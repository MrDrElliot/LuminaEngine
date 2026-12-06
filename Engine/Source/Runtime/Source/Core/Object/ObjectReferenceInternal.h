#pragma once

#include "Core/LuminaMacros.h"
#include "Core/Threading/Atomic.h"
#include "ObjectHandle.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    class CObjectBase;
}

namespace Lumina::Object::Internal
{
    // The entry table sits on this alignment, so an entry address is a run of offset bits and a run of base bits with zeros between.
    inline constexpr uint32 kEntryTableAlignShift = 36;
    inline constexpr uint32 kEntryOffsetBits = 26;
    inline constexpr uint64 kEntryOffsetMask = (1ull << kEntryOffsetBits) - 1;
    inline constexpr uint32 kUserAddressBits = 47;
    inline constexpr uint64 kEntryBaseMask = (1ull << (kUserAddressBits - kEntryTableAlignShift)) - 1;

    // A strong reference packs both address runs below the generation tag, which keeps 27 bits of the entry's generation.
    inline constexpr uint32 kStrongRefGenerationShift = kEntryOffsetBits + (kUserAddressBits - kEntryTableAlignShift);
    inline constexpr uint32 kStrongRefGenerationMask = (1u << (64 - kStrongRefGenerationShift)) - 1;

    // Marks a reference to an object that has no entry yet, which holds the object's own address instead.
    inline constexpr uint64 kStrongRefUnregisteredBit = 1;

    struct alignas(16) FCObjectEntry
    {
        FCObjectEntry() = default;

        static constexpr int32 DestroyClaimed = INT32_MIN;

        CObjectBase* Object = nullptr;
        TAtomic<int32> Generation{0};
        TAtomic<int32> StrongRefCount{0};

        FCObjectEntry(FCObjectEntry&&) = delete;
        ~FCObjectEntry() = default;
        FCObjectEntry(const FCObjectEntry&) = delete;
        FCObjectEntry& operator=(FCObjectEntry&&) = delete;
        FCObjectEntry& operator=(const FCObjectEntry&) = delete;

        FORCEINLINE CObjectBase* GetObj() const
        {
            return Object;
        }

        FORCEINLINE void SetObj(CObjectBase* InObject)
        {
            Object = InObject;
        }

        bool AddStrongRefIfAlive()
        {
            int32 PrevCount = StrongRefCount.load(std::memory_order_acquire);
            do
            {
                if (PrevCount < 0)
                {
                    return false;
                }
            }
            while (!StrongRefCount.compare_exchange_weak(PrevCount, PrevCount + 1,
                std::memory_order_acq_rel, std::memory_order_acquire));
            return true;
        }

        // For a copy of a reference already held, whose count cannot be zero or claimed, so no retry loop is needed.
        void AddStrongRefFromHolder()
        {
            StrongRefCount.fetch_add(1, std::memory_order_relaxed);
        }

        // Negative once a destroy is claimed, which is before the object is freed.
        bool IsDestroyClaimed() const
        {
            return StrongRefCount.load(std::memory_order_relaxed) < 0;
        }

        bool ReleaseStrongRef(int32& OutNewCount)
        {
            int32 PrevCount = StrongRefCount.load(std::memory_order_relaxed);
            do
            {
                if (PrevCount <= 0)
                {
                    OutNewCount = 0;
                    return false;
                }
            }
            while (!StrongRefCount.compare_exchange_weak(PrevCount, PrevCount - 1,
                std::memory_order_acq_rel, std::memory_order_relaxed));
            OutNewCount = PrevCount - 1;
            return true;
        }

        bool TryClaimDestroyIfUnreferenced()
        {
            int32 Expected = 0;
            return StrongRefCount.compare_exchange_strong(Expected, DestroyClaimed,
                std::memory_order_acq_rel, std::memory_order_relaxed);
        }

        bool TryClaimDestroyForced()
        {
            int32 PrevCount = StrongRefCount.load(std::memory_order_relaxed);
            do
            {
                if (PrevCount == DestroyClaimed)
                {
                    return false;
                }
            }
            while (!StrongRefCount.compare_exchange_weak(PrevCount, DestroyClaimed,
                std::memory_order_acq_rel, std::memory_order_relaxed));
            return true;
        }

        int32 GetStrongRefCount() const
        {
            const int32 Count = StrongRefCount.load(std::memory_order_relaxed);
            return Count > 0 ? Count : 0;
        }

        int32 GetGeneration() const
        {
            return Generation.load(std::memory_order_acquire);
        }

        void IncrementGeneration()
        {
            Generation.fetch_add(1, std::memory_order_release);
        }

        void ResetRefCount()
        {
            StrongRefCount.store(0, std::memory_order_relaxed);
        }
    };

    static_assert(sizeof(FCObjectEntry) == 16, "A strong reference relies on entries being 16-byte aligned and dense.");

    FORCEINLINE uint32 MakeGenerationTag(int32 Generation)
    {
        return (uint32)Generation & kStrongRefGenerationMask;
    }

    FORCEINLINE uint64 PackStrongRef(const FCObjectEntry* Entry, int32 Generation)
    {
        const uint64 Address = (uint64)(uintptr_t)Entry;
        return (Address & kEntryOffsetMask)
            | ((Address >> kEntryTableAlignShift) << kEntryOffsetBits)
            | ((uint64)MakeGenerationTag(Generation) << kStrongRefGenerationShift);
    }

    FORCEINLINE FCObjectEntry* UnpackStrongRefEntry(uint64 Bits)
    {
        const uint64 Base = (Bits >> kEntryOffsetBits) & kEntryBaseMask;
        return (FCObjectEntry*)(uintptr_t)((Bits & kEntryOffsetMask) | (Base << kEntryTableAlignShift));
    }

    FORCEINLINE uint32 UnpackStrongRefGeneration(uint64 Bits)
    {
        return (uint32)(Bits >> kStrongRefGenerationShift);
    }

    RUNTIME_API CObjectBase* ResolveHandle(const FObjectHandle& Handle);
    RUNTIME_API FObjectHandle GetHandleByObject(const CObjectBase* Object);
    RUNTIME_API FCObjectEntry* GetEntry(const CObjectBase* Object);
    RUNTIME_API bool ReleaseStrongRefEntry(FCObjectEntry* Entry, uint32 GenerationTag);
    RUNTIME_API CObjectBase* TryAddStrongRef(const FObjectHandle& Handle);
}
