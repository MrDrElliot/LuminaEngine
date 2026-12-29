#include "RuntimePCH.h"
#include "TransformUtils.h"
#include "World/ECS/Registry.h"
#include "Components/CharacterComponent.h"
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

        if (bPreserveWorld)
        {
            SetEntityLocalTransformIfChanged(Registry, Child, NewLocalTransform);
        }

        // An attachment change may have to reach clients, which is the netcode's business.
        if (CWorld** WorldPtr = Registry.Ctx().Find<CWorld*>())
        {
            GetNetworkRuntime().OnEntityAttachmentChanged(*WorldPtr, Child);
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

        // The last pass that found each preorder slot's own local changed, and the same for each block of slots. Numbered so no pass has to clear them.
        TVector<uint8> MovedSlots;
        TVector<uint8> MovedBlocks;
        uint8          Pass = 0;
    };

    namespace
    {
        // A changed root row copies its local into its global, so a busy pass splits finer than a count-only scan.
        constexpr uint32 kPropagateStoreChunk = 2048;

        // Below this many changed rows a pass stays on the calling thread, since waiting on busy workers costs more than the copies.
        constexpr uint32 kPropagateSerialRows = 1024;

        // Preorder slots one job carries down the tree.
        constexpr uint32 kPropagateBlockSlots = 1024;

        // The first slot at or after Slot that this pass marked, or End.
        uint32 NextMovedSlot(const uint8* Moved, uint8 Pass, uint32 Slot, uint32 End)
        {
            const __m256i Marked = _mm256_set1_epi8(static_cast<char>(Pass));
            for (; Slot + sizeof(__m256i) <= End; Slot += sizeof(__m256i))
            {
                const __m256i Marks = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(Moved + Slot));
                if (const uint32 Hits = static_cast<uint32>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(Marks, Marked))))
                {
                    return Slot + static_cast<uint32>(std::countr_zero(Hits));
                }
            }
            while (Slot < End && Moved[Slot] != Pass)
            {
                ++Slot;
            }
            return Slot;
        }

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
            return XFormStorage.Read(Entity).Transform;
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

        FTransform World = XFormStorage.Read(Chain[TopmostStale]).Transform;
        if (TopmostStale + 1 < Chain.Num())
        {
            if (const SGlobalTransformComponent* Above = Globals ? Globals.TryRead(Chain[TopmostStale + 1]) : nullptr)
            {
                World = Above->Transform * World;
            }
        }
        for (int32 i = TopmostStale - 1; i >= 0; --i)
        {
            World = World * XFormStorage.Read(Chain[i]).Transform;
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

            const TVector<ECS::FEntity>& Order = Hierarchy.GetOrder();
            const TVector<uint32>& SubtreeSizes = Hierarchy.GetSubtreeSizes();
            const TVector<uint32>& ParentSlots  = Hierarchy.GetParentSlots();
            const uint32 NumSlots = bAnyHierarchy ? (uint32)Order.Num() : 0u;
            const uint32 NumBlocks = (NumSlots + kPropagateBlockSlots - 1) / kPropagateBlockSlots;
            State.MovedSlots.SetNum(NumSlots);
            State.MovedBlocks.SetNum(NumBlocks);
            if (++State.Pass == 0)
            {
                State.MovedSlots.Init(0, NumSlots);
                State.MovedBlocks.Init(0, NumBlocks);
                State.Pass = 1;
            }
            const uint8 Pass = State.Pass;
            uint8* Moved = State.MovedSlots.GetData();
            uint8* MovedBlocks = State.MovedBlocks.GetData();

            // Entities under the changed ones, counting a nested change once per changed ancestor.
            std::atomic<uint64> NumReached{ 0 };

            // Bevy's mark step. A changed root's world is its local, so it is stored here and only hierarchy rows seed a subtree.
            const uint32 NumRows = Pool.GetDenseSize();
            auto ScanChunk = [&](const Jobs::FRange& Chunk)
            {
                uint64 Reached = 0;
                bool bStamped = false;
                const auto Visit = [&](ECS::FEntity Entity, uint32 Row)
                {
                    const uint32 OrderSlot = bAnyHierarchy ? Hierarchy.GetSlotOfLive(Entity) : ECS::FHierarchy::NoSlot;
                    if (OrderSlot != ECS::FHierarchy::NoSlot)
                    {
                        Moved[OrderSlot] = Pass;
                        Reached += SubtreeSizes[OrderSlot];
                        std::atomic_ref<uint8> BlockMoved(MovedBlocks[OrderSlot / kPropagateBlockSlots]);
                        if (BlockMoved.load(std::memory_order_relaxed) != Pass)
                        {
                            BlockMoved.store(Pass, std::memory_order_relaxed);
                        }
                        return;
                    }
                    if (const uint32 GlobalRow = GlobalRowOf(Entity, Row); GlobalRow != ECS::FSparseSet::InvalidDenseIndex)
                    {
                        bStamped |= StoreGlobal(GlobalRow, TransformStorage.GetAtDense(Row).Transform);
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
                if (Reached != 0)
                {
                    NumReached.fetch_add(Reached, std::memory_order_relaxed);
                }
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

            const uint64 Reached = NumReached.load(std::memory_order_relaxed);
            if (Reached == 0)
            {
                NoteStamps();
                return;
            }

            struct FRows
            {
                uint32 Local;
                uint32 Global;

                NODISCARD bool IsValid() const { return Global != ECS::FSparseSet::InvalidDenseIndex; }
            };
            const auto RowsOf = [&](uint32 Slot) -> FRows
            {
                const uint32 Row = Pool.FindLiveDense(Order[Slot]);
                return { Row, Row != ECS::FSparseSet::InvalidDenseIndex ? GlobalRowOf(Order[Slot], Row) : ECS::FSparseSet::InvalidDenseIndex };
            };
            const auto Compose = [&](const FTransform* Parent, uint32 LocalRow) -> FTransform
            {
                const FTransform& Local = TransformStorage.GetAtDense(LocalRow).Transform;
                return Parent != nullptr ? *Parent * Local : Local;
            };
            // Only for a parent nothing moved, whose world this pass leaves alone while other blocks read it.
            const auto SettledWorldOf = [&](uint32 Slot) -> const FTransform*
            {
                const SGlobalTransformComponent* Global = Slot != ECS::FHierarchy::NoSlot ? GlobalStorage.TryRead(Order[Slot]) : nullptr;
                return Global != nullptr ? &Global->Transform : nullptr;
            };

            // In preorder a parent outside the block is always an ancestor of the block's first slot, so each block works those out itself and waits on no other.
            auto PropagateBlock = [&](uint32 Block)
            {
                const uint32 Begin = Block * kPropagateBlockSlots;
                const uint32 End   = Math::Min(Begin + kPropagateBlockSlots, NumSlots);

                uint32 Topmost = ECS::FHierarchy::NoSlot;
                for (uint32 Up = ParentSlots[Begin]; Up != ECS::FHierarchy::NoSlot; Up = ParentSlots[Up])
                {
                    Topmost = Moved[Up] == Pass ? Up : Topmost;
                }
                if (Topmost == ECS::FHierarchy::NoSlot && MovedBlocks[Block] != Pass)
                {
                    return;
                }

                struct FAncestor
                {
                    uint32     Slot;
                    bool       bHasWorld;
                    FTransform World;
                };
                TInlineVector<FAncestor, 16> Above;
                uint32 ReachedEnd = Begin;
                if (Topmost != ECS::FHierarchy::NoSlot)
                {
                    ReachedEnd = Topmost + SubtreeSizes[Topmost];
                    for (uint32 Up = Begin; Up != Topmost;)
                    {
                        Up = ParentSlots[Up];
                        Above.Add(FAncestor{ Up, false, FTransform() });
                    }

                    const FTransform* Parent = SettledWorldOf(ParentSlots[Topmost]);
                    for (int32 i = Above.Num(); i-- > 0;)
                    {
                        const FRows Rows = RowsOf(Above[i].Slot);
                        Above[i].bHasWorld = Rows.IsValid();
                        if (Rows.IsValid())
                        {
                            Above[i].World = Compose(Parent, Rows.Local);
                        }
                        Parent = Rows.IsValid() ? &Above[i].World : nullptr;
                    }
                }
                const auto WorldAbove = [&](uint32 Slot) -> const FTransform*
                {
                    int32 i = 0;
                    while (Above[i].Slot != Slot)
                    {
                        ++i;
                    }
                    return Above[i].bHasWorld ? &Above[i].World : nullptr;
                };

                const FTransform* Worlds[kPropagateBlockSlots];
                uint32 SettledSlot = ECS::FHierarchy::NoSlot;
                const FTransform* SettledWorld = nullptr;
                bool bStamped = false;
                for (uint32 Slot = Begin; Slot < End; ++Slot)
                {
                    const FTransform* Parent = nullptr;
                    if (Slot >= ReachedEnd)
                    {
                        Slot = NextMovedSlot(Moved, Pass, Slot, End);
                        if (Slot == End)
                        {
                            break;
                        }
                        ReachedEnd = Slot + SubtreeSizes[Slot];

                        // Siblings under a parent that held still share one lookup.
                        if (ParentSlots[Slot] != SettledSlot)
                        {
                            SettledSlot  = ParentSlots[Slot];
                            SettledWorld = SettledWorldOf(SettledSlot);
                        }
                        Parent = SettledWorld;
                    }
                    else
                    {
                        const uint32 ParentSlot = ParentSlots[Slot];
                        Parent = ParentSlot >= Begin ? Worlds[ParentSlot - Begin] : WorldAbove(ParentSlot);
                    }

                    const FRows Rows = RowsOf(Slot);
                    Worlds[Slot - Begin] = Rows.IsValid() ? &GlobalStorage.GetAtDense(Rows.Global).Transform : nullptr;
                    if (Rows.IsValid())
                    {
                        bStamped |= StoreGlobal(Rows.Global, Compose(Parent, Rows.Local));
                    }
                }
                NoteJobStamped(bStamped);
            };

            LUMINA_PROFILE_VALUE("Transform/Reached", Reached);
            LUMINA_PROFILE_SECTION("PropagateBlocks");
            Jobs::ParallelForOrSerial(NumBlocks, Reached > kPropagateSerialRows ? 2u : UINT32_MAX, [&](uint32 Block) { PropagateBlock(Block); });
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

    void PlaceEntity(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& WorldTransform)
    {
        if (Registry.HasAll<STransformComponent>(Entity))
        {
            SetEntityWorldTransform(Registry, Entity, WorldTransform);
        }
        else if (Registry.IsValid(Entity))
        {
            Registry.Emplace<STransformComponent>(Entity, WorldToLocal(Registry, Entity, WorldTransform));
        }
    }

    bool SetEntityLocalTransformIfChanged(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& LocalTransform)
    {
        ValidateSystemAccess(static_cast<uint32>(ECS::GetComponentTypeID<STransformComponent>()), true, "Write<STransformComponent>");

        // Read first, so gameplay re-asserting a pose every frame never stamps the entity and its subtree as moved.
        const STransformComponent* Current = Registry.TryGet<ECS::Read<STransformComponent>>(Entity);
        if (Current == nullptr || Current->Transform == LocalTransform)
        {
            return false;
        }
        Registry.Get<STransformComponent>(Entity).SetTransform(LocalTransform);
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
            Interpolation.Previous = Interpolation.bPrimed ? Interpolation.Current : Transform.Transform;
            Interpolation.Current  = Transform.Transform;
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
