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
            const FNetRecords& Records = State.Records;
            const FNetGrid&    Grid    = Records.Grid;
            const float Grace      = Settings.RelevancyGraceSeconds;
            const float EnterR2    = Settings.AOIEnterRadius * Settings.AOIEnterRadius;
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

            // Once for every client serviced now, since each reads where things are and what changed from the same pass.
            State.ChangedGuids.Reset();
            if (Algo::Contains(Serviced, uint8(1)))
            {
                NetGraph::UpdateRecords(Registry, Settings, State.Records);
                PhaseMark(ENetPhase::Extract);
                ReplicateDirtyProperties(Registry, State);
            }
            else
            {
                NetGraph::ForgetRemoved(Registry, State.Records);
            }
            const int32 CellRadius = static_cast<int32>(Settings.AOILeaveRadius / Math::Max(Grid.CellSize, 1.0f)) + 1;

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
                // Anything out of its view is told to it whole when that comes into view. Whichever list is shorter is walked.
                const auto OweIfIn = [&](const auto& Other, uint32 Guid)
                {
                    if (Other.Contains(Guid)) { NetProperties::Owe(Properties, Guid, State.PropertyChange - 1, PropertyNow); }
                };
                if (State.ChangedGuids.Num() <= CV.Relevant.Num())
                {
                    for (uint32 Guid : State.ChangedGuids) { OweIfIn(CV.Relevant, Guid); }
                }
                else
                {
                    for (const auto& [Guid, Entry] : CV.Relevant) { OweIfIn(State.ChangedGuids, Guid); }
                }
                if (!Serviced[ci])
                {
                    return;
                }
                const float SinceServiced = ClientDelta[ci];
                TVector<FClientOp>& Ops = ClientOps[ci];
                TVector<FNetGatheredRecord>& Gathered = State.GatheredScratch[Thread];

                // A client without a pawn yet still receives everything that is relevant everywhere.
                const auto VpIt = Records.OwnerToRecord.Find(ConnId);
                const bool bHasViewpoint = VpIt != nullptr;
                const FVector3 VP = bHasViewpoint ? Records.PlaceOf(*VpIt) : FVector3(0.0f);
                ClientAnchor[ci] = VP;

                Gathered.Reset();
                const bool bSeesEveryLayer = CV.Layers == FNetClientView::kEveryLayer;
                const auto MaySee = [&](uint32 Record, uint8 Flags)
                {
                    return (bSeesEveryLayer && !(Flags & NETREC_Restricted)) || NetGraph::CanSee(Registry, Records[Record], ConnId, CV.Layers);
                };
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
                            for (const FNetGrid::FEntry& Entry : Grid.Cells[Cell])
                            {
                                const float DX = Entry.WorldPos.x - VP.x;
                                const float DZ = Entry.WorldPos.z - VP.z;
                                ENetLODTier Tier = NetGraph::TierForDistanceSq(DX * DX + DZ * DZ, Settings);
                                if (Tier == ENetLODTier::Cull)
                                {
                                    if (!(Entry.Flags & NETREC_AlwaysRelevant)) { continue; }
                                    Tier = ENetLODTier::Far;
                                }
                                if (MaySee(Entry.Record, Entry.Flags))
                                {
                                    Gathered.Emplace(Entry.Record, Entry.Guid, Entry.Flags, Tier);
                                }
                            }
                        }
                    }
                }

                // The cell window above only reaches nearby cells, so distant always-relevant records join here.
                for (uint32 Rec : Records.AlwaysRelevant)
                {
                    ENetLODTier Tier = ENetLODTier::Near;
                    if (bHasViewpoint)
                    {
                        int32 Rcx, Rcz;
                        Grid.CellCoords(Records[Rec].WorldPos, Rcx, Rcz);
                        const int32 OffX = Rcx > Vcx ? Rcx - Vcx : Vcx - Rcx;
                        const int32 OffZ = Rcz > Vcz ? Rcz - Vcz : Vcz - Rcz;
                        if (OffX <= CellRadius && OffZ <= CellRadius)
                        {
                            continue;
                        }
                        const float DX = Records[Rec].WorldPos.x - VP.x;
                        const float DZ = Records[Rec].WorldPos.z - VP.z;
                        Tier = NetGraph::TierForDistanceSq(DX * DX + DZ * DZ, Settings);
                        if (Tier == ENetLODTier::Cull)
                        {
                            Tier = ENetLODTier::Far;
                        }
                    }
                    if (MaySee(Rec, Records[Rec].Flags))
                    {
                        Gathered.Emplace(Rec, Records[Rec].Guid, Records[Rec].Flags, Tier);
                    }
                }

                // A streamed level's entities reach a client only once it has that level loaded too.
                if (!State.SubLevels.IsEmpty())
                {
                    Gathered.RemoveAll([&](const FNetGatheredRecord& G) { return (G.Flags & NETREC_Dynamic) == 0 && !State.HoldsEntity(ConnId, G.Guid); });
                }

                // A crowd keeps only the nearest entities, so a full town costs a client a bounded stream.
                if (MaxRelevant > 0 && Gathered.Num() > MaxRelevant)
                {
                    const uint32 OwnRecord = bHasViewpoint ? Records.CarrierOf(*VpIt) : Constants::kIndexNoneU32;
                    auto ScoreOf = [&](const FNetGatheredRecord& G)
                    {
                        if ((G.Flags & NETREC_AlwaysRelevant) || G.Rec == OwnRecord)
                        {
                            return -1.0f;
                        }
                        const FVector3& P = Records[G.Rec].WorldPos;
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

                // A pose that never arrived reads as unsent again, unless a newer one has gone out since.
                for (const FNetSentPose& Lost : Properties.LostPoses)
                {
                    if (FRelevantEntry* Entry = CV.Relevant.Find(Lost.Guid))
                    {
                        if (Entry->SentSeq.Pose == Lost.Seq.Pose)                 { --Entry->SentSeq.Pose; }
                        if (Lost.bScale && Entry->SentSeq.Scale == Lost.Seq.Scale) { --Entry->SentSeq.Scale; }
                    }
                }
                Properties.LostPoses.Reset();

                // An entry is "relevant this tick" iff its RelevantTick == State.RelevancyTick.
                TVector<FTransformSendRecord>& Poses    = ClientRecords[ci];

                TVector<FNetDueRecord>& Due = State.DueScratch[Thread];
                Due.Reset();

                // The relevancy diff on enter and the transform-record build. False for one that has yet to come close enough.
                const auto Tell = [&](const FNetGatheredRecord& G, bool bCarried)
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
                        if (!bCarried && !(Flags & NETREC_AlwaysRelevant))
                        {
                            const FVector3& P = Records[Rec].WorldPos;
                            const float DDX = P.x - VP.x;
                            const float DDZ = P.z - VP.z;
                            if (DDX * DDX + DDZ * DDZ > EnterR2) { return false; }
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
                                E.SentSeq          = Records[Rec].Seq;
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
                            const FNetRecord& From = Records[Rec];
                            bool bScale = false;
                            if (NetGraph::IsTransformDue(E, From.Seq, CV.bForceBaseline, Settings, bScale))
                            {
                                const bool bBaseline = CV.bForceBaseline || E.bNeedsBaseline;
                                FTransformSendRecord R;
                                R.Guid   = Guid;
                                R.Tier   = E.Tier;
                                R.Pos    = From.Pos;
                                R.Rot    = From.Rot.ToQuat();
                                R.bScale = bScale;
                                R.Scale  = From.Scale.ToVector(NetQuantize::ScaleQuantum);
                                R.bCharacter = (From.Flags & NETREC_Character) != 0;
                                R.Seq        = From.Seq;
                                R.Pitch      = From.Pitch;
                                R.MoveState  = From.MoveState;

                                // Staleness weighted by nearness, so a capped stream rotates through far entities instead of starving them.
                                const FVector3& P = Records.PlaceOf(Rec);
                                const float Distance = std::sqrt((P.x - VP.x) * (P.x - VP.x) + (P.z - VP.z) * (P.z - VP.z));
                                const float Priority = bBaseline ? 1.0e9f : E.TimeSinceSent * NetGraph::Nearness(Distance);
                                Due.Emplace(R, Priority);
                            }
                        }
                    }
                    return true;
                };
                for (const FNetGatheredRecord& G : Gathered)
                {
                    if (!Tell(G, false))
                    {
                        continue;
                    }
                    for (const uint32 Carried : Records[G.Rec].Carried)
                    {
                        const FNetRecord& Record = Records[Carried];
                        if (MaySee(Carried, Record.Flags)) { Tell(FNetGatheredRecord(Carried, Record.Guid, Record.Flags, G.Tier), true); }
                    }
                }

                // Whatever left its view goes after a grace period, and whatever it may no longer know of goes at once, before any news of it is packed.
                for (auto It = CV.Relevant.begin(); It != CV.Relevant.end(); )
                {
                    FRelevantEntry& E = It->Value;
                    if (E.RelevantTick != State.RelevancyTick)
                    {
                        const uint32 Guid = It->Key;
                        const bool bDestroyed = (State.GuidTable.Find(SNetGUID{ Guid }) == ECS::NullEntity);
                        const FNetRecord& Record = Records[E.Record];
                        const bool bTakenAway = Record.Guid == Guid && !NetGraph::CanSee(Registry, Record, ConnId, CV.Layers);
                        E.TimeOutOfAOI += SinceServiced;
                        if (bDestroyed || bTakenAway || E.TimeOutOfAOI >= Grace)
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
                    if (Entry == nullptr)
                    {
                        It = Properties.Owed.Remove(It);
                        continue;
                    }

                    // Changes to something far off wait for its turn, so those made meanwhile go as one.
                    const bool bInView = Entry->RelevantTick == State.RelevancyTick;
                    if (!bInView || PropertyNow - Entry->StateSentAt >= NetGraph::TierPeriod(Entry->Tier, Settings))
                    {
                        const float Distance = bInView && bHasViewpoint ? Math::Distance(Records.PlaceOf(Entry->Record), VP) : Settings.AOILeaveRadius;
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
                        WriteStateSince(Registry, State, Guid, Since, ConnId, OutMsg);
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
                        It->bToldAtRest    = It->SentSeq == D.Record.Seq && It->SentTier == D.Record.Tier;
                        It->SentTier       = D.Record.Tier;
                        It->bNeedsBaseline = false;
                        It->TimeSinceSent  = 0.0f;
                        It->SentSeq        = D.Record.Seq;
                    }
                    Poses.Add(D.Record);
                }

                CV.bForceBaseline = false;
                ClientRelevant[ci] = static_cast<uint32>(CV.Relevant.Num());
            });

            PhaseMark(ENetPhase::Relevancy);
            // Serial, since writing a spawn mints shared export indices. Each is written once for every client that may have the same of it.
            struct FSpawnMessage
            {
                FNetSpawnPart   Part;
                TVector<uint32> Guids;
                bool            bAudiences = false;

                // By ENetRecipient.
                TVector<uint8>  Bytes[3];
            };
            THashMap<uint32, TUniquePtr<FSpawnMessage>> SpawnCache;
            for (uint32 ci = 0; ci < NumClients; ++ci)
            {
                LUMINA_PROFILE_SECTION("Net/ClientOps");
                RelevantSum += ClientRelevant[ci];
                RelevantMax  = Math::Max(RelevantMax, ClientRelevant[ci]);
                TVector<uint8>& Reliable = ClientReliable[ci];
                const uint32 ConnId = State.ReadyClientIds[ci];
                State.Stats.PropertyPacketsLost += ClientLost[ci];

                bool bFence = false;
                THashSet<uint32> Spawned;
                TVector<uint32>  Gone;
                for (const FClientOp& Op : ClientOps[ci])
                {
                    if (Op.Op == EClientOp::Despawn)
                    {
                        Gone.Add(Op.Guid);
                        continue;
                    }

                    // It came along with the prefab it is a node of.
                    if (Op.Op == EClientOp::Spawn && Spawned.Contains(Op.Guid))
                    {
                        continue;
                    }

                    const ECS::FEntity Ent = State.GuidTable.Find(SNetGUID{ Op.Guid });
                    if (Ent == ECS::NullEntity || !Registry.IsValid(Ent))
                    {
                        continue;
                    }

                    if (Op.Op == EClientOp::Spawn)
                    {
                        TUniquePtr<FSpawnMessage>& Message = SpawnCache[Op.Guid];
                        if (Message == nullptr)
                        {
                            Message = MakeUnique<FSpawnMessage>();
                            Message->Part = Net::GatherSpawnPart(Registry, State, Ent);
                            Message->Part.ForEachBrought([&](ECS::FEntity Entity, int32)
                            {
                                Message->Guids.Add(Registry.Get<ECS::Read<SNetworkComponent>>(Entity).NetGUID.Value);
                                Message->bAudiences = Message->bAudiences || Net::HasAudiences(Registry, State, Entity);
                            });
                        }
                        const ENetRecipient To = Message->bAudiences ? RecipientOf(Registry.Get<ECS::Read<SNetworkComponent>>(Ent), ConnId) : ENetRecipient::Anyone;
                        TVector<uint8>& Bytes = Message->Bytes[static_cast<uint32>(To)];
                        if (Bytes.IsEmpty())
                        {
                            const FNetRecord& From = Records[Op.Rec];
                            WriteSpawn(Registry, State, Message->Part, From.Pos, From.Rot.ToQuat(), From.Scale.ToVector(NetQuantize::ScaleQuantum), To, Bytes);
                        }
                        Net::AppendFramedMessage(Reliable, Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
                        ++SpawnsSum;
                        for (const uint32 Guid : Message->Guids) { Spawned.Add(Guid); }
                        bFence = true;
                        continue;
                    }

                    // It loaded the map as authored, so it hears of everything that changed since.
                    TVector<uint8> Message;
                    WriteStateSince(Registry, State, Op.Guid, 0, ConnId, Message);
                    if (Message.IsEmpty())
                    {
                        continue;
                    }
                    Net::AppendFramedMessage(Reliable, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
                    bFence = true;
                }

                DespawnsSum += static_cast<uint32>(Gone.Num());
                Net::AppendCountedMessages(Views[ci]->PendingRemovals, ENetMessage::DespawnEntity, Gone.Num(), [&](FNetArchive& Ar, int32 Index)
                {
                    Net::WriteNetGuid(Ar, Gone[Index]);
                    return true;
                });

                // An older property packet still in flight could land after these and undo them, so the client ignores it and gets it again.
                if (bFence)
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

                const TVector<FTransformSendRecord>& Poses = ClientRecords[ci];
                TVector<uint8>& Unreliable = ClientUnreliable[ci];
                const NetQuantize::FQuantizedVector QAnchor = NetQuantize::FQuantizedVector::FromVector(ClientAnchor[ci], SnapshotAnchorQuantum);
                TVector<uint8> Scratch;
                int32 First = 0;
                const auto WriteHeader = [&](FNetArchive& Writer, uint16 Count)
                {
                    FNetSentPacket& Packet = NetProperties::BeginPacket(Views[ci]->Properties, PropertyNow);
                    Packet.Poses.Reserve(Count);
                    for (const int32 End = First + Count; First < End; ++First)
                    {
                        Packet.Poses.Emplace(Poses[First].Guid, Poses[First].Seq, Poses[First].bScale);
                    }
                    uint8  Type = static_cast<uint8>(ENetMessage::TransformSnapshot);
                    uint32 Seq  = Packet.Seq;
                    Writer << Type;
                    Writer << Seq;
                    Writer << ServerTime;
                    Writer << Count;
                    QAnchor.Write(Writer);
                };
                ClientLargest[ci] = AppendTransformFrames(Unreliable, Scratch, Poses, QAnchor.ToVector(SnapshotAnchorQuantum), RecordsPerDatagram, WriteHeader);

                // With nothing moving the client still needs the time, and a later number to notice a lost packet by.
                if (!Poses.IsEmpty())
                {
                    Views[ci]->LastSnapshotTime = ServerTime;
                }
                else if (ServerTime - Views[ci]->LastSnapshotTime >= kQuietSnapshotSeconds)
                {
                    Views[ci]->LastSnapshotTime = ServerTime;
                    AppendTransformFrame(Unreliable, Scratch, Poses, 0, 0, FVector3(0.0f), WriteHeader);
                }
                ClientChunks[ci] = static_cast<uint32>((Poses.Num() + RecordsPerDatagram - 1) / RecordsPerDatagram);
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
            State.Stats.MovementEntityCount    = Records.Num();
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
