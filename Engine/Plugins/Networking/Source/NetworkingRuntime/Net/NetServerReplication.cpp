#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Config/NetworkSettings.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Net/INetworkTransport.h"
#include "Net/NetInterest.h"
#include "Net/NetReplication.h"
#include "Net/NetReplicationGraph.h"
#include "Net/NetWorldState.h"
#include "Platform/Time/PlatformTime.h"
#include "TaskSystem/TaskSystem.h"
#include "World/ECS/Registry.h"
#include "World/Subsystems/WorldSettings.h"

namespace Lumina::NetworkSystemInternal
{
    namespace
    {
        constexpr uint32 kBlocksPerJob = 16;

        // A joiner's first batch has everything around it, and no later one comes close.
        constexpr int32 kKeptReliableBytes = 16 * 1024;

        // A client nothing moves for hears the host's time this often.
        constexpr double kQuietSnapshotSeconds = 0.1;

        // A client takes an entity as resting only once it hears the same pose twice, and a second one this much later rarely shares the fate of the first.
        constexpr double kRestSeconds = 0.1;

        struct FClientTurn
        {
            uint32          Connection = 0;
            FNetClientView* View       = nullptr;
            bool            bDue       = false;
            float           Elapsed    = 0.0f; // since its last turn
        };

        // Each client gets its turn at the send rate, staggered so that every tick carries only a share of them.
        TVector<FClientTurn> TakeTurns(FNetWorldState& State, float SendRate, float DeltaTime, double ServerTime)
        {
            const double Interval = SendRate > 0.0f ? 1.0 / SendRate : 0.0;
            TVector<FClientTurn> Turns;
            Turns.Reserve(State.ReadyClientIds.Num());
            for (const uint32 Connection : State.ReadyClientIds)
            {
                FNetClientView& View = State.ClientViews[Connection];
                FClientTurn&    Turn = Turns.EmplaceGetRef(Connection, &View);
                if (View.NextServiceTime < 0.0)
                {
                    // A golden-ratio offset per connection spreads joiners evenly over the interval.
                    View.NextServiceTime = ServerTime + Interval * std::fmod(Connection * 0.6180339887, 1.0);
                }
                Turn.bDue = Interval <= 0.0 || View.MovesRead == 0 || ServerTime >= View.NextServiceTime;
                if (Turn.bDue)
                {
                    Turn.Elapsed         = View.LastServiceTime < 0.0 ? DeltaTime : static_cast<float>(ServerTime - View.LastServiceTime);
                    View.LastServiceTime = ServerTime;
                    View.NextServiceTime = Math::Max(View.NextServiceTime + Interval, ServerTime);
                    View.UnseenGuid      = State.GuidTable.NextDynamic;
                }
                if (View.Layers != View.ReadLayers)
                {
                    View.ReadLayers = View.Layers;
                    NetGraph::SetLayers(State.Records, Connection, View.Layers);
                }
            }
            return Turns;
        }

        void ReadWorld(ECS::FRegistry& Registry, FNetWorldState& State, const SDefaultWorldSettings& Settings, double ServerTime)
        {
            FNetRecords& Records = State.Records;
            Records.LevelStarts.Reset();
            for (const FNetSubLevel& Level : State.SubLevels) { Records.LevelStarts.Add(Level.Base); }
            NetGraph::UpdateRecords(Registry, Settings, Records, ServerTime);

            State.RecentTicks.Emplace(Records.Tick, ServerTime);
            int32 Rested = 0;
            while (ServerTime - State.RecentTicks[Rested].Time >= kRestSeconds) { State.RestTick = State.RecentTicks[Rested++].Tick; }
            State.RecentTicks.RemoveAt(0, Rested);
        }

        void WriteSpawns(ECS::FRegistry& Registry, FNetWorldState& State, const TVector<FNetStateBlock*>& Blocks)
        {
            LUMINA_PROFILE_SCOPE();
            FNetRecords& Records = State.Records;
            struct FSpawn
            {
                FNetStateBlock* Block = nullptr;
                FNetSpawnPart   Part;
                bool            bNeedsMint = false;
            };
            TVector<FSpawn> Spawns;
            TVector<ECS::FEntity> Met;

            // A carrier's spawn can bring along what it carries, which then needs none of its own.
            for (const bool bCarried : { false, true })
            {
                for (FNetStateBlock* Block : Blocks)
                {
                    const FNetRecord& Record = Records[Block->Key.Record];
                    if (!Block->Key.bSpawn || bCarried != (Record.Carrier != FNetRecords::None) || (!Block->bByItself && Record.BroughtAt == Records.Tick))
                    {
                        continue;
                    }
                    FSpawn& Spawn = Spawns.EmplaceGetRef(Block, Net::GatherSpawnPart(Registry, State, Record.Entity));
                    NoteSpawnSent(Registry, State, Spawn.Part, Met);
                    Spawn.Part.ForEachBrought([&](ECS::FEntity Entity, int32)
                    {
                        const uint32 Brought = Records.SlotOf(Entity);
                        if (Entity != Record.Entity && Brought != FNetRecords::None) { Records.Slots[Brought].BroughtAt = Records.Tick; }
                    });
                }
            }

            const auto Write = [&](FSpawn& Spawn, FNetArchive& Writer)
            {
                const FNetRecord& Record = Records[Spawn.Block->Key.Record];
                WriteSpawn(Writer, Registry, State, Spawn.Part, Record.Pos, Record.Rot.ToQuat(), Record.Scale.ToVector(NetQuantize::ScaleQuantum), Spawn.Block->Key.To);
            };
            Jobs::ParallelForOrSerial(static_cast<uint32>(Spawns.Num()), 2 * kBlocksPerJob, [&](const Jobs::FRange& Range)
            {
                for (uint32 Index = Range.Start; Index < Range.End; ++Index)
                {
                    FSpawn& Spawn = Spawns[static_cast<int32>(Index)];
                    FNetArchive Writer(Spawn.Block->Bytes);
                    Net::BindLooking(Writer, State, Spawn.bNeedsMint);
                    Write(Spawn, Writer);
                }
            }, kBlocksPerJob);

            // Only one may number what clients have not met before.
            for (FSpawn& Spawn : Spawns)
            {
                if (Spawn.bNeedsMint)
                {
                    Spawn.Block->Bytes.Reset();
                    FNetArchive Writer(Spawn.Block->Bytes);
                    Net::BindWriters(Writer, State);
                    Write(Spawn, Writer);
                }
            }
            KeepAsTold(Registry, State, Met);
        }

        void WriteBlocks(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            LUMINA_PROFILE_SCOPE();
            const FNetRecords& Records = State.Records;
            const TVector<FNetPoseBlock*>& Poses = State.PoseBlocks.Asked();
            Jobs::ParallelForOrSerial(static_cast<uint32>(Poses.Num()), 2 * kBlocksPerJob, [&](const Jobs::FRange& Range)
            {
                for (uint32 Index = Range.Start; Index < Range.End; ++Index)
                {
                    WritePoseBlock(Records, State.RestTick, State.PoseScratch[Range.Thread], *Poses[static_cast<int32>(Index)]);
                }
            }, kBlocksPerJob);

            const TVector<FNetStateBlock*>& States = State.StateBlocks.Asked();
            Jobs::ParallelForOrSerial(static_cast<uint32>(States.Num()), 2 * kBlocksPerJob, [&](const Jobs::FRange& Range)
            {
                for (uint32 Index = Range.Start; Index < Range.End; ++Index)
                {
                    FNetStateBlock& Block = *States[static_cast<int32>(Index)];
                    if (!Block.Key.bSpawn) { WriteStateSince(Registry, State, Records[Block.Key.Record].Guid, Block.Key.Since, Block.Key.To, Block.Bytes); }
                }
            }, kBlocksPerJob);
            WriteSpawns(Registry, State, States);
            LUMINA_PROFILE_VALUE("Net/PoseBlocks", Poses.Num());
            LUMINA_PROFILE_VALUE("Net/StateBlocks", States.Num());
        }

        // Every client learns an index before any spawn that refers to it.
        void SendExports(FNetWorldState& State)
        {
            TVector<uint8> Exports;
            Net::BuildObjectExport(State.OutObjects, State.OutObjects.PendingExports, Exports);
            Net::BuildAssetExport(State.OutAssets, State.OutAssets.PendingExports, Exports);
            Net::BuildNameExport(State.OutNames, State.OutNames.PendingExports, Exports);
            State.OutObjects.PendingExports.Reset();
            State.OutAssets.PendingExports.Reset();
            State.OutNames.PendingExports.Reset();
            if (!Exports.IsEmpty())
            {
                for (const uint32 Connection : State.ReadyClientIds)
                {
                    State.Transport->Send(FConnectionHandle{ Connection }, Exports.GetData(), static_cast<SIZE_T>(Exports.Num()), 0, ESendMode::Reliable);
                }
            }
        }

        struct FOwnerNews
        {
            TVector<FNetOwnerRecord> Changes;

            // The owners of the map's entities, which no spawn tells a joiner.
            TVector<FNetOwnerRecord> ForJoiners;
        };

        FOwnerNews GatherOwnerNews(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            FOwnerNews News;
            for (const ECS::FEntity Entity : State.OwnershipChanged)
            {
                const SNetworkComponent* Net = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity) : nullptr;
                if (Net != nullptr && Net->bNetLoadOnClient && Net->NetGUID.Value != 0)
                {
                    News.Changes.Emplace(Net->NetGUID.Value, Net->OwningConnectionId);
                }
            }
            State.OwnershipChanged.Reset();

            if (!State.OwnershipJoiners.IsEmpty())
            {
                for (auto [Entity, Net] : Registry.View<ECS::Read<SNetworkComponent>>().Each())
                {
                    if (Net.bNetLoadOnClient && Net.NetGUID.Value != 0 && Net.NetGUID.Value < NetGUID_DynamicStart && Net.OwningConnectionId != 0)
                    {
                        News.ForJoiners.Emplace(Net.NetGUID.Value, Net.OwningConnectionId);
                    }
                }
            }
            return News;
        }

        // An older packet still in flight could land after what follows and undo it, so the client ignores it and gets it again.
        void WriteFence(uint32 NextSeq, TVector<uint8>& OutBatch)
        {
            TVector<uint8> Fence;
            FNetArchive Writer(Fence);
            uint8 Type = static_cast<uint8>(ENetMessage::PropertyFence);
            Writer << Type << NextSeq;
            Net::AppendFramedMessage(OutBatch, Fence.GetData(), static_cast<SIZE_T>(Fence.Num()));
        }

        // The entities the client is given this tick, and what was called on them before it had them.
        void PackArrivals(const FNetWorldState& State, uint32 Connection, FNetClientView& View)
        {
            FNetOutbox& Outbox = View.Outbox;
            for (const FNetClientOp& Op : Outbox.Ops)
            {
                const FNetStateBlock& Block = *Op.Block;
                const bool bBrought = Op.bWithCarrier && Block.Key.bSpawn && State.Records[Block.Key.Record].BroughtAt == State.Records.Tick;
                if (bBrought || Block.Bytes.IsEmpty())
                {
                    continue;
                }
                if (Outbox.Reliable.IsEmpty())
                {
                    WriteFence(View.Properties.NextSeq, Outbox.Reliable);
                }
                Net::AppendFramedMessage(Outbox.Reliable, Block.Bytes.GetData(), static_cast<SIZE_T>(Block.Bytes.Num()));
                Outbox.SpawnsSent += Block.Key.bSpawn ? 1 : 0;
            }
            if (Outbox.Reliable.IsEmpty())
            {
                return;
            }

            for (const FNetMissedCall& Missed : State.MissedCalls)
            {
                const FRelevantEntry* Entry = Missed.Caller != Connection && (Missed.Owner == 0 || Missed.Owner == Connection) ? View.Relevant.Find(Missed.Guid) : nullptr;
                if (Entry != nullptr && Entry->bDynamic && Entry->TakenUpAt == State.Records.Tick)
                {
                    Outbox.Reliable.Append(Missed.Message);
                }
            }
        }

        // What changed about the entities goes first, but movement keeps half the budget whenever it needs that much. Returns what is left for it.
        int32 PackStates(const FNetSendPass& Pass, int32 MovementBytes, FNetClientView& View)
        {
            FNetOutbox& Outbox = View.Outbox;
            const int32 Budget = Math::Max(Outbox.Allowance / 2, Outbox.Allowance - MovementBytes);
            const int32 Used = NetProperties::Pack(View.Properties, Pass.Now, Outbox.States, Budget, [&](const FNetOwedPick& Pick, uint32)
            {
                View.Relevant.Find(Pick.Guid)->StateSentAt = Pass.ServerTime;
                return TSpan<const uint8>(Pick.Block->Bytes.GetData(), Pick.Block->Bytes.Num());
            }, Outbox.StatePackets, Outbox.StatePacketCount);
            return Outbox.Allowance - Used;
        }

        void PackMovement(const FNetSendPass& Pass, int32 MovementBytes, int32 Budget, FNetClientView& View)
        {
            FNetOutbox& Outbox = View.Outbox;
            if (MovementBytes > Budget)
            {
                Algo::Sort(Outbox.Poses, [](const FNetPoseWish& A, const FNetPoseWish& B)
                {
                    return A.Priority != B.Priority ? A.Priority > B.Priority : A.Watch < B.Watch;
                });
            }

            FNetSnapshotWriter Writer(Outbox, View.Properties, Pass.Now, Pass.ServerTime);
            for (const FNetPoseWish& Wish : Outbox.Poses)
            {
                const FNetPoseBlock& Block = *Wish.Block;
                // Whoever does not fit is owed the same the next time, and waits longer for it than what went.
                if (Outbox.PosesSent > 0 && Outbox.Movement.Num() + Block.Bytes.Num() > Budget)
                {
                    break;
                }
                FNetWatch& Watch = View.Watches[Wish.Watch];
                if (!Block.Bytes.IsEmpty())
                {
                    Writer.Add(Block, FNetSentPoses{ Watch.Group, Watch.Serial, Block.Key.Since, Watch.RestSince });
                    Watch.SentTier = Watch.Tier;
                }
                Watch.RestSince = Math::Max(Watch.RestSince, Math::Min(Watch.Since, Pass.State.RestTick));
                Watch.Since     = Pass.State.Records.Tick;
                Watch.SentAt    = Pass.ServerTime;
            }

            // With nothing moving the client still needs the time, and a later number to notice a lost packet by.
            if (Outbox.PosesSent == 0 && Pass.ServerTime - View.LastSnapshotTime >= kQuietSnapshotSeconds)
            {
                Writer.AddNothing();
            }
            Writer.Finish();
            if (!Outbox.Movement.IsEmpty())
            {
                View.LastSnapshotTime = Pass.ServerTime;
            }
        }

        void FillOutbox(const FNetSendPass& Pass, const FClientTurn& Turn, uint32 Thread, const FOwnerNews& Owners)
        {
            FNetWorldState& State  = Pass.State;
            FNetClientView& View   = *Turn.View;
            FNetOutbox&     Outbox = View.Outbox;
            Outbox.Reliable.Reset();
            Outbox.Movement.Reset();
            Outbox.MovementEnds.Reset();
            Outbox.StatePacketCount = 0;
            Outbox.PosesSent = Outbox.SpawnsSent = 0;
            if (Turn.bDue)
            {
                PackArrivals(State, Turn.Connection, View);
                int32 MovementBytes = 0;
                for (const FNetPoseWish& Wish : Outbox.Poses) { MovementBytes += Wish.Block->Bytes.Num(); }
                PackMovement(Pass, MovementBytes, PackStates(Pass, MovementBytes, View), View);
                Net::AppendCountedMessages(View.PendingRemovals, ENetMessage::DespawnEntity, Outbox.Despawns.Num(), [&](FNetArchive& Ar, int32 Index)
                {
                    Net::WriteNetGuid(Ar, Outbox.Despawns[Index]);
                    return true;
                });
            }

            // Spawns lead, so nothing about an entity reaches a client before the entity.
            const bool bJoiner = State.OwnershipJoiners.Contains(Turn.Connection);
            if (!Owners.Changes.IsEmpty() || bJoiner)
            {
                AppendOwnership(State, Thread, Turn.Connection, Owners.Changes, bJoiner ? &Owners.ForJoiners : nullptr, View.PendingReliable);
            }
            Outbox.Reliable.Append(View.PendingReliable);
            View.PendingReliable.Reset();

            // Calls follow what they may be about and come before anything leaves, so a last word still lands.
            if (TVector<uint8>* Messages = State.PendingMessages.Find(Turn.Connection))
            {
                Outbox.Reliable.Append(*Messages);
                Messages->Reset();
            }
            Outbox.Reliable.Append(View.PendingRemovals);
            View.PendingRemovals.Reset();
        }

        void SendOutboxes(FNetWorldState& State, const TVector<FClientTurn>& Turns)
        {
            LUMINA_PROFILE_SCOPE();
            uint32 RelevantSum = 0, SpawnsSum = 0, DespawnsSum = 0, Chunks = 0;
            FNetReplicationStats& Stats = State.Stats;
            Stats.ReliableBatchBytes = Stats.MovementEntityCount = Stats.MovementFrameBytes = Stats.MovementTotalBytes = Stats.RelevantMax = 0;
            TVector<FNetPacket> Packets;
            for (const FClientTurn& Turn : Turns)
            {
                const FConnectionHandle Connection{ Turn.Connection };
                const FNetOutbox&       Outbox = Turn.View->Outbox;
                if (!Outbox.Reliable.IsEmpty())
                {
                    Packets.Emplace(Connection, Outbox.Reliable.GetData(), static_cast<SIZE_T>(Outbox.Reliable.Num()), uint8(0), ESendMode::Reliable);
                    Stats.ReliableBatchBytes += static_cast<uint32>(Outbox.Reliable.Num());
                }
                int32 Start = 0;
                for (const int32 End : Outbox.MovementEnds)
                {
                    Packets.Emplace(Connection, Outbox.Movement.GetData() + Start, static_cast<SIZE_T>(End - Start), uint8(0), ESendMode::UnreliableSequenced);
                    Stats.MovementFrameBytes = Math::Max(Stats.MovementFrameBytes, static_cast<uint32>(End - Start));
                    Start = End;
                }
                for (int32 Packet = 0; Packet < Outbox.StatePacketCount; ++Packet)
                {
                    const TVector<uint8>& Bytes = Outbox.StatePackets[Packet];
                    Packets.Emplace(Connection, Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()), NetPropertyChannel, ESendMode::UnreliableSequenced);
                }

                const uint32 Relevant = static_cast<uint32>(Turn.View->Relevant.Num());
                RelevantSum      += Relevant;
                Stats.RelevantMax = Math::Max(Stats.RelevantMax, Relevant);
                Stats.MovementTotalBytes  += static_cast<uint32>(Outbox.Movement.Num());
                Stats.MovementEntityCount += Outbox.PosesSent;
                Chunks    += static_cast<uint32>(Outbox.MovementEnds.Num());
                SpawnsSum += Outbox.SpawnsSent;
                if (Turn.bDue)
                {
                    DespawnsSum += static_cast<uint32>(Outbox.Despawns.Num());
                    Stats.PropertyPacketsLost += Outbox.PacketsLost;
                }
            }
            State.Transport->SendAll(Packets);
            for (const FClientTurn& Turn : Turns)
            {
                if (Turn.View->Outbox.Reliable.Num() > kKeptReliableBytes)
                {
                    Turn.View->Outbox.Reliable.Empty();
                    Turn.View->Outbox.Ops.Empty();
                }
            }

            constexpr uint32 kMost = TNumericLimits<uint16>::Max();
            Stats.UnreliableBatchBytes   = Stats.MovementTotalBytes;
            Stats.PeakMovementFrameBytes = Math::Max(Stats.PeakMovementFrameBytes, Stats.MovementFrameBytes);
            Stats.MovementChunks         = static_cast<uint16>(Math::Min(Chunks, kMost));
            Stats.SpawnsSent             = static_cast<uint16>(Math::Min(SpawnsSum, kMost));
            Stats.DespawnsSent           = static_cast<uint16>(Math::Min(DespawnsSum, kMost));
            Stats.RelevantAvg            = Turns.IsEmpty() ? 0 : RelevantSum / static_cast<uint32>(Turns.Num());
            LUMINA_PROFILE_VALUE("Net/RelevantMax", Stats.RelevantMax);
            LUMINA_PROFILE_VALUE("Net/Spawns",      SpawnsSum);
            LUMINA_PROFILE_VALUE("Net/Despawns",    DespawnsSum);
        }

        // Nothing is kept longer than until every client had its turn.
        void ForgetWhatAllHeard(FNetWorldState& State, const TVector<FClientTurn>& Turns)
        {
            uint32 CallsHeard = State.Records.Tick, MovesRead = State.Records.Tick, NewsRead = State.PropertyChange;
            for (const FClientTurn& Turn : Turns)
            {
                const FNetClientView& View = *Turn.View;
                CallsHeard = Math::Min(CallsHeard, View.MovesRead);
                // One that never had a turn takes whatever it gets whole.
                if (View.MovesRead != 0)
                {
                    MovesRead = Math::Min(MovesRead, View.MovesRead);
                    NewsRead  = Math::Min(NewsRead, View.NewsRead);
                }
            }
            NetGraph::ForgetTold(State.Records, MovesRead, NewsRead);
            State.MissedCalls.RemoveAll([CallsHeard](const FNetMissedCall& Missed) { return Missed.Tick < CallsHeard; });
        }
    }

    void ServerReplicateRelevant(ECS::FRegistry& Registry, FNetWorldState& State, const SDefaultWorldSettings& Settings, float DeltaTime, double ServerTime)
    {
        LUMINA_PROFILE_SCOPE();
        double PhaseStart = PlatformTime::Seconds();
        const auto EndPhase = [&PhaseStart, &State](ENetPhase Phase)
        {
            const double Now = PlatformTime::Seconds();
            const double Ms  = (Now - PhaseStart) * 1000.0;
            State.PhaseMsSum[static_cast<uint32>(Phase)] += Ms;
            State.PhaseMsMax[static_cast<uint32>(Phase)] = Math::Max(State.PhaseMsMax[static_cast<uint32>(Phase)], Ms);
            PhaseStart = Now;
        };

        static const TOptional<int> MaxRelevantArg   = Global::GCommandLine->GetInt("maxrelevant");
        static const TOptional<int> SnapshotBytesArg = Global::GCommandLine->GetInt("snapshotbudget");
        const CNetworkSettings* NetSettings = GetDefault<CNetworkSettings>();
        FNetRecords& Records = State.Records;
        const FNetSendPass Pass
        {
            .Registry       = Registry,
            .State          = State,
            .Settings       = Settings,
            .ServerTime     = ServerTime,
            .Now            = PlatformTime::Seconds(),
            .PacketTimeout  = NetSettings->PropertyAckTimeout,
            .MaxRelevant    = MaxRelevantArg.Get(NetSettings->MaxRelevantPerClient),
            .BytesPerSecond = SnapshotBytesArg.Get(NetSettings->MaxBytesPerClient),
        };

        const TVector<FClientTurn> Turns = TakeTurns(State, NetSettings->ServerSendRate, DeltaTime, ServerTime);
        EndPhase(ENetPhase::Schedule);

        // Once for every client whose turn it is, since each reads where things are and what changed from the same pass.
        if (Algo::AnyOf(Turns, [](const FClientTurn& Turn) { return Turn.bDue; }))
        {
            ReadWorld(Registry, State, Settings, ServerTime);
            EndPhase(ENetPhase::Extract);
            ReplicateDirtyProperties(Registry, State);
            for (const uint32 Guid : State.ChangedGuids)
            {
                NetGraph::NoteNews(Records, Records.SlotOf(State.GuidTable.Find(SNetGUID{ Guid })), State.PropertyChange);
            }
        }
        else
        {
            NetGraph::ForgetRemoved(Registry, Records);
        }

        const uint32 NumThreads = Jobs::GetNumThreadSlots();
        State.PoseBlocks.Prepare(NumThreads);
        State.StateBlocks.Prepare(NumThreads);
        const auto Fit = [NumThreads](auto& PerThread)
        {
            if (static_cast<uint32>(PerThread.Num()) < NumThreads) { PerThread.SetNum(static_cast<int32>(NumThreads)); }
        };
        Fit(State.InterestScratch);
        Fit(State.PoseScratch);
        Fit(State.OwnershipPickedScratch);
        EndPhase(ENetPhase::Schedule);

        const uint32 NumClients = static_cast<uint32>(Turns.Num());
        Jobs::ParallelFor(NumClients, [&](uint32 Index, uint32 Thread)
        {
            const FClientTurn& Turn = Turns[static_cast<int32>(Index)];
            if (Turn.bDue) { NetInterest::Listen(Pass, Turn.Connection, Turn.Elapsed, Thread, *Turn.View); }
        });
        EndPhase(ENetPhase::Relevancy);

        WriteBlocks(Registry, State);
        EndPhase(ENetPhase::Messages);

        SendExports(State);
        const FOwnerNews Owners = GatherOwnerNews(Registry, State);
        EndPhase(ENetPhase::Exports);

        Jobs::ParallelFor(NumClients, [&](uint32 Index, uint32 Thread) { FillOutbox(Pass, Turns[static_cast<int32>(Index)], Thread, Owners); });
        State.OwnershipJoiners.Reset();
        State.PoseBlocks.Forget([&](const FNetPoseBlock::FKey& Key) -> FNetPoseBlock*& { return Records.Groups[Key.Group].Blocks; });
        State.StateBlocks.Forget([&](const FNetStateBlock::FKey& Key) -> FNetStateBlock*& { return Records.Slots[Key.Record].Blocks; });
        EndPhase(ENetPhase::Payloads);

        SendOutboxes(State, Turns);
        ForgetWhatAllHeard(State, Turns);
        EndPhase(ENetPhase::Send);
    }
}
