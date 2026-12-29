#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Config/NetworkSettings.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Net/NetCountingTransport.h"
#include "Net/NetPrediction.h"
#include "Net/NetReplication.h"
#include "Net/NetReplicationGraph.h"
#include "Net/NetSimulation.h"
#include "Net/NetWorldState.h"
#include "Net/ScriptRepState.h"
#include "Net/INetworkTransport.h"
#include "Platform/Time/PlatformTime.h"
#include "Scripting/ScriptNet.h"
#include "TaskSystem/TaskSystem.h"
#include "World/ECS/Registry.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/World.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
        void ServerReplicateRelevant(ECS::FRegistry& Registry, FNetWorldState& State,
            const SDefaultWorldSettings& Settings, float DeltaTime, double ServerTime)
        {
            LUMINA_PROFILE_SCOPE();
            double PhaseStart = PlatformTime::Seconds();
            auto PhaseMark = [&PhaseStart, &State](ENetPhase Phase)
            {
                const double Now = PlatformTime::Seconds();
                const double Ms  = (Now - PhaseStart) * 1000.0;
                State.PhaseMsSum[static_cast<uint32>(Phase)] += Ms;
                State.PhaseMsMax[static_cast<uint32>(Phase)] = Math::Max(State.PhaseMsMax[static_cast<uint32>(Phase)], Ms);
                PhaseStart = Now;
            };
            ++State.RelevancyTick; // relevancy generation stamp for this tick
            NetGraph::BuildExtract(Registry, State.Extract, State.OwnerToRecord);
            NetGraph::BuildGrid(State.Extract, Settings, State.Grid);

            State.AlwaysRelevantRecords.Reset();
            for (uint32 Rec = 0; Rec < State.Extract.Num(); ++Rec)
            {
                if (State.Extract.Flags[Rec] & NETREC_AlwaysRelevant)
                {
                    State.AlwaysRelevantRecords.Add(Rec);
                }
            }

            PhaseMark(ENetPhase::Extract);
            const FNetExtract& Ex   = State.Extract;
            const FNetGrid&    Grid = State.Grid;
            const float Grace      = Settings.RelevancyGraceSeconds;
            const float EnterR2    = Settings.AOIEnterRadius * Settings.AOIEnterRadius;
            const int32 CellRadius = static_cast<int32>(Settings.AOILeaveRadius / Grid.CellSize) + 1;

            const uint32 NumClients = static_cast<uint32>(State.ReadyClientIds.Num());
            TVector<TVector<uint8>>                ClientReliable; ClientReliable.SetNum(NumClients);
            TVector<TVector<FTransformSendRecord>> ClientRecords;  ClientRecords.SetNum(NumClients);

            uint32 RelevantSum = 0, RelevantMax = 0, SpawnsSum = 0, DespawnsSum = 0;

            // Message building mints shared export indices, so the parallel pass only records what each client is owed.
            enum class EClientOp : uint8 { Spawn, MapBaseline, Despawn };
            struct FClientOp { EClientOp Op; uint32 Guid; uint32 Rec; };
            TVector<TVector<FClientOp>> ClientOps;      ClientOps.SetNum(NumClients);
            TVector<uint32>             ClientRelevant; ClientRelevant.SetNum(NumClients);

            TVector<FNetClientView*> Views;
            Views.Reserve(NumClients);
            for (uint32 ConnId : State.ReadyClientIds)
            {
                Views.Add(&State.ClientViews[ConnId]);
            }

            const CNetworkSettings* NetSettings = GetDefault<CNetworkSettings>();
            const float  SendRate     = NetSettings != nullptr ? NetSettings->ServerSendRate : 30.0f;
            static const TOptional<int> MaxRelevantArg = Global::GCommandLine->GetInt("maxrelevant");
            static const TOptional<int> SnapshotBytesArg = Global::GCommandLine->GetInt("snapshotbudget");
            const int32 BytesPerSecond = SnapshotBytesArg.Get(NetSettings->MaxBytesPerClient);
            const double PropertyNow     = PlatformTime::Seconds();
            const double PropertyTimeout = NetSettings->PropertyAckTimeout;

            // The most a late service may make up for, so one long frame does not turn into a burst.
            constexpr float MaxCatchUpSeconds = 0.1f;

            // A record runs about ten bytes once anchored and yaw-packed, which turns a byte budget into a record count.
            constexpr float ApproxRecordBytes = 10.0f;
            constexpr float MinResidencySeconds = 2.0f;
            const int32 MaxRelevant  = Math::Max(MaxRelevantArg.Get(NetSettings != nullptr ? NetSettings->MaxRelevantPerClient : 0), 0);
            const double SendInterval = SendRate > 0.0f ? 1.0 / SendRate : 0.0;
            TVector<uint8>    Serviced;     Serviced.SetNum(NumClients);
            TVector<FVector3> ClientAnchor; ClientAnchor.SetNum(NumClients, FVector3(0.0f));
            TVector<float> ClientDelta; ClientDelta.SetNum(NumClients);
            for (uint32 ci = 0; ci < NumClients; ++ci)
            {
                FNetClientView& View = *Views[ci];
                if (View.NextServiceTime < 0.0)
                {
                    // A golden-ratio offset per connection spreads joiners evenly over the interval.
                    const double Phase = std::fmod(State.ReadyClientIds[ci] * 0.6180339887, 1.0);
                    View.NextServiceTime = ServerTime + SendInterval * Phase;
                }
                const bool bDue = SendInterval <= 0.0 || View.bForceBaseline || ServerTime >= View.NextServiceTime;
                Serviced[ci] = bDue ? 1 : 0;
                if (!bDue)
                {
                    continue;
                }
                ClientDelta[ci] = View.LastServiceTime < 0.0 ? DeltaTime : static_cast<float>(ServerTime - View.LastServiceTime);
                View.LastServiceTime = ServerTime;
                View.LastServiceTick = State.RelevancyTick;
                View.UnseenGuid      = State.GuidTable.NextDynamic;
                View.NextServiceTime = Math::Max(View.NextServiceTime + SendInterval, ServerTime);
            }

            // Once for every client serviced now, since each reads what changed from the same diff.
            State.ChangedGuids.Reset();
            if (Algo::Contains(Serviced, uint8(1)))
            {
                ReplicateDirtyProperties(Registry, State);
            }

            PhaseMark(ENetPhase::Schedule);
            // One scratch slot per worker, sized before the parallel pass so no two clients ever share a buffer.
            const uint32 NumThreadSlots = Jobs::GetNumThreadSlots();
            if (static_cast<uint32>(State.GatheredScratch.Num()) < NumThreadSlots) { State.GatheredScratch.SetNum(NumThreadSlots); }
            if (static_cast<uint32>(State.DueScratch.Num())      < NumThreadSlots) { State.DueScratch.SetNum(NumThreadSlots); }
            if (static_cast<uint32>(State.OwedScratch.Num())     < NumThreadSlots) { State.OwedScratch.SetNum(NumThreadSlots); }

            TVector<TVector<TVector<uint8>>> ClientPropertyPackets; ClientPropertyPackets.SetNum(NumClients);
            TVector<int32>  ClientPropertyCount; ClientPropertyCount.SetNum(NumClients);
            TVector<uint32> ClientFence;         ClientFence.SetNum(NumClients);
            TVector<uint32> ClientLost;          ClientLost.SetNum(NumClients);

            // Phase A, the per-client gather, relevancy diff and transform records, run across workers.
            Jobs::ParallelFor(NumClients, [&](uint32 ci, uint32 Thread)
            {
                const uint32 ConnId = State.ReadyClientIds[ci];
                FNetClientView& CV  = *Views[ci];
                ClientRelevant[ci] = static_cast<uint32>(CV.Relevant.Num());

                FNetPropertyDelivery& Properties = CV.Properties;
                ClientLost[ci] = NetProperties::Expire(Properties, PropertyNow, PropertyTimeout);
                for (uint32 Guid : State.ChangedGuids)
                {
                    if (State.HoldsEntity(ConnId, Guid))
                    {
                        NetProperties::Owe(Properties, Guid, State.PropertyChange - 1, PropertyNow);
                    }
                }
                if (!Serviced[ci])
                {
                    return;
                }
                const float SinceServiced = ClientDelta[ci];
                TVector<FClientOp>& Ops = ClientOps[ci];
                TVector<FNetGatheredRecord>& Gathered = State.GatheredScratch[Thread];

                // A client without a pawn yet still receives everything that is relevant everywhere.
                const auto VpIt = State.OwnerToRecord.Find(ConnId);
                const bool bHasViewpoint = VpIt != nullptr;
                const FVector3 VP = bHasViewpoint ? Ex.WorldPos[(*VpIt)] : FVector3(0.0f);
                ClientAnchor[ci] = VP;

                Gathered.Reset();
                int32 Vcx = 0, Vcz = 0;
                if (bHasViewpoint)
                {
                    Grid.CellCoords(VP, Vcx, Vcz);
                    for (int32 cz = Vcz - CellRadius; cz <= Vcz + CellRadius; ++cz)
                    {
                        if (cz < 0 || cz >= Grid.DimZ) { continue; }
                        for (int32 cx = Vcx - CellRadius; cx <= Vcx + CellRadius; ++cx)
                        {
                            if (cx < 0 || cx >= Grid.DimX) { continue; }
                            const int32 Cell = Grid.CellIndex(cx, cz);
                            for (int32 s = Grid.CellStart[Cell]; s < Grid.CellStart[Cell + 1]; ++s)
                            {
                                const FVector3& P = Grid.SortedWorldPos[s];
                                const float DX = P.x - VP.x;
                                const float DZ = P.z - VP.z;
                                ENetLODTier Tier  = NetGraph::TierForDistanceSq(DX * DX + DZ * DZ, Settings);
                                const uint8 Flags = Grid.SortedFlags[s];
                                if (Tier == ENetLODTier::Cull)
                                {
                                    if (!(Flags & NETREC_AlwaysRelevant)) { continue; }
                                    Tier = ENetLODTier::Far;
                                }
                                Gathered.Emplace(Grid.SortedRecords[s], Grid.SortedGuid[s], Flags, Tier);
                            }
                        }
                    }
                }

                // The cell window above only reaches nearby cells, so distant always-relevant records join here.
                for (uint32 Rec : State.AlwaysRelevantRecords)
                {
                    ENetLODTier Tier = ENetLODTier::Near;
                    if (bHasViewpoint)
                    {
                        int32 Rcx, Rcz;
                        Grid.CellCoords(Ex.WorldPos[Rec], Rcx, Rcz);
                        const int32 OffX = Rcx > Vcx ? Rcx - Vcx : Vcx - Rcx;
                        const int32 OffZ = Rcz > Vcz ? Rcz - Vcz : Vcz - Rcz;
                        if (OffX <= CellRadius && OffZ <= CellRadius)
                        {
                            continue;
                        }
                        const float DX = Ex.WorldPos[Rec].x - VP.x;
                        const float DZ = Ex.WorldPos[Rec].z - VP.z;
                        Tier = NetGraph::TierForDistanceSq(DX * DX + DZ * DZ, Settings);
                        if (Tier == ENetLODTier::Cull)
                        {
                            Tier = ENetLODTier::Far;
                        }
                    }
                    Gathered.Emplace(Rec, Ex.Guid[Rec], Ex.Flags[Rec], Tier);
                }

                // A streamed level's entities reach a client only once it has that level loaded too.
                if (!State.SubLevels.IsEmpty())
                {
                    Gathered.RemoveAll([&](const FNetGatheredRecord& G) { return (G.Flags & NETREC_Dynamic) == 0 && !State.HoldsEntity(ConnId, G.Guid); });
                }

                // A crowd keeps only the nearest entities, so a full town costs a client a bounded stream.
                if (MaxRelevant > 0 && Gathered.Num() > MaxRelevant)
                {
                    const uint32 OwnRecord = bHasViewpoint ? (*VpIt) : Constants::kIndexNoneU32;
                    auto ScoreOf = [&](const FNetGatheredRecord& G)
                    {
                        if ((G.Flags & NETREC_AlwaysRelevant) || G.Rec == OwnRecord)
                        {
                            return -1.0f;
                        }
                        const FVector3& P = Ex.WorldPos[G.Rec];
                        const float DistanceSq = (P.x - VP.x) * (P.x - VP.x) + (P.z - VP.z) * (P.z - VP.z);
                        // A held entity leaves only once it is well past a newcomer, and never in its first seconds, so a crowd does not churn spawns.
                        const auto Held = CV.Relevant.Find(G.Guid);
                        if (Held == nullptr)
                        {
                            return DistanceSq;
                        }
                        return Held->TimeHeld < MinResidencySeconds ? 0.0f : DistanceSq * 0.36f;
                    };
                    for (FNetGatheredRecord& G : Gathered)
                    {
                        G.Score = ScoreOf(G);
                    }
                    Algo::NthElement(Gathered.begin(), Gathered.begin() + MaxRelevant, Gathered.end(),
                        [](const FNetGatheredRecord& A, const FNetGatheredRecord& B) { return A.Score < B.Score; });
                    Gathered.SetNum(MaxRelevant);
                }

                // An entry is "relevant this tick" iff its RelevantTick == State.RelevancyTick.
                TVector<FTransformSendRecord>& Records  = ClientRecords[ci];

                TVector<FNetDueRecord>& Due = State.DueScratch[Thread];
                Due.Reset();

                // A single pass doing the relevancy diff on enter and the transform-record build.
                for (const FNetGatheredRecord& G : Gathered)
                {
                    const uint32 Rec   = G.Rec;
                    const uint32 Guid  = G.Guid;
                    const uint8  Flags = G.Flags;
                    const bool   bDyn  = (Flags & NETREC_Dynamic) != 0;

                    FRelevantEntry* EntryPtr;
                    auto It = CV.Relevant.Find(Guid);
                    if (It == nullptr)
                    {
                        // A new entity enters at the enter radius, an existing one stays to the leave radius.
                        if (!(Flags & NETREC_AlwaysRelevant))
                        {
                            const FVector3& P = Ex.WorldPos[Rec];
                            const float DDX = P.x - VP.x;
                            const float DDZ = P.z - VP.z;
                            if (DDX * DDX + DDZ * DDZ > EnterR2) { continue; }
                        }
                        FRelevantEntry E;
                        E.Tier         = G.Tier;
                        E.RelevantTick = State.RelevancyTick;
                        E.bDynamic     = bDyn;
                        E.TimeOutOfAOI = 0.0f;
                        if (bDyn)
                        {
                            if (State.GuidTable.Find(SNetGUID{ Guid }) != ECS::NullEntity)
                            {
                                Ops.Emplace(EClientOp::Spawn, Guid, Rec);
                                E.bBaselinePending = true; // spawn carried the pose; hold the transform one tick
                                E.SentSeq          = Ex.Seq[Rec];
                            }
                        }
                        else
                        {
                            E.bNeedsBaseline = true; // the client has it from the map, so send the current pose once
                            Ops.Emplace(EClientOp::MapBaseline, Guid, Rec);
                        }
                        EntryPtr = &CV.Relevant.FindOrAdd(Guid, E); // used immediately, before any rehash
                        Properties.Owed.Remove(Guid); // it arrives whole
                    }
                    else
                    {
                        It->RelevantTick = State.RelevancyTick;
                        It->Tier         = G.Tier;
                        It->TimeOutOfAOI = 0.0f;
                        It->TimeHeld    += SinceServiced;
                        EntryPtr = &(*It);
                    }

                    EntryPtr->Record = Rec;

                    // Transform stream (movement entities only; a non-movement pose rode the spawn baseline).
                    if (Flags & NETREC_Movement)
                    {
                        FRelevantEntry& E = *EntryPtr;
                        E.TimeSinceSent += SinceServiced;
                        if (E.bBaselinePending)
                        {
                            E.bBaselinePending = false; // spawn carried the pose; hold the transform one tick
                        }
                        else
                        {
                            bool bScale = false;
                            if (NetGraph::IsTransformDue(E, Ex.Seq[Rec], CV.bForceBaseline, Settings, bScale))
                            {
                                const bool bBaseline = CV.bForceBaseline || E.bNeedsBaseline;
                                FTransformSendRecord R;
                                R.Guid   = Guid;
                                R.Tier   = E.Tier;
                                R.Pos    = Ex.Pos[Rec];
                                R.Rot    = Ex.Rot[Rec].ToQuat();
                                R.bScale = bScale;
                                R.Scale  = Ex.Scale[Rec].ToVector(NetQuantize::ScaleQuantum);
                                R.bCharacter = (Ex.Flags[Rec] & NETREC_Character) != 0;
                                R.Pitch      = Ex.Pitch[Rec];
                                R.MoveState  = Ex.MoveState[Rec];

                                // Staleness weighted by nearness, so a capped stream rotates through far entities instead of starving them.
                                const FVector3& P = Ex.WorldPos[Rec];
                                const float Distance = std::sqrt((P.x - VP.x) * (P.x - VP.x) + (P.z - VP.z) * (P.z - VP.z));
                                const float Priority = bBaseline ? 1.0e9f : E.TimeSinceSent * NetGraph::Nearness(Distance);
                                Due.Emplace(R, Priority, Ex.Seq[Rec]);
                            }
                        }
                    }
                }

                // What changed about the entities goes first, but movement keeps half the budget whenever it needs that much.
                NetProperties::AdaptRate(Properties, SinceServiced);
                const int32 Allowance = BytesPerSecond > 0
                    ? Math::Max(static_cast<int32>(BytesPerSecond * Properties.RateScale * Math::Min(SinceServiced, MaxCatchUpSeconds)), NetProperties::kPacketBudgetBytes)
                    : TNumericLimits<int32>::Max();
                const int32 MovementWants = static_cast<int32>(Due.Num() * ApproxRecordBytes);

                TVector<FNetOwedPick>& Picks = State.OwedScratch[Thread];
                Picks.Reset();
                for (auto It = Properties.Owed.begin(); It != Properties.Owed.end(); )
                {
                    const uint32 Guid = It->Key;
                    const FRelevantEntry* Entry = CV.Relevant.Find(Guid);
                    if (Entry == nullptr && !State.HoldsEntity(ConnId, Guid))
                    {
                        It = Properties.Owed.Remove(It);
                        continue;
                    }

                    // Changes to something far off wait for its turn, so those made meanwhile go as one.
                    const bool bInView = Entry != nullptr && Entry->RelevantTick == State.RelevancyTick;
                    if (!bInView || PropertyNow - Entry->StateSentAt >= NetGraph::TierPeriod(Entry->Tier, Settings))
                    {
                        const float Distance = bInView && bHasViewpoint ? Math::Distance(Ex.WorldPos[Entry->Record], VP) : Settings.AOILeaveRadius;
                        const float Waited   = static_cast<float>(PropertyNow - It->Value.At) + SinceServiced;
                        Picks.Emplace(Guid, Waited * NetGraph::Nearness(Distance));
                    }
                    ++It;
                }
                Algo::Sort(Picks, [](const FNetOwedPick& A, const FNetOwedPick& B)
                {
                    return A.Priority != B.Priority ? A.Priority > B.Priority : A.Guid < B.Guid;
                });

                ClientFence[ci] = Properties.NextSeq;
                const int32 StateBytes = NetProperties::Pack(Properties, PropertyNow, Picks, Math::Max(Allowance / 2, Allowance - MovementWants),
                    [&](uint32 Guid, uint32 Since, TVector<uint8>& OutMsg)
                    {
                        WriteStateSince(Registry, State, Guid, Since, OutMsg);
                        if (FRelevantEntry* Entry = CV.Relevant.Find(Guid))
                        {
                            Entry->StateSentAt = PropertyNow;
                        }
                    },
                    ClientPropertyPackets[ci], ClientPropertyCount[ci]);

                const int32 MaxRecords = Math::Max(static_cast<int32>((Allowance - StateBytes) / ApproxRecordBytes), 1);
                if (Due.Num() > MaxRecords)
                {
                    Algo::NthElement(Due.begin(), Due.begin() + MaxRecords, Due.end(),
                        [](const FNetDueRecord& A, const FNetDueRecord& B) { return A.Priority > B.Priority; });
                    Due.SetNum(MaxRecords);
                }
                for (const FNetDueRecord& D : Due)
                {
                    const auto It = CV.Relevant.Find(D.Record.Guid);
                    if (It != nullptr)
                    {
                        It->bNeedsBaseline = false;
                        It->TimeSinceSent  = 0.0f;
                        It->SentSeq        = D.Seq;
                    }
                    Records.Add(D.Record);
                }

                // Expire entries not seen relevant this tick (left the AOI / destroyed) -> grace then despawn.
                for (auto It = CV.Relevant.begin(); It != CV.Relevant.end(); )
                {
                    FRelevantEntry& E = It->Value;
                    if (E.RelevantTick != State.RelevancyTick)
                    {
                        const uint32 Guid = It->Key;
                        const bool bDestroyed = (State.GuidTable.Find(SNetGUID{ Guid }) == ECS::NullEntity);
                        E.TimeOutOfAOI += SinceServiced;
                        if (bDestroyed || E.TimeOutOfAOI >= Grace)
                        {
                            if (E.bDynamic)
                            {
                                Ops.Emplace(EClientOp::Despawn, Guid, 0);
                            }
                            It = CV.Relevant.Remove(It);
                            continue;
                        }
                    }
                    ++It;
                }

                CV.bForceBaseline = false;
                ClientRelevant[ci] = static_cast<uint32>(CV.Relevant.Num());
            });

            PhaseMark(ENetPhase::Relevancy);
            // Serial, since writing a message mints shared export indices. Each one is identical for every recipient.
            THashMap<uint32, TVector<uint8>> SpawnCache;
            THashMap<uint32, TVector<uint8>> BaselineCache;
            for (uint32 ci = 0; ci < NumClients; ++ci)
            {
                LUMINA_PROFILE_SECTION("Net/ClientOps");
                RelevantSum += ClientRelevant[ci];
                RelevantMax  = Math::Max(RelevantMax, ClientRelevant[ci]);
                TVector<uint8>& Reliable = ClientReliable[ci];
                const uint32 ConnId = State.ReadyClientIds[ci];
                State.Stats.PropertyPacketsLost += ClientLost[ci];

                THashSet<uint32> Spawned;
                for (const FClientOp& Op : ClientOps[ci])
                {
                    if (Op.Op == EClientOp::Despawn)
                    {
                        TVector<uint8> Buf;
                        WriteDespawnMessage(Op.Guid, Buf);
                        Net::AppendFramedMessage(Views[ci]->PendingRemovals, Buf.GetData(), static_cast<SIZE_T>(Buf.Num()));
                        ++DespawnsSum;
                        continue;
                    }

                    const ECS::FEntity Ent = State.GuidTable.Find(SNetGUID{ Op.Guid });
                    if (Ent == ECS::NullEntity || !Registry.IsValid(Ent))
                    {
                        continue;
                    }

                    if (Op.Op == EClientOp::Spawn)
                    {
                        TVector<uint8>* CachedPtr = SpawnCache.Find(Op.Guid);
                        const bool bNew = CachedPtr == nullptr;
                        TVector<uint8>& Cached = bNew ? SpawnCache.Add(Op.Guid) : *CachedPtr;
                        if (bNew)
                        {
                            WriteSpawnMessage(Registry, State, Ent, Op.Guid, Ex.OwnerConn[Op.Rec], Ex.Pos[Op.Rec], Ex.Rot[Op.Rec].ToQuat(),
                                Ex.Scale[Op.Rec].ToVector(NetQuantize::ScaleQuantum), Cached);
                        }
                        Net::AppendFramedMessage(Reliable, Cached.GetData(), static_cast<SIZE_T>(Cached.Num()));
                        ++SpawnsSum;
                        Spawned.Add(Op.Guid);
                        continue;
                    }

                    // Refs minted here are flushed by the export step before this reliable batch.
                    if (!Registry.HasAny<FComponentRepState>(Ent))
                    {
                        continue;
                    }
                    TVector<uint8>* CachedPtr = BaselineCache.Find(Op.Guid);
                    const bool bNew = CachedPtr == nullptr;
                    TVector<uint8>& Cached = bNew ? BaselineCache.Add(Op.Guid) : *CachedPtr;
                    if (bNew)
                    {
                        CollectBaseline(Registry, State, Ent, Op.Guid, nullptr, &Cached);
                    }
                    Net::AppendFramedMessage(Reliable, Cached.GetData(), static_cast<SIZE_T>(Cached.Num()));
                }

                // An older property packet still in flight could land after these spawns and undo them, so the client ignores it and gets it again.
                if (!Spawned.IsEmpty())
                {
                    TVector<uint8> Fence;
                    FNetArchive Writer(Fence);
                    uint8 Type = static_cast<uint8>(ENetMessage::PropertyFence);
                    Writer << Type;
                    Writer << ClientFence[ci];
                    Net::AppendFramedMessage(Reliable, Fence.GetData(), static_cast<SIZE_T>(Fence.Num()));

                    for (const FNetMissedCall& Missed : State.MissedCalls)
                    {
                        if (Missed.Caller != ConnId && (Missed.Owner == 0 || Missed.Owner == ConnId) && Spawned.Contains(Missed.Guid))
                        {
                            Reliable.Append(Missed.Message);
                        }
                    }
                }
            }

            uint64 OldestService = State.RelevancyTick;
            for (const FNetClientView* View : Views)
            {
                OldestService = Math::Min(OldestService, View->LastServiceTick);
            }
            State.MissedCalls.RemoveAll([OldestService](const FNetMissedCall& Missed) { return Missed.Tick < OldestService; });

            LUMINA_PROFILE_VALUE("Net/RelevantMax", RelevantMax);
            LUMINA_PROFILE_VALUE("Net/Spawns",      SpawnsSum);
            LUMINA_PROFILE_VALUE("Net/Despawns",    DespawnsSum);

            PhaseMark(ENetPhase::Messages);
            // Exports first, so every client learns an index before any spawn that references it.
            TVector<uint8> Exports;
            Net::BuildObjectExport(State.OutObjects, State.OutObjects.PendingExports, Exports);
            Net::BuildAssetExport(State.OutAssets, State.OutAssets.PendingExports, Exports);
            Net::BuildNameExport(State.OutNames, State.OutNames.PendingExports, Exports);
            State.OutObjects.PendingExports.Reset();
            State.OutAssets.PendingExports.Reset();
            State.OutNames.PendingExports.Reset();
            if (!Exports.IsEmpty())
            {
                for (const uint32 ConnId : State.ReadyClientIds)
                {
                    State.Transport->Send(FConnectionHandle{ ConnId }, Exports.GetData(), static_cast<SIZE_T>(Exports.Num()), 0, ESendMode::Reliable);
                }
            }

            PhaseMark(ENetPhase::Exports);
            // Ownership changes resolve to GUIDs here, after this tick's spawns have minted theirs.
            TVector<FNetOwnerRecord> OwnerChanges;
            for (ECS::FEntity Entity : State.OwnershipChanged)
            {
                const SNetworkComponent* Net = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity) : nullptr;
                if (Net != nullptr && Net->bNetLoadOnClient && Net->NetGUID.Value != 0)
                {
                    OwnerChanges.Emplace(Net->NetGUID.Value, Net->OwningConnectionId);
                }
            }
            State.OwnershipChanged.Reset();

            TVector<FNetOwnerRecord> JoinerTable;
            if (!State.OwnershipJoiners.IsEmpty())
            {
                for (auto [Entity, Net] : Registry.View<ECS::Read<SNetworkComponent>>().Each())
                {
                    if (Net.bNetLoadOnClient && Net.NetGUID.Value != 0 && Net.NetGUID.Value < NetGUID_DynamicStart && Net.OwningConnectionId != 0)
                    {
                        JoinerTable.Emplace(Net.NetGUID.Value, Net.OwningConnectionId);
                    }
                }
            }

            PhaseMark(ENetPhase::Exports);
            // Phase B builds every client's payload across workers, since only the transport calls must stay serial.
            TVector<TVector<uint8>> ClientUnreliable; ClientUnreliable.SetNum(NumClients);
            TVector<uint32>         ClientLargest;    ClientLargest.SetNum(NumClients);
            TVector<uint32>         ClientBytes;      ClientBytes.SetNum(NumClients);
            TVector<uint32>         ClientChunks;     ClientChunks.SetNum(NumClients);
            if (static_cast<uint32>(State.OwnershipPickedScratch.Num()) < NumThreadSlots) { State.OwnershipPickedScratch.SetNum(NumThreadSlots); }
            Jobs::ParallelFor(NumClients, [&](uint32 ci, uint32 Thread)
            {
                const uint32 ConnId = State.ReadyClientIds[ci];
                TVector<uint8>& Pending = Views[ci]->PendingReliable;

                const bool bJoiner = Algo::Find(State.OwnershipJoiners, ConnId) != State.OwnershipJoiners.end();
                if (!OwnerChanges.IsEmpty() || bJoiner)
                {
                    AppendOwnership(State, Thread, ConnId, OwnerChanges, bJoiner ? &JoinerTable : nullptr, Pending);
                }
                // Spawns lead, so an update never reaches a client before the entity it changes.
                ClientReliable[ci].Append(Pending);
                Pending.Reset();
                if (!Serviced[ci])
                {
                    return;
                }

                const TVector<FTransformSendRecord>& Records = ClientRecords[ci];
                TVector<uint8>& Unreliable = ClientUnreliable[ci];
                const NetQuantize::FQuantizedVector QAnchor = NetQuantize::FQuantizedVector::FromVector(ClientAnchor[ci], SnapshotAnchorQuantum);
                TVector<uint8> Scratch;
                ClientLargest[ci] = AppendTransformFrames(Unreliable, Scratch, Records, QAnchor.ToVector(SnapshotAnchorQuantum), RecordsPerDatagram, [&](FNetArchive& Writer, uint16 Count)
                {
                    uint8 Type = static_cast<uint8>(ENetMessage::TransformSnapshot);
                    Writer << Type;
                    Writer << ServerTime;
                    Writer << Count;
                    QAnchor.Write(Writer);
                });
                ClientChunks[ci] = static_cast<uint32>((Records.Num() + RecordsPerDatagram - 1) / RecordsPerDatagram);
                ClientBytes[ci]  = static_cast<uint32>(Unreliable.Num()) - ClientChunks[ci] * sizeof(uint16);
            });

            PhaseMark(ENetPhase::Payloads);
            uint32 LargestFrame = 0, TotalBytes = 0, Chunks = 0, ReliableBytes = 0;
            {
                LUMINA_PROFILE_SECTION("Net/ClientSend");
                for (uint32 ci = 0; ci < NumClients; ++ci)
                {
                    const FConnectionHandle Conn{ State.ReadyClientIds[ci] };
                    TVector<uint8>& Reliable = ClientReliable[ci];

                    // Calls follow what they may be about and come before anything leaves, so a last word still lands.
                    if (TVector<uint8>* Messages = State.PendingMessages.Find(Conn.Value))
                    {
                        Reliable.Append(*Messages);
                        Messages->Reset();
                    }
                    Reliable.Append(Views[ci]->PendingRemovals);
                    Views[ci]->PendingRemovals.Reset();
                    if (!Reliable.IsEmpty())
                    {
                        State.Transport->Send(Conn, Reliable.GetData(), static_cast<SIZE_T>(Reliable.Num()), 0, ESendMode::Reliable);
                        ReliableBytes += static_cast<uint32>(Reliable.Num());
                    }
                    Net::ForEachFramedMessage(ClientUnreliable[ci].GetData(), static_cast<SIZE_T>(ClientUnreliable[ci].Num()), [&](const uint8* Msg, SIZE_T MsgSize)
                    {
                        State.Transport->Send(Conn, Msg - sizeof(uint16), MsgSize + sizeof(uint16), 0, ESendMode::UnreliableSequenced);
                    });
                    for (int32 Packet = 0; Packet < ClientPropertyCount[ci]; ++Packet)
                    {
                        const TVector<uint8>& Bytes = ClientPropertyPackets[ci][Packet];
                        State.Transport->Send(Conn, Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()), NetPropertyChannel, ESendMode::UnreliableSequenced);
                    }
                    LargestFrame = Math::Max(LargestFrame, ClientLargest[ci]);
                    TotalBytes  += ClientBytes[ci];
                    Chunks      += ClientChunks[ci];
                }
            }

            PhaseMark(ENetPhase::Send);
            State.OwnershipJoiners.Reset();
            State.Stats.ReliableBatchBytes     = ReliableBytes;
            State.Stats.MovementEntityCount    = Ex.Num();
            State.Stats.MovementFrameBytes     = LargestFrame;
            State.Stats.MovementTotalBytes     = TotalBytes;
            State.Stats.UnreliableBatchBytes   = TotalBytes;
            State.Stats.MovementChunks         = static_cast<uint16>(Chunks > 0xFFFF ? 0xFFFF : Chunks);
            State.Stats.PeakMovementFrameBytes = Math::Max(State.Stats.PeakMovementFrameBytes, LargestFrame);
            State.Stats.SpawnsSent             = static_cast<uint16>(SpawnsSum > 0xFFFF ? 0xFFFF : SpawnsSum);
            State.Stats.DespawnsSent           = static_cast<uint16>(DespawnsSum > 0xFFFF ? 0xFFFF : DespawnsSum);
            State.Stats.RelevantAvg            = NumClients ? (RelevantSum / NumClients) : 0;
            State.Stats.RelevantMax            = RelevantMax;
        }
    }
}
