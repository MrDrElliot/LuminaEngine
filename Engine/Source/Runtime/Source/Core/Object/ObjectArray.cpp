#include "RuntimePCH.h"
#include "ObjectArray.h"
#include "ObjectBase.h"

#include "Class.h"          // CField, for the shutdown type-object ordering below
#include "Package/Package.h"
#include "Containers/HashPrimitives.h"
#include "Core/Templates/Align.h"
#include "Memory/Memory.h"
#include "Memory/MemoryTracking.h"
#include "Memory/Swap.h"


namespace Lumina::Object::Internal
{
    namespace
    {
        FCObjectArray GObjectArray;
    }

    void AllocateObjectPool() { GObjectArray.AllocateObjectPool(); }
    void BeginShutdown() { GObjectArray.BeginShutdown(); }
    void Shutdown() { GObjectArray.Shutdown(); }
    FObjectHandle AllocateObject(CObjectBase* Object) { return GObjectArray.AllocateObject(Object); }
    void DeallocateObject(int32 Index) { GObjectArray.DeallocateObject(Index); }
    CObjectBase* ResolveHandle(const FObjectHandle& Handle) { return GObjectArray.ResolveHandle(Handle); }
    void AddReinstanceRedirects(const THashMap<FObjectHandle, FObjectHandle>& Redirects) { GObjectArray.AddReinstanceRedirects(Redirects); }
    FObjectHandle GetHandleByObject(const CObjectBase* Object) { return GObjectArray.GetHandleByObject(Object); }
    FObjectHandle GetHandleByIndex(int32 Index) { return GObjectArray.GetHandleByIndex(Index); }
    FCObjectEntry* GetEntry(const CObjectBase* Object) { return GObjectArray.GetEntry(Object); }
    bool ReleaseStrongRefEntry(FCObjectEntry* Entry, uint32 GenerationTag) { return GObjectArray.ReleaseStrongRefEntry(Entry, GenerationTag); }
    bool ReleaseStrongRef(CObjectBase* Object) { return GObjectArray.ReleaseStrongRef(Object); }
    void FlushPendingDestroys() { GObjectArray.FlushPendingDestroys(); }
    void FlushPendingDestroys(TFunctionRef<bool(const CObjectBase*)> Filter) { GObjectArray.FlushPendingDestroys(Filter); }
    CObjectBase* TryAddStrongRef(const FObjectHandle& Handle) { return GObjectArray.TryAddStrongRef(Handle); }
    bool ConditionalDestroy(CObjectBase* Object) { return GObjectArray.DestroyClaimed(Object, false, "ConditionalDestroy"); }
    bool ForceDestroy(CObjectBase* Object) { return GObjectArray.DestroyClaimed(Object, true, "ForceDestroy"); }
    bool TryClaimDestroyForShutdown(CObjectBase* Object) { return GObjectArray.TryClaimDestroyForShutdown(Object); }
    int32 GetStrongRefCountByIndex(int32 Index) { return GObjectArray.GetStrongRefCountByIndex(Index); }
    int32 GetNumAliveObjects() { return GObjectArray.GetNumAliveObjects(); }
    int32 GetMaxObjects() { return GObjectArray.GetMaxObjects(); }
    bool IsShuttingDown() { return GObjectArray.IsShuttingDown(); }
    TVector<IObjectReferenceProvider*>& GetReferenceProviders() { return GObjectArray.GetReferenceProviders(); }

    void FCObjectEntryTable::Initialize(int32 InMaxElements)
    {
        DEBUG_ASSERT(Entries == nullptr, "Already initialized!");
        DEBUG_ASSERT(InMaxElements > 100);

        MaxElements = Align(InMaxElements, EntriesPerCommit);
        NumElements = 0;
        NumCommitted = 0;

        const size_t Bytes = (size_t)MaxElements * sizeof(FCObjectEntry);
        ASSERT(Bytes <= (1ull << kEntryOffsetBits), "{} CObjects do not fit the offset bits a strong reference keeps.", MaxElements);

        // Over-reserved by the alignment, which costs address space only, so the table can start on it.
        constexpr size_t Alignment = 1ull << kEntryTableAlignShift;
        ReservedBytes = Bytes + Alignment;
        Reservation = Memory::VirtualReserve(ReservedBytes);
        ASSERT(Reservation != nullptr, "Could not reserve address space for {} CObjects.", MaxElements);

        Entries = reinterpret_cast<FCObjectEntry*>(Align((uintptr_t)Reservation, (uintptr_t)Alignment));
        ASSERT((uintptr_t)Entries + Bytes <= (1ull << kUserAddressBits), "The CObject entry table was reserved above the range a strong reference packs.");
    }

    void FCObjectEntryTable::Shutdown()
    {
        Memory::VirtualRelease(Reservation, ReservedBytes);
        Reservation = nullptr;
        ReservedBytes = 0;
        Entries = nullptr;
        MaxElements = 0;
        NumElements = 0;
        NumCommitted = 0;
    }

    void FCObjectEntryTable::EnsureCommitted(int32 Index)
    {
        if (Index < NumCommitted.load(std::memory_order_acquire))
        {
            return;
        }

        FScopeLock Lock(CommitMutex);
        int32 Committed = NumCommitted.load(std::memory_order_relaxed);
        while (Committed <= Index && Committed < MaxElements)
        {
            FCObjectEntry* Run = Entries + Committed;
            if (!Memory::VirtualCommit(Run, EntriesPerCommit * sizeof(FCObjectEntry)))
            {
                PANIC("Could not commit memory for CObject entries {} to {}.", Committed, Committed + EntriesPerCommit);
            }
            for (int32 Offset = 0; Offset < EntriesPerCommit; ++Offset)
            {
                new (Run + Offset) FCObjectEntry();
            }
            Committed += EntriesPerCommit;
            NumCommitted.store(Committed, std::memory_order_release);
        }
    }

    void FCObjectArray::AllocateObjectPool()
    {
        LUMINA_MEMORY_SCOPE("CObject");
        DEBUG_ASSERT(!bInitialized && "Object pool already allocated!");

        EntryTable.Initialize(MaxObjects);

        for (FSlotShard& Shard : SlotShards)
        {
            Shard.QuarantinedIndices.Reserve(QuarantineCapacity);
        }

        bInitialized = true;
    }

    void FCObjectArray::BeginShutdown()
    {
        FlushPendingDestroys();
        bShuttingDown.store(true, std::memory_order_release);
    }

    void FCObjectArray::Shutdown()
    {
        FlushPendingDestroys();
        bShuttingDown.store(true, std::memory_order_release);

        // Freed indices are recycled, so index order alone cannot keep a class alive past its instances.
        auto DestroyPass = [this](bool bTypeObjects)
        {
            // Classified before anything dies, since IsA reads the class objects this pass goes on to free.
            TVector<TPair<int32, CObjectBase*>> Matched;
            ForEachObject([&Matched, bTypeObjects](CObjectBase* Object, int32 Index)
            {
                if (Object->IsA<CField>() == bTypeObjects)
                {
                    Matched.Emplace(Index, Object);
                }
            });

            // An OnDestroy can free something else in the list, so the slot is rechecked before each step.
            for (const TPair<int32, CObjectBase*>& Entry : Matched)
            {
                if (GetObjectByIndex(Entry.Key) == Entry.Value)
                {
                    Entry.Value->RunOnDestroy();
                }
            }

            for (const TPair<int32, CObjectBase*>& Entry : Matched)
            {
                if (GetObjectByIndex(Entry.Key) == Entry.Value)
                {
                    Entry.Value->FinishDestroyForShutdown();
                }
            }
        };

        DestroyPass(/*bTypeObjects*/ false);
        DestroyPass(/*bTypeObjects*/ true);

        // Anything the two passes created on their way out (a type object minted during an OnDestroy, say).
        ForEachObject([](CObjectBase* Object, int32)
        {
            Object->RunOnDestroy();
        });

        ForEachObject([](CObjectBase* Object, int32)
        {
            Object->FinishDestroyForShutdown();
        });

        // The entry table stays, so a script's own thread that outlives the engine finds an empty slot rather than freed memory.
        for (FSlotShard& Shard : SlotShards)
        {
            FScopeLock ShardLock(Shard.Mutex);
            Shard.FreeIndices.Reset();
            Shard.QuarantinedIndices.Reset();
            Shard.QuarantineCursor = 0;
        }
        bInitialized = false;
    }

    FCObjectArray::FSlotShard& FCObjectArray::SlotShardForThisThread() const
    {
        return SlotShards[Containers::MixHash64(Threading::GetThreadID()) % SlotShardCount];
    }

    int32 FCObjectArray::ReclaimQuarantinedIndex()
    {
        for (FSlotShard& Shard : SlotShards)
        {
            FScopeLock Lock(Shard.Mutex);
            for (int32 Quarantined : Shard.QuarantinedIndices)
            {
                Shard.FreeIndices.Add(Quarantined);
            }
            Shard.QuarantinedIndices.Reset();
            Shard.QuarantineCursor = 0;

            if (!Shard.FreeIndices.IsEmpty())
            {
                const int32 Index = Shard.FreeIndices.Last();
                Shard.FreeIndices.Pop();
                return Index;
            }
        }
        return Constants::kIndexNone;
    }

    FObjectHandle FCObjectArray::AllocateObject(CObjectBase* Object)
    {
        DEBUG_ASSERT(bInitialized && "Object pool not initialized!");
        DEBUG_ASSERT(Object != nullptr);

        int32 Index = Constants::kIndexNone;
        {
            FSlotShard& Shard = SlotShardForThisThread();
            FScopeLock Lock(Shard.Mutex);
            if (!Shard.FreeIndices.IsEmpty())
            {
                Index = Shard.FreeIndices.Last();
                Shard.FreeIndices.Pop();
            }
        }

        if (Index == Constants::kIndexNone)
        {
            Index = EntryTable.ClaimFreshIndex();
            if (Index != Constants::kIndexNone)
            {
                EntryTable.EnsureCommitted(Index);

                FCObjectEntry* Item = EntryTable.GetItem(Index);
                DEBUG_ASSERT(Item != nullptr);

                constexpr int32 Generation = 1;
                Item->Generation.store(Generation, std::memory_order_release);
                Item->ResetRefCount();
                Item->SetObj(Object);
                return FObjectHandle(Index, Generation);
            }

            Index = ReclaimQuarantinedIndex();
            ASSERT(Index != Constants::kIndexNone, "Object pool capacity exceeded!");
        }

        FCObjectEntry* Item = EntryTable.GetItem(Index);
        DEBUG_ASSERT(Item != nullptr);
        DEBUG_ASSERT(Item->GetObj() == nullptr);

        Item->IncrementGeneration();
        const int32 Generation = Item->GetGeneration();

        Item->ResetRefCount();
        Item->SetObj(Object);

        return FObjectHandle(Index, Generation);
    }

    void FCObjectArray::DeallocateObject(int32 Index)
    {
        DEBUG_ASSERT(bInitialized, "Object pool not initialized!");

        // Nothing else can reach the slot until it is pushed below, so the entry is reset outside the lock.
        FCObjectEntry* Item = EntryTable.GetItem(Index);
        DEBUG_ASSERT(Item != nullptr);
        DEBUG_ASSERT(Item->GetObj() != nullptr);

        Item->SetObj(nullptr);
        Item->IncrementGeneration();

        FSlotShard& Shard = SlotShardForThisThread();
        FScopeLock Lock(Shard.Mutex);

        if (Shard.QuarantinedIndices.Num() < QuarantineCapacity)
        {
            Shard.QuarantinedIndices.Add(Index);
            return;
        }

        // A ring, since erasing the front of the vector would memmove the whole window on every free.
        Shard.FreeIndices.Add(Shard.QuarantinedIndices[Shard.QuarantineCursor]);
        Shard.QuarantinedIndices[Shard.QuarantineCursor] = Index;
        Shard.QuarantineCursor = (Shard.QuarantineCursor + 1) % QuarantineCapacity;
    }

    void FCObjectArray::AddReinstanceRedirects(const THashMap<FObjectHandle, FObjectHandle>& Redirects)
    {
        FWriteScopeLock Lock(RedirectMutex);

        // Every entry stays one hop, and one whose target died without being reinstanced can never resolve again.
        ReinstanceRedirects.RemoveAll([&](auto& Entry)
        {
            if (const FObjectHandle* Next = Redirects.Find(Entry.Value))
            {
                Entry.Value = *Next;
                return false;
            }
            const FCObjectEntry* Item = EntryTable.GetItem(Entry.Value.Index);
            return Item == nullptr || Item->GetGeneration() != Entry.Value.Generation;
        });

        for (const auto& [From, To] : Redirects)
        {
            if (From.IsValid() && To.IsValid() && From != To)
            {
                ReinstanceRedirects.Add(From, To);
            }
        }
        bHasRedirects.store(!ReinstanceRedirects.IsEmpty(), std::memory_order_release);
    }

    // The claim is set before any free and the entry is never freed, so reading it never touches object memory.
    bool FCObjectArray::IsGone(const FCObjectEntry* Item, const CObjectBase* Object) const
    {
        if (Object == nullptr || Item->IsDestroyClaimed())
        {
            return true;
        }
        // The shutdown sweep marks objects a phase before it claims them, and it runs on one thread.
        return IsShuttingDown() && Object->HasAnyFlag(OF_MarkedDestroy);
    }

    CObjectBase* FCObjectArray::ResolveRedirect(const FObjectHandle& Handle) const
    {
        if (!bHasRedirects.load(std::memory_order_acquire))
        {
            return nullptr;
        }

        FObjectHandle Target;
        {
            FReadScopeLock Lock(RedirectMutex);
            const FObjectHandle* Found = ReinstanceRedirects.Find(Handle);
            if (Found == nullptr)
            {
                return nullptr;
            }
            Target = *Found;
        }

        const FCObjectEntry* Item = EntryTable.GetItem(Target.Index);
        if (Item == nullptr || Item->GetGeneration() != Target.Generation)
        {
            return nullptr;
        }

        CObjectBase* Object = Item->GetObj();
        return IsGone(Item, Object) ? nullptr : Object;
    }

    CObjectBase* FCObjectArray::ResolveHandle(const FObjectHandle& Handle) const
    {
        if (!Handle.IsValid())
        {
            return nullptr;
        }
    
        const FCObjectEntry* Item = EntryTable.GetItem(Handle.Index);
        if (!Item)
        {
            return nullptr;
        }
    
        const int32 Generation = Item->GetGeneration();
        if (Generation != Handle.Generation)
        {
            return ResolveRedirect(Handle);
        }

        // An object already claimed for destruction reads as gone, matching FindObject, unless a reinstance replaced it.
        CObjectBase* Object = Item->GetObj();
        return IsGone(Item, Object) ? ResolveRedirect(Handle) : Object;
    }

    CObjectBase* FCObjectArray::GetObjectByIndex(int32 Index) const
    {
        const FCObjectEntry* Item = EntryTable.GetItem(Index);
        return Item ? Item->GetObj() : nullptr;
    }

    FObjectHandle FCObjectArray::GetHandleByObject(const CObjectBase* Object) const
    {
        return GetHandleByIndex(Object->GetInternalIndex());
    }

    FObjectHandle FCObjectArray::GetHandleByIndex(int32 Index) const
    {
        const FCObjectEntry* Item = EntryTable.GetItem(Index);
        if (!Item || !Item->GetObj())
        {
            return FObjectHandle();
        }
    
        return FObjectHandle(Index, Item->GetGeneration());
    }

    // A freed object's slot is recycled immediately, so a stale reference would land on its successor.
    bool FCObjectArray::OwnsSlot(const CObjectBase* Object, const FCObjectEntry* Item, const char* Site) const
    {
        if (Item != nullptr && Item->GetObj() == Object)
        {
            return true;
        }

        const CObjectBase* Occupant = Item != nullptr ? Item->GetObj() : nullptr;
        const CClass* OccupantClass = Occupant != nullptr ? Occupant->GetClass() : nullptr;
        LOG_ERROR("FCObjectArray::{}: reference to freed object {} whose slot {} now holds {} ('{}'). "
                  "Something outlived the object it referenced; the reference was dropped instead of applied.",
            Site, (const void*)Object, Object->GetInternalIndex(), (const void*)Occupant,
            OccupantClass != nullptr ? *OccupantClass->GetName() : "empty");

        // Fatal outside Shipping, so the next one stops at the release site instead of accruing in a log.
        DEBUG_ASSERT(FScopedStaleReferenceTolerance::IsTolerated(),
            "Stale CObject reference released; see the error above for the slot and its current occupant.");
        return false;
    }

    void FCObjectArray::ReportUnbalancedRelease(const char* Site, const CObjectBase* Object) const
    {
        LOG_ERROR("FCObjectArray::{}: unbalanced release of {}; the entry's strong count was already zero or "
                  "the object was claimed for destruction. Destruction was skipped.",
            Site, (const void*)Object);

        DEBUG_ASSERT(FScopedStaleReferenceTolerance::IsTolerated(),
            "Unbalanced CObject release; a holder released a reference it did not own.");
    }

    FCObjectEntry* FCObjectArray::GetEntry(const CObjectBase* Object) const
    {
        if (Object == nullptr)
        {
            return nullptr;
        }

        FCObjectEntry* Item = const_cast<FCObjectEntry*>(EntryTable.GetItem(Object->GetInternalIndex()));
        return (Item != nullptr && Item->GetObj() == Object) ? Item : nullptr;
    }

    bool FCObjectArray::ReleaseStrongRefEntry(FCObjectEntry* Entry, uint32 GenerationTag)
    {
        // The shutdown sweep frees every object itself, so a release then has nothing to decide.
        if (IsShuttingDown() || Entry == nullptr)
        {
            return false;
        }

        // A claimed entry is as good as freed, so releasing it is the same stale reference it would be after the drain.
        if (MakeGenerationTag(Entry->GetGeneration()) != GenerationTag || Entry->GetObj() == nullptr || Entry->IsDestroyClaimed())
        {
            const CObjectBase* Occupant = Entry->GetObj();
            const CClass* OccupantClass = Occupant != nullptr ? Occupant->GetClass() : nullptr;
            LOG_ERROR("FCObjectArray::ReleaseStrongRefEntry: reference to a freed object whose slot now holds "
                      "{} ('{}'). Dropped rather than charged to the new occupant.",
                (const void*)Occupant, OccupantClass != nullptr ? *OccupantClass->GetName() : "empty");

            DEBUG_ASSERT(FScopedStaleReferenceTolerance::IsTolerated(),
                "Stale strong reference released; something outlived the object it owned a reference to.");
            return false;
        }

        int32 NewCount = 0;
        if (!Entry->ReleaseStrongRef(NewCount))
        {
            ReportUnbalancedRelease("ReleaseStrongRefEntry", Entry->GetObj());
            return false;
        }

        if (NewCount != 0)
        {
            return false;
        }

        // Read after the decrement, since the entry is what stayed valid, not the caller's pointer.
        CObjectBase* Object = Entry->GetObj();
        return Object != nullptr && DestroyReleased(Object);
    }

    bool FCObjectArray::DestroyReleased(CObjectBase* Object)
    {
        if (CPackage::RetainUnsavedExport(Object))
        {
            return false;
        }

        FCObjectEntry* Item = EntryTable.GetItem(Object->GetInternalIndex());
        if (!OwnsSlot(Object, Item, "DestroyReleased") || !Item->TryClaimDestroyIfUnreferenced())
        {
            return false;
        }

        // Claimed now, so a weak upgrade or a raw pointer cannot take it back while it waits.
        Object->SetFlag(OF_MarkedDestroy);
        FScopeLock Lock(PendingDestroyMutex);
        PendingDestroys.Add(Object);
        return true;
    }

    void FCObjectArray::FlushPendingDestroys()
    {
        // Swapped rather than moved, so both vectors keep their capacity across frames.
        TVector<CObjectBase*> Batch;
        while (true)
        {
            {
                FScopeLock Lock(PendingDestroyMutex);
                if (PendingDestroys.IsEmpty())
                {
                    return;
                }
                Memory::Swap(Batch, PendingDestroys);
            }

            // A destroy that releases another object queues it, and the next pass takes it.
            for (CObjectBase* Object : Batch)
            {
                Object->DestroyInternal();
            }
            Batch.Reset();
        }
    }

    void FCObjectArray::FlushPendingDestroys(TFunctionRef<bool(const CObjectBase*)> Filter)
    {
        TVector<CObjectBase*> Batch;
        do
        {
            Batch.Reset();
            {
                FScopeLock Lock(PendingDestroyMutex);
                PendingDestroys.RemoveAll([&](CObjectBase* Object)
                {
                    const bool bTake = Filter(Object);
                    if (bTake)
                    {
                        Batch.Add(Object);
                    }
                    return bTake;
                });
            }
            for (CObjectBase* Object : Batch)
            {
                Object->DestroyInternal();
            }
        }
        while (!Batch.IsEmpty());
    }

    bool FCObjectArray::ReleaseStrongRef(CObjectBase* Object)
    {
        // The shutdown sweep frees every object itself, so a release then has nothing to decide.
        if (IsShuttingDown())
        {
            return false;
        }

        if (Object)
        {
            // The caller still holds the ref being dropped, so reading the index is safe and only the free locks.
            FCObjectEntry* Item = EntryTable.GetItem(Object->GetInternalIndex());
            if (Item != nullptr && OwnsSlot(Object, Item, "ReleaseStrongRef"))
            {
                int32 NewCount = 0;
                if (!Item->ReleaseStrongRef(NewCount))
                {
                    ReportUnbalancedRelease("ReleaseStrongRef", Object);
                    return false;
                }

                if (NewCount == 0)
                {
                    return DestroyReleased(Object);
                }
            }
        }
        return false;
    }

    CObjectBase* FCObjectArray::TryAddStrongRef(const FObjectHandle& Handle)
    {
        if (!Handle.IsValid())
        {
            return nullptr;
        }

        FCObjectEntry* Item = EntryTable.GetItem(Handle.Index);
        if (!Item || Item->GetGeneration() != Handle.Generation)
        {
            return nullptr;
        }

        CObjectBase* Object = Item->GetObj();
        if (Object == nullptr)
        {
            return nullptr;
        }

        // Refused outright once the destroy is claimed, so there is no resurrection after free.
        if (!Item->AddStrongRefIfAlive())
        {
            return nullptr;
        }

        // Held now, so the object cannot be freed under the checks below, but the slot may have changed hands before the claim.
        if (Item->GetGeneration() != Handle.Generation || Item->GetObj() != Object || IsGone(Item, Object))
        {
            int32 Unused = 0;
            (void)Item->ReleaseStrongRef(Unused);
            return nullptr;
        }
        return Object;
    }

    bool FCObjectArray::TryClaimDestroyForShutdown(CObjectBase* Object)
    {
        if (Object == nullptr)
        {
            return false;
        }

        FCObjectEntry* Item = EntryTable.GetItem(Object->GetInternalIndex());
        if (Item == nullptr)
        {
            return true; // never registered, so the sweep is the only thing that can reach it
        }

        if (Item->GetObj() != Object)
        {
            return false; // freed already, and the slot has moved on
        }

        return Item->TryClaimDestroyForced();
    }

    bool FCObjectArray::DestroyClaimed(CObjectBase* Object, bool bForced, const char* Site)
    {
        if (Object == nullptr)
        {
            return false;
        }

        FCObjectEntry* Item = EntryTable.GetItem(Object->GetInternalIndex());
        if (!OwnsSlot(Object, Item, Site))
        {
            return false; // freed already, and the slot has moved on
        }

        // The claim is exactly once across every destroy path, and a weak upgrade either beats it or is refused by it.
        if (!(bForced ? Item->TryClaimDestroyForced() : Item->TryClaimDestroyIfUnreferenced()))
        {
            return false;
        }

        Object->DestroyInternal();
        return true;
    }

    int32 FCObjectArray::GetStrongRefCountByIndex(int32 Index) const
    {
        const FCObjectEntry* Item = EntryTable.GetItem(Index);
        return Item ? Item->GetStrongRefCount() : 0;
    }

    int32 FCObjectArray::GetNumAliveObjects() const
    {
        // Quarantined slots hold no object either, they are just held back from reuse for a while.
        int32 Empty = 0;
        for (FSlotShard& Shard : SlotShards)
        {
            FScopeLock Lock(Shard.Mutex);
            Empty += Shard.FreeIndices.Num() + Shard.QuarantinedIndices.Num();
        }
        return EntryTable.GetNumElements() - Empty;
    }

    int32 FCObjectArray::GetMaxObjects() const
    {
        return EntryTable.GetMaxElements();
    }

    namespace
    {
        thread_local int32 GStaleReferenceTolerance = 0;
    }

    FScopedStaleReferenceTolerance::FScopedStaleReferenceTolerance()
    {
        ++GStaleReferenceTolerance;
    }

    FScopedStaleReferenceTolerance::~FScopedStaleReferenceTolerance()
    {
        --GStaleReferenceTolerance;
    }

    bool FScopedStaleReferenceTolerance::IsTolerated()
    {
        return GStaleReferenceTolerance > 0;
    }
}

namespace Lumina
{
    void ForEachObject(TFunctionRef<bool(CObjectBase*, int32)> Function)
    {
        Object::Internal::GObjectArray.ForEachObject(Function);
    }
}
