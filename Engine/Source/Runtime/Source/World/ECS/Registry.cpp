#include "RuntimePCH.h"
#include "Registry.h"

#include "Core/Assertions/Assert.h"
#include "Core/Object/Class.h"
#include "Core/Threading/Thread.h"

namespace Lumina::ECS
{
    FComponentTypeRegistry& FComponentTypeRegistry::Get()
    {
        static FComponentTypeRegistry Instance;
        return Instance;
    }

    FComponentTypeRegistry::FComponentTypeRegistry()
    {
        Types.Reserve(MaxComponentTypes);
    }

    void FComponentTypeRegistry::BindStruct(FComponentTypeID TypeID, CStruct* Struct)
    {
        if (TypeID < Types.Num())
        {
            Types[TypeID]->CachedStruct = Struct;
        }
    }

    void FComponentTypeRegistry::SetEventFanOut(FComponentTypeID TypeID, FEventFanOut FanOut)
    {
        if (TypeID < Types.Num())
        {
            Types[TypeID]->EventFanOut = FanOut;
        }
    }

    FComponentTypeID FComponentTypeRegistry::Acquire(const FComponentTypeInfo& Info)
    {
        FScopeLock Lock(TypesLock);

        if (const FComponentTypeID Existing = FindByNameLocked(Info.Name); Existing != InvalidComponentTypeID)
        {
            return Existing;
        }

        ASSERT(Types.Num() < InvalidComponentTypeID);
        ASSERT(static_cast<size_t>(Types.Num()) < MaxComponentTypes);

        TUniquePtr<FComponentTypeInfo> Stored = MakeUnique<FComponentTypeInfo>(Info);
        Stored->TypeID = static_cast<FComponentTypeID>(Types.Num());

        const FComponentTypeID TypeID = Stored->TypeID;
        Types.Add(Move(Stored));
        return TypeID;
    }

    const FComponentTypeInfo& FComponentTypeRegistry::GetInfo(FComponentTypeID TypeID) const
    {
        ASSERT(TypeID < Types.Num());
        return *Types[TypeID];
    }

    FComponentTypeID FComponentTypeRegistry::FindByName(const FName& Name) const
    {
        FScopeLock Lock(TypesLock);
        return FindByNameLocked(Name);
    }

    FComponentTypeID FComponentTypeRegistry::FindByNameLocked(const FName& Name) const
    {
        for (const TUniquePtr<FComponentTypeInfo>& Info : Types)
        {
            if (Info->Name == Name)
            {
                return Info->TypeID;
            }
        }
        return InvalidComponentTypeID;
    }

    FComponentTypeID FComponentTypeRegistry::FindByStruct(const CStruct* Struct) const
    {
        if (Struct == nullptr)
        {
            return InvalidComponentTypeID;
        }

        FScopeLock Lock(TypesLock);
        for (const TUniquePtr<FComponentTypeInfo>& Info : Types)
        {
            if (Info->GetStruct() == Struct)
            {
                return Info->TypeID;
            }
        }
        return InvalidComponentTypeID;
    }

    int32 FComponentTypeRegistry::Num() const
    {
        FScopeLock Lock(TypesLock);
        return Types.Num();
    }

    void FComponentTypeRegistry::Relayout(FComponentTypeID TypeID, const FComponentTypeInfo& Info, FMigrateComponentValue Migrate)
    {
        FComponentTypeInfo* StoredPtr = nullptr;
        {
            FScopeLock Lock(TypesLock);
            ASSERT(TypeID < Types.Num());
            StoredPtr = &*Types[TypeID];
            const FEventFanOut FanOut = StoredPtr->EventFanOut;
            *StoredPtr = Info;
            StoredPtr->EventFanOut = FanOut;
            StoredPtr->TypeID = TypeID;
            StoredPtr->bRuntimeLayout = true;
        }
        FComponentTypeInfo& Stored = *StoredPtr;

        FScopeLock Lock(PoolLock);
        for (FSparseSet* Pool : RuntimeLayoutPools)
        {
            if (Pool->GetTypeID() == TypeID)
            {
                Pool->Relayout(Stored, Migrate);
            }
        }
    }

    void FComponentTypeRegistry::TrackPool(FSparseSet* Pool)
    {
        FScopeLock Lock(PoolLock);
        RuntimeLayoutPools.Add(Pool);
    }

    void FComponentTypeRegistry::UntrackPool(FSparseSet* Pool)
    {
        FScopeLock Lock(PoolLock);
        for (int32 Index = 0; Index < RuntimeLayoutPools.Num(); ++Index)
        {
            if (RuntimeLayoutPools[Index] == Pool)
            {
                RuntimeLayoutPools[Index] = RuntimeLayoutPools.Last();
                RuntimeLayoutPools.Pop();
                return;
            }
        }
    }

    uint32* FComponentTypeRegistry::AcquireLayoutEpochSlot()
    {
        FScopeLock Lock(LayoutEpochLock);
        if (LayoutEpochUsed == LayoutEpochSlotsPerChunk)
        {
            LayoutEpochChunk = static_cast<uint32*>(Memory::Malloc(sizeof(uint32) * LayoutEpochSlotsPerChunk, alignof(uint32)));
            LayoutEpochUsed = 0;
        }

        uint32* Slot = &LayoutEpochChunk[LayoutEpochUsed++];
        *Slot = 1;
        return Slot;
    }

    uint64 FComponentTypeRegistry::AcquireWriteEpochBase()
    {
        return static_cast<uint64>(NextWriteEpochPool.fetch_add(1, std::memory_order_relaxed)) << 32;
    }

    uint32 FComponentTypeRegistry::GetChangeTick() const
    {
        return ChangeClock.load(std::memory_order_relaxed);
    }

    void FComponentTypeRegistry::RegisterDisablingComponent(FComponentTypeID TypeID, FComponentTypeID Source)
    {
        const uint32 Previous = DisablingComponent.exchange(TypeID, std::memory_order_relaxed);
        const uint32 PreviousSource = DisablingSource.exchange(Source, std::memory_order_relaxed);
        DEBUG_ASSERT((Previous == InvalidComponentTypeID || Previous == TypeID) && (PreviousSource == InvalidComponentTypeID || PreviousSource == Source),
            "System queries skip the holders of one disabling component");
    }

    uint32 FComponentTypeRegistry::AdvanceChangeTick(uint32 Count)
    {
        return ChangeClock.fetch_add(Count, std::memory_order_relaxed);
    }



    // Slots past EntityRecords.Num() up to NextAppendIndex are handed out but not yet stored, so a reservation never reallocates the records a reader may be walking.
    struct FEntityAllocState
    {
        FMutex Mutex;
        uint32 NextAppendIndex = 0;
    };

    FEntityAllocHolder::FEntityAllocHolder() : State(MakeUnique<FEntityAllocState>()) {}
    FEntityAllocHolder::~FEntityAllocHolder() = default;

    FEntityAllocHolder::FEntityAllocHolder(FEntityAllocHolder&& Other) noexcept
        : State(Move(Other.State))
    {
        Other.State = MakeUnique<FEntityAllocState>();
    }

    FEntityAllocHolder& FEntityAllocHolder::operator = (FEntityAllocHolder&& Other) noexcept
    {
        State = Move(Other.State);
        Other.State = MakeUnique<FEntityAllocState>();
        return *this;
    }

    void FEntityAllocHolder::Swap(FEntityAllocHolder& Other) noexcept
    {
        TUniquePtr<FEntityAllocState> Mine = Move(State);
        State = Move(Other.State);
        Other.State = Move(Mine);
    }

    FRegistry::FRegistry() = default;
    FRegistry::~FRegistry() = default;

    FRegistry::FRegistry(FRegistry&& Other) noexcept = default;
    FRegistry& FRegistry::operator = (FRegistry&& Other) noexcept = default;

    uint32 FRegistry::TakeSlotLocked(uint32& OutVersion)
    {
        if (FreeEntityHead != NoFreeSlot)
        {
            const uint32 Index = FreeEntityHead;
            FEntity& Record = EntityRecords[Index];
            FreeEntityHead = Record.GetIndex();
            OutVersion = Record.GetVersion();
            Record = FEntity(NoFreeSlot, OutVersion);
            return Index;
        }

        const uint32 Index = Math::Max(AllocState->NextAppendIndex, static_cast<uint32>(EntityRecords.Num()));
        ASSERT(Index <= FEntity::MaxIndex);
        AllocState->NextAppendIndex = Index + 1u;
        OutVersion = 0u;
        return Index;
    }

    void FRegistry::EnsureRecordLocked(uint32 Index)
    {
        if (Index >= static_cast<uint32>(EntityRecords.Num()))
        {
            // The slots in between belong to reservations other threads still hold, so they stay unlinked.
            EntityRecords.SetNum(Index + 1u, FEntity(NoFreeSlot, 0u));
        }
    }

    void FRegistry::NoteCreated(FEntity Entity)
    {
        const uint32 Index = Entity.GetIndex();
        if (Index >= static_cast<uint32>(CreationSerials.Num()))
        {
            CreationSerials.SetNum(Index + 1u, 0u);
        }
        CreationSerials[Index] = ++LastCreationSerial;
        ++LiveEntityCount;
        EntityCreated.Broadcast(*this, Entity);
    }

    FEntity FRegistry::Create()
    {
        FEntity Created;
        {
            TScopeLock<FMutex> Lock(AllocState->Mutex);
            uint32 Version = 0u;
            const uint32 Index = TakeSlotLocked(Version);
            EnsureRecordLocked(Index);
            Created = FEntity(Index, Version);
            EntityRecords[Index] = Created;
        }

        NoteCreated(Created);
        return Created;
    }

    FEntity FRegistry::CreateInFreshSlot()
    {
        FEntity Created;
        {
            TScopeLock<FMutex> Lock(AllocState->Mutex);
            const uint32 Index = Math::Max(AllocState->NextAppendIndex, static_cast<uint32>(EntityRecords.Num()));
            ASSERT(Index <= FEntity::MaxIndex);
            AllocState->NextAppendIndex = Index + 1u;
            EnsureRecordLocked(Index);
            Created = FEntity(Index, 0u);
            EntityRecords[Index] = Created;
        }

        NoteCreated(Created);
        return Created;
    }

    FEntity FRegistry::ReserveEntity()
    {
        TScopeLock<FMutex> Lock(AllocState->Mutex);
        uint32 Version = 0u;
        const uint32 Index = TakeSlotLocked(Version);
        return FEntity(Index, Version);
    }

    void FRegistry::MaterializeReserved(FEntity Entity)
    {
        const uint32 Index = Entity.GetIndex();
        {
            TScopeLock<FMutex> Lock(AllocState->Mutex);
            EnsureRecordLocked(Index);
            if (EntityRecords[Index].GetIndex() != NoFreeSlot)
            {
                return;
            }
            EntityRecords[Index] = Entity;
        }

        NoteCreated(Entity);
    }

    void FRegistry::ReleaseReserved(FEntity Entity)
    {
        const uint32 Index = Entity.GetIndex();
        TScopeLock<FMutex> Lock(AllocState->Mutex);
        EnsureRecordLocked(Index);
        if (EntityRecords[Index].GetIndex() != NoFreeSlot)
        {
            return;
        }
        EntityRecords[Index] = FEntity(FreeEntityHead, Entity.GetVersion());
        FreeEntityHead = Index;
    }

    FEntity FRegistry::Create(FEntity Hint)
    {
        if (Hint.IsNull())
        {
            return Create();
        }

        const uint32 Index = Hint.GetIndex();
        ASSERT(Index <= FEntity::MaxIndex);

        bool bSlotLive = false;
        {
            TScopeLock<FMutex> Lock(AllocState->Mutex);

            if (Index >= static_cast<uint32>(EntityRecords.Num()))
            {
                // Everything between the end and the hint becomes free, linked head-first so Create reuses it.
                const uint32 FirstNew = static_cast<uint32>(EntityRecords.Num());
                EntityRecords.SetNum(Index + 1u);

                for (uint32 Slot = FirstNew; Slot < Index; ++Slot)
                {
                    EntityRecords[Slot] = FEntity(FreeEntityHead, 0);
                    FreeEntityHead = Slot;
                }

                EntityRecords[Index] = Hint;
                AllocState->NextAppendIndex = Math::Max(AllocState->NextAppendIndex, Index + 1u);
            }
            else if (EntityRecords[Index].GetIndex() == Index)
            {
                bSlotLive = true;
            }
            else
            {
                // Unlink the slot from wherever it sits in the free chain, then stamp the requested version.
                if (FreeEntityHead == Index)
                {
                    FreeEntityHead = EntityRecords[Index].GetIndex();
                }
                else
                {
                    uint32 Previous = FreeEntityHead;
                    while (Previous != NoFreeSlot && EntityRecords[Previous].GetIndex() != Index)
                    {
                        Previous = EntityRecords[Previous].GetIndex();
                    }
                    if (Previous != NoFreeSlot)
                    {
                        EntityRecords[Previous] = FEntity(EntityRecords[Index].GetIndex(), EntityRecords[Previous].GetVersion());
                    }
                }

                EntityRecords[Index] = Hint;
            }
        }

        if (bSlotLive)
        {
            // The slot is live, so the caller gets a fresh handle instead of a collision.
            return Create();
        }

        NoteCreated(Hint);
        return Hint;
    }

    void FRegistry::Destroy(FEntity Entity)
    {
        if (!IsValid(Entity) || DestroyingEntities.Contains(Entity))
        {
            return;
        }

        DestroyingEntities.Add(Entity);
        EntityDestroyed.Broadcast(*this, Entity);
        DestroyHierarchyLinks(Entity);
        DetachFromAllStorages(Entity);
        DestroyingEntities.Pop();

        const uint32 Index = Entity.GetIndex();
        {
            TScopeLock<FMutex> Lock(AllocState->Mutex);
            FEntity& Record = EntityRecords[Index];
            Record = FEntity(FreeEntityHead, Record.GetNextVersion());
            FreeEntityHead = Index;
        }
        --LiveEntityCount;
    }

    void FRegistry::DestroyHierarchyLinks(FEntity Entity)
    {
        if (!Hierarchy.IsLinked(Entity))
        {
            Hierarchy.Forget(Entity);
            return;
        }

        const FEntity Parent = Hierarchy.GetParent(Entity);
        Hierarchy.Unlink(Entity);
        if (!Parent.IsNull())
        {
            HierarchyChanged.Broadcast(*this, Parent);
        }

        if (bDestroyDescendantsWithParent)
        {
            TVector<FEntity> Subtree;
            Hierarchy.ForEachDescendant(Entity, [&](FEntity Descendant) { Subtree.Add(Descendant); });

            // Reversed, so every child goes before its parent, and unlinked first, since nobody is left to tell.
            for (int32 Index = Subtree.Num(); Index-- > 0;)
            {
                Hierarchy.Unlink(Subtree[Index]);
                Destroy(Subtree[Index]);
            }
        }
        else
        {
            Hierarchy.ForEachChild(Entity, [&](FEntity Orphan)
            {
                Hierarchy.Unlink(Orphan);
                RefreshDisabledSubtree(Orphan);
                HierarchyChanged.Broadcast(*this, Orphan);
            });
        }

        Hierarchy.Forget(Entity);
    }

    bool FRegistry::AttachChild(FEntity Child, FEntity Parent, uint32 Position)
    {
        if (Child == Parent || !IsValid(Child) || !IsValid(Parent) || Hierarchy.IsDescendantOf(Parent, Child))
        {
            return false;
        }

        const bool bSameParent = Hierarchy.GetParent(Child) == Parent;
        if (bSameParent && Position == FHierarchy::AppendPosition)
        {
            return true;
        }

        const FEntity OldParent = Hierarchy.GetParent(Child);
        Hierarchy.Unlink(Child);
        Hierarchy.Link(Child, Parent, Position);
        if (!bSameParent)
        {
            RefreshDisabledSubtree(Child);
            HierarchyChanged.Broadcast(*this, Child);
            HierarchyChanged.Broadcast(*this, Parent);
            if (!OldParent.IsNull())
            {
                HierarchyChanged.Broadcast(*this, OldParent);
            }
        }
        return true;
    }

    void FRegistry::DetachFromParent(FEntity Child)
    {
        const FEntity OldParent = Hierarchy.GetParent(Child);
        if (OldParent.IsNull())
        {
            return;
        }
        Hierarchy.Unlink(Child);
        RefreshDisabledSubtree(Child);
        HierarchyChanged.Broadcast(*this, Child);
        HierarchyChanged.Broadcast(*this, OldParent);
    }

    void FRegistry::RefreshDisabledSubtree(FEntity Root, FEntity Removing)
    {
        const FComponentTypeID DisablingID = ComponentTypes->GetDisablingComponent();
        const FComponentTypeID SourceID = ComponentTypes->GetDisablingSource();
        if (DisablingID == InvalidComponentTypeID || SourceID == InvalidComponentTypeID || DestroyingEntities.Contains(Root))
        {
            return;
        }

        TVector<FEntity> Pending;
        Pending.Add(Root);
        while (!Pending.IsEmpty())
        {
            const FEntity Entity = Pending.Pop();
            const FSparseSet* Source = FindStorage(SourceID);
            const FSparseSet* Disabling = FindStorage(DisablingID);
            const FEntity Parent = Hierarchy.GetParent(Entity);
            const bool bHoldsSource = Entity != Removing && Source != nullptr && Source->Contains(Entity);
            const bool bShouldDisable = bHoldsSource || (!Parent.IsNull() && Disabling != nullptr && Disabling->Contains(Parent));
            const bool bDisabled = Disabling != nullptr && Disabling->Contains(Entity);
            if (bShouldDisable == bDisabled)
            {
                continue;
            }

            if (bShouldDisable)
            {
                GetOrEmplaceRaw(DisablingID, Entity);
            }
            else
            {
                RemoveRaw(DisablingID, Entity);
            }
            Hierarchy.ForEachChild(Entity, [&Pending](FEntity Child) { Pending.Add(Child); });
        }
    }

    void FRegistry::OnDisablingSourceAdded(FRegistry& Registry, FEntity Entity)
    {
        Registry.RefreshDisabledSubtree(Entity);
    }

    void FRegistry::OnDisablingSourceRemoved(FRegistry& Registry, FEntity Entity)
    {
        Registry.RefreshDisabledSubtree(Entity, Entity);
    }

    // Indexed and repeated, since an OnDestroy handler can create a pool or add to one already passed; the last pass is silent.
    void FRegistry::DetachFromAllStorages(FEntity Entity)
    {
        constexpr int32 MaxNotifyingPasses = 4;
        for (int32 Pass = 0; Pass <= MaxNotifyingPasses; ++Pass)
        {
            bool bDetachedAny = false;
            for (int32 Index = 0; Index < ActiveStorages.Num(); ++Index)
            {
                FSparseSet* Storage = ActiveStorages[Index];
                if (!Storage->Contains(Entity))
                {
                    continue;
                }
                if (Pass < MaxNotifyingPasses)
                {
                    Storage->Signals.OnDestroy.Broadcast(*this, Entity);
                }
                if (Storage->Contains(Entity))
                {
                    Storage->RemoveEntity(Entity);
                }
                bDetachedAny = true;
            }
            if (!bDetachedAny)
            {
                return;
            }
        }
        LOG_WARN("Entity {} kept gaining components while it was destroyed; the last ones were removed without notifying.", Entity.GetPacked());
    }

    void FRegistry::Clear()
    {
        for (FSparseSet* Storage : ActiveStorages)
        {
            Storage->ClearAll();
        }

        Hierarchy.Reset();
        EntityRecords.Reset();
        CreationSerials.Reset();
        FreeEntityHead = NoFreeSlot;
        LiveEntityCount = 0;
        AllocState->NextAppendIndex = 0u;

        // An emptied registry is often refilled by a loader thread, which may claim it afresh.
        PoolTableOwner = 0;
    }

    void FRegistry::Reserve(int32 EntityCount)
    {
        EntityRecords.Reserve(EntityCount);
    }

    void FRegistry::Compact()
    {
        for (FSparseSet* Storage : ActiveStorages)
        {
            Storage->Compact();
        }
    }

    void FRegistry::Swap(FRegistry& Other) noexcept
    {
        swap(EntityRecords, Other.EntityRecords);
        swap(CreationSerials, Other.CreationSerials);
        Memory::Swap(LastCreationSerial, Other.LastCreationSerial);
        swap(OwnedStorages, Other.OwnedStorages);
        swap(Groups, Other.Groups);
        swap(StoragesByTypeID, Other.StoragesByTypeID);
        swap(ActiveStorages, Other.ActiveStorages);
        swap(NamedStorages, Other.NamedStorages);
        Memory::Swap(LastChangeTickCheck, Other.LastChangeTickCheck);
        Context.Swap(Other.Context);
        // Its listener is the transform propagation state held in Context, which would otherwise stop hearing about reparents.
        Memory::Swap(HierarchyChanged, Other.HierarchyChanged);
        Memory::Swap(Hierarchy, Other.Hierarchy);

        const uint32 FreeHead = FreeEntityHead;
        FreeEntityHead = Other.FreeEntityHead;
        Other.FreeEntityHead = FreeHead;

        AllocState.Swap(Other.AllocState);

        const int32 LiveCount = LiveEntityCount;
        LiveEntityCount = Other.LiveEntityCount;
        Other.LiveEntityCount = LiveCount;

        // Whoever resolved a pool through either registry now names the other one's, so each has to look again.
        for (FRegistry* Side : { this, &Other })
        {
            for (FSparseSet* Storage : Side->ActiveStorages)
            {
                Storage->BumpLayoutEpoch();
            }
        }

        // Both pool tables now belong to whoever swapped them, rather than to whichever loader filled one.
        PoolTableOwner = 0;
        Other.PoolTableOwner = 0;
        CheckPoolTableThread();
        Other.CheckPoolTableThread();
    }

    uint64 FRegistry::MakeNamedStorageKey(FComponentTypeID TypeID, const FName& Name)
    {
        return (static_cast<uint64>(TypeID) << 32) | static_cast<uint64>(Name.Hash() & 0xFFFFFFFFull);
    }

    FSparseSet* FRegistry::FindNamedStorage(FComponentTypeID TypeID, const FName& Name) const
    {
        const auto It = NamedStorages.Find(MakeNamedStorageKey(TypeID, Name));
        return It != nullptr ? It->get() : nullptr;
    }

    FSparseSet* FRegistry::AssureNamedStorage(FComponentTypeID TypeID, const FName& Name)
    {
        const uint64 Key = MakeNamedStorageKey(TypeID, Name);

        const auto It = NamedStorages.Find(Key);
        if (It != nullptr)
        {
            return It->get();
        }

        TUniquePtr<FSparseSet> Storage = MakeUnique<FSparseSet>(FComponentTypeRegistry::Get().GetInfo(TypeID));
        FSparseSet* Raw = Storage.Get();

        CheckPoolTableThread();
        NamedStorages.TryAdd(Key, Move(Storage));

        // Joins the walk so a destroy detaches from it too, but never the by-type-id index, which one pool owns.
        ActiveStorages.Add(Raw);
        return Raw;
    }

    FSparseSet& FRegistry::AssureStorage(FComponentTypeID TypeID)
    {
        if (TypeID >= StoragesByTypeID.Num() || StoragesByTypeID[TypeID] == nullptr)
        {
            CreateStorage(TypeID);
        }
        return *StoragesByTypeID[TypeID];
    }

    void* FRegistry::GetOrEmplaceRaw(FComponentTypeID TypeID, FEntity Entity, FComponentInit Init)
    {
        FSparseSet& Storage = AssureStorage(TypeID);
        if (Storage.Contains(Entity))
        {
            return Storage.GetRawForWrite(Entity);
        }
        void* Value = Storage.EmplaceDefaultRaw(Entity);
        if (Init != nullptr && Value != nullptr)
        {
            Init(Value);
        }
        InsertRequired(TypeID, Entity);
        Storage.Signals.OnConstruct.Broadcast(*this, Entity);
        return Value;
    }

    void* FRegistry::EmplaceOrReplaceRaw(FComponentTypeID TypeID, FEntity Entity, const void* Source)
    {
        FSparseSet& Storage = AssureStorage(TypeID);
        const bool bExisted = Storage.Contains(Entity);
        void* Value = Storage.EmplaceCopyRaw(Entity, Source);
        if (!bExisted)
        {
            InsertRequired(TypeID, Entity);
        }
        (bExisted ? Storage.Signals.OnUpdate : Storage.Signals.OnConstruct).Broadcast(*this, Entity);
        return Value;
    }

    void FRegistry::InsertRequired(FComponentTypeID TypeID, FEntity Entity)
    {
        const FComponentTypeInfo& Info = FComponentTypeRegistry::Get().GetInfo(TypeID);
        if (Info.GetRequired == nullptr)
        {
            return;
        }
        uint32 Count = 0;
        const FRequiredComponent* Required = Info.GetRequired(Count);
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            // Through GetOrEmplaceRaw, which inserts what the required component requires in turn.
            if (Required[Index].TypeID != TypeID)
            {
                AssureStorage(Required[Index].TypeID).bInsertedByRequirement = true;
                (void)GetOrEmplaceRaw(Required[Index].TypeID, Entity, Required[Index].Init);
            }
        }
    }

    bool FRegistry::RemoveRaw(FComponentTypeID TypeID, FEntity Entity)
    {
        FSparseSet* Storage = FindStorage(TypeID);
        if (Storage == nullptr || !Storage->Contains(Entity))
        {
            return false;
        }
        Storage->Signals.OnDestroy.Broadcast(*this, Entity);
        return Storage->RemoveEntity(Entity);
    }

    void FRegistry::PatchRaw(FComponentTypeID TypeID, FEntity Entity)
    {
        FSparseSet* Storage = FindStorage(TypeID);
        if (Storage != nullptr && !Storage->IsTagOnly() && Storage->Contains(Entity))
        {
            Storage->MarkWritten(Storage->GetDenseIndex(Entity));
            Storage->Signals.OnUpdate.Broadcast(*this, Entity);
        }
    }

    void FRegistry::MarkChangedRaw(FComponentTypeID TypeID, FEntity Entity)
    {
        FSparseSet* Storage = FindStorage(TypeID);
        if (Storage != nullptr && Storage->Contains(Entity))
        {
            Storage->MarkWritten(Storage->GetDenseIndex(Entity));
        }
    }

    uint32 FRegistry::AdvanceChangeTick()
    {
        const uint32 Previous = FSparseSet::AdvanceChangeTick();
        ExpireEscapedPointers();
        return Previous;
    }

    void FRegistry::RotateRemovals()
    {
        for (FSparseSet* Storage : ActiveStorages)
        {
            Storage->RotateRemovals();
        }
    }

    void FRegistry::CheckChangeTicks()
    {
        const uint32 Now = FSparseSet::GetChangeTick();
        if (Now - LastChangeTickCheck < kChangeTickCheckInterval)
        {
            return;
        }
        LastChangeTickCheck = Now;
        for (FSparseSet* Storage : ActiveStorages)
        {
            Storage->CheckChangeTicks(Now);
        }
        Context.CheckChangeTicks(Now);
    }

    void FRegistry::ExpireEscapedPointers()
    {
        for (FSparseSet* Storage : ActiveStorages)
        {
            Storage->ExpireEscapedPointers();
        }
    }

    void FRegistry::AssureStorages(TSpan<const FComponentTypeID> TypeIDs)
    {
        for (const FComponentTypeID TypeID : TypeIDs)
        {
            (void)AssureStorage(TypeID);
        }
    }

    void FRegistry::CheckPoolTableThread()
    {
#if defined(LE_DEBUG) || defined(LE_DEVELOPMENT)
        const uint64 Self = Threading::GetThreadID();
        if (PoolTableOwner == 0)
        {
            PoolTableOwner = Self;
        }
        DEBUG_ASSERT(PoolTableOwner == Self || Threading::IsMainThread(),
            "Created a component pool off the registry's thread, which races every view and lookup reading the pool table. Create it first with AssureStorages, or read through FindView.");
#endif
    }

    void FRegistry::CreateStorage(FComponentTypeID TypeID)
    {
        CheckPoolTableThread();

        if (TypeID >= StoragesByTypeID.Num())
        {
            StoragesByTypeID.SetNum(TypeID + 1u, nullptr);
        }

        TUniquePtr<FSparseSet> Storage = MakeUnique<FSparseSet>(FComponentTypeRegistry::Get().GetInfo(TypeID));

        FSparseSet* Raw = Storage.Get();
        StoragesByTypeID[TypeID] = Raw;
        ActiveStorages.Add(Raw);
        OwnedStorages.Add(Move(Storage));

        if (TypeID == ComponentTypes->GetDisablingSource())
        {
            Raw->Signals.OnConstruct.Connect<&FRegistry::OnDisablingSourceAdded>();
            Raw->Signals.OnDestroy.Connect<&FRegistry::OnDisablingSourceRemoved>();
        }
    }

    FOwningGroup* FRegistry::DeclareGroup(TSpan<const FComponentTypeID> TypeIDs)
    {
        if (TypeIDs.Num() < 2)
        {
            LOG_ERROR("Cannot declare a group of {} component types: a group owns at least two.", TypeIDs.Num());
            return nullptr;
        }

        TInlineVector<FSparseSet*, 8> Sets;
        for (const FComponentTypeID TypeID : TypeIDs)
        {
            FSparseSet* Set = &AssureStorage(TypeID);
            if (Sets.Contains(Set))
            {
                LOG_ERROR("Cannot declare a group listing {} twice.", Set->GetName());
                return nullptr;
            }
            Sets.Add(Set);
        }

        FOwningGroup* Existing = Sets[0]->OwningGroup;
        if (Existing != nullptr && Existing->Owned.Num() == Sets.Num()
            && Sets.FindByPredicate([Existing](const FSparseSet* Set) { return Set->OwningGroup != Existing; }) == nullptr)
        {
            return Existing;
        }

        for (const FSparseSet* Set : Sets)
        {
            if (Set->OwningGroup != nullptr)
            {
                LOG_ERROR("Cannot declare a group owning {}: another group already owns it, and a component type can be owned by one group only.", Set->GetName());
                return nullptr;
            }
            if (Set->bInPlaceDelete)
            {
                LOG_ERROR("Cannot declare a group owning {}: an in-place-delete pool leaves holes, which a packed group cannot hold.", Set->GetName());
                return nullptr;
            }
        }

        FOwningGroup* Group = Groups.EmplaceGetRef(MakeUnique<FOwningGroup>()).Get();
        Group->Owned = Sets;

        FSparseSet* Smallest = Sets[0];
        for (FSparseSet* Set : Sets)
        {
            Set->OwningGroup = Group;
            if (Set->Num() < Smallest->Num())
            {
                Smallest = Set;
            }
        }

        for (int32 Index = 0; Index < Smallest->GetDenseSize(); ++Index)
        {
            const FEntity Entity = Smallest->Dense[Index];
            if (Sets.FindByPredicate([Entity](const FSparseSet* Set) { return !Set->Contains(Entity); }) != nullptr)
            {
                continue;
            }
            const uint32 Target = static_cast<uint32>(Group->Num++);
            for (FSparseSet* Set : Sets)
            {
                Set->SwapDenseSlots(Set->GetDenseIndex(Entity), Target);
            }
        }
        return Group;
    }

    void FRegistry::PermuteDense(TSpan<FSparseSet* const> Sets, int32 Begin, TSpan<int32> Order)
    {
        for (int32 Start = 0; Start < Order.Num(); ++Start)
        {
            int32 Current = Start;
            int32 Next = Order[Current] - Begin;
            while (Next != Start)
            {
                for (FSparseSet* Set : Sets)
                {
                    Set->SwapDenseSlots(static_cast<uint32>(Begin + Current), static_cast<uint32>(Begin + Next));
                }
                Order[Current] = Begin + Current;
                Current = Next;
                Next = Order[Current] - Begin;
            }
            Order[Current] = Begin + Current;
        }

        for (FSparseSet* Set : Sets)
        {
            Set->BumpWriteEpoch();
        }
    }
}
