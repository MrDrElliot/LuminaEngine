#include "RuntimePCH.h"
#include "NetworkSystem.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Engine/Engine.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Log/Log.h"
#include "LuminaNetworkRuntime.h"
#include "Net/NetCountingTransport.h"
#include "Net/NetMessages.h"
#include "Net/NetPrediction.h"
#include "Net/NetReplication.h"
#include "Net/NetReplicationGraph.h"
#include "Net/NetSimulation.h"
#include "Net/NetWorldState.h"
#include "Networking/INetworkTransport.h"
#include "Physics/PhysicsScene.h"
#include "Platform/Process/PlatformProcess.h"
#include "Platform/Time/PlatformTime.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptNet.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Systems/LifetimeSystem.h"
#include "World/Entity/Systems/ScriptSyncSystem.h"
#include "World/Entity/Systems/SystemContext.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/World.h"
#include "World/WorldContext.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
        bool IsServerMode(ENetMode Mode)
        {
            return Mode == ENetMode::ListenServer || Mode == ENetMode::DedicatedServer;
        }

        const char* NetModeToString(ENetMode Mode)
        {
            switch (Mode)
            {
            case ENetMode::Standalone:      return "Standalone";
            case ENetMode::Client:          return "Client";
            case ENetMode::ListenServer:    return "ListenServer";
            case ENetMode::DedicatedServer: return "DedicatedServer";
            }
            return "Unknown";
        }

        const char* MessageName(uint32 Type)
        {
            switch (static_cast<ENetMessage>(Type))
            {
                case ENetMessage::TransformSnapshot: return "transform";
                case ENetMessage::ScriptRpc:         return "rpc";
                case ENetMessage::OwnershipUpdate:   return "ownership";
                case ENetMessage::SpawnEntity:       return "spawn";
                case ENetMessage::DespawnEntity:     return "despawn";
                case ENetMessage::TearOffEntity:     return "tearoff";
                case ENetMessage::EventMessage:      return "message";
                case ENetMessage::LoadSubLevel:
                case ENetMessage::UnloadSubLevel:    return "sublevel";
                case ENetMessage::PropertyUpdate:
                case ENetMessage::PropertyPacket:    return "property";
                case ENetMessage::MoveAck:           return "moveack";
                case ENetMessage::ObjectExport:      return "objects";
                case ENetMessage::AssetExport:       return "assets";
                case ENetMessage::NameExport:        return "names";
                default:                             return "other";
            }
        }

        void LogStats(FNetWorldState& State, float DeltaTime)
        {
            static const float Interval = (float)Global::GCommandLine->GetInt("netstats").Get(0);
            if (Interval <= 0.0f || State.Transport == nullptr)
            {
                return;
            }

            // From this world's first stage to its send, which leaves out the frame cap's sleep.
            const float FrameMs = static_cast<float>((PlatformTime::Seconds() - State.StatsTickStart) * 1000.0);
            State.StatsFrameMsMax = Math::Max(State.StatsFrameMsMax, FrameMs);
            State.StatsFrameMsSum += FrameMs;
            ++State.StatsFrames;
            State.StatsTimer += DeltaTime;
            if (State.StatsTimer < Interval)
            {
                return;
            }

            const FNetworkStats Totals = State.Transport->GetStats();
            TVector<FConnectionStats> Peers;
            State.Transport->GetConnectionStats(Peers);
            uint32 RttSum = 0, RttMax = 0, BacklogMax = 0;
            float LossMax = 0.0f;
            for (const FConnectionStats& Peer : Peers)
            {
                RttSum += Peer.RoundTripTimeMs;
                RttMax = Math::Max(RttMax, Peer.RoundTripTimeMs);
                LossMax = Math::Max(LossMax, Peer.PacketLoss);
                BacklogMax = Math::Max(BacklogMax, State.Transport->GetReliableBacklogBytes(FConnectionHandle{ Peer.ConnectionId }));
            }
            const float Seconds = State.StatsTimer;
            LOG_DISPLAY("[Net][Stats] clients {}  tick {:.0f} Hz  out {:.1f} KB/s  in {:.1f} KB/s  rtt avg {} max {} ms  relevant avg {} max {}  work avg {:.2f} max {:.2f} ms  backlog max {:.1f} KB  loss max {:.1f}%  memory {} MB  net receive {:.2f} send avg {:.2f} max {:.2f} ms",
                State.ConnectedClients, (double)State.StatsFrames / State.StatsTimer,
                (double)(Totals.TotalSentBytes - State.StatsLastSent) / 1024.0 / Seconds,
                (double)(Totals.TotalReceivedBytes - State.StatsLastReceived) / 1024.0 / Seconds,
                Peers.IsEmpty() ? 0u : RttSum / (uint32)Peers.Num(), RttMax,
                State.Stats.RelevantAvg, State.Stats.RelevantMax,
                State.StatsFrames ? State.StatsFrameMsSum / State.StatsFrames : 0.0, State.StatsFrameMsMax,
                BacklogMax / 1024.0, LossMax * 100.0f, Platform::GetProcessMemoryUsageMegaBytes(),
                State.StatsFrames ? State.StatsReceiveMsSum / State.StatsFrames : 0.0,
                State.StatsFrames ? State.StatsSendMsSum / State.StatsFrames : 0.0, State.StatsSendMsMax);

            if (FNetCountingTransport* Counting = State.CountingTransport)
            {
                const TArray<uint64, FNetCountingTransport::TypeCount> Bytes = Counting->TakeBytesByType();
                FString Breakdown;
                for (uint32 Type = 0; Type < FNetCountingTransport::TypeCount; ++Type)
                {
                    if (Bytes[Type] > 0)
                    {
                        Breakdown += *Format("  {} {:.1f}", MessageName(Type), (double)Bytes[Type] / 1024.0 / Seconds);
                    }
                }
                LOG_DISPLAY("[Net][Stats] out KB/s by type{}", *Breakdown);
            }

            static const char* const PhaseNames[] = { "extract", "schedule", "relevancy", "messages", "exports", "payloads", "send", "flush" };
            FString Phases;
            for (uint32 Phase = 0; Phase < static_cast<uint32>(ENetPhase::Count); ++Phase)
            {
                Phases += *Format("  {} {:.2f}/{:.1f}", PhaseNames[Phase], State.StatsFrames ? State.PhaseMsSum[Phase] / State.StatsFrames : 0.0, State.PhaseMsMax[Phase]);
                State.PhaseMsSum[Phase] = 0.0;
                State.PhaseMsMax[Phase] = 0.0;
            }
            LOG_DISPLAY("[Net][Stats] ms per tick avg/max{}", *Phases);

            State.StatsLastSent     = Totals.TotalSentBytes;
            State.StatsLastReceived = Totals.TotalReceivedBytes;
            State.StatsTimer        = 0.0f;
            State.StatsFrameMsMax   = 0.0f;
            State.StatsFrameMsSum   = 0.0;
            State.StatsReceiveMsSum = 0.0;
            State.StatsSendMsSum    = 0.0;
            State.StatsSendMsMax    = 0.0f;
            State.StatsFrames       = 0;
        }

        void SendFrame(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, const SSystemContext& Context, bool bServer)
        {
            LUMINA_PROFILE_SCOPE();
            NetSimulation::Pump(World, State, bServer);
            if (bServer)
            {
                ProcessTearOffs(World, Registry, State);
                MarkSyncChanges(Registry, State);
                if (!State.ReadyClientIds.IsEmpty())
                {
                    State.Stats.PropertyUpdatesSent = 0;
                    State.Stats.bKeyframeThisTick   = false;

                    // A periodic keyframe re-arms every client's baseline so a dropped delta heals.
                    const SDefaultWorldSettings& WorldSettings = World->GetDefaultWorldSettings();
                    const float KeyframeInterval = WorldSettings.TransformKeyframeInterval;
                    if (KeyframeInterval > 0.0f)
                    {
                        State.TimeSinceKeyframe += Context.GetDeltaTime();
                        if (State.TimeSinceKeyframe >= KeyframeInterval)
                        {
                            State.TimeSinceKeyframe       = 0.0f;
                            State.Stats.bKeyframeThisTick = true;
                        }
                    }

                    {
                        LUMINA_PROFILE_SECTION("Net/DynamicLifetime");
                        MaintainDynamicLifetime(Registry, State);
                    }

                    // Broadcast inside ServerReplicateRelevant, after the spawns mint and export their indices.
                    TVector<uint8> ReliableBatch;
                    ReplicateStableDespawns(Registry, State, ReliableBatch);
                    State.PendingProperties.Reset();
                    State.PendingPropertyBytes.Reset();
                    ReplicateDirtyProperties(Registry, State, Context.GetTime());

                    ServerReplicateRelevant(Registry, State, WorldSettings,
                        Context.GetDeltaTime(), static_cast<float>(Context.GetTime()), ReliableBatch);
                    LUMINA_PROFILE_SECTION("Net/Acks");
                    NetPrediction::SendAcks(Registry, State, Context.GetDeltaTime());
                }
                else
                {
                    SeedDirtyBaselines(Registry, State);
                }
            }
            else
            {
                TickClientSession(World, State);

                if (State.bClientConnected)
                {
                    SendOwnedTransforms(Registry, State, Context.GetDeltaTime());
                    NetPrediction::SendCommands(Registry, State);

                    TVector<uint8> Ack;
                    if (NetProperties::WriteAck(State.PropertyAcks, Ack))
                    {
                        State.Transport->Send(State.ServerConnection, Ack.GetData(), static_cast<SIZE_T>(Ack.Num()), NetPropertyChannel, ESendMode::UnreliableSequenced);
                    }
                }
            }

            {
                LUMINA_PROFILE_SECTION("Net/FlushRpcs");
                FlushRpcs(State);
            }
            {
                LUMINA_PROFILE_SECTION("Net/TransportFlush");
                const double FlushStart = PlatformTime::Seconds();
                State.Transport->Flush();
                const double FlushMs = (PlatformTime::Seconds() - FlushStart) * 1000.0;
                State.PhaseMsSum[static_cast<uint32>(ENetPhase::Flush)] += FlushMs;
                State.PhaseMsMax[static_cast<uint32>(ENetPhase::Flush)] = Math::Max(State.PhaseMsMax[static_cast<uint32>(ENetPhase::Flush)], FlushMs);
            }
            if (bServer)
            {
                LogStats(State, Context.GetDeltaTime());
            }
        }

        // Client, the first property packet that may touch entities whose spawns came before it.
        void ApplyPropertyFence(FNetWorldState& State, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8  Type     = 0;
            uint32 Sequence = 0;
            Reader << Type;
            Reader << Sequence;
            if (!Reader.HasError())
            {
                State.PropertyAcks.Floor = Math::Max(State.PropertyAcks.Floor, Sequence);
            }
        }

        // Host, which property packets a client says arrived, so the ones it missed go again.
        void ApplyPropertyAck(FNetWorldState& State, uint32 Sender, const uint8* Data, SIZE_T Size)
        {
            uint32 Latest = 0;
            uint32 Bits   = 0;
            FNetClientView* View = State.ClientViews.Find(Sender);
            if (View != nullptr && NetProperties::ReadAck(Data, Size, Latest, Bits))
            {
                State.Stats.PropertyPacketsLost += NetProperties::ApplyAck(View->Properties, Latest, Bits);
            }
        }

        // Host to client only, so a client that sends one of these is ignored.
        void DispatchHostMessage(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, uint32 Sender, ENetMessage Type, const uint8* Msg, SIZE_T MsgSize)
        {
            switch (Type)
            {
            case ENetMessage::TransformSnapshot: ApplyTransformSnapshot(Registry, State, Msg, MsgSize); break;
            case ENetMessage::OwnershipUpdate:   ApplyOwnershipUpdate(Registry, State, Msg, MsgSize); break;
            case ENetMessage::SpawnEntity:       ApplySpawnEntity(Registry, State, Sender, Msg, MsgSize); break;
            case ENetMessage::DespawnEntity:     ApplyDespawnEntity(Registry, State, Msg, MsgSize); break;
            case ENetMessage::TearOffEntity:     ApplyTearOff(Registry, World, State, Msg, MsgSize); break;
            case ENetMessage::PropertyUpdate:    ApplyPropertyUpdate(Registry, State, Sender, Msg, MsgSize); break;
            case ENetMessage::PropertyPacket:    ApplyPropertyPacket(Registry, State, Sender, Msg, MsgSize); break;
            case ENetMessage::PropertyFence:     ApplyPropertyFence(State, Msg, MsgSize); break;
            case ENetMessage::MoveAck:
                if (Physics::IPhysicsScene* Scene = World->GetPhysicsScene())
                {
                    NetPrediction::ReceiveAck(Registry, State, *Scene, NetPrediction::FixedStepOf(World), Msg, MsgSize);
                }
                break;
            default:
                break;
            }
        }

        // Client to host only.
        void DispatchClientMessage(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, uint32 Sender, double ServerNow, ENetMessage Type,
            const uint8* Msg, SIZE_T MsgSize)
        {
            switch (Type)
            {
            case ENetMessage::PropertyAck:     ApplyPropertyAck(State, Sender, Msg, MsgSize); break;
            case ENetMessage::ClientTransform: ApplyClientTransform(Registry, State, Sender, ServerNow, Msg, MsgSize); break;
            case ENetMessage::MoveCommands:
                if (Physics::IPhysicsScene* Scene = World->GetPhysicsScene())
                {
                    NetPrediction::ReceiveCommands(Registry, *Scene, NetPrediction::FixedStepOf(World), Sender, Msg, MsgSize);
                }
                break;
            default:
                break;
            }
        }

        void DispatchMessage(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, double ServerNow, bool bServer, FConnectionHandle Connection,
            const uint8* Msg, SIZE_T MsgSize)
        {
            // The type came off the wire, so it may be anything.
            const ENetMessage Type   = static_cast<ENetMessage>(Msg[0]);
            const uint32      Sender = Connection.Value;
            if (HandleSessionMessage(World, Registry, State, bServer, Connection, Type, Msg, MsgSize))
            {
                return;
            }
            // A connection that has not joined could be any build or anyone, so nothing else of its is read.
            if (bServer && !HasJoined(State, Sender))
            {
                return;
            }
            if (NetSimulation::HandleMessage(World, State, bServer, Sender, Type, Msg, MsgSize))
            {
                return;
            }

            switch (Type)
            {
            // The index space is sender-owned, and the host needs a client's for the references in its RPC arguments.
            case ENetMessage::ObjectExport: Net::ApplyObjectExport(State.InObjects[Sender], Msg, MsgSize); break;
            case ENetMessage::AssetExport:  Net::ApplyAssetExport(State.InAssets[Sender], Msg, MsgSize); break;
            case ENetMessage::NameExport:   Net::ApplyNameExport(State.InNames[Sender], Msg, MsgSize); break;
            case ENetMessage::ScriptRpc:    ReceiveScriptRpc(Registry, State, bServer, Sender, Msg, MsgSize); break;
            case ENetMessage::EventMessage:
                NetMessages::Apply(State, FLuminaNetworkRuntime::Get().GetScriptNetMessages(), bServer ? Sender : 0u, Msg, MsgSize);
                break;
            default:
                if (bServer)
                {
                    DispatchClientMessage(World, Registry, State, Sender, ServerNow, Type, Msg, MsgSize);
                }
                else
                {
                    DispatchHostMessage(World, Registry, State, Sender, Type, Msg, MsgSize);
                }
                break;
            }
        }
    }

    void CNetworkSystem::Configure()
    {
        RequireUpdate(EUpdateStage::FrameStart);
        RequireUpdate(EUpdateStage::FrameEnd);
        // The frame end snapshot leaves out what expired this frame.
        RunsAfter<CLifetimeSystem>();
        // Sync fields a script wrote this frame have to be compared before the send reads them.
        RunsAfter<CScriptSyncSystem>();
    }

    void CNetworkSystem::OnExclusiveUpdate(const SExclusiveContext& Context)
    {
        using namespace NetworkSystemInternal;

        ECS::FRegistry& Registry = Context.GetRegistry();

        CWorld* World = Context.GetWorld();
        if (World == nullptr)
        {
            return;
        }

        const ENetMode NetMode = World->GetNetMode();
        if (NetMode == ENetMode::Standalone)
        {
            return;
        }

        // Lazily create the per-world net state on the first networked tick; log the role once.
        FNetWorldState* State = Registry.Ctx().Find<FNetWorldState>();
        if (State == nullptr)
        {
            State = &Registry.Ctx().Emplace<FNetWorldState>();
            State->Registry = &Registry;
            State->Events   = &Context.GetEvents();
            LOG_DISPLAY("[Net] World '{}' net mode = {}", *World->GetName(), NetModeToString(NetMode));
        }
        Clock->bNetworked = true;

        const bool bServer = IsServerMode(NetMode);

        // Adopt pre-placed entities into stable NetGUIDs once, before any transport activity.
        if (!State->bStableEntitiesAdopted)
        {
            State->bStableEntitiesAdopted = true;
            AdoptStableNetworkEntities(Registry, *State, bServer);
        }

        if (!State->bInitialized)
        {
            State->bInitialized = true;

            if (Physics::IPhysicsScene* Scene = World->GetPhysicsScene())
            {
                Scene->SetCharacterStepHook([World](float, bool bAfter)
                {
                    Physics::IPhysicsScene* StepScene = World->GetPhysicsScene();
                    if (World->GetNetMode() == ENetMode::Client && StepScene != nullptr)
                    {
                        NetPrediction::OnCharacterStep(World->GetEntityRegistry(), *StepScene, bAfter);
                    }
                });
            }

            Registry.GetSignals<SNetworkComponent>().OnDestroy.Connect<&OnNetworkComponentDestroyed>();
            StartSession(World, *State, bServer);
        }

        if (State->Transport == nullptr)
        {
            return;
        }

        if (Context.GetUpdateStage() == EUpdateStage::FrameEnd)
        {
            TrackScriptSync(Registry);
            const double SendStart = PlatformTime::Seconds();
            SendFrame(World, Registry, *State, Context, bServer);
            const float SendMs = static_cast<float>((PlatformTime::Seconds() - SendStart) * 1000.0);
            State->StatsSendMsSum += SendMs;
            State->StatsSendMsMax  = Math::Max(State->StatsSendMsMax, SendMs);
            return;
        }

        State->StatsTickStart = PlatformTime::Seconds();
        if (bServer)
        {
            NetPrediction::TickBudgets(Registry, NetPrediction::FixedStepOf(World), Context.GetDeltaTime());
        }

        if (bServer)
        {
            ReleaseDepartedConnections(World, Registry, *State);
            TickHostSession(*State);
        }

        // Reuse the events buffer across ticks; Service appends, so clear it first.
        TVector<FNetworkEvent>& Events = State->ServiceEvents;
        Events.Reset();
        {
            LUMINA_PROFILE_SECTION("Net/Service");
            State->Transport->Service(Events);
        }

        for (const FNetworkEvent& Event : Events)
        {
            LUMINA_PROFILE_SECTION("Net/Event");
            switch (Event.Type)
            {
            case ENetworkEventType::Connected:
                HandleConnected(World, *State, bServer, Event.Connection);
                break;
            case ENetworkEventType::Disconnected:
                HandleDisconnected(World, *State, bServer, Event.Connection, Event.Reason);
                break;
            case ENetworkEventType::Data:
                // Every packet is a batch of length-framed messages, each led by its type byte.
                Net::ForEachFramedMessage(Event.Data.GetData(), Event.Data.Num(), [&](const uint8* Msg, SIZE_T MsgSize)
                {
                    if (MsgSize != 0)
                    {
                        DispatchMessage(World, Registry, *State, Context.GetTime(), bServer, Event.Connection, Msg, MsgSize);
                    }
                });
                break;
            }
        }

        Clock->LatestServerTime = State->LatestServerTime;
        State->StatsReceiveMsSum += (PlatformTime::Seconds() - State->StatsTickStart) * 1000.0;

        // Roles fall out of net mode + ownership; recompute every tick (cheap, few networked entities).
        RefreshNetRoles(Registry, *State, bServer);
        NetPrediction::RefreshDrives(World, Registry, bServer);

        // Smoothing back onto the transform is done by CNetMovementInterpSystem, not here.
        EnsureRepTransforms(Registry);

        if (!bServer)
        {
            // Keep proxy physics from fighting replication; each proxy is configured once.
            ConfigureProxyPhysics(Registry, World);

            if (!State->PredictedSpawns.IsEmpty())
            {
                ExpirePredictedSpawns(Registry, *State, PlatformTime::Seconds());
            }
        }
    }
}
