#include "RuntimePCH.h"
#include "NetReplicationGraph.h"

#include <atomic>

#include "World/ECS/Registry.h"

#include "Core/Profiler/Profile.h"
#include "TaskSystem/TaskSystem.h"
#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/SocketAttachmentComponent.h"
#include "World/Net/NetGUID.h"
#include "World/Net/NetInterpolation.h"
#include "Net/NetReplication.h"
#include "Net/NetworkSystemInternal.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina
{
    namespace
    {
        template<typename T>
        const ECS::FSparseSet& TrackedPool(ECS::FRegistry& Registry)
        {
            Registry.TrackChanges<T>();
            return *Registry.GetStorage<T>().GetSet();
        }
    }

    bool FNetGrid::Fit(const SDefaultWorldSettings& Settings)
    {
        const float Half = Settings.WorldHalfExtent;
        float Cell = Math::Max(Settings.GridCellSize, 1.0f);
        const float Dim = Math::Ceil((2.0f * Half) / Cell);
        if (Dim > static_cast<float>(MaxDim))
        {
            Cell = (2.0f * Half) / static_cast<float>(MaxDim);
            LOG_WARN_ONCE("Net relevancy grid would need {} cells per axis, widening cells to {} to stay at {}", Dim, Cell, MaxDim);
        }
        const int32 NewDim = Math::Max(static_cast<int32>(Math::Min(Dim, static_cast<float>(MaxDim))), 1);
        if (NewDim == DimX && Cell == CellSize && Origin.x == -Half)
        {
            return false;
        }
        Origin       = FVector3(-Half, 0.0f, -Half);
        CellSize     = Cell;
        DimX         = NewDim;
        DimZ         = NewDim;
        TilesPerSide = Math::Max(static_cast<int32>(Math::Ceil(Cell / TileSize)), 1);
        Cells.Reset();
        Cells.SetNum(DimX * DimZ);
        return true;
    }

    FNetPlot FNetGrid::PlotAt(const FVector3& P, bool bWholeTile) const
    {
        const auto Step = [](float Along, float Width, int32 Count) { return Math::Clamp(static_cast<int32>(Along / Width), 0, Count - 1); };

        int32 cx, cz;
        CellCoords(P, cx, cz);
        FNetPlot Plot;
        Plot.Cell = CellIndex(cx, cz);

        const float TileWidth = CellSize / static_cast<float>(TilesPerSide);
        const float InCellX   = P.x - (Origin.x + static_cast<float>(cx) * CellSize);
        const float InCellZ   = P.z - (Origin.z + static_cast<float>(cz) * CellSize);
        const int32 tx = Step(InCellX, TileWidth, TilesPerSide);
        const int32 tz = Step(InCellZ, TileWidth, TilesPerSide);
        Plot.Tile = tz * TilesPerSide + tx;

        const FCell& Cell = Cells[Plot.Cell];
        if (!bWholeTile && !Cell.Tiles.IsEmpty() && Cell.Tiles[Plot.Tile].bSplit)
        {
            const float PartWidth = TileWidth / static_cast<float>(PartsPerSide);
            Plot.Part = Step(InCellZ - static_cast<float>(tz) * TileWidth, PartWidth, PartsPerSide) * PartsPerSide
                      + Step(InCellX - static_cast<float>(tx) * TileWidth, PartWidth, PartsPerSide);
        }
        return Plot;
    }

    FVector3 FNetGrid::CenterOf(const FNetPlot& Plot, float& OutHalfSize) const
    {
        const float TileWidth = CellSize / static_cast<float>(TilesPerSide);
        FVector3 Corner(Origin.x + static_cast<float>(Plot.Cell % DimX) * CellSize + static_cast<float>(Plot.Tile % TilesPerSide) * TileWidth, 0.0f,
                        Origin.z + static_cast<float>(Plot.Cell / DimX) * CellSize + static_cast<float>(Plot.Tile / TilesPerSide) * TileWidth);
        float Width = TileWidth;
        if (Plot.Part >= 0)
        {
            Width     = TileWidth / static_cast<float>(PartsPerSide);
            Corner.x += static_cast<float>(Plot.Part % PartsPerSide) * Width;
            Corner.z += static_cast<float>(Plot.Part / PartsPerSide) * Width;
        }
        OutHalfSize = Width * 0.5f;
        return Corner + FVector3(OutHalfSize, 0.0f, OutHalfSize);
    }

    void FNetChangeReader::Collect(ECS::FRegistry& Registry, TVector<ECS::FEntity>& Out)
    {
        const ECS::FSparseSet& Nets    = TrackedPool<SNetworkComponent>(Registry);
        const ECS::FSparseSet& Sockets = TrackedPool<SSocketAttachmentComponent>(Registry);
        const uint32 Since = Cursor.Advance();
        if (Sockets.HasDroppedRemovalsSince(Since))
        {
            Nets.CollectChangedSince(0, Out);
            return;
        }
        Nets.CollectChangedSince(Since, Out);
        const auto AddNetworked = [&](ECS::FEntity Entity, uint32 = 0)
        {
            if (Nets.Contains(Entity) && !Nets.HasChangedSince(Entity, Since)) { Out.Add(Entity); }
        };
        Sockets.ForEachChangedSince(Since, AddNetworked);
        Sockets.ForEachRemovedSince(Since, AddNetworked);
    }
}

namespace Lumina::NetGraph
{
    namespace
    {
        constexpr uint32 kReadsPerJob = 64;

        // Deterministic for a connection owning more than one record, whatever order they are filed in.
        bool IsBetterViewpointAnchor(const FNetRecord& Candidate, const FNetRecord& Current)
        {
            const bool bCandidateCharacter = (Candidate.Flags & NETREC_Character) != 0;
            const bool bCurrentCharacter   = (Current.Flags & NETREC_Character) != 0;
            return bCandidateCharacter != bCurrentCharacter ? bCandidateCharacter : Candidate.Guid < Current.Guid;
        }

        void Touch(FNetRecords& Records, uint32 Slot)
        {
            if (Slot != FNetRecords::None && !Records.Slots[Slot].bTouched)
            {
                Records.Slots[Slot].bTouched = true;
                Records.Touched.Add(Slot);
            }
        }

        bool IsPoseDue(const FNetRecord& Record, float Frequency, double ServerTime, double Slack)
        {
            return Frequency <= 0.0f || ServerTime - Record.PosedAt >= 1.0 / Frequency - Slack;
        }

        // Things that set off together are spread over the time between their poses rather than sent in one burst each time.
        double PacedFrom(const FNetRecord& Record, float Frequency, double ServerTime)
        {
            const double Period = Frequency > 0.0f ? 1.0 / Frequency : 0.0;
            const bool   bRested = ServerTime - Record.PosedAt > 2.0 * Period;
            return bRested ? ServerTime - Period * std::fmod(Record.Guid * 0.6180339887, 1.0) : ServerTime;
        }

        // Its log is read by every client watching it before NetGraph::ForgetTold empties it.
        void StartTalking(FNetRecords& Records, uint32 Index)
        {
            const FNetGroup& Group = Records.Groups[Index];
            if (Group.Moves.IsEmpty() && Group.News.IsEmpty())
            {
                Records.Talking.Add(Index);
            }
        }

        // Splits or merges the tile once its crowd calls for it, leaving those already in it to be filed again.
        void CountInTile(FNetRecords& Records, const FNetPlot& Plot, int32 Change)
        {
            FNetGrid::FTile& Tile = Records.Grid.Cells[Plot.Cell].Tiles[Plot.Tile];
            Tile.Count += Change;
            if (Tile.bSplit ? Tile.Count < FNetGrid::MergeBelow : Tile.Count > FNetGrid::SplitAbove)
            {
                Tile.bSplit = !Tile.bSplit;
                Records.Uneven.Add(Plot);
            }
        }

        int32 PlaceIn(const FNetGroup& Group, uint32 Guid)
        {
            const auto At = Algo::LowerBound(Group.Members, Guid, [](const FNetGroup::FMember& Member, uint32 Value) { return Member.Guid < Value; });
            return static_cast<int32>(At - Group.Members.begin());
        }

        void Leave(FNetRecords& Records, uint32 Slot)
        {
            FNetRecord& Record = Records.Slots[Slot];
            if (Record.Group == FNetRecords::None)
            {
                return;
            }
            StartTalking(Records, Record.Group);
            FNetGroup& Group = Records.Groups[Record.Group];
            Group.Moves.Emplace(Records.Tick, Slot, Record.FiledGuid, false);
            Group.Members.RemoveAt(PlaceIn(Group, Record.FiledGuid));
            Group.Heads -= Record.bHead ? 1 : 0;
            Record.Group = FNetRecords::None;
            if (Group.Plot.Cell >= 0 && !Group.IsPrivate())
            {
                CountInTile(Records, FNetPlot(Group.Plot), -1);
            }
        }

        void Join(FNetRecords& Records, uint32 Slot, uint32 Index)
        {
            StartTalking(Records, Index);
            FNetRecord& Record = Records.Slots[Slot];
            FNetGroup&  Group  = Records.Groups[Index];
            Record.Group     = Index;
            Record.FiledGuid = Record.Guid;
            Record.bHead     = Record.Carrier == FNetRecords::None;
            Group.Heads     += Record.bHead ? 1 : 0;
            Group.Members.Insert(FNetGroup::FMember{ Record.Guid, Slot }, PlaceIn(Group, Record.Guid));
            Group.Moves.Emplace(Records.Tick, Slot, Record.Guid, true);

            // A client can be further behind on the group it came from than on this one, so what it last did counts as new here.
            if (Record.Flags & NETREC_Movement)
            {
                Record.Seq       = FNetChangeSeq{ Records.Tick, Records.Tick };
                Group.NewestPose = Records.Tick;
            }
            if (!Group.IsPrivate())
            {
                CountInTile(Records, FNetPlot(Group.Plot), 1);
            }
        }

        uint32 LevelOf(const FNetRecords& Records, uint32 Guid)
        {
            const auto After = Algo::UpperBound(Records.LevelStarts, Guid);
            return Guid < NetGUID_DynamicStart && After != Records.LevelStarts.begin() ? *(After - 1) : 0u;
        }

        FNetAudience AudienceOf(const FNetRecords& Records, uint32 Slot)
        {
            const FNetRecord& Record = Records[Slot];
            FNetAudience Audience;
            Audience.Layers     = Record.Layers;
            Audience.bOwnerOnly = (Record.Flags & NETREC_OwnerOnly) != 0;
            Audience.Owner      = Audience.bOwnerOnly ? Record.OwnerConn : Record.LayersExemptFor;
            Audience.Reach      = (Record.Flags & NETREC_Placeless) ? ENetReach::Placeless : (Record.Flags & NETREC_AlwaysRelevant) ? ENetReach::Everywhere : ENetReach::Nearby;
            Audience.Level      = LevelOf(Records, Record.Guid);
            Audience.Hidden     = (Record.Flags & NETREC_Hidden) ? Slot : FNetRecords::None;
            return Audience;
        }

        // Whether it still belongs where it is filed. One on the edge of its plot has to get well past that, or it would be filed again every time it shook.
        bool IsSettled(const FNetRecords& Records, uint32 Slot)
        {
            const FNetRecord& Record = Records[Slot];
            if (Record.FiledGuid != Record.Guid || (Record.Group == FNetRecords::None) != (Record.Guid == 0))
            {
                return false;
            }
            if (Record.Guid == 0)
            {
                return true;
            }
            const FNetGroup& Group = Records.Groups[Record.Group];
            if (Group.Plot.Cell < 0 || Group.Audience != AudienceOf(Records, Slot))
            {
                return false;
            }
            constexpr float kPastEdge = 1.0f + 1.0f / 16.0f;
            const float Reach  = Group.HalfSize * kPastEdge;
            const bool  bSplit = !Group.IsPrivate() && Records.Grid.Cells[Group.Plot.Cell].Tiles[Group.Plot.Tile].bSplit;
            const bool  bNear  = Math::Abs(Record.WorldPos.x - Group.Center.x) <= Reach && Math::Abs(Record.WorldPos.z - Group.Center.z) <= Reach;
            return (bNear && bSplit == (Group.Plot.Part >= 0)) || Records.Grid.PlotAt(Record.WorldPos, Group.IsPrivate()) == Group.Plot;
        }

        // Where the groups that share Audience and a cell are looked up.
        TVector<uint32>& ListFor(FNetRecords& Records, const FNetPlot& Plot, const FNetAudience& Audience)
        {
            return Audience.bOwnerOnly ? Records.Private[Audience.Owner] : Records.Grid.Cells[Plot.Cell].Groups;
        }

        uint32 GroupFor(FNetRecords& Records, const FNetPlot& Plot, const FNetAudience& Audience)
        {
            FNetGrid::FCell& Cell = Records.Grid.Cells[Plot.Cell];
            if (Cell.Tiles.IsEmpty())
            {
                Cell.Tiles.SetNum(Records.Grid.TilesPerSide * Records.Grid.TilesPerSide);
            }
            TVector<uint32>& Listed = ListFor(Records, Plot, Audience);
            for (const uint32 Index : Listed)
            {
                const FNetGroup& Group = Records.Groups[Index];
                if (Group.Plot == Plot && Group.Audience == Audience)
                {
                    return Index;
                }
            }

            uint32 Index = static_cast<uint32>(Records.Groups.Num());
            if (Records.FreeGroups.IsEmpty())
            {
                Records.Groups.Emplace();
            }
            else
            {
                Index = Records.FreeGroups.Last();
                Records.FreeGroups.RemoveAt(Records.FreeGroups.Num() - 1);
            }
            FNetGroup& Group = Records.Groups[Index];
            Group.Plot       = Plot;
            Group.Audience   = Audience;
            Group.Serial     = Records.NextSerial++;
            Group.Center     = Records.Grid.CenterOf(Plot, Group.HalfSize);
            Group.NewestPose = 0;
            Listed.Add(Index);
            if (Audience.Reach != ENetReach::Nearby && !Audience.bOwnerOnly)
            {
                Records.Everywhere.Add(Index);
            }
            return Index;
        }

        void Unhang(FNetRecords& Records, FNetRecord& Record)
        {
            if (Record.Carrier != FNetRecords::None)
            {
                TVector<uint32>& Carried = Records.Slots[Record.Carrier].Carried;
                Carried.RemoveAtSwap(Record.CarriedRow);
                if (Record.CarriedRow < Carried.Num())
                {
                    Records.Slots[Carried[Record.CarriedRow]].CarriedRow = Record.CarriedRow;
                }
                Record.Carrier = FNetRecords::None;
            }
        }

        // One whose decider does not replicate goes by itself.
        uint32 WantedCarrier(const FNetRecords& Records, const FNetRecord& Record)
        {
            return Record.Decider != Record.Entity ? Records.SlotOf(Record.Decider) : FNetRecords::None;
        }

        bool IsInPlace(const FNetRecords& Records, uint32 Slot)
        {
            const FNetRecord& Record = Records[Slot];
            if (Record.Carrier != WantedCarrier(Records, Record))
            {
                return false;
            }
            return Record.Carrier == FNetRecords::None ? IsSettled(Records, Slot)
                : Record.FiledGuid == Record.Guid && (Record.Guid == 0 || Record.Group == Records[Record.Carrier].Group);
        }

        // Files it where it belongs now, with everything it carries. One whose carrier has yet to be filed waits for that.
        void Refile(FNetRecords& Records, uint32 Slot)
        {
            FNetRecord& Record = Records.Slots[Slot];
            Unhang(Records, Record);
            Record.Carrier = WantedCarrier(Records, Record);

            uint32 Group = FNetRecords::None;
            if (Record.Carrier != FNetRecords::None)
            {
                TVector<uint32>& Carried = Records.Slots[Record.Carrier].Carried;
                Record.CarriedRow = Carried.Num();
                Carried.Add(Slot);
                Group = Records.Slots[Record.Carrier].Group;
            }
            else if (Record.Guid != 0)
            {
                const FNetAudience Audience = AudienceOf(Records, Slot);
                Group = GroupFor(Records, Records.Grid.PlotAt(Record.WorldPos, Audience.bOwnerOnly), Audience);
            }
            const auto FileIn = [&](uint32 Filed)
            {
                Leave(Records, Filed);
                if (Group != FNetRecords::None && Records[Filed].Guid != 0) { Join(Records, Filed, Group); }
                else                                                       { Records.Slots[Filed].FiledGuid = Records[Filed].Guid; }
            };
            FileIn(Slot);
            for (const uint32 Carried : Records[Slot].Carried) { FileIn(Carried); }
        }

        // Moves everyone in a tile that was split or merged to the plots it has now.
        void LevelOut(FNetRecords& Records)
        {
            TVector<uint32> Movers;
            while (!Records.Uneven.IsEmpty())
            {
                const FNetPlot Plot = Records.Uneven.Last();
                Records.Uneven.RemoveAt(Records.Uneven.Num() - 1);
                const bool bSplit = Records.Grid.Cells[Plot.Cell].Tiles[Plot.Tile].bSplit;
                Movers.Reset();
                for (const uint32 Index : Records.Grid.Cells[Plot.Cell].Groups)
                {
                    const FNetGroup& Group = Records.Groups[Index];
                    if (Group.Plot.Tile != Plot.Tile || bSplit == (Group.Plot.Part >= 0))
                    {
                        continue;
                    }
                    for (const FNetGroup::FMember& Member : Group.Members)
                    {
                        if (Records[Member.Record].Carrier == FNetRecords::None) { Movers.Add(Member.Record); }
                    }
                }
                for (const uint32 Mover : Movers) { Refile(Records, Mover); }
            }
        }

        void SetListed(TVector<uint32>& List, bool& bListed, uint32 Slot, bool bWanted)
        {
            if (bListed != bWanted)
            {
                bListed = bWanted;
                if (bWanted) { List.Add(Slot); }
                else         { List.RemoveSingleSwap(Slot); }
            }
        }

        uint32 Claim(FNetRecords& Records, ECS::FEntity Entity)
        {
            uint32 Slot = static_cast<uint32>(Records.Slots.Num());
            if (Records.Free.IsEmpty())
            {
                Records.Slots.Emplace();
            }
            else
            {
                Slot = Records.Free.Last();
                Records.Free.RemoveAt(Records.Free.Num() - 1);
            }
            const int32 Index = static_cast<int32>(Entity.GetIndex());
            if (Index >= Records.SlotByEntity.Num())
            {
                Records.SlotByEntity.SetNum(Math::Max(Index + 1, Records.SlotByEntity.Num() * 2), FNetRecords::None);
            }
            Records.SlotByEntity[Index] = Slot;
            Records.Slots[Slot].Entity  = Entity;
            return Slot;
        }

        void Release(FNetRecords& Records, uint32 Slot)
        {
            Leave(Records, Slot);
            FNetRecord& Record = Records.Slots[Slot];
            Unhang(Records, Record);
            for (const uint32 Left : Record.Carried)
            {
                Records.Slots[Left].Carrier = FNetRecords::None;
                Touch(Records, Left);
            }
            SetListed(Records.Owned, Record.bListedOwned, Slot, false);
            if (const uint32* Anchor = Records.OwnerToRecord.Find(Record.OwnerConn); Anchor != nullptr && *Anchor == Slot)
            {
                Records.OwnerToRecord.Remove(Record.OwnerConn);
                Records.bOwnersStale = true;
            }
            Records.SlotByEntity[static_cast<int32>(Record.Entity.GetIndex())] = FNetRecords::None;

            const bool bTouched = Record.bTouched;
            Record          = FNetRecord{};
            Record.bTouched = bTouched;
            Records.Free.Add(Slot);
        }
    }

    ECS::FEntity DeciderOf(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SNetworkComponent* Net = Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity);
        while (Net != nullptr && Net->bInherited)
        {
            const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Entity);
            Net = Parent != ECS::NullEntity ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Parent) : nullptr;
            Entity = Net != nullptr ? Parent : Entity;
        }
        return Entity;
    }

    void SetVisibleTo(ECS::FRegistry& Registry, ECS::FEntity Entity, uint32 Connection, bool bVisible)
    {
        Entity = DeciderOf(Registry, Entity);
        const FNetHiddenFrom* Known = Registry.TryGet<ECS::Read<FNetHiddenFrom>>(Entity);
        if (bVisible == (Known == nullptr || !Known->Connections.Contains(Connection)))
        {
            return;
        }
        FNetHiddenFrom& Hidden = Registry.GetOrEmplace<FNetHiddenFrom>(Entity);
        if (!bVisible)
        {
            Hidden.Connections.Add(Connection);
        }
        else if (Hidden.Connections.RemoveSingleSwap(Connection); Hidden.Connections.IsEmpty())
        {
            Registry.Remove<FNetHiddenFrom>(Entity);
        }
        // A record is read again once its networking changes.
        (void)Registry.TryGet<ECS::Write<SNetworkComponent>>(Entity);
    }

    void ForgetClient(ECS::FRegistry& Registry, FNetRecords& Records, uint32 Connection)
    {
        SetLayers(Records, Connection, FNetClientView::kEveryLayer);
        TVector<ECS::FEntity> Holders;
        for (auto [Entity, Hidden] : Registry.View<ECS::Read<FNetHiddenFrom>>().Each())
        {
            if (Hidden.Connections.Contains(Connection)) { Holders.Add(Entity); }
        }
        for (const ECS::FEntity Entity : Holders)
        {
            SetVisibleTo(Registry, Entity, Connection, true);
        }
    }

    void SetLayers(FNetRecords& Records, uint32 Connection, uint32 Layers)
    {
        if (Layers == FNetClientView::kEveryLayer) { Records.Choosy.Remove(Connection); }
        else                                       { Records.Choosy.FindOrAdd(Connection) = Layers; }
        for (const uint32 Slot : Records.Owned)
        {
            if (Records[Slot].OwnerConn == Connection) { Touch(Records, Slot); }
        }
    }

    void NoteNews(FNetRecords& Records, uint32 Slot, uint32 Change)
    {
        if (Slot == FNetRecords::None)
        {
            return;
        }
        FNetRecord& Record = Records.Slots[Slot];
        Record.NewsAt = Change;
        if (Record.Group != FNetRecords::None)
        {
            StartTalking(Records, Record.Group);
            Records.Groups[Record.Group].News.Emplace(Change, Record.Guid);
        }
    }

    void ForgetTold(FNetRecords& Records, uint32 MovesRead, uint32 NewsRead)
    {
        Records.Talking.RemoveAll([&](uint32 Index)
        {
            FNetGroup& Group = Records.Groups[Index];
            Group.Moves.RemoveAll([&](const FNetGroup::FMove& Move) { return Move.At <= MovesRead; });
            Group.News.RemoveAll([&](const FNetGroup::FNews& News) { return News.Change <= NewsRead; });
            if (!Group.Moves.IsEmpty() || !Group.News.IsEmpty())
            {
                return false;
            }
            if (Group.Members.IsEmpty())
            {
                if (Group.IsPrivate() || Group.Plot.Cell >= 0)
                {
                    TVector<uint32>& Listed = ListFor(Records, Group.Plot, Group.Audience);
                    Listed.RemoveSingleSwap(Index);
                    if (Group.IsPrivate() && Listed.IsEmpty()) { Records.Private.Remove(Group.Audience.Owner); }
                }
                if (Group.Audience.Reach != ENetReach::Nearby && !Group.IsPrivate())
                {
                    Records.Everywhere.RemoveSingleSwap(Index);
                }
                Group.Serial = 0;
                Group.Plot   = FNetPlot{};
                Records.FreeGroups.Add(Index);
            }
            return true;
        });
    }

    void ForgetRemoved(ECS::FRegistry& Registry, FNetRecords& Records)
    {
        const ECS::FSparseSet& Nets = TrackedPool<SNetworkComponent>(Registry);
        const ECS::FSparseSet* const Read[] = { &TrackedPool<STransformComponent>(Registry), &TrackedPool<SSocketAttachmentComponent>(Registry),
            &TrackedPool<SCharacterControllerComponent>(Registry), &TrackedPool<SCharacterMovementComponent>(Registry) };
        const uint32 Since = Records.Removals.Advance();
        // Anyone who read the groups before now has yet to read what follows.
        ++Records.Tick;

        const auto Forget = [&](ECS::FEntity Entity)
        {
            // A child poses itself in the world once its parent no longer replicates, and what inherited through this one is on its own.
            Registry.GetHierarchy().ForEachDescendant(Entity, [&](ECS::FEntity Below) { Touch(Records, Records.SlotOf(Below)); });
            if (const uint32 Slot = Records.SlotOf(Entity); Slot != FNetRecords::None) { Release(Records, Slot); }
        };
        if (Nets.HasDroppedRemovalsSince(Since) || Algo::AnyOf(Read, [&](const ECS::FSparseSet* Pool) { return Pool->HasDroppedRemovalsSince(Since); }))
        {
            for (uint32 Slot = 0; Slot < static_cast<uint32>(Records.Slots.Num()); ++Slot)
            {
                const ECS::FEntity Entity = Records.Slots[Slot].Entity;
                if (Entity == ECS::NullEntity)
                {
                    continue;
                }
                if (Nets.Contains(Entity)) { Touch(Records, Slot); }
                else                       { Forget(Entity); }
            }
            return;
        }

        Nets.ForEachRemovedSince(Since, Forget);
        for (const ECS::FSparseSet* Pool : Read)
        {
            Pool->ForEachRemovedSince(Since, [&](ECS::FEntity Entity) { Touch(Records, Records.SlotOf(Entity)); });
        }
    }

    void UpdateRecords(ECS::FRegistry& Registry, const SDefaultWorldSettings& Settings, FNetRecords& Records, double ServerTime)
    {
        LUMINA_PROFILE_SCOPE();
        // A rate the passes do not divide into takes the nearest one.
        const double Slack = (ServerTime - Records.ReadAt) * 0.5;
        Records.ReadAt = ServerTime;
        ForgetRemoved(Registry, Records);

        if (Records.Grid.Fit(Settings))
        {
            for (FNetGroup& Group : Records.Groups)
            {
                Group.Plot = FNetPlot{};
            }
            for (uint32 Slot = 0; Slot < static_cast<uint32>(Records.Slots.Num()); ++Slot)
            {
                Leave(Records, Slot);
                Touch(Records, Slot);
            }
        }

        const ECS::FSparseSet& Nets        = TrackedPool<SNetworkComponent>(Registry);
        const ECS::FSparseSet& Transforms  = TrackedPool<STransformComponent>(Registry);
        const ECS::FSparseSet& Controllers = TrackedPool<SCharacterControllerComponent>(Registry);
        const ECS::FSparseSet& Movements   = TrackedPool<SCharacterMovementComponent>(Registry);
        const ECS::FSparseSet& Sockets     = TrackedPool<SSocketAttachmentComponent>(Registry);
        const ECS::FSparseSet& Hiding      = *Registry.GetStorage<FNetHiddenFrom>().GetSet();
        const ECS::FHierarchy& Hierarchy   = Registry.GetHierarchy();
        const uint32 Since = Records.Changes.Advance();

        auto NetStorage        = Registry.GetStorage<SNetworkComponent>();
        auto TransformStorage  = Registry.GetStorage<STransformComponent>();
        auto ControllerStorage = Registry.GetStorage<SCharacterControllerComponent>();
        auto MovementStorage   = Registry.GetStorage<SCharacterMovementComponent>();

        const auto TouchEntity = [&](ECS::FEntity Entity, uint32 = 0) { Touch(Records, Records.SlotOf(Entity)); };
        Nets.ForEachChangedSince(Since, [&](ECS::FEntity Entity, uint32)
        {
            const SNetworkComponent& Net = NetStorage.Read(Entity);
            uint32 Slot = Records.SlotOf(Entity);
            if (!Net.bReplicates || !Net.bNetLoadOnClient)
            {
                if (Slot != FNetRecords::None) { Release(Records, Slot); }
            }
            else
            {
                Touch(Records, Slot != FNetRecords::None ? Slot : Claim(Records, Entity));
            }
            // A child's pose is relative to this one only while this one replicates, and what inherited its networking is seen by whoever sees it.
            Hierarchy.ForEachDescendant(Entity, TouchEntity);
        });
        Transforms.ForEachChangedSince(Since, [&](ECS::FEntity Entity, uint32)
        {
            const uint32 Moved = Records.SlotOf(Entity);
            Touch(Records, Moved);
            // Moving leaves what rides along as it was, unless it was attached elsewhere, which changes whose settings those go by.
            const bool bSameDecider = Moved != FNetRecords::None && Records[Moved].Decider == DeciderOf(Registry, Entity);
            Hierarchy.ForEachDescendant(Entity, [&](ECS::FEntity Below)
            {
                const uint32 Slot = Records.SlotOf(Below);
                if (Slot != FNetRecords::None && !(bSameDecider && Records[Slot].bRidesParent)) { Touch(Records, Slot); }
            });
        });
        Controllers.ForEachChangedSince(Since, TouchEntity);
        Movements.ForEachChangedSince(Since, TouchEntity);
        Sockets.ForEachChangedSince(Since, TouchEntity);

        const uint32 NumThreads = Jobs::IsRuntimeRunning() ? Jobs::GetNumThreadSlots() : 1u;
        if (static_cast<uint32>(Records.Refile.Num()) < NumThreads)
        {
            Records.Refile.SetNum(NumThreads);
            Records.Held.SetNum(NumThreads);
        }

        // Each worker writes its own slots and their rows in the grid, and leaves whatever has to change place to the pass after.
        const auto Read = [&](uint32 Slot, uint32 Thread)
        {
            FNetRecord& Record = Records.Slots[Slot];
            Record.bTouched = false;
            const ECS::FEntity Entity = Record.Entity;
            if (Entity == ECS::NullEntity)
            {
                return;
            }

            const SNetworkComponent& Net = NetStorage.Read(Entity);
            const bool bNewOwner = Record.OwnerConn != Net.OwningConnectionId;
            if (Record.Guid != Net.NetGUID.Value || bNewOwner)
            {
                std::atomic_ref<bool>(Records.bOwnersStale).store(true, std::memory_order_relaxed);
            }
            Record.Guid      = Net.NetGUID.Value;
            Record.OwnerConn = Net.OwningConnectionId;

            Record.Decider   = Net.bInherited ? DeciderOf(Registry, Entity) : Entity;

            const SNetworkComponent& Decides = Net.bInherited ? NetStorage.Read(Record.Decider) : Net;
            Record.Layers = Decides.VisibilityLayers;

            uint8 Flags = NETREC_None;
            if (Decides.bAlwaysRelevant)                       { Flags |= NETREC_AlwaysRelevant; }
            if (Decides.bOnlyForOwner || Record.Layers == 0)   { Flags |= NETREC_OwnerOnly; }
            if (Hiding.Contains(Record.Decider))               { Flags |= NETREC_Hidden; }
            if (Net.NetGUID.Value >= NetGUID_DynamicStart)     { Flags |= NETREC_Dynamic; }

            const uint32* OwnerLayers = Record.OwnerConn != 0 ? Records.Choosy.Find(Record.OwnerConn) : nullptr;
            Record.LayersExemptFor = OwnerLayers != nullptr && (*OwnerLayers & Record.Layers) == 0 ? Record.OwnerConn : 0;

            const uint32 Carrier = WantedCarrier(Records, Record);
            Record.bRidesParent  = false;

            FTransform World;
            FVector3 Pos(0.0f);
            FQuat    Rot   = FQuat::Identity();
            FVector3 Scale = FVector3(1.0f);
            if (!TransformStorage.Contains(Entity))
            {
                // With no place in the world nobody is far from it, so everyone gets it.
                Flags |= NETREC_AlwaysRelevant | NETREC_Placeless;
            }
            else
            {
                World = ECS::Utils::ComputeWorldTransform(Registry, Entity);
                // The client places it under the same parent, so both have to agree on whether it has one.
                const ECS::FEntity Parent  = Hierarchy.GetParent(Entity);
                const bool bNetParent      = Parent != ECS::NullEntity && Net::ParentReplicates(Registry, Parent);
                const FTransform& Sent     = bNetParent ? TransformStorage.Read(Entity).Transform : World;
                Record.bRidesParent        = bNetParent && Carrier != FNetRecords::None;
                Pos   = Sent.GetLocation();
                Rot   = Sent.GetRotation();
                Scale = Sent.GetScale();
                if (bNetParent) { Flags |= NETREC_Local; }
                if (NetworkSystemInternal::StreamsMovement(Registry, Entity, Net)) { Flags |= NETREC_Movement; }
            }

            // Other players see where a character looks and whether it crouches or jumps, so those move the record like its pose does.
            int8  Pitch     = 0;
            uint8 MoveState = 0;
            if (ControllerStorage.Contains(Entity))
            {
                Pitch = QuantizeViewPitch(ControllerStorage.Read(Entity).LookInput.y);
                if (const SCharacterMovementComponent* Movement = MovementStorage.TryRead(Entity))
                {
                    MoveState = FNetCharacterMoveState::Pack(Movement->bIsCrouched, Movement->JumpCount);
                }
                Flags |= NETREC_Character;
            }

            const NetQuantize::FQuantizedQuat   QRot   = NetQuantize::FQuantizedQuat::FromQuat(Rot);
            const NetQuantize::FQuantizedVector QScale = NetQuantize::FQuantizedVector::FromVector(Scale, NetQuantize::ScaleQuantum);

            // Anything else has its pose told only when it spawns.
            const FNetChangeSeq Before = Record.Seq;
            if (Flags & NETREC_Movement)
            {
                const bool bFirst = !(Record.Flags & NETREC_Movement);
                const bool bMoved = Record.bPoseHeld || QRot != Record.Rot || Pitch != Record.Pitch || MoveState != Record.MoveState
                    || NetQuantize::FQuantizedVector::FromVector(Pos, NetQuantize::PoseQuantum) != NetQuantize::FQuantizedVector::FromVector(Record.Pos, NetQuantize::PoseQuantum);
                // Whoever gave it up had left it where it liked.
                const bool bAtOnce = bFirst || bNewOwner;
                Record.bPoseHeld = bMoved && !bAtOnce && !IsPoseDue(Record, Decides.NetUpdateFrequency, ServerTime, Slack);
                if (Record.bPoseHeld)
                {
                    Records.Held[Thread].Add(Slot);
                }
                else if (bMoved || bAtOnce)
                {
                    Record.Seq.Pose = Records.Tick;
                    Record.PosedAt  = PacedFrom(Record, Decides.NetUpdateFrequency, ServerTime);
                }
                if (bFirst || QScale != Record.Scale)
                {
                    Record.Seq.Scale = Records.Tick;
                }
            }
            if ((Record.Flags ^ Flags) & NETREC_Character)
            {
                std::atomic_ref<bool>(Records.bOwnersStale).store(true, std::memory_order_relaxed);
            }
            Record.Flags     = Flags;
            Record.Pitch     = Pitch;
            Record.MoveState = MoveState;
            Record.Pos       = Pos;
            Record.WorldPos  = World.GetLocation();
            Record.Rot       = QRot;
            Record.Scale     = QScale;

            if (!IsInPlace(Records, Slot) || Record.bListedOwned != (Record.OwnerConn != 0))
            {
                Records.Refile[Thread].Add(Slot);
            }
            if (Record.Seq != Before && Record.Group != FNetRecords::None)
            {
                std::atomic_ref<uint32>(Records.Groups[Record.Group].NewestPose).store(Records.Tick, std::memory_order_relaxed);
            }
        };
        const TVector<uint32>& Touched = Records.Touched;
        Jobs::ParallelForOrSerial(static_cast<uint32>(Touched.Num()), 2 * kReadsPerJob, [&](const Jobs::FRange& Range)
        {
            for (uint32 Index = Range.Start; Index < Range.End; ++Index)
            {
                Read(Touched[static_cast<int32>(Index)], Range.Thread);
            }
        }, kReadsPerJob);
        LUMINA_PROFILE_VALUE("Net/RecordsRead", Touched.Num());
        Records.Touched.Reset();

        for (TVector<uint32>& Waiting : Records.Held)
        {
            for (const uint32 Slot : Waiting) { Touch(Records, Slot); }
            Waiting.Reset();
        }
        for (TVector<uint32>& Moved : Records.Refile)
        {
            for (const uint32 Slot : Moved)
            {
                if (!IsInPlace(Records, Slot)) { Refile(Records, Slot); }
                FNetRecord& Record = Records.Slots[Slot];
                SetListed(Records.Owned, Record.bListedOwned, Slot, Record.OwnerConn != 0);
            }
            Moved.Reset();
        }
        LevelOut(Records);

        if (Records.bOwnersStale)
        {
            Records.bOwnersStale = false;
            Records.OwnerToRecord.Reset();
            for (const uint32 Slot : Records.Owned)
            {
                const FNetRecord& Record = Records.Slots[Slot];
                const uint32* Existing = Records.OwnerToRecord.Find(Record.OwnerConn);
                if (Existing == nullptr || IsBetterViewpointAnchor(Record, Records[*Existing]))
                {
                    Records.OwnerToRecord[Record.OwnerConn] = Slot;
                }
            }
        }
        LUMINA_PROFILE_VALUE("Net/ExtractRecords", Records.Num());
    }

    float TierPeriod(ENetLODTier Tier, const SDefaultWorldSettings& Settings)
    {
        const float Rate = Tier == ENetLODTier::Mid ? Settings.TierMidRate : Tier == ENetLODTier::Far ? Settings.TierFarRate : 0.0f;
        return Rate > 0.0f ? 1.0f / Rate : 0.0f;
    }

    ENetLODTier TierForDistanceSq(float DistSq, const SDefaultWorldSettings& Settings)
    {
        const float Leave = Settings.AOILeaveRadius;
        if (DistSq > Leave * Leave) { return ENetLODTier::Cull; }
        const float Near = Settings.TierNearDistance;
        if (DistSq <= Near * Near) { return ENetLODTier::Near; }
        const float Mid = Settings.TierMidDistance;
        if (DistSq <= Mid * Mid) { return ENetLODTier::Mid; }
        return ENetLODTier::Far;
    }
}
