#include "RuntimePCH.h"
#include "Net/NetInterest.h"

#include "Components/NetworkComponent.h"
#include "Net/NetworkSystemInternal.h"
#include "Net/NetWorldState.h"
#include "World/ECS/Registry.h"
#include "World/Subsystems/WorldSettings.h"

namespace Lumina::NetInterest
{
    namespace
    {
        bool MaySee(const FNetSendPass& Pass, const FNetAudience& Audience, uint32 Connection, uint32 Layers)
        {
            if (Audience.Owner != Connection && (Audience.bOwnerOnly || (Audience.Layers & Layers) == 0))
            {
                return false;
            }
            if (Audience.Level != 0)
            {
                const FNetSubLevel* Level = Pass.State.FindSubLevelOf(Audience.Level);
                if (Level == nullptr || !Level->ReadyClients.Contains(Connection))
                {
                    return false;
                }
            }
            if (Audience.Hidden != FNetRecords::None)
            {
                const ECS::FEntity Decider = Pass.State.Records[Audience.Hidden].Decider;
                const FNetHiddenFrom* Hidden = Decider != ECS::NullEntity ? Pass.Registry.TryGet<ECS::Read<FNetHiddenFrom>>(Decider) : nullptr;
                return Hidden == nullptr || !Hidden->Connections.Contains(Connection);
            }
            return true;
        }

        // A tier that is sent less often than its clients are serviced goes on beats they share, so they are all owed the same when it does.
        int64 BeatOf(double Time, float Period, uint32 Serial)
        {
            return static_cast<int64>(std::floor(Time / Period + Serial * 0.6180339887));
        }

        // One client's turn.
        class FListener
        {
        public:

            FListener(const FNetSendPass& InPass, uint32 InConnection, uint32 InThread, FNetClientView& InView)
                : Pass(InPass)
                , State(InPass.State)
                , Records(InPass.State.Records)
                , Scratch(InPass.State.InterestScratch[static_cast<int32>(InThread)])
                , View(InView)
                , Outbox(InView.Outbox)
                , Connection(InConnection)
                , Thread(InThread)
                , Tick(InPass.State.Records.Tick)
            {
                if (const uint32* Own = Records.OwnerToRecord.Find(Connection))
                {
                    bHasViewpoint = true;
                    Viewpoint     = Records.Grid.Inside(Records.PlaceOf(*Own));
                    OwnGroup      = Records[*Own].Group;
                }
            }

            void Run(float SinceServiced)
            {
                Outbox.Ops.Reset();
                Outbox.Despawns.Reset();
                Outbox.Poses.Reset();
                Outbox.States.Reset();

                IndexWatches();
                FindGroups();
                KeepNearest();
                const int32 NumKnown = View.Watches.Num();
                WatchFound();
                PutBackLostPoses();
                ReadNews(NumKnown);
                ReadMoves(NumKnown);
                TakeUpNewGroups(NumKnown);
                LetGo();
                DropWatches();
                View.MovesRead = Tick;
                View.NewsRead  = State.PropertyChange;

                WishForPoses();
                PickStates(SinceServiced);
                for (const FNetWatch& Watch : View.Watches) { Scratch.WatchOf[Watch.Group] = -1; }
            }

        private:

            bool IsWatched(uint32 Group) const
            {
                const int32 Index = Scratch.WatchOf[Group];
                return Index >= 0 && View.Watches[Index].SeenAt == Tick;
            }

            bool IsHere(uint32 Slot, uint32 Guid) const
            {
                const FNetRecord& Record = Records[Slot];
                return Record.Guid == Guid && Record.Group != FNetRecords::None && IsWatched(Record.Group);
            }

            void IndexWatches()
            {
                if (Scratch.WatchOf.Num() < Records.Groups.Num())
                {
                    Scratch.WatchOf.SetNum(Records.Groups.Num(), -1);
                }
                for (int32 Index = 0; Index < View.Watches.Num(); ++Index)
                {
                    const FNetWatch& Watch = View.Watches[Index];
                    if (Records.Groups[Watch.Group].Serial == Watch.Serial) { Scratch.WatchOf[Watch.Group] = Index; }
                }
            }

            void FindGroups()
            {
                Scratch.Found.Reset();
                const SDefaultWorldSettings& Settings = Pass.Settings;
                if (bHasViewpoint)
                {
                    const FNetGrid& Grid = Records.Grid;
                    const float Reach = Math::Max(Settings.AOIEnterRadius, Settings.AOILeaveRadius) + FNetGrid::TileSize;
                    int32 MinX, MinZ, MaxX, MaxZ;
                    Grid.CellCoords(Viewpoint - FVector3(Reach, 0.0f, Reach), MinX, MinZ);
                    Grid.CellCoords(Viewpoint + FVector3(Reach, 0.0f, Reach), MaxX, MaxZ);
                    for (int32 cz = MinZ; cz <= MaxZ; ++cz)
                    {
                        for (int32 cx = MinX; cx <= MaxX; ++cx)
                        {
                            for (const uint32 Group : Grid.Cells[Grid.CellIndex(cx, cz)].Groups)
                            {
                                if (Records.Groups[Group].Audience.Reach == ENetReach::Nearby) { Consider(Group); }
                            }
                        }
                    }
                }
                for (const uint32 Group : Records.Everywhere) { Consider(Group); }
                if (const TVector<uint32>* Own = Records.Private.Find(Connection))
                {
                    for (const uint32 Group : *Own) { Consider(Group); }
                }
            }

            void Consider(uint32 Index)
            {
                const FNetGroup& Group = Records.Groups[Index];
                const ENetReach  Reach = Group.Audience.Reach;
                if (Group.Members.IsEmpty() || (Reach == ENetReach::Nearby && !bHasViewpoint) || !MaySee(Pass, Group.Audience, Connection, View.Layers))
                {
                    return;
                }

                FNetInterestScratch::FFound Found;
                Found.Group = Index;
                Found.Score = -1.0f;
                if (bHasViewpoint && Reach != ENetReach::Placeless)
                {
                    const float DX = Math::Abs(Viewpoint.x - Group.Center.x);
                    const float DZ = Math::Abs(Viewpoint.z - Group.Center.z);
                    const float EX = Math::Max(DX - Group.HalfSize, 0.0f);
                    const float EZ = Math::Max(DZ - Group.HalfSize, 0.0f);
                    const float CenterSq = DX * DX + DZ * DZ;
                    Found.DistanceSq = EX * EX + EZ * EZ;
                    Found.Tier       = Found.DistanceSq > 0.0f ? NetGraph::TierForDistanceSq(CenterSq, Pass.Settings) : ENetLODTier::Near;

                    // One heard of already stays to the leave radius, and a new one starts at the enter radius.
                    const int32 Known    = Scratch.WatchOf[Index];
                    const bool  bEntered = Found.DistanceSq <= Pass.Settings.AOIEnterRadius * Pass.Settings.AOIEnterRadius;
                    if (Reach == ENetReach::Nearby)
                    {
                        if (!bEntered && (Known < 0 || Found.Tier == ENetLODTier::Cull))
                        {
                            return;
                        }
                        // It leaves only once it is well past a newcomer, and never in its first seconds, so a crowd does not churn spawns.
                        constexpr double kResidencySeconds = 2.0;
                        constexpr float  kHeldScale        = 0.36f;
                        const bool bSettlingIn = Known >= 0 && Pass.ServerTime - View.Watches[Known].WatchedAt < kResidencySeconds;
                        Found.Score = Index == OwnGroup ? -1.0f : bSettlingIn ? 0.0f : Known >= 0 ? CenterSq * kHeldScale : CenterSq;
                    }
                    if (Found.Tier == ENetLODTier::Cull) { Found.Tier = ENetLODTier::Far; }
                }
                Scratch.Found.Add(Found);
            }

            // A crowd keeps only the nearest entities, so a full town costs a client a bounded stream.
            void KeepNearest()
            {
                if (Pass.MaxRelevant <= 0)
                {
                    return;
                }
                TVector<FNetInterestScratch::FFound>& Found = Scratch.Found;
                int32 Heads = 0;
                for (const FNetInterestScratch::FFound& One : Found) { Heads += Records.Groups[One.Group].Heads; }
                if (Heads <= Pass.MaxRelevant)
                {
                    return;
                }
                Algo::Sort(Found, [](const FNetInterestScratch::FFound& A, const FNetInterestScratch::FFound& B)
                {
                    return A.Score != B.Score ? A.Score < B.Score : A.Group < B.Group;
                });
                int32 Kept = 0;
                Heads = 0;
                for (; Kept < Found.Num(); ++Kept)
                {
                    Heads += Records.Groups[Found[Kept].Group].Heads;
                    if (Heads > Pass.MaxRelevant && Found[Kept].Score >= 0.0f) { break; }
                }
                Found.SetNum(Kept);
            }

            void WatchFound()
            {
                for (const FNetInterestScratch::FFound& Found : Scratch.Found)
                {
                    int32& Index = Scratch.WatchOf[Found.Group];
                    if (Index < 0)
                    {
                        Index = View.Watches.Num();
                        FNetWatch& New = View.Watches.EmplaceGetRef();
                        New.Group     = Found.Group;
                        New.Serial    = Records.Groups[Found.Group].Serial;
                        New.SentTier  = Found.Tier;
                        New.WatchedAt = Pass.ServerTime;
                    }
                    FNetWatch& Watch = View.Watches[Index];
                    Watch.SeenAt     = Tick;
                    Watch.Tier       = Found.Tier;
                    Watch.DistanceSq = Found.DistanceSq;
                }
            }

            // Poses that never arrived are owed again, along with any that moved since.
            void PutBackLostPoses()
            {
                for (const FNetSentPoses& Lost : View.Properties.LostPoses)
                {
                    const int32 Index = Scratch.WatchOf[Lost.Group];
                    if (Index >= 0 && View.Watches[Index].Serial == Lost.Serial)
                    {
                        FNetWatch& Watch = View.Watches[Index];
                        Watch.Since      = Math::Min(Watch.Since, Lost.Since);
                        Watch.RestSince  = Math::Min(Watch.RestSince, Lost.RestSince);
                    }
                }
                View.Properties.LostPoses.Reset();
            }

            void ReadNews(int32 NumKnown)
            {
                for (int32 Index = 0; Index < NumKnown; ++Index)
                {
                    const FNetWatch& Watch = View.Watches[Index];
                    if (Watch.SeenAt != Tick)
                    {
                        continue;
                    }
                    for (const FNetGroup::FNews& News : Records.Groups[Watch.Group].News)
                    {
                        if (News.Change > View.NewsRead && View.Relevant.Contains(News.Guid))
                        {
                            NetProperties::Owe(View.Properties, News.Guid, News.Change - 1, Pass.Now);
                        }
                    }
                }
            }

            void ReadMoves(int32 NumKnown)
            {
                for (int32 Index = 0; Index < NumKnown; ++Index)
                {
                    const FNetWatch& Watch = View.Watches[Index];
                    const FNetGroup& Group = Records.Groups[Watch.Group];
                    // A slot another group has since took over was left by everyone before this client last read it.
                    if (Group.Serial != Watch.Serial)
                    {
                        continue;
                    }
                    if (Watch.SeenAt != Tick)
                    {
                        for (const FNetGroup::FMember& Member : Group.Members) { Settle(Member.Record, Member.Guid); }
                    }
                    for (const FNetGroup::FMove& Move : Group.Moves)
                    {
                        if (Move.At > View.MovesRead) { Settle(Move.Record, Move.Guid); }
                    }
                }
            }

            void TakeUpNewGroups(int32 NumKnown)
            {
                for (int32 Index = NumKnown; Index < View.Watches.Num(); ++Index)
                {
                    bool bAllFresh = true;
                    for (const FNetGroup::FMember& Member : Records.Groups[View.Watches[Index].Group].Members)
                    {
                        Settle(Member.Record, Member.Guid);
                        const FRelevantEntry& Entry = *View.Relevant.Find(Member.Guid);
                        bAllFresh &= Entry.bDynamic && Entry.TakenUpAt == Tick;
                    }
                    // Their spawns carry their poses.
                    if (bAllFresh)
                    {
                        View.Watches[Index].Since     = Tick;
                        View.Watches[Index].RestSince = Tick;
                    }
                }
            }

            // Takes up, keeps or lets go of an entity that came or went, by where it is now.
            void Settle(uint32 Slot, uint32 Guid)
            {
                FRelevantEntry* Entry = View.Relevant.Find(Guid);
                if (!IsHere(Slot, Guid))
                {
                    if (Entry != nullptr && !Entry->bLingers && !IsHere(Entry->Record, Guid))
                    {
                        Entry->bLingers  = true;
                        Entry->LeftAt    = Pass.ServerTime;
                        Entry->KnownNews = View.NewsRead;
                        View.Lingering.Add(Guid);
                    }
                    return;
                }
                if (Entry == nullptr)
                {
                    TakeUp(Slot, Guid);
                    return;
                }
                if (Entry->TakenUpAt == Tick)
                {
                    return;
                }
                const uint32 Known = Entry->bLingers ? Entry->KnownNews : View.NewsRead;
                if (Entry->bLingers)
                {
                    Entry->bLingers = false;
                    View.Lingering.RemoveSingleSwap(Guid);
                }
                // What changed while it was between groups is in no news this client read.
                if (Records[Slot].NewsAt > Known || Entry->Record != Slot)
                {
                    NetProperties::Owe(View.Properties, Guid, Known, Pass.Now);
                }
                Entry->Record = Slot;
            }

            void TakeUp(uint32 Slot, uint32 Guid)
            {
                FNetRecord& Record = Records.Slots[static_cast<int32>(Slot)];
                bool bWithCarrier = false;
                if (Record.Carrier != FNetRecords::None)
                {
                    // Its carrier goes first, since that spawn may bring this one along.
                    const uint32 CarrierGuid = Records[Record.Carrier].Guid;
                    Settle(Record.Carrier, CarrierGuid);
                    const FRelevantEntry* Carrier = View.Relevant.Find(CarrierGuid);
                    bWithCarrier = Carrier != nullptr && Carrier->TakenUpAt == Tick;
                }

                FRelevantEntry Entry;
                Entry.Record    = Slot;
                Entry.TakenUpAt = Tick;
                Entry.bDynamic  = (Record.Flags & NETREC_Dynamic) != 0;
                View.Relevant.Add(Guid, Entry);
                View.Properties.Owed.Remove(Guid); // it arrives whole

                // A map's entity is there as authored, so the client hears of everything that changed since.
                FNetStateBlock& Block = State.StateBlocks.Ask(Record.Blocks, Thread, { Slot, 0, NetworkSystemInternal::RecipientOf(Record.OwnerConn, Connection), Entry.bDynamic });
                if (!bWithCarrier)
                {
                    std::atomic_ref<bool>(Block.bByItself).store(true, std::memory_order_relaxed);
                }
                Outbox.Ops.Emplace(Guid, &Block, bWithCarrier);
            }

            // Whatever left its view goes after a grace period, and whatever it may no longer know of goes at once, before any news of it is packed.
            void LetGo()
            {
                View.Lingering.RemoveAll([&](uint32 Guid)
                {
                    const FRelevantEntry* Entry = View.Relevant.Find(Guid);
                    if (Entry == nullptr)
                    {
                        return true;
                    }
                    const FNetRecord& Record = Records[Entry->Record];
                    const bool bDestroyed = State.GuidTable.Find(SNetGUID{ Guid }) == ECS::NullEntity;
                    const bool bTakenAway = Record.Guid == Guid && Record.Group != FNetRecords::None && !MaySee(Pass, Records.Groups[Record.Group].Audience, Connection, View.Layers);
                    if (!bDestroyed && !bTakenAway && Pass.ServerTime - Entry->LeftAt < Pass.Settings.RelevancyGraceSeconds)
                    {
                        return false;
                    }
                    if (Entry->bDynamic) { Outbox.Despawns.Add(Guid); }
                    View.Properties.Owed.Remove(Guid);
                    View.Relevant.Remove(Guid);
                    return true;
                });
            }

            void DropWatches()
            {
                int32 Kept = 0;
                for (int32 Index = 0; Index < View.Watches.Num(); ++Index)
                {
                    const FNetWatch Watch = View.Watches[Index];
                    if (Watch.SeenAt == Tick)
                    {
                        Scratch.WatchOf[Watch.Group] = Kept;
                        View.Watches[Kept++] = Watch;
                    }
                    else if (Scratch.WatchOf[Watch.Group] == Index)
                    {
                        Scratch.WatchOf[Watch.Group] = -1;
                    }
                }
                View.Watches.SetNum(Kept);
            }

            bool IsOnBeat(ENetLODTier Tier, uint32 Serial, double SentAt) const
            {
                const float Period = NetGraph::TierPeriod(Tier, Pass.Settings);
                return Period <= 0.0f || BeatOf(Pass.ServerTime, Period, Serial) != BeatOf(SentAt, Period, Serial);
            }

            void WishForPoses()
            {
                for (int32 Index = 0; Index < View.Watches.Num(); ++Index)
                {
                    const FNetWatch& Watch = View.Watches[Index];
                    FNetGroup& Group = Records.Groups[static_cast<int32>(Watch.Group)];

                    // Going nearer tells it of everyone once more, at the finer precision.
                    const bool bFiner  = Watch.Tier < Watch.SentTier;
                    const bool bMoved  = Group.NewestPose > Watch.Since;
                    const bool bRested = Group.NewestPose > Watch.RestSince && State.RestTick > Watch.RestSince;
                    if (Group.NewestPose == 0 || !(bFiner || bMoved || bRested) || !IsOnBeat(Watch.Tier, Watch.Serial, Watch.SentAt))
                    {
                        continue;
                    }
                    FNetPoseBlock::FKey Key{ Watch.Group, Watch.Tier, bFiner ? 0u : Watch.Since, Watch.RestSince };
                    if (Key.Since == 0) { Key.RestSince = 0; }

                    // Staleness weighted by nearness, so a capped stream rotates through far groups instead of starving them.
                    constexpr double kLongestWait = 10.0;
                    const float Waited = static_cast<float>(Math::Min(Pass.ServerTime - Watch.SentAt, kLongestWait));
                    Outbox.Poses.Emplace(Index, &State.PoseBlocks.Ask(Group.Blocks, Thread, Key), Waited * NetGraph::Nearness(Math::Sqrt(Watch.DistanceSq)));
                }
            }

            void PickStates(float SinceServiced)
            {
                // The most a late service may make up for, so one long frame does not turn into a burst.
                constexpr float kLongestCatchUp = 0.1f;
                FNetPropertyDelivery& Properties = View.Properties;
                NetProperties::AdaptRate(Properties, SinceServiced);
                Outbox.Allowance = Pass.BytesPerSecond > 0
                    ? Math::Max(static_cast<int32>(Pass.BytesPerSecond * Properties.RateScale * Math::Min(SinceServiced, kLongestCatchUp)), NetProperties::kPacketBudgetBytes)
                    : TNumericLimits<int32>::Max();

                TVector<FNetOwedPick>& Picks = Outbox.States;
                for (auto It = Properties.Owed.begin(); It != Properties.Owed.end(); )
                {
                    const uint32 Guid = It->Key;
                    const FRelevantEntry* Entry = View.Relevant.Find(Guid);
                    if (Entry == nullptr)
                    {
                        It = Properties.Owed.Remove(It);
                        continue;
                    }
                    // One that lingers hears of it when it is back. Changes to something far off wait for its turn, so those made meanwhile go as one.
                    if (!Entry->bLingers)
                    {
                        const FNetWatch& Watch = View.Watches[Scratch.WatchOf[Records[Entry->Record].Group]];
                        if (IsOnBeat(Watch.Tier, Watch.Serial, Entry->StateSentAt))
                        {
                            const float Waited = static_cast<float>(Pass.Now - It->Value.At) + SinceServiced;
                            Picks.Emplace(Guid, Waited * NetGraph::Nearness(Math::Sqrt(Watch.DistanceSq)));
                        }
                    }
                    ++It;
                }
                Algo::Sort(Picks, [](const FNetOwedPick& A, const FNetOwedPick& B)
                {
                    return A.Priority != B.Priority ? A.Priority > B.Priority : A.Guid < B.Guid;
                });

                // No more are written than could fit.
                constexpr int32 kLeastUpdateBytes = 8;
                Picks.SetNum(Math::Min(Picks.Num(), Outbox.Allowance / kLeastUpdateBytes + 1));
                for (FNetOwedPick& Pick : Picks)
                {
                    const uint32 Slot = View.Relevant.Find(Pick.Guid)->Record;
                    FNetRecord& Record = Records.Slots[static_cast<int32>(Slot)];
                    Pick.Block = &State.StateBlocks.Ask(Record.Blocks, Thread,
                        { Slot, Properties.Owed.Find(Pick.Guid)->Since, NetworkSystemInternal::RecipientOf(Record.OwnerConn, Connection), false });
                }
            }

            const FNetSendPass&  Pass;
            FNetWorldState&      State;
            FNetRecords&         Records;
            FNetInterestScratch& Scratch;
            FNetClientView&      View;
            FNetOutbox&          Outbox;
            const uint32         Connection;
            const uint32         Thread;
            const uint32         Tick;

            // A client without a pawn yet still hears of everything that is heard of everywhere.
            bool                 bHasViewpoint = false;
            FVector3             Viewpoint     = FVector3(0.0f);
            uint32               OwnGroup      = FNetRecords::None;
        };
    }

    void Listen(const FNetSendPass& Pass, uint32 Connection, float SinceServiced, uint32 Thread, FNetClientView& View)
    {
        View.Outbox.PacketsLost = NetProperties::Expire(View.Properties, Pass.Now, Pass.PacketTimeout);
        FListener(Pass, Connection, Thread, View).Run(SinceServiced);
    }
}
