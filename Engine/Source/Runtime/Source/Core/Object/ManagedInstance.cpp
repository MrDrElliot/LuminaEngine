#include "RuntimePCH.h"
#include "ManagedInstance.h"

#include "Containers/Vector.h"
#include "Core/Assertions/Assert.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"
#include "Log/Log.h"
#include "Lumina.h"
#include "Memory/Memory.h"
#include "ObjectBase.h"

namespace Lumina
{
    namespace
    {
        // Comparing against a probe keeps the check meaningful when a field is added, if mirrored here too.
        struct FObjectBaseLayoutProbe
        {
            virtual ~FObjectBaseLayoutProbe() = default;

            EObjectFlags Flags;
            CClass*      Class;
            CPackage*    Package;
            FName        Name;
            FGuid        Guid;
            int32        InternalIndex;
            int32        LoaderIndex;
        };
    }

    // Exactly one cache line. Every object in the engine is one of these.
    static_assert(sizeof(CObjectBase) == 64, "CObjectBase left its cache line; re-check the member order.");

    static_assert(sizeof(CObjectBase) == sizeof(FObjectBaseLayoutProbe),
        "ManagedInstanceSlot grew CObjectBase instead of fitting the padding after ObjectFlags. Re-check the "
        "field order in Core/Object/ObjectBase.h before accepting a larger object.");

    // A GC handle with what kind it is above the address bits, one word so a reader without the lock never pairs one instance's handle with another's kind.
    struct FTaggedHandle
    {
        static constexpr uint64 ScriptTwinBit = 1ull << 62;  // a script's own instance, which a weak wrapper may not displace
        static constexpr uint64 WeakTwinBit   = 1ull << 63;  // a twin C# adopted, alive only while C# references it
        static constexpr uint64 TagMask       = ScriptTwinBit | WeakTwinBit;

        uint64 Bits = 0;

        static FTaggedHandle Make(void* Handle, uint64 Tags)
        {
            DEBUG_ASSERT((reinterpret_cast<uintptr_t>(Handle) & TagMask) == 0, "A GC handle uses the bits that hold its kind.");
            return { static_cast<uint64>(reinterpret_cast<uintptr_t>(Handle)) | Tags };
        }

        void* Get() const { return reinterpret_cast<void*>(static_cast<uintptr_t>(Bits & ~TagMask)); }
        bool IsScriptTwin() const { return (Bits & ScriptTwinBit) != 0; }
        bool IsWeakTwin() const { return (Bits & WeakTwinBit) != 0; }
    };

    // Changed only under the table's lock and read without it.
    class FManagedInstanceTable
    {
    public:

        static FManagedInstanceTable& Get()
        {
            static FManagedInstanceTable Instance;
            return Instance;
        }

        void SetFreeHandleFn(ManagedInstances::FFreeHandleFn Fn)
        {
            FreeHandleFn = Fn;
        }

        void SetIsHandleAliveFn(ManagedInstances::FIsHandleAliveFn Fn)
        {
            IsHandleAliveFn = Fn;
        }

        void* Find(const CObjectBase* Object) const
        {
            if (Object != nullptr && Object->ManagedInstanceSlot != Constants::kIndexNone && !IsValidSlot(Object->ManagedInstanceSlot))
            {
                ReportBadSlot("Find", Object, Object->ManagedInstanceSlot);
                return nullptr;
            }
            return Read(Object).Get();
        }

        void* FindSettled(const CObjectBase* Object, bool bWantsScriptTwin) const
        {
            const FTaggedHandle Found = Read(Object);
            return Found.IsWeakTwin() || (bWantsScriptTwin && !Found.IsScriptTwin()) ? nullptr : Found.Get();
        }

        uint32 GetHandleGeneration() const
        {
            return HandleGeneration.load(std::memory_order_relaxed);
        }

        void* FindScriptTwin(const CObjectBase* Object) const
        {
            const FTaggedHandle Found = Read(Object);
            if (!Found.IsScriptTwin() || (Found.IsWeakTwin() && IsHandleAliveFn != nullptr && !IsHandleAliveFn(Found.Get())))
            {
                return nullptr;
            }
            return Found.Get();
        }

        bool AdoptScriptTwin(CObjectBase* Object, void* WeakHandle, int32 HandedReferences)
        {
            if (Object == nullptr || WeakHandle == nullptr || Object->ManagedInstanceSlot == Constants::kIndexNone)
            {
                return false;
            }

            NoteMutation();

            void* Replaced = nullptr;
            {
                FScopeLock Lock(Mutex);

                const FTaggedHandle Current = Read(Object);
                if (!Current.IsScriptTwin() || Current.IsWeakTwin() || Object->GetStrongRefCount() != HandedReferences)
                {
                    return false;
                }
                HandleGeneration.fetch_add(1u, std::memory_order_relaxed);
                Replaced = Current.Get();
                SlotAt(Object->ManagedInstanceSlot).Publish(Object, FTaggedHandle::Make(WeakHandle, FTaggedHandle::ScriptTwinBit | FTaggedHandle::WeakTwinBit));
            }

            FreeHandle(Replaced);
            return true;
        }

        bool IsScriptTwin(const CObjectBase* Object) const
        {
            return Read(Object).IsScriptTwin();
        }

        void Set(CObjectBase* Object, void* Handle, bool bScriptTwin)
        {
            if (Object == nullptr)
            {
                return;
            }

            if (Handle == nullptr)
            {
                Release(Object);
                return;
            }

            // A weak wrapper must never take the slot from a script's own instance, or the script goes dark.
            if (!bScriptTwin && IsScriptTwin(Object))
            {
                FreeHandle(Handle);
                return;
            }

            NoteMutation();

            // Freeing re-enters the managed runtime, so it happens after the lock is dropped.
            void* Replaced = nullptr;
            const FTaggedHandle Tagged = FTaggedHandle::Make(Handle, bScriptTwin ? FTaggedHandle::ScriptTwinBit : 0);
            {
                FScopeLock Lock(Mutex);

                const int32 Existing = Object->ManagedInstanceSlot;
                if (Existing != Constants::kIndexNone && !IsValidSlot(Existing))
                {
                    ReportBadSlot("Set", Object, Existing);
                    Object->ManagedInstanceSlot = Constants::kIndexNone;
                }

                if (Object->ManagedInstanceSlot != Constants::kIndexNone)
                {
                    // Replacing an instance (the previous wrapper was collected, or was the wrong type).
                    HandleGeneration.fetch_add(1u, std::memory_order_relaxed);
                    FSlot& Slot = SlotAt(Object->ManagedInstanceSlot);
                    Replaced = Slot.Load().Get();
                    Slot.Publish(Object, Tagged);
                }
                else
                {
                    const int32 Slot = AcquireSlot();
                    SlotAt(Slot).Publish(Object, Tagged);
                    Object->ManagedInstanceSlot = Slot;
                    ++LiveCount;
                }
            }

            FreeHandle(Replaced);
        }

        void Release(CObjectBase* Object)
        {
            if (Object == nullptr || Object->ManagedInstanceSlot == Constants::kIndexNone)
            {
                return;
            }

            NoteMutation();

            void* Released = nullptr;
            {
                FScopeLock Lock(Mutex);

                const int32 Slot = Object->ManagedInstanceSlot;
                Object->ManagedInstanceSlot = Constants::kIndexNone;

                // A slot the table never handed out must not reach FreeSlots; it would be reissued as a valid one.
                if (!IsValidSlot(Slot))
                {
                    ReportBadSlot("Release", Object, Slot);
                    return;
                }

                HandleGeneration.fetch_add(1u, std::memory_order_relaxed);
                Released = SlotAt(Slot).Load().Get();
                SlotAt(Slot).Publish(nullptr, {});
                FreeSlots.Add(Slot);
                --LiveCount;
            }

            FreeHandle(Released);
        }

        void ReleaseAll()
        {
            NoteMutation();

            TVector<void*> Released;
            {
                FScopeLock Lock(Mutex);

                const int32 Count = NumSlots.load(std::memory_order_relaxed);
                Released.Reserve(Count);
                HandleGeneration.fetch_add(1u, std::memory_order_relaxed);

                // Cleared through the back-reference list, so a later Find sees Constants::kIndexNone, not a recycled slot.
                for (int32 Index = 0; Index < Count; ++Index)
                {
                    FSlot& Slot = SlotAt(Index);
                    if (CObjectBase* Owner = Slot.Owner.load(std::memory_order_relaxed))
                    {
                        Owner->ManagedInstanceSlot = Constants::kIndexNone;
                        Released.Add(Slot.Load().Get());
                        Slot.Publish(nullptr, {});
                    }
                }

                NumSlots.store(0, std::memory_order_release);
                FreeSlots.Reset();
                LiveCount = 0;
            }

            for (void* Handle : Released)
            {
                FreeHandle(Handle);
            }
        }

        int32 GetLiveCount() const { FScopeLock Lock(Mutex); return LiveCount; }
        int32 GetSlotCapacity() const { return NumSlots.load(std::memory_order_acquire); }

    private:

        struct FSlot
        {
            TAtomic<uint64>       Handle{0};
            TAtomic<CObjectBase*> Owner{nullptr};  // so ReleaseAll can clear slot indices, and a reader can tell a reissued slot

            FTaggedHandle Load() const { return { Handle.load(std::memory_order_acquire) }; }

            // A new owner is published before its handle, so a reader that sees the handle also sees whose it is.
            void Publish(CObjectBase* NewOwner, FTaggedHandle NewHandle)
            {
                if (Owner.load(std::memory_order_relaxed) != NewOwner)
                {
                    Handle.store(0, std::memory_order_relaxed);
                    Owner.store(NewOwner, std::memory_order_release);
                }
                Handle.store(NewHandle.Bits, std::memory_order_release);
            }
        };

        static constexpr int32 kBlockShift = 10;
        static constexpr int32 kBlockSize  = 1 << kBlockShift;
        static constexpr int32 kMaxBlocks  = 1 << 12;

        bool IsValidSlot(int32 Slot) const
        {
            return Slot >= 0 && Slot < NumSlots.load(std::memory_order_acquire);
        }

        FSlot& SlotAt(int32 Slot) const
        {
            return Blocks[Slot >> kBlockShift].load(std::memory_order_acquire)[Slot & (kBlockSize - 1)];
        }

        FTaggedHandle Read(const CObjectBase* Object) const
        {
            const int32 Slot = Object != nullptr ? Object->ManagedInstanceSlot : Constants::kIndexNone;
            if (!IsValidSlot(Slot))
            {
                return {};
            }

            // Read on both sides of the owner, since the slot can leave Object and come back to it in between.
            const FSlot& Found = SlotAt(Slot);
            FTaggedHandle Handle = Found.Load();
            while (Found.Owner.load(std::memory_order_acquire) == Object)
            {
                const FTaggedHandle Again = Found.Load();
                if (Again.Bits == Handle.Bits)
                {
                    return Handle;
                }
                Handle = Again;
            }
            return {};
        }

        void NoteMutation()
        {
            if (!Threading::IsMainThread())
            {
                OffMainThreadMutations.fetch_add(1, std::memory_order_relaxed);
            }
        }

        // A temporary diagnostic, since a slot the table never issued means a stale object or a race.
        void ReportBadSlot(const char* Site, const CObjectBase* Object, int32 Slot) const
        {
            if (bReportedBadSlot.exchange(true, std::memory_order_relaxed))
            {
                return;
            }

            LOG_ERROR("ManagedInstances::{}: object {} carries slot {}, but the table has {} slots. "
                      "Object InternalIndex {}, flags {}. Caller on main thread: {}. Off-main-thread table "
                      "mutations so far: {}.",
                Site, (const void*)Object, Slot, NumSlots.load(std::memory_order_relaxed), Object->GetInternalIndex(),
                (uint32)Object->GetFlags(), Threading::IsMainThread(),
                OffMainThreadMutations.load(std::memory_order_relaxed));
        }

        int32 AcquireSlot()
        {
            if (!FreeSlots.IsEmpty())
            {
                const int32 Slot = FreeSlots.Last();
                FreeSlots.Pop();
                return Slot;
            }

            const int32 Slot = NumSlots.load(std::memory_order_relaxed);
            ASSERT(Slot < kMaxBlocks * kBlockSize, "The managed instance table is full.");

            TAtomic<FSlot*>& Block = Blocks[Slot >> kBlockShift];
            if (Block.load(std::memory_order_relaxed) == nullptr)
            {
                Block.store(Memory::NewArray<FSlot>(kBlockSize), std::memory_order_release);
            }
            NumSlots.store(Slot + 1, std::memory_order_release);
            return Slot;
        }

        void FreeHandle(void* Handle)
        {
            if (Handle != nullptr && FreeHandleFn != nullptr)
            {
                FreeHandleFn(Handle);
            }
        }

        // The render thread reaches this through the managed RenderScene bridge, so it is not game-thread only.
        mutable FMutex                    Mutex;
        TAtomic<FSlot*>                   Blocks[kMaxBlocks] = {};  // never moved or freed, so a lookup needs no lock
        TAtomic<int32>                    NumSlots{0};
        TVector<int32>                    FreeSlots;
        int32                             LiveCount = 0;
        ManagedInstances::FFreeHandleFn   FreeHandleFn = nullptr;
        ManagedInstances::FIsHandleAliveFn IsHandleAliveFn = nullptr;
        TAtomic<uint64>                   OffMainThreadMutations{0};
        TAtomic<uint32>                   HandleGeneration{1};
        mutable TAtomic<bool>             bReportedBadSlot{false};
    };

    namespace ManagedInstances
    {
        void SetFreeHandleFn(FFreeHandleFn Fn)
        {
            FManagedInstanceTable::Get().SetFreeHandleFn(Fn);
        }

        void SetIsHandleAliveFn(FIsHandleAliveFn Fn)
        {
            FManagedInstanceTable::Get().SetIsHandleAliveFn(Fn);
        }

        bool AdoptScriptTwin(CObjectBase* Object, void* WeakHandle, int32 HandedReferences)
        {
            return FManagedInstanceTable::Get().AdoptScriptTwin(Object, WeakHandle, HandedReferences);
        }

        void* Find(const CObjectBase* Object)
        {
            return FManagedInstanceTable::Get().Find(Object);
        }

        void* FindSettled(const CObjectBase* Object, bool bWantsScriptTwin)
        {
            return FManagedInstanceTable::Get().FindSettled(Object, bWantsScriptTwin);
        }

        bool IsScriptTwin(const CObjectBase* Object)
        {
            return FManagedInstanceTable::Get().IsScriptTwin(Object);
        }

        void* FindScriptTwin(const CObjectBase* Object)
        {
            return FManagedInstanceTable::Get().FindScriptTwin(Object);
        }

        uint32 GetHandleGeneration()
        {
            return FManagedInstanceTable::Get().GetHandleGeneration();
        }

        void Set(CObjectBase* Object, void* Handle, bool bScriptTwin)
        {
            FManagedInstanceTable::Get().Set(Object, Handle, bScriptTwin);
        }

        void Release(CObjectBase* Object)
        {
            FManagedInstanceTable::Get().Release(Object);
        }

        void ReleaseAll()
        {
            FManagedInstanceTable::Get().ReleaseAll();
        }

        int32 GetLiveCount()
        {
            return FManagedInstanceTable::Get().GetLiveCount();
        }

        int32 GetSlotCapacity()
        {
            return FManagedInstanceTable::Get().GetSlotCapacity();
        }
    }
}
