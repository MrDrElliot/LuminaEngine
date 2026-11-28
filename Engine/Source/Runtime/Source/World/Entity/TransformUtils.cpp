#include "RuntimePCH.h"
#include "TransformUtils.h"
#include "World/ECS/Registry.h"
#include "Components/CharacterComponent.h"
#include "Components/EntityTags.h"
#include "Components/PhysicsComponent.h"
#include "Components/TransformComponent.h"
#include "Components/TransformInterpolationComponent.h"
#include "Systems/SystemAccess.h"
#include "Networking/INetworkRuntime.h"
#include "Core/Threading/Sync.h"
#include "Memory/SmartPtr.h"
#include "TaskSystem/TaskSystem.h"
#include "World/World.h"
#include <atomic>

namespace Lumina::ECS::Utils
{
    void ReparentEntity(ECS::FRegistry& Registry, ECS::FEntity Child, ECS::FEntity Parent, bool bPreserveWorld)
    {
        if (Child == Parent)
        {
            LOG_ERROR("Cannot parent an entity to itself!");
            return;
        }

        if (Child == ECS::NullEntity)
        {
            LOG_ERROR("Cannot parent a null entity!");
            return;
        }

        if (Parent != ECS::NullEntity && Registry.GetHierarchy().IsDescendantOf(Parent, Child))
        {
            LOG_ERROR("Cannot create circular hierarchy - parent is a descendant of child!");
            return;
        }

        if (Registry.GetHierarchy().GetParent(Child) == Parent)
        {
            return;
        }

        FTransform NewLocalTransform;
        if (bPreserveWorld)
        {
            const FTransform ChildWorld = ComputeWorldTransform(Registry, Child);
            NewLocalTransform = Parent != ECS::NullEntity
                ? ChildWorld.GetRelativeTo(ECS::Utils::ComputeWorldTransform(Registry, Parent))
                : ChildWorld;
        }

        if (Registry.GetHierarchy().GetParent(Child) != ECS::NullEntity)
        {
            Registry.DetachFromParent(Child);
        }

        if (Parent != ECS::NullEntity)
        {
            Registry.AttachChild(Child, Parent);
        }

        if (Parent != ECS::NullEntity && Registry.HasAny<SDisabledTag>(Parent))
        {
            if (!Registry.HasAny<SDisabledTag>(Child))
            {
                Registry.Emplace<SDisabledTag>(Child);
            }
        }

        if (bPreserveWorld)
        {
            SetEntityLocalTransformIfChanged(Registry, Child, NewLocalTransform);
        }

        // An attachment change may have to reach clients, which is the netcode's business.
        if (INetworkRuntime* NetRuntime = GetNetworkRuntime())
        {
            if (CWorld** WorldPtr = Registry.Ctx().Find<CWorld*>())
            {
                NetRuntime->OnEntityAttachmentChanged(*WorldPtr, Child);
            }
        }
    }

    void DetachImmediateChildren(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        Registry.GetHierarchy().ForEachChild(Entity, [&](ECS::FEntity Child)
        {
            ReparentEntity(Registry, Child, ECS::NullEntity);
        });
    }

    struct CACHE_ALIGN FTransformPropagationState
    {
        // Stamps newer than this tick have not been carried down the hierarchy yet.
        std::atomic<uint32> PropagatedTick{ 0 };

        // Rows from before this state existed may carry any tick, so the first pass visits every row rather than the changed ones.
        std::atomic<bool> bPropagateAll{ true };

        FMutex Guard;

        // Preorder slots of the changed hierarchical rows, one list per worker, then the subtree ranges that cover them.
        TVector<TVector<uint32>>      HierBySlot;
        TVector<uint32>               HierScratch;
        TVector<uint32>               RangeStarts;
        TVector<uint8>                SlotMarks;
        TVector<SGlobalTransformComponent*> SlotTransforms;

        FTransformPropagationState()
        {
            HierBySlot.SetNum(Jobs::IsRuntimeRunning() ? Jobs::GetNumThreadSlots() : 1);
        }
    };

    namespace
    {
        // A changed root row copies its local into its global, so a busy pass splits finer than a count-only scan.
        constexpr uint32 kPropagateStoreChunk = 2048;

        // Below this many changed rows a pass stays on the calling thread, since waiting on busy workers costs more than the copies.
        constexpr uint32 kPropagateSerialRows = 1024;

        // A new parent moves the child in world space while its local stays put.
        void OnHierarchyChanged(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            Registry.MarkChangedRaw(ECS::GetComponentTypeID<STransformComponent>(), Entity);
        }

        const FTransformPropagationState* FindPropagationState(const ECS::FRegistry& Registry)
        {
            const TUniquePtr<FTransformPropagationState>* Holder = Registry.Ctx().Find<TUniquePtr<FTransformPropagationState>>();
            return Holder != nullptr ? Holder->get() : nullptr;
        }

        FTransformPropagationState* EnsurePropagationState(ECS::FRegistry& Registry)
        {
            if (TUniquePtr<FTransformPropagationState>* Holder = Registry.Ctx().Find<TUniquePtr<FTransformPropagationState>>())
            {
                return Holder->get();
            }

            FTransformPropagationState& State = *Registry.Ctx().Emplace<TUniquePtr<FTransformPropagationState>>(MakeUnique<FTransformPropagationState>());
            State.PropagatedTick.store(ECS::FSparseSet::AdvanceChangeTick(), std::memory_order_release);
            Registry.OnHierarchyChanged().Connect<&OnHierarchyChanged>();
            return &State;
        }
    }

    bool HasUnpropagatedTransforms(const ECS::FRegistry& Registry)
    {
        const FTransformPropagationState* State = FindPropagationState(Registry);
        const ECS::FSparseSet* Pool = Registry.FindStorage(ECS::GetComponentTypeID<STransformComponent>());
        if (Pool == nullptr || Pool->IsEmpty())
        {
            return false;
        }
        return State == nullptr || State->bPropagateAll.load(std::memory_order_acquire) || Pool->HasAnyChangeSince(State->PropagatedTick.load(std::memory_order_acquire));
    }

    FTransform ComputeWorldTransform(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const auto XFormStorage = Registry.FindStorage<STransformComponent>();
        if (!XFormStorage || !XFormStorage.Contains(Entity))
        {
            return FTransform();
        }
        const ECS::FSparseSet& Pool = *XFormStorage.GetSet();
        const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();

        // A root's world is its local, which is current even between propagations.
        const ECS::FEntity RootParent = Hierarchy.GetParent(Entity);
        if (RootParent == ECS::NullEntity || !Registry.IsValid(RootParent) || !XFormStorage.Contains(RootParent))
        {
            return XFormStorage.Read(Entity).LocalTransform;
        }

        // With no propagation yet, no parented world transform was ever written, so the whole chain is composed.
        const FTransformPropagationState* State = FindPropagationState(Registry);
        const uint32 Propagated = State != nullptr ? State->PropagatedTick.load(std::memory_order_acquire) : 0u;
        const bool bNothingPropagated = State == nullptr || State->bPropagateAll.load(std::memory_order_acquire);
        const auto IsStale = [&](ECS::FEntity Link) { return bNothingPropagated || Pool.HasChangedSince(Link, Propagated); };

        // Everything above the highest ancestor stamped since the last propagation still has a current world, so the walk stops being needed there.
        TInlineVector<ECS::FEntity, 64> Chain;
        int32 TopmostStale = -1;

        ECS::FEntity Current = Entity;
        while (Current != ECS::NullEntity)
        {
            if (IsStale(Current))
            {
                TopmostStale = Chain.Num();
            }
            Chain.Add(Current);

            const ECS::FEntity Parent = Hierarchy.GetParent(Current);
            if (Parent == ECS::NullEntity || !Registry.IsValid(Parent) || !XFormStorage.Contains(Parent))
            {
                break;
            }
            Current = Parent;
        }

        const auto Globals = Registry.FindStorage<SGlobalTransformComponent>();
        if (TopmostStale < 0)
        {
            if (const SGlobalTransformComponent* Global = Globals ? Globals.TryRead(Entity) : nullptr)
            {
                return Global->Transform;
            }
            TopmostStale = Chain.Num() - 1;
        }

        FTransform World = XFormStorage.Read(Chain[TopmostStale]).LocalTransform;
        if (TopmostStale + 1 < Chain.Num())
        {
            if (const SGlobalTransformComponent* Above = Globals ? Globals.TryRead(Chain[TopmostStale + 1]) : nullptr)
            {
                World = Above->Transform * World;
            }
        }
        for (int32 i = TopmostStale - 1; i >= 0; --i)
        {
            World = World * XFormStorage.Read(Chain[i]).LocalTransform;
        }
        return World;
    }

    namespace
    {
        void PropagateChangedSince(ECS::FRegistry& Registry, FTransformPropagationState& State, uint32 Since, uint32 Now, bool bAll)
        {
            auto TransformStorage = Registry.GetStorage<STransformComponent>();
            ECS::FSparseSet& Pool = *TransformStorage.GetSet();
            auto GlobalStorage = Registry.GetStorage<SGlobalTransformComponent>();
            ECS::FSparseSet& GlobalPool = *GlobalStorage.GetSet();

            // Both pools fill together through Requires, so the global row usually sits at the local row's index and the sparse probe is skipped.
            const auto GlobalRowOf = [&](ECS::FEntity Entity, uint32 LocalRow) -> uint32
            {
                return LocalRow < (uint32)GlobalPool.GetDenseSize() && GlobalPool.GetDenseData()[LocalRow] == Entity ? LocalRow : GlobalPool.FindLiveDense(Entity);
            };

            // Like Bevy's set_if_neq, a world transform that comes out the same leaves its row unstamped, so readers of Changed skip it.
            std::atomic<bool> bAnyStamped{ false };
            const auto StoreGlobal = [&](uint32 GlobalRow, const FTransform& World) -> bool
            {
                FTransform& Stored = GlobalStorage.GetAtDense(GlobalRow).Transform;
                if (World == Stored)
                {
                    return false;
                }
                Stored = World;
                GlobalPool.SetChangeTickAt(GlobalRow, Now);
                return true;
            };
            // Read before written, so the flag is stored once and the workers do not pass its cache line between them.
            const auto NoteJobStamped = [&](bool bStamped)
            {
                if (bStamped && !bAnyStamped.load(std::memory_order_relaxed))
                {
                    bAnyStamped.store(true, std::memory_order_relaxed);
                }
            };
            const auto NoteStamps = [&]
            {
                if (bAnyStamped.load(std::memory_order_relaxed))
                {
                    GlobalPool.NoteStampTick(Now);
                }
            };

            const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
            const bool bAnyHierarchy = Hierarchy.NumLinked() != 0;
            if (bAnyHierarchy)
            {
                Hierarchy.EnsureOrder();
            }

            for (TVector<uint32>& Slot : State.HierBySlot)
            {
                Slot.Reset();
            }

            // Bevy's mark step. A changed root's world is its local, so it is stored here and only hierarchy rows seed a subtree.
            const uint32 NumRows = Pool.GetDenseSize();
            auto ScanChunk = [&](const Jobs::FRange& Chunk)
            {
                uint32 Worker = Jobs::GetThreadSlot();
                if (Worker >= static_cast<uint32>(State.HierBySlot.Num())) { Worker = 0; }
                TVector<uint32>& WorkerSlots = State.HierBySlot[Worker];

                bool bStamped = false;
                const auto Visit = [&](ECS::FEntity Entity, uint32 Row)
                {
                    const uint32 OrderSlot = bAnyHierarchy ? Hierarchy.GetSlotOfLive(Entity) : ECS::FHierarchy::NoSlot;
                    if (OrderSlot != ECS::FHierarchy::NoSlot)
                    {
                        WorkerSlots.Add(OrderSlot);
                        return;
                    }
                    if (const uint32 GlobalRow = GlobalRowOf(Entity, Row); GlobalRow != ECS::FSparseSet::InvalidDenseIndex)
                    {
                        bStamped |= StoreGlobal(GlobalRow, TransformStorage.GetAtDense(Row).LocalTransform);
                    }
                };
                if (!bAll)
                {
                    Pool.ForEachChangedSince(Since, Visit, Chunk.Start, Chunk.End);
                }
                else
                {
                    const ECS::FEntity* Rows = Pool.GetDenseData();
                    for (uint32 Row = Chunk.Start; Row < Chunk.End; ++Row)
                    {
                        if (!Rows[Row].IsTombstone())
                        {
                            Visit(Rows[Row], Row);
                        }
                    }
                }
                NoteJobStamped(bStamped);
            };

            LUMINA_PROFILE_VALUE("Transform/Rows", NumRows);
            if (bAll ? NumRows > kPropagateSerialRows : Pool.HasMoreChangesSince(Since, kPropagateSerialRows))
            {
                LUMINA_PROFILE_SECTION("ScanChanged");
                Jobs::ParallelFor(NumRows, ScanChunk, kPropagateStoreChunk);
            }
            else
            {
                ScanChunk(Jobs::FRange{ 0, NumRows, 0 });
            }

            TVector<uint32>& DirtySlots = State.HierScratch;
            DirtySlots.Reset();
            {
                size_t Total = 0;
                for (const TVector<uint32>& Slot : State.HierBySlot)
                {
                    Total += Slot.Num();
                }

                DirtySlots.Reserve(IntCastChecked<int32>(Total));
                for (const TVector<uint32>& Slot : State.HierBySlot)
                {
                    DirtySlots.Append(Slot);
                }
            }

            if (DirtySlots.IsEmpty())
            {
                NoteStamps();
                return;
            }

            const TVector<ECS::FEntity>& Order = Hierarchy.GetOrder();
            const TVector<uint32>& SubtreeSizes = Hierarchy.GetSubtreeSizes();
            const TVector<uint32>& ParentSlots  = Hierarchy.GetParentSlots();

            // Ascending slots make a changed descendant of a changed ancestor fall inside the ancestor's range.
            TVector<uint32>& RangeStarts = State.RangeStarts;
            RangeStarts.Reset();
            uint32 RangeTotal = 0;

            constexpr size_t SortedDirtyRatio = 16;
            if (DirtySlots.Num() * SortedDirtyRatio < static_cast<size_t>(Order.Num()))
            {
                Algo::Sort(DirtySlots);

                uint32 CoveredEnd = 0;
                for (const uint32 Slot : DirtySlots)
                {
                    if (Slot < CoveredEnd)
                    {
                        continue;
                    }
                    RangeStarts.Add(Slot);
                    CoveredEnd = Slot + SubtreeSizes[Slot];
                    RangeTotal += SubtreeSizes[Slot];
                }
            }
            else
            {
                // Most of the tree changed, so one pass over a mark per slot beats sorting the slots.
                TVector<uint8>& Marks = State.SlotMarks;
                Marks.Init(0, Order.Num());
                for (const uint32 Slot : DirtySlots)
                {
                    Marks[Slot] = 1;
                }

                const uint32 NumSlots = (uint32)Order.Num();
                for (uint32 Slot = 0; Slot < NumSlots;)
                {
                    if (Marks[Slot] == 0)
                    {
                        ++Slot;
                        continue;
                    }
                    RangeStarts.Add(Slot);
                    RangeTotal += SubtreeSizes[Slot];
                    Slot += SubtreeSizes[Slot];
                }
            }

            TVector<SGlobalTransformComponent*>& SlotTransforms = State.SlotTransforms;
            if (SlotTransforms.Num() < Order.Num())
            {
                SlotTransforms.SetNum(Order.Num());
            }

            auto PropagateRange = [&](uint32 RangeIndex)
            {
                const uint32 Begin = RangeStarts[RangeIndex];
                const uint32 End   = Begin + SubtreeSizes[Begin];

                // Every parent inside the range was written earlier in this walk, so only the head looks outside it.
                const uint32 HeadParent = ParentSlots[Begin];
                const SGlobalTransformComponent* HeadParentGlobal = HeadParent != ECS::FHierarchy::NoSlot ? GlobalStorage.TryRead(Order[HeadParent]) : nullptr;

                bool bStamped = false;
                for (uint32 Slot = Begin; Slot < End; ++Slot)
                {
                    const ECS::FEntity Entity = Order[Slot];
                    const uint32 Row = Pool.FindLiveDense(Entity);
                    const uint32 GlobalRow = Row != ECS::FSparseSet::InvalidDenseIndex ? GlobalRowOf(Entity, Row) : ECS::FSparseSet::InvalidDenseIndex;
                    SlotTransforms[Slot] = GlobalRow != ECS::FSparseSet::InvalidDenseIndex ? &GlobalStorage.GetAtDense(GlobalRow) : nullptr;
                    if (SlotTransforms[Slot] == nullptr)
                    {
                        continue;
                    }

                    const SGlobalTransformComponent* Parent = Slot == Begin ? HeadParentGlobal : SlotTransforms[ParentSlots[Slot]];
                    const FTransform& Local = TransformStorage.GetAtDense(Row).LocalTransform;
                    bStamped |= StoreGlobal(GlobalRow, Parent != nullptr ? Parent->Transform * Local : Local);
                }
                NoteJobStamped(bStamped);
            };

            LUMINA_PROFILE_VALUE("Transform/Ranges", RangeStarts.Num());
            LUMINA_PROFILE_VALUE("Transform/RangeEntities", RangeTotal);
            if (RangeTotal > 1000 && RangeStarts.Num() > 1)
            {
                LUMINA_PROFILE_SECTION("PropagateRanges");
                Jobs::ParallelFor((uint32)RangeStarts.Num(), [&](uint32 RangeIndex) { PropagateRange(RangeIndex); });
            }
            else
            {
                for (uint32 RangeIndex = 0; RangeIndex < (uint32)RangeStarts.Num(); ++RangeIndex)
                {
                    PropagateRange(RangeIndex);
                }
            }
            NoteStamps();
        }
    }

    void PropagateTransforms(ECS::FRegistry& Registry)
    {
        LUMINA_PROFILE_SCOPE();

        ValidateSystemAccess(static_cast<uint32>(ECS::GetComponentTypeID<SGlobalTransformComponent>()), true, "Write<SGlobalTransformComponent>");

        FTransformPropagationState& State = *EnsurePropagationState(Registry);
        FScopeLock Lock(State.Guard);

        auto TransformStorage = Registry.GetStorage<STransformComponent>();
        ECS::FSparseSet& Pool = *TransformStorage.GetSet();
        const uint32 Since = State.PropagatedTick.load(std::memory_order_relaxed);
        const bool bAll = State.bPropagateAll.load(std::memory_order_relaxed);
        if (!bAll && !Pool.HasAnyChangeSince(Since))
        {
            return;
        }

        // Every write before this call stamped at most Now, and the world transforms written below stamp Now, so the next pass sees neither again.
        const uint32 Now = ECS::FSparseSet::AdvanceChangeTick();
        PropagateChangedSince(Registry, State, Since, Now, bAll);
        State.PropagatedTick.store(Now, std::memory_order_release);
        State.bPropagateAll.store(false, std::memory_order_release);
    }

    FTransform WorldToLocal(const ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& World)
    {
        const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Entity);
        return Parent != ECS::NullEntity && Registry.HasAll<STransformComponent>(Parent) ? World.GetRelativeTo(ComputeWorldTransform(Registry, Parent)) : World;
    }

    void SetEntityWorldTransform(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& WorldTransform)
    {
        SetEntityLocalTransformIfChanged(Registry, Entity, WorldToLocal(Registry, Entity, WorldTransform));
    }

    bool SetEntityLocalTransformIfChanged(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& LocalTransform)
    {
        ValidateSystemAccess(static_cast<uint32>(ECS::GetComponentTypeID<STransformComponent>()), true, "Write<STransformComponent>");

        // Read first, so gameplay re-asserting a pose every frame never stamps the entity and its subtree as moved.
        const STransformComponent* Current = Registry.TryGet<ECS::Read<STransformComponent>>(Entity);
        if (Current == nullptr || Current->LocalTransform == LocalTransform)
        {
            return false;
        }
        Registry.Get<STransformComponent>(Entity).SetLocalTransform(LocalTransform);
        return true;
    }

    namespace
    {
        // Bodies and characters are already eased by physics between its own steps.
        template<typename TFunc>
        void ForEachInterpolated(ECS::FRegistry& Registry, TFunc&& Func)
        {
            Registry.View<ECS::Write<STransformInterpolationComponent>, ECS::Read<STransformComponent>, ECS::Without<SRigidBodyComponent>, ECS::Without<SCharacterPhysicsComponent>>()
                .ForEach([&](ECS::FEntity Entity, ECS::TMut<STransformInterpolationComponent> Interpolation, const STransformComponent& Transform)
            {
                Func(Entity, Interpolation.GetMut(), Transform);
            });
        }
    }

    void RestoreInterpolatedTransforms(ECS::FRegistry& Registry)
    {
        const ECS::FSparseSet* Pool = Registry.FindStorage(ECS::GetComponentTypeID<STransformComponent>());
        ForEachInterpolated(Registry, [&](ECS::FEntity Entity, STransformInterpolationComponent& Interpolation, const STransformComponent&)
        {
            // A write since the last ease is a teleport, which stays put and restarts the easing from where it landed.
            if (Interpolation.bPrimed && Pool->HasChangedSince(Entity, Interpolation.EasedTick))
            {
                Interpolation.bPrimed = false;
            }
            else if (Interpolation.bPrimed)
            {
                SetEntityLocalTransformIfChanged(Registry, Entity, Interpolation.Current);
            }
        });
    }

    void RecordInterpolatedTransforms(ECS::FRegistry& Registry)
    {
        ForEachInterpolated(Registry, [](ECS::FEntity, STransformInterpolationComponent& Interpolation, const STransformComponent& Transform)
        {
            Interpolation.Previous = Interpolation.bPrimed ? Interpolation.Current : Transform.LocalTransform;
            Interpolation.Current  = Transform.LocalTransform;
            Interpolation.bPrimed  = true;
        });
    }

    void EaseInterpolatedTransforms(ECS::FRegistry& Registry, float Alpha)
    {
        ForEachInterpolated(Registry, [&](ECS::FEntity Entity, STransformInterpolationComponent& Interpolation, const STransformComponent&)
        {
            if (!Interpolation.bPrimed)
            {
                return;
            }
            SetEntityLocalTransformIfChanged(Registry, Entity, FTransform::Blend(Interpolation.Previous, Interpolation.Current, Alpha));
            Interpolation.EasedTick = ECS::FSparseSet::GetChangeTick();
        });
    }
}
