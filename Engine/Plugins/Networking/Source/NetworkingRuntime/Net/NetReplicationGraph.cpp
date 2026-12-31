#include "RuntimePCH.h"
#include "NetReplicationGraph.h"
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
        Origin   = FVector3(-Half, 0.0f, -Half);
        CellSize = Cell;
        DimX     = NewDim;
        DimZ     = NewDim;
        Cells.Reset();
        Cells.SetNum(DimX * DimZ);
        return true;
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

        void Unfile(FNetRecords& Records, FNetRecord& Record)
        {
            const auto Leave = [&](auto& List, auto&& SlotAt)
            {
                List.RemoveAtSwap(Record.Row);
                if (Record.Row < List.Num())
                {
                    Records.Slots[SlotAt(List[Record.Row])].Row = Record.Row;
                }
            };
            if (Record.Carrier != FNetRecords::None)
            {
                Leave(Records.Slots[Record.Carrier].Carried, [](uint32 Slot) { return Slot; });
                Record.Carrier = FNetRecords::None;
            }
            else if (Record.Cell >= 0)
            {
                Leave(Records.Grid.Cells[Record.Cell], [](const FNetGrid::FEntry& Entry) { return Entry.Record; });
                Record.Cell = -1;
            }
        }

        // One whose decider does not replicate goes by itself.
        uint32 WantedCarrier(const FNetRecords& Records, const FNetRecord& Record)
        {
            return Record.Decider != Record.Entity ? Records.SlotOf(Record.Decider) : FNetRecords::None;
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
            FNetRecord& Record = Records.Slots[Slot];
            Unfile(Records, Record);
            for (const uint32 Left : Record.Carried)
            {
                Records.Slots[Left].Carrier = FNetRecords::None;
                Touch(Records, Left);
            }
            SetListed(Records.AlwaysRelevant, Record.bListedRelevant, Slot, false);
            SetListed(Records.Owned, Record.bListedOwned, Slot, false);
            if (const uint32* Anchor = Records.OwnerToRecord.Find(Record.OwnerConn); Anchor != nullptr && *Anchor == Slot)
            {
                Records.OwnerToRecord.Remove(Record.OwnerConn);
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

    bool CanSee(const ECS::FRegistry& Registry, const FNetRecord& Record, uint32 Connection, uint32 Layers)
    {
        if (Record.OwnerConn != Connection && (Record.Layers & Layers) == 0)
        {
            return false;
        }
        if (!(Record.Flags & NETREC_Restricted))
        {
            return true;
        }
        if (Record.OwnerConn != Connection && Registry.Get<ECS::Read<SNetworkComponent>>(Record.Decider).bOnlyForOwner)
        {
            return false;
        }
        const FNetHiddenFrom* Hidden = Registry.TryGet<ECS::Read<FNetHiddenFrom>>(Record.Decider);
        return Hidden == nullptr || !Hidden->Connections.Contains(Connection);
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

    void ForgetClient(ECS::FRegistry& Registry, uint32 Connection)
    {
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

    void ForgetRemoved(ECS::FRegistry& Registry, FNetRecords& Records)
    {
        const ECS::FSparseSet& Nets = TrackedPool<SNetworkComponent>(Registry);
        const ECS::FSparseSet* const Read[] = { &TrackedPool<STransformComponent>(Registry), &TrackedPool<SSocketAttachmentComponent>(Registry),
            &TrackedPool<SCharacterControllerComponent>(Registry), &TrackedPool<SCharacterMovementComponent>(Registry) };
        const uint32 Since = Records.Removals.Advance();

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

    void UpdateRecords(ECS::FRegistry& Registry, const SDefaultWorldSettings& Settings, FNetRecords& Records)
    {
        LUMINA_PROFILE_SCOPE();
        ForgetRemoved(Registry, Records);
        ++Records.Tick;

        if (Records.Grid.Fit(Settings))
        {
            for (uint32 Slot = 0; Slot < static_cast<uint32>(Records.Slots.Num()); ++Slot)
            {
                Records.Slots[Slot].Cell = -1;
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
            Record.Guid      = Net.NetGUID.Value;
            Record.OwnerConn = Net.OwningConnectionId;

            Record.Decider   = Net.bInherited ? DeciderOf(Registry, Entity) : Entity;

            const SNetworkComponent& Decides = Net.bInherited ? NetStorage.Read(Record.Decider) : Net;
            Record.Layers = Decides.VisibilityLayers;

            uint8 Flags = NETREC_None;
            if (Decides.bAlwaysRelevant)                   { Flags |= NETREC_AlwaysRelevant; }
            if (Decides.bOnlyForOwner || Record.Layers == 0 || Hiding.Contains(Record.Decider)) { Flags |= NETREC_Restricted; }
            if (Net.NetGUID.Value >= NetGUID_DynamicStart) { Flags |= NETREC_Dynamic; }

            const uint32 Carrier = WantedCarrier(Records, Record);
            Record.bRidesParent  = false;

            FTransform World;
            FVector3 Pos(0.0f);
            FQuat    Rot   = FQuat::Identity();
            FVector3 Scale = FVector3(1.0f);
            if (!TransformStorage.Contains(Entity))
            {
                // With no place in the world nobody is far from it, so everyone gets it.
                Flags |= NETREC_AlwaysRelevant;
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
            if (Flags & NETREC_Movement)
            {
                const bool bFirst = !(Record.Flags & NETREC_Movement);
                if (bFirst || NetQuantize::FQuantizedVector::FromVector(Pos) != NetQuantize::FQuantizedVector::FromVector(Record.Pos) || QRot != Record.Rot
                    || Pitch != Record.Pitch || MoveState != Record.MoveState)
                {
                    Record.Seq.Pose = Records.Tick;
                }
                if (bFirst || QScale != Record.Scale)
                {
                    Record.Seq.Scale = Records.Tick;
                }
            }
            Record.Flags     = Flags;
            Record.Pitch     = Pitch;
            Record.MoveState = MoveState;
            Record.Pos       = Pos;
            Record.WorldPos  = World.GetLocation();
            Record.Rot       = QRot;
            Record.Scale     = QScale;

            const bool bCarried   = Carrier != FNetRecords::None;
            const bool bSamePlace = Carrier == Record.Carrier && (bCarried || Records.Grid.CellAt(Record.WorldPos) == Record.Cell);
            if (bSamePlace && !bCarried)
            {
                Records.Grid.Cells[Record.Cell][Record.Row] = { Record.WorldPos, Slot, Record.Guid, Flags };
            }
            if (!bSamePlace || Record.bListedOwned != (Record.OwnerConn != 0) || Record.bListedRelevant != (!bCarried && (Flags & NETREC_AlwaysRelevant) != 0))
            {
                Records.Refile[Thread].Add(Slot);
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

        for (TVector<uint32>& Moved : Records.Refile)
        {
            for (const uint32 Slot : Moved)
            {
                FNetRecord& Record = Records.Slots[Slot];
                Unfile(Records, Record);
                Record.Carrier = WantedCarrier(Records, Record);
                if (Record.Carrier != FNetRecords::None)
                {
                    TVector<uint32>& Carried = Records.Slots[Record.Carrier].Carried;
                    Record.Row = Carried.Num();
                    Carried.Add(Slot);
                }
                else
                {
                    Record.Cell = Records.Grid.CellAt(Record.WorldPos);
                    TVector<FNetGrid::FEntry>& Cell = Records.Grid.Cells[Record.Cell];
                    Record.Row = Cell.Num();
                    Cell.Add({ Record.WorldPos, Slot, Record.Guid, Record.Flags });
                }
                SetListed(Records.Owned, Record.bListedOwned, Slot, Record.OwnerConn != 0);
                SetListed(Records.AlwaysRelevant, Record.bListedRelevant, Slot, Record.Carrier == FNetRecords::None && (Record.Flags & NETREC_AlwaysRelevant) != 0);
            }
            Moved.Reset();
        }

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
        LUMINA_PROFILE_VALUE("Net/ExtractRecords", Records.Num());
    }

    float TierPeriod(ENetLODTier Tier, const SDefaultWorldSettings& Settings)
    {
        const float Rate = Tier == ENetLODTier::Mid ? Settings.TierMidRate : Tier == ENetLODTier::Far ? Settings.TierFarRate : 0.0f;
        return Rate > 0.0f ? 1.0f / Rate : 0.0f;
    }

    bool IsTransformDue(const FRelevantEntry& Entry, const FNetChangeSeq& Current, bool bForceBaseline,
        const SDefaultWorldSettings& Settings, bool& bOutScale)
    {
        constexpr float kRestSeconds = 0.1f;

        const bool bScaleChanged = Current.Scale != Entry.SentSeq.Scale;
        // A closer tier is sent more precisely, so what the client holds from further out is no longer good enough.
        const bool bSharper      = Entry.Tier < Entry.SentTier;
        const bool bChanged      = bScaleChanged || bSharper || Current.Pose != Entry.SentSeq.Pose;
        const bool bBaseline     = bForceBaseline || Entry.bNeedsBaseline;

        // Near sends every changed tick, Mid and Far throttle to tier rate, and a baseline bypasses.
        const float Period  = TierPeriod(Entry.Tier, Settings);
        const bool bCadence = (Period <= 0.0f) || (Entry.TimeSinceSent >= Period);

        // One repeat once it stops, or a client that carries movement on past the newest pose would leave it there.
        const bool bStopped = !bChanged && !Entry.bToldAtRest && Entry.TimeSinceSent >= Math::Max(Period, kRestSeconds);

        bOutScale = bScaleChanged || bBaseline;
        return bBaseline || bStopped || (bChanged && bCadence);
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
