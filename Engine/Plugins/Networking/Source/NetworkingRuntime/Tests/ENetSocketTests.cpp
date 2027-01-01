#include <gtest/gtest.h>

#include "Containers/Algorithm.h"
#include "Containers/HashTable.h"
#include "Containers/StringFormat.h"
#include "ENet/ENetTransport.h"
#include "Memory/Memcpy.h"
#include "Memory/SmartPtr.h"
#include "Platform/Time/PlatformTime.h"

using namespace Lumina;

namespace
{
    constexpr uint16 kPort     = 45891;
    constexpr uint8  kChannels = 2;

    // A server and clients on this machine, over real sockets.
    struct FLoopback
    {
        struct FEnd
        {
            FENetTransport         Transport;
            FConnectionHandle      Host;
            TVector<FNetworkEvent> Events;

            int32 CountOf(ENetworkEventType Type) const
            {
                return static_cast<int32>(Algo::CountIf(Events, [&](const FNetworkEvent& Event) { return Event.Type == Type; }));
            }
        };

        FEnd                      Server;
        TVector<TUniquePtr<FEnd>> Clients;

        bool Start(uint32 Sockets, uint32 MaxConnections, uint32 MaxPerAddress = 0)
        {
            return Server.Transport.StartServer(FListenParams{ .Port = kPort, .MaxConnections = MaxConnections, .ChannelCount = kChannels, .MaxPerAddress = MaxPerAddress, .Sockets = Sockets });
        }

        void Join(int32 Count)
        {
            for (int32 Index = 0; Index < Count; ++Index)
            {
                FConnectParams Params;
                Params.Address      = FNetworkAddress{ "127.0.0.1", kPort };
                Params.ChannelCount = kChannels;
                FEnd& Client = *Clients.AddGetRef(MakeUnique<FEnd>());
                Client.Host  = Client.Transport.ConnectToServer(Params);
            }
        }

        void Pump()
        {
            Server.Transport.Flush();
            Server.Transport.Service(Server.Events);
            for (const TUniquePtr<FEnd>& Client : Clients)
            {
                Client->Transport.Flush();
                Client->Transport.Service(Client->Events);
            }
        }

        template<typename TDone>
        bool PumpUntil(TDone&& Done, double Seconds = 5.0)
        {
            for (const double GiveUpAt = PlatformTime::Seconds() + Seconds; PlatformTime::Seconds() < GiveUpAt;)
            {
                Pump();
                if (Done()) { return true; }
            }
            return false;
        }

        int32 CountOf(ENetworkEventType Type) const
        {
            int32 Count = 0;
            for (const TUniquePtr<FEnd>& Client : Clients) { Count += Client->CountOf(Type); }
            return Count;
        }

        bool AllJoined() const
        {
            return CountOf(ENetworkEventType::Connected) == Clients.Num() && Server.CountOf(ENetworkEventType::Connected) == Clients.Num();
        }
    };

    uint32 ValueOf(const FNetworkEvent& Event)
    {
        uint32 Value = ~0u;
        if (Event.Data.Num() == sizeof(Value)) { Memory::Memcpy(&Value, Event.Data.GetData(), sizeof(Value)); }
        return Value;
    }
}

TEST(ENetSockets, PlayersAreSpreadEvenly)
{
    FLoopback Net;
    ASSERT_TRUE(Net.Start(3, 30));
    Net.Join(30);
    ASSERT_TRUE(Net.PumpUntil([&] { return Net.AllJoined(); }));

    THashMap<FString, int32> ByPort;
    for (const auto& Client : Net.Clients) { ++ByPort[Client->Transport.GetRemoteAddress(Client->Host)]; }
    EXPECT_EQ(ByPort.Num(), 3);
    for (const auto& [Address, Count] : ByPort) { EXPECT_EQ(Count, 10) << *Address; }
}

TEST(ENetSockets, EachPlayerGetsItsOwnMessagesInOrder)
{
    constexpr uint32 kEach = 20;
    for (const uint32 Sockets : { 1u, 4u })
    {
        FLoopback Net;
        ASSERT_TRUE(Net.Start(Sockets, 16));
        Net.Join(16);
        ASSERT_TRUE(Net.PumpUntil([&] { return Net.AllJoined(); }));

        // Each says who it is, so the server knows which connection is whose.
        for (uint32 Index = 0; Index < 16; ++Index)
        {
            EXPECT_TRUE(Net.Clients[static_cast<int32>(Index)]->Transport.Send(Net.Clients[static_cast<int32>(Index)]->Host, &Index, sizeof(Index), 0, ESendMode::Reliable));
        }
        ASSERT_TRUE(Net.PumpUntil([&] { return Net.Server.CountOf(ENetworkEventType::Data) == 16; }));
        TVector<FConnectionHandle> Connections(16);
        for (const FNetworkEvent& Event : Net.Server.Events)
        {
            if (Event.Type == ENetworkEventType::Data) { Connections[static_cast<int32>(ValueOf(Event))] = Event.Connection; }
        }

        TVector<uint32> Values(16 * kEach);
        TVector<FNetPacket> Packets;
        for (uint32 Index = 0; Index < 16 * kEach; ++Index)
        {
            Values[static_cast<int32>(Index)] = Index;
            Packets.EmplaceGetRef(Connections[static_cast<int32>(Index % 16)], &Values[static_cast<int32>(Index)], sizeof(uint32), uint8(0), ESendMode::Reliable);
        }
        Net.Server.Transport.SendAll(Packets);
        ASSERT_TRUE(Net.PumpUntil([&] { return Net.CountOf(ENetworkEventType::Data) == static_cast<int32>(16 * kEach); }));
        for (uint32 Index = 0; Index < 16; ++Index)
        {
            uint32 Next = Index;
            for (const FNetworkEvent& Event : Net.Clients[static_cast<int32>(Index)]->Events)
            {
                if (Event.Type != ENetworkEventType::Data) { continue; }
                EXPECT_EQ(ValueOf(Event), Next);
                Next += 16;
            }
            EXPECT_EQ(Next, Index + 16 * kEach);
        }
    }
}

TEST(ENetSockets, ThoseWhoLeaveMakeRoomOnTheSocketTheyLeft)
{
    FLoopback Net;
    ASSERT_TRUE(Net.Start(2, 160));
    Net.Join(160);
    ASSERT_TRUE(Net.PumpUntil([&] { return Net.AllJoined(); }));

    // Everybody on the second socket leaves, and as many others come.
    const FString Second = Format("127.0.0.1:{}", kPort + 1);
    const int32 Before = Net.Clients.Num();
    Net.Clients.RemoveAll([&](const auto& Client)
    {
        const bool bLeaves = Client->Transport.GetRemoteAddress(Client->Host) == Second;
        if (bLeaves) { Client->Transport.Disconnect(Client->Host, 7, true); Client->Transport.Flush(); }
        return bLeaves;
    });
    const int32 Left = Before - Net.Clients.Num();
    EXPECT_EQ(Left, 80);
    ASSERT_TRUE(Net.PumpUntil([&] { return Net.Server.CountOf(ENetworkEventType::Disconnected) == Left; }));
    for (const FNetworkEvent& Event : Net.Server.Events)
    {
        EXPECT_TRUE(Event.Type != ENetworkEventType::Disconnected || Event.Reason == 7);
    }
    Net.Join(Left);
    EXPECT_TRUE(Net.PumpUntil([&] { return Net.CountOf(ENetworkEventType::Connected) == 160; }));
}

TEST(ENetSockets, OneAddressHoldsNoMoreThanItMay)
{
    FLoopback Net;
    ASSERT_TRUE(Net.Start(3, 30, 5));
    Net.Join(9);
    EXPECT_TRUE(Net.PumpUntil([&] { return Net.Server.CountOf(ENetworkEventType::Connected) == 5; }));
    Net.PumpUntil([] { return false; }, 0.5);
    EXPECT_EQ(Net.Server.CountOf(ENetworkEventType::Connected), 5);
    EXPECT_EQ(Net.CountOf(ENetworkEventType::Connected), 5);
}

TEST(ENetSockets, AServerThatGoesAwayTellsEveryPlayer)
{
    FLoopback Net;
    ASSERT_TRUE(Net.Start(3, 12));
    Net.Join(12);
    ASSERT_TRUE(Net.PumpUntil([&] { return Net.AllJoined(); }));
    for (const FNetworkEvent& Event : TVector<FNetworkEvent>(Net.Server.Events))
    {
        if (Event.Type == ENetworkEventType::Connected) { Net.Server.Transport.Disconnect(Event.Connection, 3, false); }
    }
    EXPECT_TRUE(Net.PumpUntil([&] { return Net.CountOf(ENetworkEventType::Disconnected) == 12; }));
    for (const auto& Client : Net.Clients)
    {
        EXPECT_EQ(Client->CountOf(ENetworkEventType::Connected), 1);
        EXPECT_EQ(Client->Events.Last().Reason, 3u);
    }
}
