#pragma once

#include "ObjectReferenceInternal.h"
#include "ObjectIteration.h"
#include "Containers/Vector.h"
#include "Core/Threading/Thread.h"
#include "Containers/HashTable.h"

namespace Lumina
{
    class CObjectBase;
    class IObjectReferenceProvider;
}

namespace Lumina::Object::Internal
{
    // Address space for every entry is reserved up front and committed as indices reach it, so an entry never moves and a lookup is one offset.
    class FCObjectEntryTable
    {
    public:

        // Committed a 64 KB run at a time, a whole number of pages on every platform.
        static constexpr int32 EntriesPerCommit = 4096;

    private:

        FCObjectEntry* Entries = nullptr;
        void* Reservation = nullptr;
        size_t ReservedBytes = 0;
        int32 MaxElements = 0;
        std::atomic<int32> NumElements = 0;
        std::atomic<int32> NumCommitted = 0;
        FMutex CommitMutex;

    public:

        FCObjectEntryTable() = default;
        ~FCObjectEntryTable()
        {
            Shutdown();
        }

        LE_NO_COPYMOVE(FCObjectEntryTable);

        void Initialize(int32 InMaxElements);

        void Shutdown();

        void EnsureCommitted(int32 Index);

        FORCEINLINE const FCObjectEntry* GetItem(int32 Index) const
        {
            return (uint32)Index < (uint32)NumCommitted.load(std::memory_order_acquire) ? &Entries[Index] : nullptr;
        }

        FORCEINLINE FCObjectEntry* GetItem(int32 Index)
        {
            return (uint32)Index < (uint32)NumCommitted.load(std::memory_order_acquire) ? &Entries[Index] : nullptr;
        }

        FORCEINLINE int32 GetMaxElements() const { return MaxElements; }
        FORCEINLINE int32 GetNumElements() const { return NumElements.load(std::memory_order_acquire); }

        // An index never handed out before, or kIndexNone once every slot has been.
        int32 ClaimFreshIndex()
        {
            int32 Index = NumElements.load(std::memory_order_relaxed);
            do
            {
                if (Index >= MaxElements)
                {
                    return Constants::kIndexNone;
                }
            }
            while (!NumElements.compare_exchange_weak(Index, Index + 1, std::memory_order_acq_rel, std::memory_order_relaxed));
            return Index;
        }
    };
        
    class FCObjectArray
    {
    private:

        // Reserved as address space up front, so the cap costs nothing until objects reach it.
        static constexpr int32      MaxObjects = 4'194'304;

        // Delays slot reuse so a stale reference meets an empty slot, not an address-identical stranger.
        static constexpr int32      QuarantineCapacity = 1024;

        // Freed slots go back to the freeing thread's shard, so threads creating and destroying objects do not share a lock.
        static constexpr int32      SlotShardCount = 16;

        struct alignas(64) FSlotShard
        {
            FMutex          Mutex;
            TVector<int32>  FreeIndices;
            TVector<int32>  QuarantinedIndices;
            int32           QuarantineCursor = 0;
        };

        FCObjectEntryTable          EntryTable;
        mutable FSlotShard          SlotShards[SlotShardCount];

        // Objects whose last strong reference went, destroyed at the next drain on the game thread rather than inside the release.
        FMutex                      PendingDestroyMutex;
        TVector<CObjectBase*>       PendingDestroys;

        // Written by a script reload on the game thread and read by weak resolves on any thread.
        mutable FSharedMutex        RedirectMutex;
        THashMap<FObjectHandle, FObjectHandle> ReinstanceRedirects;
        TAtomic<bool>               bHasRedirects{ false };

        TVector<IObjectReferenceProvider*> ReferenceProviders;
        bool                        bInitialized = false;
        TAtomic<bool>               bShuttingDown{ false };
    
    public:
        FCObjectArray() = default;
        ~FCObjectArray() = default;

        LE_NO_COPYMOVE(FCObjectArray);

        void AllocateObjectPool();

        // Arms the shutdown guard so releasing the root set stops destroying objects individually. Idempotent.
        void BeginShutdown();

        void Shutdown();

        FObjectHandle AllocateObject(CObjectBase* Object);

        void DeallocateObject(int32 Index);

        CObjectBase* ResolveHandle(const FObjectHandle& Handle) const;

        // Points every future resolve of each old handle at its replacement, so weak references follow a reinstanced object.
        void AddReinstanceRedirects(const THashMap<FObjectHandle, FObjectHandle>& Redirects);

    private:

        CObjectBase* ResolveRedirect(const FObjectHandle& Handle) const;

        bool IsGone(const FCObjectEntry* Item, const CObjectBase* Object) const;

        FSlotShard& SlotShardForThisThread() const;

        // Only once no fresh index is left, since capacity beats the quarantine window.
        int32 ReclaimQuarantinedIndex();

    public:

        CObjectBase* GetObjectByIndex(int32 Index) const;

        FObjectHandle GetHandleByObject(const CObjectBase* Object) const;

        FObjectHandle GetHandleByIndex(int32 Index) const;

        // False once Object's slot has been recycled to someone else, so a stale reference is dropped not applied.
        bool OwnsSlot(const CObjectBase* Object, const FCObjectEntry* Item, const char* Site) const;

        void ReportUnbalancedRelease(const char* Site, const CObjectBase* Object) const;

        // Frees Object once its claim is won, which unforced needs no strong reference left and forced takes regardless.
        bool DestroyClaimed(CObjectBase* Object, bool bForced, const char* Site);

        // What a release that left no strong reference does, which spares an export its package still has to save.
        bool DestroyReleased(CObjectBase* Object);

        // Destroys until nothing is queued, cascades included.
        void FlushPendingDestroys();

        // The same for the queued objects Filter accepts, for a caller that cannot wait for the frame to end. The rest may still be in use up the stack.
        void FlushPendingDestroys(TFunctionRef<bool(const CObjectBase*)> Filter);

        // Entries outlive every object, so a reference caching one refcounts without touching object memory.
        FCObjectEntry* GetEntry(const CObjectBase* Object) const;

        // Releases through the entry rather than the object, and destroys at zero.
        bool ReleaseStrongRefEntry(FCObjectEntry* Entry, uint32 GenerationTag);

        bool ReleaseStrongRef(CObjectBase* Object);

        // The only safe weak to strong upgrade, serialized with the destroy decision, and null once the slot was freed or reused.
        CObjectBase* TryAddStrongRef(const FObjectHandle& Handle);

        // Claims the destroy for the shutdown sweep, which frees the object itself rather than via ForceDestroy.
        bool TryClaimDestroyForShutdown(CObjectBase* Object);

        int32 GetStrongRefCountByIndex(int32 Index) const;

        int32 GetNumAliveObjects() const;

        int32 GetMaxObjects() const;

        FORCEINLINE bool IsShuttingDown() const { return bShuttingDown.load(std::memory_order_acquire); }

        // The holders the reflected graph cannot reach on its own, such as an ECS registry or an editor selection.
        NODISCARD TVector<IObjectReferenceProvider*>& GetReferenceProviders() { return ReferenceProviders; }
    
        template<typename Func>
        requires std::is_invocable_v<Func, CObjectBase*, int32>
        void ForEachObject(Func&& Function) const
        {
            const int32 MaxElements = EntryTable.GetNumElements();
            for (int32 Index = 0; Index < MaxElements; ++Index)
            {
                const FCObjectEntry* Entry = EntryTable.GetItem(Index);
                if (!Entry || !Entry->GetObj())
                {
                    continue;
                }
                if constexpr (std::is_same_v<std::invoke_result_t<Func, CObjectBase*, int32>, bool>)
                {
                    if (!Invoke(Function, Entry->GetObj(), Index))
                    {
                        break;
                    }
                }
                else
                {
                    Invoke(Function, Entry->GetObj(), Index);
                }
            }
        }
    };

    RUNTIME_API void AllocateObjectPool();
    RUNTIME_API void BeginShutdown();
    RUNTIME_API void Shutdown();
    RUNTIME_API FObjectHandle AllocateObject(CObjectBase* Object);
    RUNTIME_API void DeallocateObject(int32 Index);
    RUNTIME_API void AddReinstanceRedirects(const THashMap<FObjectHandle, FObjectHandle>& Redirects);
    RUNTIME_API FObjectHandle GetHandleByIndex(int32 Index);
    RUNTIME_API bool ReleaseStrongRef(CObjectBase* Object);
    RUNTIME_API void FlushPendingDestroys();
    RUNTIME_API void FlushPendingDestroys(TFunctionRef<bool(const CObjectBase*)> Filter);
    RUNTIME_API bool ConditionalDestroy(CObjectBase* Object);
    RUNTIME_API bool ForceDestroy(CObjectBase* Object);
    RUNTIME_API bool TryClaimDestroyForShutdown(CObjectBase* Object);
    RUNTIME_API int32 GetStrongRefCountByIndex(int32 Index);
    RUNTIME_API int32 GetNumAliveObjects();
    RUNTIME_API int32 GetMaxObjects();
    RUNTIME_API bool IsShuttingDown();
    RUNTIME_API TVector<IObjectReferenceProvider*>& GetReferenceProviders();

    // Downgrades the stale-reference assert to a log for this thread, for tests that stage one on purpose.
    class FScopedStaleReferenceTolerance
    {
    public:
        RUNTIME_API FScopedStaleReferenceTolerance();
        RUNTIME_API ~FScopedStaleReferenceTolerance();

        LE_NO_COPYMOVE(FScopedStaleReferenceTolerance);

        static RUNTIME_API bool IsTolerated();
    };
}
