#include <gtest/gtest.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "Components/NetworkComponent.h"
#include "Config/NetworkSettings.h"
#include "Containers/StringFormat.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Math/Random.h"
#include "Core/Object/ObjectCore.h"
#include "ENet/ENetTransport.h"
#include "Net/INetworkTransport.h"
#include "Net/NetPropertyDelivery.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Net/NetworkSystemInternal.h"
#include "Platform/Process/PlatformProcess.h"
#include "Platform/Time/PlatformTime.h"
#include "TaskSystem/TaskSystem.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/ProjectileComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/WorldSettings.h"

// Run with GTEST_ALSO_RUN_DISABLED_TESTS=1 and a filter of NetCrowdBench.*
namespace Lumina::NetworkSystemInternal
{
    namespace
    {
        constexpr float kTickSeconds = 1.0f / 60.0f;

        // Takes every packet, and confirms all but the lost ones a few ticks later as a real client would.
        struct FAckingTransport final : INetworkTransport
        {
            struct FPeer
            {
                FNetPropertyAcks Acks;
                TVector<uint32>  Arriving;
            };
            TVector<FPeer> Peers;
            FRandomStream  Rng{ 7 };
            float          LossShare = 0.0f;
            uint64         Bytes     = 0;
            uint64         Packets   = 0;

            bool StartServer(const FListenParams&) override { return false; }
            FConnectionHandle ConnectToServer(const FConnectParams&) override { return {}; }
            bool IsServer() const override { return true; }
            void Disconnect(FConnectionHandle, uint32, bool) override {}
            void Service(TVector<FNetworkEvent>&) override {}
            EConnectionState GetConnectionState(FConnectionHandle) const override { return EConnectionState::Connected; }

            bool Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8, ESendMode Mode) override
            {
                Bytes += Size;
                ++Packets;
                if (Mode != ESendMode::Reliable && Rng.RandRange(0.0f, 1.0f) >= LossShare)
                {
                    Net::ForEachFramedMessage(static_cast<const uint8*>(Data), Size, [&](const uint8* Msg, SIZE_T MsgSize)
                    {
                        uint32 Seq = 0;
                        if (NetProperties::ReadPacketHeader(Msg, MsgSize, Seq) != 0) { Peers[static_cast<int32>(Connection.Value) - 1].Arriving.Add(Seq); }
                    });
                }
                return true;
            }
        };

        // Real clients on this machine, which only confirm what reaches them.
        struct FSocketPeers
        {
            static constexpr uint16 kPort = 45871;

            struct FPeer
            {
                TUniquePtr<FENetTransport> Transport = MakeUnique<FENetTransport>();
                FConnectionHandle          Host;
                FNetPropertyAcks           Acks;
                TVector<FNetworkEvent>     Events;
                bool                       bConnected = false;
            };
            TVector<FPeer>         Peers;
            TVector<FNetworkEvent> Events;
            std::atomic<uint64>    Bytes   = 0;
            std::atomic<uint64>    Packets = 0;

            bool Connect(INetworkTransport& Server, uint32 Players, uint32 Sockets)
            {
                if (!Server.StartServer(FListenParams{ .Port = kPort, .MaxConnections = Players, .ChannelCount = NetChannelCount, .Sockets = Sockets }))
                {
                    return false;
                }
                Peers.SetNum(static_cast<int32>(Players));
                int32  Started = 0;
                uint32 Joined  = 0;
                const double GiveUpAt = PlatformTime::Seconds() + 20.0;
                while (Joined < Players && PlatformTime::Seconds() < GiveUpAt)
                {
                    for (int32 Burst = 0; Burst < 100 && Started < Peers.Num(); ++Burst, ++Started)
                    {
                        FConnectParams Params;
                        Params.Address      = FNetworkAddress{ "127.0.0.1", kPort };
                        Params.ChannelCount = NetChannelCount;
                        Peers[Started].Host = Peers[Started].Transport->ConnectToServer(Params);
                    }
                    Receive(true);
                    Events.Reset();
                    Server.Service(Events);
                    for (const FNetworkEvent& Event : Events) { Joined += Event.Type == ENetworkEventType::Connected ? 1 : 0; }
                }
                return Joined == Players;
            }

            void Receive(bool bConfirm)
            {
                Jobs::ParallelFor(static_cast<uint32>(Peers.Num()), [&](uint32 Index, uint32)
                {
                    FPeer& Peer = Peers[static_cast<int32>(Index)];
                    if (!Peer.Host.IsValid())
                    {
                        return;
                    }
                    Peer.Events.Reset();
                    Peer.Transport->Service(Peer.Events);
                    for (const FNetworkEvent& Event : Peer.Events)
                    {
                        if (Event.Type != ENetworkEventType::Data) { continue; }
                        Bytes   += static_cast<uint64>(Event.Data.Num());
                        Packets += 1;
                        Net::ForEachFramedMessage(Event.Data.GetData(), static_cast<SIZE_T>(Event.Data.Num()), [&](const uint8* Msg, SIZE_T Size)
                        {
                            const ENetMessage Type = static_cast<ENetMessage>(Msg[0]);
                            uint32 Seq = 0;
                            if ((Type == ENetMessage::TransformSnapshot || Type == ENetMessage::PropertyPacket) && NetProperties::ReadPacketHeader(Msg, Size, Seq) != 0)
                            {
                                NetProperties::NoteReceived(Peer.Acks, Seq);
                            }
                        });
                    }
                    TVector<uint8> Ack;
                    if (bConfirm && NetProperties::WriteAck(Peer.Acks, PlatformTime::Seconds(), Ack))
                    {
                        Peer.Transport->Send(Peer.Host, Ack.GetData(), static_cast<SIZE_T>(Ack.Num()), 0, ESendMode::Unreliable);
                        Peer.Transport->Flush();
                    }
                }, 16);
            }

            void TakeAcks(FNetWorldState& State)
            {
                Events.Reset();
                State.Transport->Service(Events);
                for (const FNetworkEvent& Event : Events)
                {
                    if (Event.Type == ENetworkEventType::Data)
                    {
                        Net::ForEachFramedMessage(Event.Data.GetData(), static_cast<SIZE_T>(Event.Data.Num()), [&](const uint8* Msg, SIZE_T Size)
                        {
                            uint32 Latest = 0;
                            uint64 Bits   = 0;
                            if (NetProperties::ReadAck(Msg, Size, Latest, Bits)) { NetProperties::ApplyAck(State.ClientViews[Event.Connection.Value].Properties, Latest, Bits); }
                        });
                    }
                }
            }
        };

        struct FCrowd
        {
            const char* Name;
            uint32      Players;
            float       Side;        // of the square they stand in
            int32       MaxRelevant;
            float       LossShare;
            uint32      Sockets = 0; // 0 to send nothing for real
        };

        void Measure(const FCrowd& Crowd)
        {
            // Everyone joining at once takes real links a while to get over.
            const int32 kWarmTicks      = Crowd.Sockets == 0 ? 90 : 400;
            constexpr int32 kTicks      = 120;
            constexpr float kWalkSpeed  = 4.0f;
            // One in this many players has a field change each tick.
            constexpr uint32 kChangeOneIn = 30;

            RegisterPendingTypes();
            if (!Jobs::IsRuntimeRunning())
            {
                Jobs::Initialize();
            }
            FCommandLine CommandLine;
            const bool bOwnsCommandLine = Global::GCommandLine == nullptr;
            if (bOwnsCommandLine)
            {
                Global::GCommandLine = &CommandLine;
            }
            CNetworkSettings& NetSettings = *GetMutableDefault<CNetworkSettings>();
            const int32 WasMaxRelevant = NetSettings.MaxRelevantPerClient;
            NetSettings.MaxRelevantPerClient = Crowd.MaxRelevant;

            {
                ECS::FRegistry Host;
                FNetWorldState& State = Host.Ctx().Emplace<FNetWorldState>();
                FAckingTransport* Wire = Crowd.Sockets == 0 ? new FAckingTransport() : nullptr;
                FSocketPeers Real;
                State.Registry = &Host;
                State.bHost    = true;
                if (Wire != nullptr)
                {
                    State.Transport.reset(Wire);
                    Wire->LossShare = Crowd.LossShare;
                    Wire->Peers.SetNum(static_cast<int32>(Crowd.Players));
                }
                else
                {
                    State.Transport = MakeUnique<FENetTransport>();
                    ASSERT_TRUE(Real.Connect(*State.Transport, Crowd.Players, Crowd.Sockets));
                }
                TrackReplicatedChanges(Host, State);
                Host.GetSignals<SNetworkComponent>().OnDestroy.Connect<&OnNetworkComponentDestroyed>();

                FRandomStream Rng{ 11 };
                struct FWalker { ECS::FEntity Entity; FVector3 At; float Heading; };
                TVector<FWalker> Walkers;
                for (uint32 Player = 1; Player <= Crowd.Players; ++Player)
                {
                    FWalker& Walker = Walkers.EmplaceGetRef();
                    Walker.Entity  = Host.Create();
                    Walker.At      = FVector3(Rng.RandRange(-0.5f, 0.5f) * Crowd.Side, 0.0f, Rng.RandRange(-0.5f, 0.5f) * Crowd.Side);
                    Walker.Heading = Rng.RandRange(0.0f, Math::TwoPi<float>());
                    Host.Emplace<STransformComponent>(Walker.Entity).Transform = FTransform(Walker.At);
                    Host.Emplace<SProjectileComponent>(Walker.Entity);
                    Host.Emplace<SNetworkComponent>(Walker.Entity).OwningConnectionId = Player;
                    State.ClientViews[Player].bJoined = true;
                    State.ReadyClientIds.Add(Player);
                }

                SDefaultWorldSettings Settings;
                double Time = 0.0, Spent = 0.0, Worst = 0.0, Flushing = 0.0, Receiving = 0.0;
                const size_t MemoryBefore = Platform::GetProcessMemoryUsageMegaBytes();
                for (int32 Tick = 0; Tick < kWarmTicks + kTicks; ++Tick)
                {
                    Time += kTickSeconds;
                    for (FWalker& Walker : Walkers)
                    {
                        Walker.Heading += Rng.RandRange(-0.05f, 0.05f);
                        Walker.At += FVector3(std::cos(Walker.Heading), 0.0f, std::sin(Walker.Heading)) * (kWalkSpeed * kTickSeconds);
                        Walker.At.x = Math::Clamp(Walker.At.x, -0.5f * Crowd.Side, 0.5f * Crowd.Side);
                        Walker.At.z = Math::Clamp(Walker.At.z, -0.5f * Crowd.Side, 0.5f * Crowd.Side);
                        Host.Get<ECS::Write<STransformComponent>>(Walker.Entity).Transform.SetLocation(Walker.At);
                    }
                    for (uint32 Change = 0; Change < Crowd.Players / kChangeOneIn; ++Change)
                    {
                        const int32 Which = Math::Min(static_cast<int32>(Rng.RandRange(0.0f, 1.0f) * Walkers.Num()), Walkers.Num() - 1);
                        Host.Get<ECS::Write<SProjectileComponent>>(Walkers[Which].Entity).GravityScale += 1.0f;
                    }
                    if (Tick == kWarmTicks)
                    {
                        if (Wire != nullptr) { Wire->Bytes = Wire->Packets = 0; }
                        Real.Bytes   = 0;
                        Real.Packets = 0;
                        for (double& Sum : State.PhaseMsSum) { Sum = 0.0; }
                    }

                    const double Start = PlatformTime::Seconds();
                    if (Wire == nullptr) { Real.TakeAcks(State); }
                    const double Received = PlatformTime::Seconds();
                    RefreshNetRoles(Host, State, true);
                    MarkSyncChanges(Host, State);
                    MaintainDynamicLifetime(Host, State);
                    ServerReplicateRelevant(Host, State, Settings, kTickSeconds, Time);
                    const double Written = PlatformTime::Seconds();
                    State.Transport->Flush();
                    const double End = PlatformTime::Seconds();
                    const double Ms = (End - Start) * 1000.0;
                    if (Tick >= kWarmTicks)
                    {
                        Flushing  += (End - Written) * 1000.0;
                        Receiving += (Received - Start) * 1000.0;
                        Spent += Ms;
                        Worst = Math::Max(Worst, Ms);
                    }

                    constexpr int32 kAckEvery = 3;
                    if (Wire == nullptr)
                    {
                        Real.Receive(Tick % kAckEvery == 0);
                    }
                    else if (Tick % kAckEvery == 0)
                    {
                        for (uint32 Player = 1; Player <= Crowd.Players; ++Player)
                        {
                            FAckingTransport::FPeer& Peer = Wire->Peers[static_cast<int32>(Player) - 1];
                            for (const uint32 Seq : Peer.Arriving) { NetProperties::NoteReceived(Peer.Acks, Seq); }
                            Peer.Arriving.Reset();
                            NetProperties::ApplyAck(State.ClientViews[Player].Properties, Peer.Acks.Latest, Peer.Acks.Bits);
                        }
                    }
                }

                const double Seconds = kTicks * kTickSeconds;
                const uint64 Bytes   = Wire != nullptr ? Wire->Bytes : Real.Bytes.load();
                const uint64 Packets = Wire != nullptr ? Wire->Packets : Real.Packets.load();
                const FString Summary = Format("{}: {:.2f} ms a tick, worst {:.2f}, {:.1f} KB/s and {:.0f} packets/s a client, {} held, {} MB\n"
                    "    extract {:.2f}  state {:.2f}  relevancy {:.2f}  messages {:.2f}  payloads {:.2f}  send {:.2f}  flush {:.2f}  receive {:.2f}\n",
                    Crowd.Name, Spent / kTicks, Worst, Bytes / 1024.0 / Seconds / Crowd.Players, Packets / Seconds / Crowd.Players, State.Stats.RelevantAvg,
                    Platform::GetProcessMemoryUsageMegaBytes() - MemoryBefore, State.PhaseMsSum[0] / kTicks, State.PhaseMsSum[1] / kTicks,
                    State.PhaseMsSum[2] / kTicks, State.PhaseMsSum[3] / kTicks, State.PhaseMsSum[5] / kTicks, State.PhaseMsSum[6] / kTicks, Flushing / kTicks, Receiving / kTicks);
                std::fputs(*Summary, stdout);
                std::fflush(stdout);
            }

            NetSettings.MaxRelevantPerClient = WasMaxRelevant;
            if (bOwnsCommandLine)
            {
                Global::GCommandLine = nullptr;
            }
        }
    }

    TEST(NetCrowdBench, DISABLED_SocketHundred)     { Measure({ "100 players in 100 m, for real",       100,  100.0f,   0, 0.0f, 1 }); }
    TEST(NetCrowdBench, DISABLED_SocketThousand)    { Measure({ "1000 players in 150 m, for real",     1000,  150.0f,   0, 0.0f, 1 }); }
    TEST(NetCrowdBench, DISABLED_SocketsThousand)   { Measure({ "1000 players in 150 m, 4 sockets",    1000,  150.0f,   0, 0.0f, 4 }); }
    TEST(NetCrowdBench, DISABLED_SocketThousands)   { Measure({ "3000 players in 300 m, 8 sockets",    3000,  300.0f,   0, 0.0f, 8 }); }
    TEST(NetCrowdBench, DISABLED_SocketsNearest)    { Measure({ "5000 players in 300 m, nearest 256, 8 sockets", 5000, 300.0f, 256, 0.0f, 8 }); }
    TEST(NetCrowdBench, DISABLED_Few)               { Measure({ "8 players with each other",            8,   50.0f,   0, 0.01f }); }
    TEST(NetCrowdBench, DISABLED_Hundred)           { Measure({ "100 players in 100 m",               100,  100.0f,   0, 0.01f }); }
    TEST(NetCrowdBench, DISABLED_ThousandTogether)  { Measure({ "1000 players in 150 m",             1000,  150.0f,   0, 0.01f }); }
    TEST(NetCrowdBench, DISABLED_ThousandNearest)   { Measure({ "1000 players in 150 m, nearest 256", 1000, 150.0f, 256, 0.01f }); }
    TEST(NetCrowdBench, DISABLED_ThousandsTogether) { Measure({ "3000 players in 300 m",             3000,  300.0f,   0, 0.01f }); }
    TEST(NetCrowdBench, DISABLED_ThousandsNearest)  { Measure({ "5000 players in 300 m, nearest 256", 5000, 300.0f, 256, 0.01f }); }
    TEST(NetCrowdBench, DISABLED_ThousandsSpread)   { Measure({ "5000 players over 4 km",            5000, 4000.0f,   0, 0.01f }); }
}
