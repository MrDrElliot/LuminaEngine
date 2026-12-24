#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cstdio>

#include "Core/LuminaMacros.h"
#include "Core/Threading/Sync.h"
#include "Containers/FunctionRef.h"
#include "Memory.h"
#include "MemoryTracking.h"
#include "Platform/GenericPlatform.h"
#include "Platform/Platform.h"

#if defined(LE_PLATFORM_WINDOWS)
    #include <intrin.h>
#endif

namespace Lumina::Memory
{
    namespace HeapLayout
    {
        inline constexpr uint32 kGranuleShift    = 16;
        inline constexpr size_t kGranuleSize     = size_t(1) << kGranuleShift;
        inline constexpr size_t kMinBlockSize    = 16;
        inline constexpr size_t kMaxBlockSize    = kGranuleSize;
        inline constexpr uint32 kNumSizeClasses  = 80;
        inline constexpr uint32 kWordsPerGranule = uint32(kGranuleSize / kMinBlockSize / 64);
        inline constexpr uint32 kTagsPerGranule  = uint32(kGranuleSize / kMinBlockSize);

        struct FSizeClassInfo
        {
            uint32 BlockSize = 0;
            uint32 InverseBlockSize = 0;
            uint16 NumBlocks = 0;
            uint16 SlotOffset = 0;
            uint8  CacheLimit = 0;
            uint8  NumGranules = 0;
            uint8  TagShift = 0;
        };

        // Sizes step by 16 bytes up to 256, then by an eighth of the power of two below.
        constexpr uint32 GetSizeClass(size_t Size)
        {
            const size_t Last  = Size - 1;
            const uint32 Shift = uint32(std::bit_width(Last | 128)) - 4;
            return ((Shift - 4) << 3) + uint32(Last >> Shift) + 1;
        }

        constexpr std::array<FSizeClassInfo, kNumSizeClasses + 1> MakeSizeClasses()
        {
            std::array<FSizeClassInfo, kNumSizeClasses + 1> Table{};
            uint32 SlotOffset = 0;
            for (uint32 Index = 0; Index < kNumSizeClasses; ++Index)
            {
                const uint32 Shift = Index < 16 ? 4 : (Index >> 3) + 3;
                const uint32 Step  = Index < 16 ? Index + 1 : (Index & 7) + 9;

                FSizeClassInfo& Info  = Table[Index + 1];
                Info.BlockSize        = Step << Shift;
                Info.InverseBlockSize = uint32(((uint64(1) << 32) + Info.BlockSize - 1) / Info.BlockSize);
                Info.NumGranules      = Info.BlockSize <= 16 * 1024 ? 1 : Info.BlockSize <= 32 * 1024 ? 2 : 4;
                Info.NumBlocks        = uint16(Info.NumGranules * kGranuleSize / Info.BlockSize);
                Info.CacheLimit       = uint8(Info.BlockSize <= 512 ? 128 : Info.BlockSize >= 32 * 1024 ? 2 : 64 * 1024 / Info.BlockSize);
                Info.TagShift         = uint8(std::bit_width(Info.BlockSize) - 1);
                Info.SlotOffset       = uint16(SlotOffset);
                SlotOffset += Info.CacheLimit + 1u;
            }
            Table[0].SlotOffset = uint16(SlotOffset);
            return Table;
        }

        inline constexpr std::array<FSizeClassInfo, kNumSizeClasses + 1> kSizeClasses = MakeSizeClasses();
    }

    // The general purpose heap. Blocks up to 64 KiB come from pages of one block size, and each thread stacks free blocks per size, so most calls reach no shared state.
    class FPagedHeap
    {
    public:

        constexpr FPagedHeap() noexcept = default;
        LE_NO_COPYMOVE(FPagedHeap);

        // Null when the OS has no memory left to give. Alignment is a power of two.
        NODISCARD FORCEINLINE void* Allocate(size_t Size, size_t Alignment);
        NODISCARD void* Reallocate(void* Memory, size_t NewSize, size_t Alignment);
        FORCEINLINE void Free(void* Memory);

        NODISCARD size_t GetAllocationSize(const void* Memory) const;

        // Grows a large block into the free memory after it, or claims the slack a smaller one was rounded up by.
        NODISCARD bool TryExpand(void* Memory, size_t NewSize);

        // Makes everything the calling thread caches available to the others, without returning it to the OS.
        void FlushThreadCache();

        // For a thread that is ending, which also leaves its cache for the next thread to start.
        void ReleaseThreadCache();

        // Returns up to this much of the free memory no thread is holding to the OS, and says how much that was.
        size_t Trim(size_t MaxBytes);

        // How much memory stayed free the whole time since the last call, and so could be trimmed without anyone missing it.
        NODISCARD size_t TakeUnusedBytes();

        NODISCARD FHeapStats GetStats();
        void DumpStats(FILE* File);

    #if LUMINA_MEMORY_TRACKING
        // Only the thread these belong to writes them, so counting needs no locked instruction.
        struct FCategoryCounts
        {
            std::atomic<int64>  PendingBytes{ 0 };
            std::atomic<uint64> NumAllocs{ 0 };
            std::atomic<uint64> NumFrees{ 0 };
        };

        static constexpr uint32 kMaxCategories = 256;

        // The calling thread's counts by category, or null when there is no memory left to keep them in.
        NODISCARD FORCEINLINE FCategoryCounts* GetThreadCounts();
        void VisitThreadCounts(TFunctionRef<void(const FCategoryCounts*)> Visit);

        // Every block has eight bytes set aside for its owner, zero until they are set. Returns the tag this replaces.
        FORCEINLINE uint64 ExchangeTag(const void* Memory, uint64 Tag);

        // Calls Visit with every tag that is not zero, and leaves what it returns in its place.
        void VisitTags(TFunctionRef<uint64(uint64)> Visit);
    #endif

    private:

        static constexpr uint32 kNumSizeClasses = HeapLayout::kNumSizeClasses;
        static constexpr uint32 kNumRunBins     = 184;
        static constexpr uint32 kMaxCachedRuns  = 32;

        // Granule zero is never handed out, so its index can stand for nothing in every list.
        static constexpr uint32 kNone = 0;
        static constexpr uint32 kNewest = kNone - 1;

        // What starts at or covers a granule. One through kNumSizeClasses is a page of that size class.
        enum EGranuleKind : uint8
        {
            Unused,
            LargeBlock = kNumSizeClasses + 1,
            RetainedRun,
            ReleasedRun,
            NumKinds,
        };

        struct FThreadCache;

        // The shared half of a page counts free blocks above these flags, so the one atomic that returns blocks also tells which thread must act on it.
        static constexpr int64  kHeldFlag       = 1;
        static constexpr int64  kListedFlag     = 2;
        static constexpr uint32 kFreeCountShift = 2;

        // Describes the page, large block or free run starting at a granule.
        struct alignas(64) FPage
        {
            std::atomic<int64>         State{ 0 };
            std::atomic<FThreadCache*> Holder{ nullptr };
            uint32                     NumGranules = 0;
            uint32                     GranulesToHead = 0;
            uint32                     Next = kNone;
            uint32                     Previous = kNone;

            // The free runs of its pool that went unused for a longer and for a shorter time.
            uint32                     Older = kNone;
            uint32                     Newer = kNone;

            // How much of the granule's tags the OS has backed, which outlives what the granule is used for.
            uint8                      NumTagPages = 0;

            // Only the holder touches these. The blocks it counts are in HeldBits, and those other threads returned since are in SharedBits.
            uint32                     NumFree = 0;
            uint32                     Cursor = 0;
        };

        // Top points at the block handed out next, and the slot under the first block holds null, so popping needs no count.
        struct FBlockStack
        {
            void** Top;
            void** End;
        };

        // Oldest first, so each page has had time to collect more free blocks before it is used again.
        struct FPageList
        {
            std::atomic<uint32> First{ kNone };
            uint32              Last = kNone;
            uint32              Count = 0;
        };

        // Pages with free blocks that no thread holds.
        struct alignas(64) FSharedPages
        {
            FMutex    Lock;
            FPageList List;
        };

        // Free runs of granules, binned by length.
        struct FRunPool
        {
            uint32 Heads[kNumRunBins] = {};
            uint64 NonEmptyBins[(kNumRunBins + 63) / 64] = {};
            uint32 NumGranules = 0;
            uint32 Oldest = kNone;
            uint32 Newest = kNone;
        };

        // Free runs one thread keeps for itself. The lengths are apart from the rest so a search compares eight at a time.
        struct FRunCache
        {
            alignas(32) uint32 Lengths[kMaxCachedRuns];
            uint32             Firsts[kMaxCachedRuns];
            uint32             Count;
            uint32             NumGranules;
        };

        struct FThreadCache
        {
            // The kinds that are not a size class have a stack that is both empty and full, which sends them down the slow path.
            FBlockStack   Stacks[NumKinds];
            FPageList     Pages[kNumSizeClasses + 1];
            FRunCache     Runs;

            FPagedHeap*   Heap;
            FThreadCache* Next;
            FThreadCache* NextSpare;

        #if LUMINA_MEMORY_TRACKING
            FCategoryCounts Counts[kMaxCategories];
        #endif

            void*         Slots[HeapLayout::kSizeClasses[0].SlotOffset + 1];

            void** GetBottom(uint32 SizeClass) { return Slots + HeapLayout::kSizeClasses[SizeClass].SlotOffset; }
        };

        // Null as well when the thread's slot is too far out to be read directly, which the slow paths then look up.
        FORCEINLINE FThreadCache* GetNearThreadCache() const;
        FThreadCache* GetThreadCache() const;
        void SetThreadCache(FThreadCache* Cache);
        FThreadCache* AcquireThreadCache();
        void FlushCache(FThreadCache& Cache);
        void ReleaseCache(FThreadCache& Cache);
        bool Initialize();

    #if defined(LE_PLATFORM_WINDOWS)
        static void __stdcall OnThreadExit(void* Cache);
    #else
        static void OnThreadExit(void* Cache);
    #endif

        void* AllocateSlow(uint32 SizeClass);
        void* AllocateUncommon(size_t Size, size_t Alignment);
        void* AllocateLarge(size_t Size, size_t Alignment);
        void FreeSlow(void* Memory);
        void FreeLarge(uint32 First);

        uint32 TakeBlocks(FPage& Page, uint32 SizeClass, void** Slots, uint32 Wanted);
        void ReturnBlocks(FThreadCache* Cache, uint32 SizeClass, void* const* Blocks, uint32 Count);
        uint32 ReturnHeldBlocks(FThreadCache& Cache, uint32 SizeClass, FPage& Page, void* const* Blocks, uint32 Count);
        void ReturnSharedBlocks(FThreadCache* Cache, uint32 SizeClass, FPage& Page, void* const* Blocks, uint64 Which);

        // Pages the calling thread holds.
        FPage* FindPage(FThreadCache& Cache, uint32 SizeClass);
        FPage* MakePage(FThreadCache& Cache, uint32 SizeClass);
        void HoldPage(FThreadCache& Cache, FPage& Page, uint32 SizeClass);
        void DropPage(FThreadCache& Cache, FPage& Page, uint32 SizeClass);
        void CollectSharedBlocks(FPage& Page, uint32 SizeClass);
        void ReleaseIfAllFree(FThreadCache& Cache, FPage& Page, uint32 SizeClass);

        // Pages no thread holds.
        FPage* TakeSharedPage(uint32 SizeClass);
        void SharePage(FThreadCache* Cache, FPage& Page, uint32 SizeClass);
        void ReleaseIfSharedAndAllFree(FThreadCache* Cache, FPage& Page, uint32 SizeClass);

        void AppendPage(FPageList& List, FPage& Page);
        void RemovePage(FPageList& List, FPage& Page);
        void ReleasePage(FThreadCache* Cache, FPage& Page);

        uint32 AllocateCachedRun(FThreadCache& Cache, uint32 NumGranules);
        void FreeCachedRun(FThreadCache* Cache, uint32 First, uint32 NumGranules);
        void FlushOldestRuns(FRunCache& Runs, uint32 Count);

        uint32 AllocateRun(uint32 NumGranules, uint32 Alignment = 1);
        uint32 AllocateRetainedRuns(uint32 NumGranules, uint32* Firsts, uint32 MaxCount);
        void FreeRuns(const uint32* Firsts, const uint32* Lengths, uint32 Count);
        bool ExpandRun(uint32 First, uint32 NumGranules);

        // These expect ArenaLock to be held.
        uint32 TakeRun(EGranuleKind Kind, uint32 NumGranules, uint32 Alignment);
        void InsertRun(EGranuleKind Kind, uint32 First, uint32 NumGranules, uint32 Older = kNewest);
        void RemoveRun(EGranuleKind Kind, uint32 First);
        bool ExtendFrontier(uint32 NumGranules);

        bool Commit(void* Memory, size_t Bytes);
        bool CommitRun(uint32 First, uint32 NumGranules);
        uint32 DecommitOldestRun(uint32 MaxGranules);
        bool CommitTags(uint32 First, uint32 NumGranules, uint32 TagsPerGranule);
        void DecommitTags(uint32 First, uint32 NumGranules);

        FRunPool& GetPool(EGranuleKind Kind) { return Kind == RetainedRun ? Retained : Released; }
        uint32 GetIndex(const FPage& Page) const { return uint32(&Page - Pages); }
        uint8* GetMemory(uint32 Granule) const { return Base + (size_t(Granule) << HeapLayout::kGranuleShift); }
        std::atomic<uint64>* GetSharedBits(const FPage& Page) const { return SharedBits + size_t(GetIndex(Page)) * HeapLayout::kWordsPerGranule; }
        uint64* GetHeldBits(const FPage& Page) const { return HeldBits + size_t(GetIndex(Page)) * HeapLayout::kWordsPerGranule; }
        uint8 GetKind(uint32 Granule) const { return Kinds[Granule].load(std::memory_order_relaxed); }
        void SetKind(uint32 Granule, uint8 Kind) { Kinds[Granule].store(Kind, std::memory_order_release); }

        // Written once by the first allocation, so the line these share stays in every core's cache.
        uint8*               Base = nullptr;
        size_t               ArenaSize = 0;
        std::atomic<uint8>*  Kinds = nullptr;
        FPage*               Pages = nullptr;
        std::atomic<uint64>* SharedBits = nullptr;
        uint64*              HeldBits = nullptr;
        std::atomic<uint64>* Tags = nullptr;
        std::atomic<uint32>  NearSlotOffset{ 0 };
        std::atomic<uint32>  ThreadSlot{ 0 };
        uint32               ExitSlot = 0;

        alignas(64) FMutex   ThreadLock;
        FThreadCache*        AllCaches = nullptr;
        FThreadCache*        SpareCaches = nullptr;

        alignas(64) FMutex   ArenaLock;
        uint32               Frontier = 1;
        uint32               NumDescribed = 0;
        std::atomic<size_t>  CommittedBytes{ 0 };
        uint32               FewestRetained = 0;
        FRunPool             Retained;
        FRunPool             Released;

        FSharedPages         SharedPages[kNumSizeClasses + 1];
    };

    FORCEINLINE FPagedHeap::FThreadCache* FPagedHeap::GetNearThreadCache() const
    {
    #if defined(LE_PLATFORM_WINDOWS)
        // The OS keeps a thread's first slots in the block the segment register points at, one load away.
        const uint32 Offset = NearSlotOffset.load(std::memory_order_acquire);
        return Offset != 0 ? reinterpret_cast<FThreadCache*>(__readgsqword(Offset)) : nullptr;
    #else
        return GetThreadCache();
    #endif
    }

    FORCEINLINE void* FPagedHeap::Allocate(size_t Size, size_t Alignment)
    {
        // A size that is a multiple of the alignment gets blocks that all land on it, since pages start on a granule.
        if (Alignment > HeapLayout::kMinBlockSize && Size <= HeapLayout::kMaxBlockSize)
        {
            if (Alignment > HeapLayout::kMaxBlockSize) [[unlikely]]
            {
                return AllocateUncommon(Size, Alignment);
            }
            Size = (Size + Alignment - 1) & ~(Alignment - 1);
        }
        // Zero wraps around, so this one compare finds both it and the large sizes.
        if (Size - 1 >= HeapLayout::kMaxBlockSize) [[unlikely]]
        {
            return AllocateUncommon(Size, Alignment);
        }

        const uint32 SizeClass = HeapLayout::GetSizeClass(Size);
        if (FThreadCache* Cache = GetNearThreadCache()) [[likely]]
        {
            FBlockStack& Stack = Cache->Stacks[SizeClass];
            if (void* Block = *Stack.Top) [[likely]]
            {
                --Stack.Top;
                return Block;
            }
        }
        return AllocateSlow(SizeClass);
    }

    FORCEINLINE void FPagedHeap::Free(void* Memory)
    {
        const size_t Offset = size_t(static_cast<uint8*>(Memory) - Base);
        if (Offset < ArenaSize) [[likely]]
        {
            if (FThreadCache* Cache = GetNearThreadCache()) [[likely]]
            {
                FBlockStack& Stack = Cache->Stacks[GetKind(uint32(Offset >> HeapLayout::kGranuleShift))];
                if (Stack.Top != Stack.End) [[likely]]
                {
                    *++Stack.Top = Memory;
                    return;
                }
            }
        }
        FreeSlow(Memory);
    }

#if LUMINA_MEMORY_TRACKING
    FORCEINLINE FPagedHeap::FCategoryCounts* FPagedHeap::GetThreadCounts()
    {
        FThreadCache* Cache = GetNearThreadCache();
        if (Cache == nullptr) [[unlikely]]
        {
            Cache = GetThreadCache();
            Cache = Cache != nullptr ? Cache : AcquireThreadCache();
        }
        return Cache != nullptr ? Cache->Counts : nullptr;
    }

    FORCEINLINE uint64 FPagedHeap::ExchangeTag(const void* Memory, uint64 Tag)
    {
        const size_t Offset = size_t(static_cast<const uint8*>(Memory) - Base);
        if (Offset >= ArenaSize) [[unlikely]]
        {
            return 0;
        }
        const uint32 Granule = uint32(Offset >> HeapLayout::kGranuleShift);
        const uint8  Kind    = GetKind(Granule);
        if (Kind == Unused || Kind > LargeBlock) [[unlikely]]
        {
            return 0;
        }
        // Blocks start at least this power of two apart, so the shift tells them apart without a division.
        const uint32 Index = Kind != LargeBlock ? uint32(Offset & (HeapLayout::kGranuleSize - 1)) >> HeapLayout::kSizeClasses[Kind].TagShift : 0;
        std::atomic<uint64>& Slot = Tags[size_t(Granule) * HeapLayout::kTagsPerGranule + Index];
        const uint64 Previous = Slot.load(std::memory_order_relaxed);
        Slot.store(Tag, std::memory_order_relaxed);
        return Previous;
    }
#endif

    // The one every Memory:: function uses.
    FPagedHeap& GetHeap();
}
