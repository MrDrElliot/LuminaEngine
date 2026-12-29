#include "RuntimePCH.h"
#include "PagedHeap.h"

#include <cstring>
#include <immintrin.h>
#include <utility>

#include "Core/Assertions/Assert.h"
#include "Core/Math/Scalar.h"
#include "Core/Templates/Align.h"
#include "Core/Threading/Thread.h"
#include "Memory.h"

#if defined(LE_PLATFORM_WINDOWS)
    #include <Windows.h>
    #include <winternl.h>
#else
    #include <pthread.h>
#endif

namespace Lumina::Memory
{
    using namespace HeapLayout;

    namespace
    {
        constexpr uint32 kMaxGranules      = 1u << 24;
        constexpr uint32 kMinGranules      = 1u << 16;
        // The tables beside the arena are backed this many granules at a time, which fills whole OS pages in each.
        constexpr uint32 kDescribeStep     = 4096;
        // Small requests still ask the OS for 4 MiB, and what they leave over serves the next ones.
        constexpr uint32 kCommitStep       = 64;
        // Free memory past this and a quarter of what is in use goes back to the OS at once, without waiting to be trimmed.
        constexpr uint32 kMinRetained      = 4096;
        constexpr uint32 kMinDecommitted   = 256;
        constexpr uint32 kMaxDecommittedRuns = 16;
        constexpr uint32 kMaxCachedGranules = 64;
        constexpr uint32 kPagesPerRefill   = 8;
        constexpr uint32 kMaxHeldPages     = 256;
        constexpr uint32 kFirstCacheLimit  = 8;
        // Blocks go back to their pages this many at a time, so a set of them fits one mask.
        constexpr uint32 kMaxReturned      = 64;
        constexpr size_t kTagPageSize      = 4096;
        constexpr size_t kTagBytes         = LUMINA_MEMORY_TRACKING ? kTagsPerGranule * sizeof(uint64) : 0;

        constexpr uint32 GetRunBin(uint32 NumGranules)
        {
            if (NumGranules < 8)
            {
                return NumGranules;
            }
            const uint32 Shift = uint32(std::bit_width(NumGranules)) - 4;
            return (Shift << 3) + (NumGranules >> Shift);
        }

        [[noreturn]] FORCENOINLINE void ReportBadFree(const void* Memory, const char* Problem)
        {
            PANIC("Heap corruption. The pointer {} {}.", Memory, Problem);
            std::abort();
        }

        FORCEINLINE uint32 GetBlockIndex(const FSizeClassInfo& Info, const uint8* PageMemory, const void* Block)
        {
            const uint32 Offset = uint32(static_cast<const uint8*>(Block) - PageMemory);
            const uint32 Index  = uint32((uint64(Offset) * Info.InverseBlockSize) >> 32);
            if (Index * Info.BlockSize != Offset || Index >= Info.NumBlocks) [[unlikely]]
            {
                ReportBadFree(Block, "is not the start of a block");
            }
            return Index;
        }

        // Stacks 64 consecutive blocks below End, the first of them on top.
        FORCEINLINE void StackWholeWord(void** End, uint8* First, size_t BlockSize)
        {
            const int64 Size = int64(BlockSize);
            __m256i Blocks = _mm256_add_epi64(_mm256_set1_epi64x(reinterpret_cast<int64>(First)), _mm256_set_epi64x(0, Size, Size * 2, Size * 3));
            const __m256i Step = _mm256_set1_epi64x(Size * 4);
            for (void** Slot = End - 4; Slot >= End - 64; Slot -= 4)
            {
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(Slot), Blocks);
                Blocks = _mm256_add_epi64(Blocks, Step);
            }
        }

        // Which entries from First on equal Value. Entries is padded to a multiple of eight.
        FORCEINLINE uint64 FindEqual(const uint32* Entries, uint32 First, uint32 Count, uint32 Value)
        {
            const __m256i Wanted = _mm256_set1_epi32(int32(Value));
            uint64 Equal = 0;
            for (uint32 Index = First & ~7u; Index < Count; Index += 8)
            {
                const __m256i Same = _mm256_cmpeq_epi32(_mm256_load_si256(reinterpret_cast<const __m256i*>(Entries + Index)), Wanted);
                Equal |= uint64(uint32(_mm256_movemask_ps(_mm256_castsi256_ps(Same)))) << Index;
            }
            return Equal;
        }
    }

    static_assert(GetSizeClass(kMaxBlockSize) == kNumSizeClasses);

    // Thread caches

    FPagedHeap::FThreadCache* FPagedHeap::GetThreadCache() const
    {
        const uint32 Slot = ThreadSlot.load(std::memory_order_acquire);
        if (Slot == 0)
        {
            return nullptr;
        }
    #if defined(LE_PLATFORM_WINDOWS)
        if (NearSlotOffset.load(std::memory_order_relaxed) != 0) [[likely]]
        {
            return GetNearThreadCache();
        }
        // Reading a slot clears the last error, which an allocation must leave alone.
        const DWORD LastError = GetLastError();
        void* Cache = TlsGetValue(Slot);
        SetLastError(LastError);
        return static_cast<FThreadCache*>(Cache);
    #else
        return static_cast<FThreadCache*>(pthread_getspecific(Slot));
    #endif
    }

    void FPagedHeap::SetThreadCache(FThreadCache* Cache)
    {
        const uint32 Slot = ThreadSlot.load(std::memory_order_relaxed);
    #if defined(LE_PLATFORM_WINDOWS)
        TlsSetValue(Slot, Cache);
        FlsSetValue(ExitSlot, Cache);
    #else
        pthread_setspecific(Slot, Cache);
    #endif
    }

    #if defined(LE_PLATFORM_WINDOWS)
    void __stdcall FPagedHeap::OnThreadExit(void* Cache)
    #else
    void FPagedHeap::OnThreadExit(void* Cache)
    #endif
    {
        if (Cache != nullptr)
        {
            FThreadCache& Ending = *static_cast<FThreadCache*>(Cache);
            Ending.Heap->ReleaseCache(Ending);
        }
    }

    bool FPagedHeap::Initialize()
    {
        if (ThreadSlot.load(std::memory_order_relaxed) != 0)
        {
            return true;
        }

        for (uint32 NumGranules = kMaxGranules; NumGranules >= kMinGranules; NumGranules /= 2)
        {
            const size_t NumEntries = NumGranules;
            const size_t TableBytes = NumEntries * (sizeof(FPage) + 2 * kWordsPerGranule * sizeof(uint64) + kTagBytes + sizeof(uint8));
            uint8* Tables = static_cast<uint8*>(VirtualReserve(TableBytes + (NumEntries + 1) * kGranuleSize));
            if (Tables == nullptr)
            {
                continue;
            }

            Pages      = reinterpret_cast<FPage*>(Tables);
            SharedBits = reinterpret_cast<std::atomic<uint64>*>(Pages + NumEntries);
            HeldBits   = reinterpret_cast<uint64*>(SharedBits + NumEntries * kWordsPerGranule);
            Tags       = reinterpret_cast<std::atomic<uint64>*>(HeldBits + NumEntries * kWordsPerGranule);
            Kinds      = reinterpret_cast<std::atomic<uint8>*>(reinterpret_cast<uint8*>(Tags) + NumEntries * kTagBytes);
            Base       = reinterpret_cast<uint8*>((reinterpret_cast<uintptr_t>(Tables) + TableBytes + kGranuleSize - 1) & ~(kGranuleSize - 1));
            ArenaSize  = NumEntries * kGranuleSize;

            // Slot zero stands for a heap that is not set up yet, so it is left unused if that is what the OS gives.
        #if defined(LE_PLATFORM_WINDOWS)
            ExitSlot = FlsAlloc(&FPagedHeap::OnThreadExit);
            DWORD Slot = TlsAlloc();
            Slot = Slot != 0 ? Slot : TlsAlloc();
            NearSlotOffset.store(Slot < TLS_MINIMUM_AVAILABLE ? uint32(offsetof(TEB, TlsSlots) + Slot * sizeof(void*)) : 0, std::memory_order_release);
        #else
            pthread_key_t Slot = 0;
            pthread_key_create(&Slot, &FPagedHeap::OnThreadExit);
            if (Slot == 0)
            {
                pthread_key_create(&Slot, &FPagedHeap::OnThreadExit);
            }
        #endif
            ThreadSlot.store(uint32(Slot), std::memory_order_release);
            return true;
        }
        return false;
    }

    FPagedHeap::FThreadCache* FPagedHeap::AcquireThreadCache()
    {
        FThreadCache* Cache = nullptr;
        {
            TScopeLock Lock(ThreadLock);
            if (!Initialize())
            {
                return nullptr;
            }
            Cache = SpareCaches;
            if (Cache != nullptr)
            {
                SpareCaches = Cache->NextSpare;
            }
        }

        if (Cache == nullptr)
        {
            static_assert(sizeof(FThreadCache) <= kGranuleSize);
            const uint32 Granule = AllocateRun(1);
            if (Granule == kNone)
            {
                return nullptr;
            }

            Cache = reinterpret_cast<FThreadCache*>(GetMemory(Granule));
            std::memset(static_cast<void*>(Cache), 0, sizeof(FThreadCache));
            Cache->Heap = this;
            for (uint32 Kind = 0; Kind < NumKinds; ++Kind)
            {
                const bool bSizeClass = Kind != Unused && Kind <= kNumSizeClasses;
                void** Bottom = Cache->GetBottom(bSizeClass ? Kind : Unused);
                Cache->Stacks[Kind] = { Bottom, bSizeClass ? Bottom + Math::Min<uint32>(kFirstCacheLimit, kSizeClasses[Kind].CacheLimit) : Bottom };
            }

            TScopeLock Lock(ThreadLock);
            Cache->Next = AllCaches;
            AllCaches   = Cache;
        }

        SetThreadCache(Cache);
        return Cache;
    }

    void FPagedHeap::FlushCache(FThreadCache& Cache)
    {
        for (uint32 SizeClass = 1; SizeClass <= kNumSizeClasses; ++SizeClass)
        {
            FBlockStack& Stack = Cache.Stacks[SizeClass];
            void** Bottom = Cache.GetBottom(SizeClass);
            while (Stack.Top != Bottom)
            {
                const uint32 Count = uint32(Math::Min<size_t>(size_t(Stack.Top - Bottom), kMaxReturned));
                Stack.Top -= Count;
                ReturnBlocks(&Cache, SizeClass, Stack.Top + 1, Count);
            }
            Stack.End = Bottom + Math::Min<uint32>(kFirstCacheLimit, kSizeClasses[SizeClass].CacheLimit);

            while (const uint32 First = Cache.Pages[SizeClass].First.load(std::memory_order_relaxed))
            {
                DropPage(Cache, Pages[First], SizeClass);
            }
        }
        FlushOldestRuns(Cache.Runs, Cache.Runs.Count);
    }

    void FPagedHeap::ReleaseCache(FThreadCache& Cache)
    {
        if (GetThreadCache() == &Cache)
        {
            SetThreadCache(nullptr);
        }
        FlushCache(Cache);

        TScopeLock Lock(ThreadLock);
        Cache.NextSpare = SpareCaches;
        SpareCaches     = &Cache;
    }

    void FPagedHeap::FlushThreadCache()
    {
        if (FThreadCache* Cache = GetThreadCache())
        {
            FlushCache(*Cache);
        }
    }

    void FPagedHeap::ReleaseThreadCache()
    {
        if (FThreadCache* Cache = GetThreadCache())
        {
            ReleaseCache(*Cache);
        }
    }

    // Blocks

    FORCENOINLINE void* FPagedHeap::AllocateSlow(uint32 SizeClass)
    {
        FThreadCache* Cache = GetThreadCache();
        if (Cache == nullptr)
        {
            Cache = AcquireThreadCache();
            if (Cache == nullptr)
            {
                return nullptr;
            }
        }

        FBlockStack& Stack = Cache->Stacks[SizeClass];
        if (void* Block = *Stack.Top)
        {
            --Stack.Top;
            return Block;
        }

        void** Bottom = Cache->GetBottom(SizeClass);
        const uint32 Limit = Math::Min<uint32>(uint32(Stack.End - Bottom) * 2, kSizeClasses[SizeClass].CacheLimit);
        Stack.End = Bottom + Limit;

        FPage* Page = FindPage(*Cache, SizeClass);
        if (Page == nullptr)
        {
            return nullptr;
        }
        // Half full leaves as much room for blocks that are about to be freed.
        const uint32 Count = TakeBlocks(*Page, SizeClass, Bottom + 1, Limit / 2);
        Stack.Top = Bottom + Count - 1;
        return Bottom[Count];
    }

    FORCENOINLINE void FPagedHeap::FreeSlow(void* Memory)
    {
        if (Memory == nullptr)
        {
            return;
        }
        const size_t Offset = size_t(static_cast<uint8*>(Memory) - Base);
        if (Offset >= ArenaSize)
        {
            ReportBadFree(Memory, "did not come from this heap");
        }

        const uint32 Granule = uint32(Offset >> kGranuleShift);
        const uint8  Kind    = GetKind(Granule);
        if (Kind == LargeBlock && GetMemory(Granule) == Memory)
        {
            FreeLarge(Granule);
            return;
        }
        if (Kind == Unused || Kind > kNumSizeClasses)
        {
            ReportBadFree(Memory, "is not a block in use, so it was freed twice or never allocated");
        }

        // A thread without a cache is ending or has only ever freed, and neither is worth starting one for.
        FThreadCache* Cache = GetThreadCache();
        if (Cache == nullptr)
        {
            ReturnBlocks(nullptr, Kind, &Memory, 1);
            return;
        }

        FBlockStack& Stack = Cache->Stacks[Kind];
        void** Bottom = Cache->GetBottom(Kind);
        const uint32 Limit = uint32(Stack.End - Bottom);
        if (Stack.Top != Stack.End)
        {
            *++Stack.Top = Memory;
            return;
        }
        if (Limit < kSizeClasses[Kind].CacheLimit)
        {
            Stack.End = Bottom + Math::Min<uint32>(Limit * 2, kSizeClasses[Kind].CacheLimit);
        }
        else
        {
            // The oldest half goes back, because the newest is the most likely to still be in the core's cache.
            const uint32 Count = (Limit + 1) / 2;
            ReturnBlocks(Cache, Kind, Bottom + 1, Count);
            std::memmove(Bottom + 1, Bottom + 1 + Count, (Limit - Count) * sizeof(void*));
            Stack.Top -= Count;
        }
        *++Stack.Top = Memory;
    }

    uint32 FPagedHeap::TakeBlocks(FPage& Page, uint32 SizeClass, void** Slots, uint32 Wanted)
    {
        const FSizeClassInfo& Info = kSizeClasses[SizeClass];
        const uint32 NumWords = (Info.NumBlocks + 63u) / 64u;
        const uint32 Count    = Math::Min(Wanted, Page.NumFree);
        uint64* Words = GetHeldBits(Page);
        uint8* Memory = GetMemory(GetIndex(Page));

        // Filled from the end, so the lowest address is on top and the caller walks forward through memory.
        uint32 Room = Count;
        while (Room != 0)
        {
            uint64& Word = Words[Page.Cursor];
            uint8* First = Memory + size_t(Page.Cursor) * 64 * Info.BlockSize;
            if (Word == ~uint64(0) && Room >= 64)
            {
                StackWholeWord(Slots + Room, First, Info.BlockSize);
                Room -= 64;
                Word  = 0;
            }
            for (; Word != 0 && Room != 0; Word &= Word - 1)
            {
                Slots[--Room] = First + size_t(std::countr_zero(Word)) * Info.BlockSize;
            }
            if (Word == 0)
            {
                Page.Cursor = Page.Cursor + 1 != NumWords ? Page.Cursor + 1 : 0;
            }
        }
        Page.NumFree -= Count;
        return Count;
    }

    void FPagedHeap::ReturnBlocks(FThreadCache* Cache, uint32 SizeClass, void* const* Blocks, uint32 Count)
    {
        alignas(32) uint32 Heads[kMaxReturned] = {};
        void* Shared[kMaxReturned];
        uint32 NumShared = 0;
        const bool bOneGranule = kSizeClasses[SizeClass].NumGranules == 1;
        for (uint32 Index = 0; Index < Count;)
        {
            const uint32 Granule = uint32(size_t(static_cast<uint8*>(Blocks[Index]) - Base) >> kGranuleShift);
            const uint32 Head    = bOneGranule ? Granule : Granule - Pages[Granule].GranulesToHead;
            if (Cache != nullptr && Pages[Head].Holder.load(std::memory_order_relaxed) == Cache)
            {
                Index += ReturnHeldBlocks(*Cache, SizeClass, Pages[Head], Blocks + Index, Count - Index);
                continue;
            }
            Heads[NumShared]    = Head;
            Shared[NumShared++] = Blocks[Index++];
        }

        // One visit per page however the blocks are shuffled, since every visit costs atomics on lines other threads may want.
        uint64 Pending = NumShared != 0 ? ~uint64(0) >> (kMaxReturned - NumShared) : 0;
        while (Pending != 0)
        {
            const uint32 First = uint32(std::countr_zero(Pending));
            const uint64 Same  = FindEqual(Heads, First, NumShared, Heads[First]) & Pending;
            Pending ^= Same;
            ReturnSharedBlocks(Cache, SizeClass, Pages[Heads[First]], Shared, Same);
        }
    }

    // Takes as many blocks from the front as belong to the page.
    FORCEINLINE uint32 FPagedHeap::ReturnHeldBlocks(FThreadCache& Cache, uint32 SizeClass, FPage& Page, void* const* Blocks, uint32 Count)
    {
        const FSizeClassInfo& Info = kSizeClasses[SizeClass];
        const uint8* Memory  = GetMemory(GetIndex(Page));
        const size_t NumBytes = size_t(Info.NumGranules) << kGranuleShift;
        uint64* Words = GetHeldBits(Page);
        uint32 NumReturned = 0;
        do
        {
            const void* Block  = Blocks[NumReturned];
            const uint32 Index = GetBlockIndex(Info, Memory, Block);
            const uint64 Bit   = uint64(1) << (Index & 63);
            const uint64 Word  = Words[Index >> 6];
            if (Word & Bit) [[unlikely]]
            {
                ReportBadFree(Block, "was freed twice");
            }
            Words[Index >> 6] = Word | Bit;
            ++NumReturned;
        }
        while (NumReturned != Count && size_t(static_cast<const uint8*>(Blocks[NumReturned]) - Memory) < NumBytes);

        Page.NumFree += NumReturned;
        if (Page.NumFree + (Page.State.load(std::memory_order_relaxed) >> kFreeCountShift) == Info.NumBlocks)
        {
            ReleaseIfAllFree(Cache, Page, SizeClass);
        }
        return NumReturned;
    }

    void FPagedHeap::ReturnSharedBlocks(FThreadCache* Cache, uint32 SizeClass, FPage& Page, void* const* Blocks, uint64 Which)
    {
        const FSizeClassInfo& Info = kSizeClasses[SizeClass];
        const uint8* Memory = GetMemory(GetIndex(Page));
        std::atomic<uint64>* Words = GetSharedBits(Page);
        for (uint64 Left = Which; Left != 0;)
        {
            const void* Block = Blocks[std::countr_zero(Left)];
            const uint32 Word = GetBlockIndex(Info, Memory, Block) >> 6;
            uint64 Bits = 0;
            for (; Left != 0; Left &= Left - 1)
            {
                Block = Blocks[std::countr_zero(Left)];
                const uint32 Index = GetBlockIndex(Info, Memory, Block);
                const uint64 Bit   = uint64(1) << (Index & 63);
                if (Index >> 6 != Word)
                {
                    break;
                }
                if (Bits & Bit)
                {
                    ReportBadFree(Block, "was freed twice");
                }
                Bits |= Bit;
            }
            if (Words[Word].fetch_or(Bits, std::memory_order_release) & Bits)
            {
                ReportBadFree(Block, "was freed twice, or another block freed with it was");
            }
        }

        // The count goes up last, so whoever sees every block free knows no other thread is still in here.
        const int64 Count   = std::popcount(Which);
        const int64 State   = Page.State.fetch_add(Count << kFreeCountShift, std::memory_order_acq_rel);
        const int64 NumFree = State >> kFreeCountShift;
        if (State & kHeldFlag)
        {
            return;
        }
        // The count dips below zero while a thread that held the page has taken blocks not yet counted here.
        if (NumFree <= 0 && NumFree + Count > 0)
        {
            // Whoever frees into a full page is likely to free the rest of it, and holding the page makes those frees private.
            if (Cache != nullptr && Cache->Pages[SizeClass].Count < kMaxHeldPages)
            {
                Page.State.fetch_add(kHeldFlag, std::memory_order_acq_rel);
                HoldPage(*Cache, Page, SizeClass);
                ReleaseIfAllFree(*Cache, Page, SizeClass);
            }
            else
            {
                SharePage(Cache, Page, SizeClass);
            }
        }
        else if (NumFree + Count == Info.NumBlocks)
        {
            ReleaseIfSharedAndAllFree(Cache, Page, SizeClass);
        }
    }

    // Pages

    FPagedHeap::FPage* FPagedHeap::FindPage(FThreadCache& Cache, uint32 SizeClass)
    {
        while (const uint32 First = Cache.Pages[SizeClass].First.load(std::memory_order_relaxed))
        {
            FPage& Page = Pages[First];
            if (Page.NumFree == 0 && Page.State.load(std::memory_order_relaxed) >> kFreeCountShift > 0)
            {
                CollectSharedBlocks(Page, SizeClass);
            }
            if (Page.NumFree != 0)
            {
                return &Page;
            }
            DropPage(Cache, Page, SizeClass);
        }

        if (FPage* Page = TakeSharedPage(SizeClass))
        {
            HoldPage(Cache, *Page, SizeClass);
            if (Page->NumFree != 0)
            {
                return Page;
            }
        }
        return MakePage(Cache, SizeClass);
    }

    FPagedHeap::FPage* FPagedHeap::MakePage(FThreadCache& Cache, uint32 SizeClass)
    {
        const FSizeClassInfo& Info = kSizeClasses[SizeClass];
        const uint32 First = AllocateCachedRun(Cache, Info.NumGranules);
        if (First == kNone)
        {
            return nullptr;
        }
        if (!CommitTags(First, Info.NumGranules, uint32(kGranuleSize >> Info.TagShift)))
        {
            FreeCachedRun(&Cache, First, Info.NumGranules);
            return nullptr;
        }

        FPage& Page = Pages[First];
        const uint32 NumWords = (Info.NumBlocks + 63u) / 64u;
        std::memset(GetHeldBits(Page), 0xFF, NumWords * sizeof(uint64));
        std::memset(static_cast<void*>(GetSharedBits(Page)), 0, NumWords * sizeof(uint64));
        if (const uint32 Rest = Info.NumBlocks % 64u; Rest != 0)
        {
            GetHeldBits(Page)[NumWords - 1] = (uint64(1) << Rest) - 1;
        }

        Page.NumGranules = Info.NumGranules;
        Page.NumFree     = Info.NumBlocks;
        Page.Cursor      = 0;
        Page.State.store(kHeldFlag, std::memory_order_relaxed);
        Page.Holder.store(&Cache, std::memory_order_relaxed);
        AppendPage(Cache.Pages[SizeClass], Page);
        for (uint32 Index = 0; Index < Info.NumGranules; ++Index)
        {
            Pages[First + Index].GranulesToHead = Index;
            SetKind(First + Index, uint8(SizeClass));
        }
        return &Page;
    }

    // The caller has already made the page its own by raising the held flag.
    void FPagedHeap::HoldPage(FThreadCache& Cache, FPage& Page, uint32 SizeClass)
    {
        Page.Cursor = 0;
        Page.Holder.store(&Cache, std::memory_order_relaxed);
        AppendPage(Cache.Pages[SizeClass], Page);
        CollectSharedBlocks(Page, SizeClass);
    }

    void FPagedHeap::DropPage(FThreadCache& Cache, FPage& Page, uint32 SizeClass)
    {
        RemovePage(Cache.Pages[SizeClass], Page);
        Page.Holder.store(nullptr, std::memory_order_relaxed);

        const int64 NumFree = std::exchange(Page.NumFree, 0u);
        if (NumFree != 0)
        {
            uint64* Held = GetHeldBits(Page);
            std::atomic<uint64>* Shared = GetSharedBits(Page);
            for (uint32 Word = 0; Word < (kSizeClasses[SizeClass].NumBlocks + 63u) / 64u; ++Word)
            {
                if (const uint64 Bits = std::exchange(Held[Word], 0); Bits != 0)
                {
                    Shared[Word].fetch_or(Bits, std::memory_order_release);
                }
            }
        }

        const int64 Change = (NumFree << kFreeCountShift) - kHeldFlag;
        if ((Page.State.fetch_add(Change, std::memory_order_acq_rel) + Change) >> kFreeCountShift > 0)
        {
            SharePage(&Cache, Page, SizeClass);
        }
    }

    void FPagedHeap::CollectSharedBlocks(FPage& Page, uint32 SizeClass)
    {
        uint64* Held = GetHeldBits(Page);
        std::atomic<uint64>* Shared = GetSharedBits(Page);
        int64 NumCollected = 0;
        for (uint32 Word = 0; Word < (kSizeClasses[SizeClass].NumBlocks + 63u) / 64u; ++Word)
        {
            if (Shared[Word].load(std::memory_order_relaxed) != 0)
            {
                const uint64 Bits = Shared[Word].exchange(0, std::memory_order_acquire);
                if (Held[Word] & Bits)
                {
                    ReportBadFree(GetMemory(GetIndex(Page)), "starts a page in which a block was freed twice");
                }
                Held[Word]   |= Bits;
                NumCollected += std::popcount(Bits);
            }
        }
        Page.NumFree += uint32(NumCollected);
        Page.State.fetch_sub(NumCollected << kFreeCountShift, std::memory_order_acq_rel);
    }

    void FPagedHeap::ReleaseIfAllFree(FThreadCache& Cache, FPage& Page, uint32 SizeClass)
    {
        if (Page.State.load(std::memory_order_relaxed) >> kFreeCountShift > 0)
        {
            CollectSharedBlocks(Page, SizeClass);
        }
        // Any other state means a thread has set bits it has yet to count, and the page must outlive that.
        if (Page.NumFree == kSizeClasses[SizeClass].NumBlocks && Page.State.load(std::memory_order_acquire) == kHeldFlag)
        {
            RemovePage(Cache.Pages[SizeClass], Page);
            Page.Holder.store(nullptr, std::memory_order_relaxed);
            Page.State.store(0, std::memory_order_relaxed);
            Page.NumFree = 0;
            ReleasePage(&Cache, Page);
        }
    }

    FPagedHeap::FPage* FPagedHeap::TakeSharedPage(uint32 SizeClass)
    {
        FSharedPages& Shared = SharedPages[SizeClass];
        if (Shared.List.First.load(std::memory_order_relaxed) == kNone)
        {
            return nullptr;
        }
        TScopeLock Lock(Shared.Lock);
        const uint32 First = Shared.List.First.load(std::memory_order_relaxed);
        if (First == kNone)
        {
            return nullptr;
        }
        RemovePage(Shared.List, Pages[First]);
        Pages[First].State.fetch_add(kHeldFlag - kListedFlag, std::memory_order_acq_rel);
        return &Pages[First];
    }

    // Only the thread that took a page from no free blocks to some, or that let go of one with some, may share it.
    void FPagedHeap::SharePage(FThreadCache* Cache, FPage& Page, uint32 SizeClass)
    {
        {
            FSharedPages& Shared = SharedPages[SizeClass];
            TScopeLock Lock(Shared.Lock);
            if (Page.State.load(std::memory_order_acquire) >> kFreeCountShift != kSizeClasses[SizeClass].NumBlocks)
            {
                AppendPage(Shared.List, Page);
                Page.State.fetch_add(kListedFlag, std::memory_order_acq_rel);
                return;
            }
        }
        ReleasePage(Cache, Page);
    }

    void FPagedHeap::ReleaseIfSharedAndAllFree(FThreadCache* Cache, FPage& Page, uint32 SizeClass)
    {
        {
            FSharedPages& Shared = SharedPages[SizeClass];
            TScopeLock Lock(Shared.Lock);
            // Before the lock was taken a thread may have picked the page up, released it, or not shared it yet and will release it itself.
            const int64 ListedAndFree = (int64(kSizeClasses[SizeClass].NumBlocks) << kFreeCountShift) + kListedFlag;
            if (GetKind(GetIndex(Page)) != SizeClass || Page.State.load(std::memory_order_acquire) != ListedAndFree)
            {
                return;
            }
            RemovePage(Shared.List, Page);
            Page.State.store(0, std::memory_order_relaxed);
        }
        ReleasePage(Cache, Page);
    }

    void FPagedHeap::AppendPage(FPageList& List, FPage& Page)
    {
        const uint32 Index = GetIndex(Page);
        Page.Previous = List.Last;
        Page.Next     = kNone;
        if (List.Last != kNone)
        {
            Pages[List.Last].Next = Index;
        }
        else
        {
            List.First.store(Index, std::memory_order_relaxed);
        }
        List.Last = Index;
        ++List.Count;
    }

    void FPagedHeap::RemovePage(FPageList& List, FPage& Page)
    {
        if (Page.Previous != kNone)
        {
            Pages[Page.Previous].Next = Page.Next;
        }
        else
        {
            List.First.store(Page.Next, std::memory_order_relaxed);
        }
        if (Page.Next != kNone)
        {
            Pages[Page.Next].Previous = Page.Previous;
        }
        else
        {
            List.Last = Page.Previous;
        }
        --List.Count;
    }

    void FPagedHeap::ReleasePage(FThreadCache* Cache, FPage& Page)
    {
        const uint32 First = GetIndex(Page);
        for (uint32 Index = 0; Index < Page.NumGranules; ++Index)
        {
            SetKind(First + Index, Unused);
        }
        FreeCachedRun(Cache, First, Page.NumGranules);
    }

    // Large blocks

    FORCENOINLINE void* FPagedHeap::AllocateUncommon(size_t Size, size_t Alignment)
    {
        return Size != 0 ? AllocateLarge(Size, Alignment) : Allocate(1, Alignment);
    }

    void* FPagedHeap::AllocateLarge(size_t Size, size_t Alignment)
    {
        FThreadCache* Cache = GetThreadCache();
        if (Cache == nullptr)
        {
            Cache = AcquireThreadCache();
        }
        // The sizes are compared before they are rounded, so neither can wrap to something small.
        if (Cache == nullptr || Size >= ArenaSize || Alignment >= ArenaSize)
        {
            return nullptr;
        }

        const uint32 NumGranules = uint32((Size + kGranuleSize - 1) >> kGranuleShift);
        const uint32 First = Alignment <= kGranuleSize ? AllocateCachedRun(*Cache, NumGranules) : AllocateRun(NumGranules, uint32(Alignment >> kGranuleShift));
        if (First == kNone)
        {
            return nullptr;
        }
        if (!CommitTags(First, 1, 1))
        {
            FreeCachedRun(Cache, First, NumGranules);
            return nullptr;
        }
        Pages[First].NumGranules = NumGranules;
        SetKind(First, LargeBlock);
        return GetMemory(First);
    }

    void FPagedHeap::FreeLarge(uint32 First)
    {
        const uint32 NumGranules = Pages[First].NumGranules;
        SetKind(First, Unused);
        FreeCachedRun(GetThreadCache(), First, NumGranules);
    }

    size_t FPagedHeap::GetAllocationSize(const void* Memory) const
    {
        const size_t Offset = size_t(static_cast<const uint8*>(Memory) - Base);
        if (Memory == nullptr || Offset >= ArenaSize)
        {
            return 0;
        }
        const uint32 Granule = uint32(Offset >> kGranuleShift);
        const uint8  Kind    = GetKind(Granule);
        return Kind == LargeBlock ? size_t(Pages[Granule].NumGranules) << kGranuleShift
             : Kind <= kNumSizeClasses ? kSizeClasses[Kind].BlockSize : 0;
    }

    bool FPagedHeap::TryExpand(void* Memory, size_t NewSize)
    {
        const size_t Size = GetAllocationSize(Memory);
        if (NewSize <= Size)
        {
            return Size != 0;
        }
        return Size > kMaxBlockSize && NewSize < ArenaSize
            && ExpandRun(uint32(size_t(static_cast<uint8*>(Memory) - Base) >> kGranuleShift), uint32((NewSize + kGranuleSize - 1) >> kGranuleShift));
    }

    void* FPagedHeap::Reallocate(void* Memory, size_t NewSize, size_t Alignment)
    {
        if (Memory == nullptr)
        {
            return Allocate(NewSize, Alignment);
        }
        const size_t OldSize = GetAllocationSize(Memory);
        if (OldSize == 0)
        {
            ReportBadFree(Memory, "was reallocated but is not a block of this heap in use");
        }
        if ((reinterpret_cast<uintptr_t>(Memory) & (Alignment - 1)) == 0 && NewSize >= OldSize / 2 && TryExpand(Memory, NewSize))
        {
            return Memory;
        }

        // Growing by a few bytes at a time must not copy every time.
        const size_t Wanted = NewSize > OldSize ? Math::Max(NewSize, OldSize + OldSize / 8 * 3) : NewSize;
        void* Moved = Allocate(Wanted, Alignment);
        if (Moved != nullptr)
        {
            std::memcpy(Moved, Memory, Math::Min(OldSize, NewSize));
            Free(Memory);
        }
        return Moved;
    }

    // Runs of granules

    uint32 FPagedHeap::AllocateCachedRun(FThreadCache& Cache, uint32 NumGranules)
    {
        FRunCache& Runs = Cache.Runs;
        if (const uint64 Fitting = FindEqual(Runs.Lengths, 0, Runs.Count, NumGranules) & ((uint64(1) << Runs.Count) - 1); Fitting != 0)
        {
            // The one freed last is the most likely to still be in the core's cache.
            const uint32 Index = 63 - uint32(std::countl_zero(Fitting));
            const uint32 First = Runs.Firsts[Index];
            --Runs.Count;
            Runs.Firsts[Index]  = Runs.Firsts[Runs.Count];
            Runs.Lengths[Index] = Runs.Lengths[Runs.Count];
            Runs.NumGranules   -= NumGranules;
            return First;
        }

        // Pages are taken several at a time, which leaves the arena lock alone for the next few.
        uint32 Firsts[kPagesPerRefill];
        const bool bPage = NumGranules <= kSizeClasses[kNumSizeClasses].NumGranules;
        uint32 NumTaken = AllocateRetainedRuns(NumGranules, Firsts, bPage ? kPagesPerRefill : 1);
        if (NumTaken == 0)
        {
            return AllocateRun(NumGranules);
        }
        while (--NumTaken != 0)
        {
            FreeCachedRun(&Cache, Firsts[NumTaken], NumGranules);
        }
        return Firsts[0];
    }

    void FPagedHeap::FreeCachedRun(FThreadCache* Cache, uint32 First, uint32 NumGranules)
    {
        if (Cache == nullptr || NumGranules > kMaxCachedGranules)
        {
            FreeRuns(&First, &NumGranules, 1);
            return;
        }

        FRunCache& Runs = Cache->Runs;
        while (Runs.Count == kMaxCachedRuns || Runs.NumGranules + NumGranules > kMaxCachedGranules)
        {
            FlushOldestRuns(Runs, (Runs.Count + 1) / 2);
        }
        Runs.Firsts[Runs.Count]  = First;
        Runs.Lengths[Runs.Count] = NumGranules;
        Runs.NumGranules        += NumGranules;
        ++Runs.Count;
    }

    void FPagedHeap::FlushOldestRuns(FRunCache& Runs, uint32 Count)
    {
        FreeRuns(Runs.Firsts, Runs.Lengths, Count);
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            Runs.NumGranules -= Runs.Lengths[Index];
        }
        Runs.Count -= Count;
        std::memmove(Runs.Firsts, Runs.Firsts + Count, Runs.Count * sizeof(uint32));
        std::memmove(Runs.Lengths, Runs.Lengths + Count, Runs.Count * sizeof(uint32));
    }

    uint32 FPagedHeap::AllocateRun(uint32 NumGranules, uint32 Alignment)
    {
        do
        {
            {
                TScopeLock Lock(ArenaLock);
                if (const uint32 First = TakeRun(RetainedRun, NumGranules, Alignment); First != kNone)
                {
                    return First;
                }
            }

            for (const uint32 Step : { Math::Max(NumGranules, kCommitStep), NumGranules })
            {
                uint32 First;
                {
                    TScopeLock Lock(ArenaLock);
                    First = TakeRun(ReleasedRun, Step, Alignment);
                    if (First == kNone && ExtendFrontier(Step + Alignment - 1))
                    {
                        First = TakeRun(ReleasedRun, Step, Alignment);
                    }
                }
                if (First == kNone)
                {
                    continue;
                }

                // The OS is called outside the lock, on granules nothing else can see.
                const bool bCommitted = CommitRun(First, Step);
                if (!bCommitted || Step != NumGranules)
                {
                    TScopeLock Lock(ArenaLock);
                    bCommitted ? InsertRun(RetainedRun, First + NumGranules, Step - NumGranules) : InsertRun(ReleasedRun, First, Step);
                }
                if (bCommitted)
                {
                    return First;
                }
            }
        }
        while (Trim(ArenaSize) != 0);
        return kNone;
    }

    uint32 FPagedHeap::AllocateRetainedRuns(uint32 NumGranules, uint32* Firsts, uint32 MaxCount)
    {
        TScopeLock Lock(ArenaLock);
        uint32 Count = 0;
        while (Count != MaxCount)
        {
            const uint32 First = TakeRun(RetainedRun, NumGranules, 1);
            if (First == kNone)
            {
                break;
            }
            Firsts[Count++] = First;
        }
        return Count;
    }

    void FPagedHeap::FreeRuns(const uint32* Firsts, const uint32* Lengths, uint32 Count)
    {
        uint32 NumExcess = 0;
        {
            TScopeLock Lock(ArenaLock);
            for (uint32 Index = 0; Index < Count; ++Index)
            {
                InsertRun(RetainedRun, Firsts[Index], Lengths[Index]);
            }
            const uint32 InUse = uint32(CommittedBytes.load(std::memory_order_relaxed) >> kGranuleShift) - Retained.NumGranules;
            const uint32 Limit = Math::Max(kMinRetained, InUse / 4);
            if (Retained.NumGranules > Limit)
            {
                NumExcess = Math::Max(Retained.NumGranules - Limit, kMinDecommitted);
            }
        }
        for (uint32 Run = 0; Run < kMaxDecommittedRuns && NumExcess != 0; ++Run)
        {
            NumExcess -= DecommitOldestRun(NumExcess);
        }
    }

    bool FPagedHeap::ExpandRun(uint32 First, uint32 NumGranules)
    {
        const uint32 Extra = NumGranules - Pages[First].NumGranules;
        const uint32 After = First + Pages[First].NumGranules;
        uint8 Kind;
        {
            TScopeLock Lock(ArenaLock);
            // Free memory that ends at the frontier is as long as it needs to be.
            const uint32 Free = After != Frontier && GetKind(After) == ReleasedRun ? Pages[After].NumGranules : 0;
            if (After + Free == Frontier && Free < Extra && !ExtendFrontier(Extra - Free))
            {
                return false;
            }
            Kind = GetKind(After);
            if ((Kind != RetainedRun && Kind != ReleasedRun) || Pages[After].NumGranules < Extra)
            {
                return false;
            }
            const uint32 Available = Pages[After].NumGranules;
            RemoveRun(EGranuleKind(Kind), After);
            if (Available != Extra)
            {
                InsertRun(EGranuleKind(Kind), After + Extra, Available - Extra);
            }
        }
        if (Kind == ReleasedRun && !CommitRun(After, Extra))
        {
            TScopeLock Lock(ArenaLock);
            InsertRun(ReleasedRun, After, Extra);
            return false;
        }
        Pages[First].NumGranules = NumGranules;
        return true;
    }

    size_t FPagedHeap::Trim(size_t MaxBytes)
    {
        const uint32 MaxGranules = uint32(Math::Min(MaxBytes, ArenaSize) >> kGranuleShift);
        uint32 NumTrimmed = 0;
        while (NumTrimmed < MaxGranules)
        {
            const uint32 NumDecommitted = DecommitOldestRun(MaxGranules - NumTrimmed);
            if (NumDecommitted == 0)
            {
                break;
            }
            NumTrimmed += NumDecommitted;
        }
        return size_t(NumTrimmed) << kGranuleShift;
    }

    size_t FPagedHeap::TakeUnusedBytes()
    {
        TScopeLock Lock(ArenaLock);
        return size_t(std::exchange(FewestRetained, Retained.NumGranules)) << kGranuleShift;
    }

    uint32 FPagedHeap::DecommitOldestRun(uint32 MaxGranules)
    {
        uint32 First;
        uint32 NumGranules;
        {
            TScopeLock Lock(ArenaLock);
            First = Retained.Oldest;
            if (First == kNone)
            {
                return 0;
            }
            const uint32 Length = Pages[First].NumGranules;
            NumGranules = Math::Min(Length, MaxGranules);
            RemoveRun(RetainedRun, First);
            if (Length != NumGranules)
            {
                // Allocations take the front of a run, so its end has gone unused the longest.
                InsertRun(RetainedRun, First, Length - NumGranules, kNone);
                First += Length - NumGranules;
            }
        }

        // The OS is called outside the lock, on granules nothing else can see.
        const size_t Bytes = size_t(NumGranules) << kGranuleShift;
        VirtualDecommit(GetMemory(First), Bytes);
        CommittedBytes.fetch_sub(Bytes, std::memory_order_relaxed);
        DecommitTags(First, NumGranules);

        TScopeLock Lock(ArenaLock);
        InsertRun(ReleasedRun, First, NumGranules);
        return NumGranules;
    }

    uint32 FPagedHeap::TakeRun(EGranuleKind Kind, uint32 NumGranules, uint32 Alignment)
    {
        const FRunPool& Pool = GetPool(Kind);
        const uint32 Needed  = NumGranules + Alignment - 1;
        const uint32 Bin     = GetRunBin(Needed);
        uint32 First = Pool.Heads[Bin];
        if (First == kNone || Pages[First].NumGranules < Needed)
        {
            // Every run in a later bin is long enough.
            First = kNone;
            uint64 Mask = ~uint64(1) << (Bin & 63);
            for (uint32 Word = Bin / 64; Word < LE_COUNTOF32(Pool.NonEmptyBins); ++Word, Mask = ~uint64(0))
            {
                if (const uint64 Bins = Pool.NonEmptyBins[Word] & Mask; Bins != 0)
                {
                    First = Pool.Heads[Word * 64 + std::countr_zero(Bins)];
                    break;
                }
            }
            if (First == kNone)
            {
                return kNone;
            }
        }

        // What is left of the run has gone unused as long as all of it had.
        const uint32 Length = Pages[First].NumGranules;
        const uint32 Older  = Pages[First].Older;
        RemoveRun(Kind, First);
        const uint32 Misalignment = uint32((reinterpret_cast<uintptr_t>(GetMemory(First)) >> kGranuleShift) & (Alignment - 1));
        const uint32 Skipped = Misalignment != 0 ? Alignment - Misalignment : 0;
        if (Skipped != 0)
        {
            InsertRun(Kind, First, Skipped, Older);
        }
        if (Length != Skipped + NumGranules)
        {
            InsertRun(Kind, First + Skipped + NumGranules, Length - Skipped - NumGranules, Older);
        }
        return First + Skipped;
    }

    void FPagedHeap::InsertRun(EGranuleKind Kind, uint32 First, uint32 NumGranules, uint32 Older)
    {
        // Merged with its free neighbors, which mark both their ends for this.
        if (GetKind(First - 1) == Kind)
        {
            const uint32 Before = First - 1 - Pages[First - 1].GranulesToHead;
            NumGranules += Pages[Before].NumGranules;
            RemoveRun(Kind, Before);
            First = Before;
        }
        if (const uint32 After = First + NumGranules; After < Frontier && GetKind(After) == Kind)
        {
            NumGranules += Pages[After].NumGranules;
            RemoveRun(Kind, After);
        }

        const uint32 Last = First + NumGranules - 1;
        Pages[Last].GranulesToHead = NumGranules - 1;
        SetKind(First, Kind);
        SetKind(Last, Kind);

        FRunPool& Pool = GetPool(Kind);
        const uint32 Bin = GetRunBin(NumGranules);
        FPage& Run = Pages[First];
        Run.NumGranules = NumGranules;
        Run.Previous    = kNone;
        Run.Next        = std::exchange(Pool.Heads[Bin], First);
        if (Run.Next != kNone)
        {
            Pages[Run.Next].Previous = First;
        }
        Pool.NonEmptyBins[Bin / 64] |= uint64(1) << (Bin & 63);
        Pool.NumGranules += NumGranules;

        Run.Older = Older == kNewest ? Pool.Newest : Older;
        Run.Newer = std::exchange(Run.Older != kNone ? Pages[Run.Older].Newer : Pool.Oldest, First);
        (Run.Newer != kNone ? Pages[Run.Newer].Older : Pool.Newest) = First;
    }

    void FPagedHeap::RemoveRun(EGranuleKind Kind, uint32 First)
    {
        FRunPool& Pool = GetPool(Kind);
        const FPage& Run = Pages[First];
        const uint32 Bin = GetRunBin(Run.NumGranules);
        if (Run.Next != kNone)
        {
            Pages[Run.Next].Previous = Run.Previous;
        }
        if (Run.Previous != kNone)
        {
            Pages[Run.Previous].Next = Run.Next;
        }
        else
        {
            Pool.Heads[Bin] = Run.Next;
            if (Run.Next == kNone)
            {
                Pool.NonEmptyBins[Bin / 64] &= ~(uint64(1) << (Bin & 63));
            }
        }
        (Run.Older != kNone ? Pages[Run.Older].Newer : Pool.Oldest) = Run.Newer;
        (Run.Newer != kNone ? Pages[Run.Newer].Older : Pool.Newest) = Run.Older;
        Pool.NumGranules -= Run.NumGranules;
        FewestRetained    = Math::Min(FewestRetained, Retained.NumGranules);
        SetKind(First, Unused);
        SetKind(First + Run.NumGranules - 1, Unused);
    }

    bool FPagedHeap::ExtendFrontier(uint32 NumGranules)
    {
        const uint32 ArenaGranules = uint32(ArenaSize >> kGranuleShift);
        if (NumGranules >= ArenaGranules - Frontier)
        {
            return false;
        }

        const uint32 NewFrontier = Frontier + NumGranules;
        while (NumDescribed < NewFrontier)
        {
            if (!Commit(Pages + NumDescribed, kDescribeStep * sizeof(FPage))
                || !Commit(SharedBits + size_t(NumDescribed) * kWordsPerGranule, size_t(kDescribeStep) * kWordsPerGranule * sizeof(uint64))
                || !Commit(HeldBits + size_t(NumDescribed) * kWordsPerGranule, size_t(kDescribeStep) * kWordsPerGranule * sizeof(uint64))
                || !Commit(Kinds + NumDescribed, kDescribeStep))
            {
                return false;
            }
            NumDescribed += kDescribeStep;
        }

        const uint32 First = std::exchange(Frontier, NewFrontier);
        InsertRun(ReleasedRun, First, NumGranules);
        return true;
    }

    bool FPagedHeap::Commit(void* Memory, size_t Bytes)
    {
        if (!VirtualCommit(Memory, Bytes))
        {
            return false;
        }
        CommittedBytes.fetch_add(Bytes, std::memory_order_relaxed);
        return true;
    }

    bool FPagedHeap::CommitRun(uint32 First, uint32 NumGranules)
    {
        return Commit(GetMemory(First), size_t(NumGranules) << kGranuleShift);
    }

    // Tags

    bool FPagedHeap::CommitTags(uint32 First, uint32 NumGranules, uint32 TagsPerGranule)
    {
        if constexpr (kTagBytes != 0)
        {
            const uint8 NumPages = uint8((TagsPerGranule * sizeof(uint64) + kTagPageSize - 1) / kTagPageSize);
            for (uint32 Granule = First; Granule < First + NumGranules; ++Granule)
            {
                uint8& NumBacked = Pages[Granule].NumTagPages;
                if (NumBacked < NumPages)
                {
                    uint8* Memory = reinterpret_cast<uint8*>(Tags) + size_t(Granule) * kTagBytes + NumBacked * kTagPageSize;
                    if (!Commit(Memory, (NumPages - NumBacked) * kTagPageSize))
                    {
                        return false;
                    }
                    NumBacked = NumPages;
                }
            }
        }
        return true;
    }

    void FPagedHeap::DecommitTags(uint32 First, uint32 NumGranules)
    {
        size_t NumPages = 0;
        for (uint32 Granule = First; Granule < First + NumGranules; ++Granule)
        {
            NumPages += std::exchange(Pages[Granule].NumTagPages, uint8(0));
        }
        if (NumPages != 0)
        {
            VirtualDecommit(reinterpret_cast<uint8*>(Tags) + size_t(First) * kTagBytes, size_t(NumGranules) * kTagBytes);
            CommittedBytes.fetch_sub(NumPages * kTagPageSize, std::memory_order_relaxed);
        }
    }

#if LUMINA_MEMORY_TRACKING
    void FPagedHeap::VisitThreadCounts(TFunctionRef<void(const FCategoryCounts*)> Visit)
    {
        TScopeLock Lock(ThreadLock);
        for (const FThreadCache* Cache = AllCaches; Cache != nullptr; Cache = Cache->Next)
        {
            Visit(Cache->Counts);
        }
    }

    void FPagedHeap::VisitTags(TFunctionRef<uint64(uint64)> Visit)
    {
        constexpr uint32 kGranulesPerLock = 256;
        for (uint32 First = 1;; First += kGranulesPerLock)
        {
            // Tags go back to the OS only once their granules are in a retained run, and nothing gets into one while this is held.
            TScopeLock Lock(ArenaLock);
            const uint32 End = Math::Min(First + kGranulesPerLock, Frontier);
            if (First >= End)
            {
                return;
            }
            for (uint32 Granule = First; Granule < End; ++Granule)
            {
                const uint8 Kind = Kinds[Granule].load(std::memory_order_acquire);
                if (Kind == Unused || Kind > LargeBlock)
                {
                    continue;
                }
                const uint32 NumTags = Kind != LargeBlock ? uint32(kGranuleSize >> kSizeClasses[Kind].TagShift) : 1;
                for (uint32 Index = 0; Index < NumTags; ++Index)
                {
                    std::atomic<uint64>& Slot = Tags[size_t(Granule) * kTagsPerGranule + Index];
                    if (uint64 Tag = Slot.load(std::memory_order_relaxed); Tag != 0)
                    {
                        // A thread that has just freed or reused the block keeps what it wrote.
                        if (const uint64 Wanted = Visit(Tag); Wanted != Tag)
                        {
                            Slot.compare_exchange_strong(Tag, Wanted, std::memory_order_relaxed);
                        }
                    }
                }
            }
        }
    }
#endif

    // Statistics

    FHeapStats FPagedHeap::GetStats()
    {
        FHeapStats Stats;
        Stats.CommittedBytes = CommittedBytes.load(std::memory_order_relaxed);
        {
            TScopeLock Lock(ArenaLock);
            Stats.ReservedBytes = size_t(Frontier) << kGranuleShift;
            Stats.RetainedBytes = size_t(Retained.NumGranules) << kGranuleShift;
            for (uint32 Granule = 1; Granule < Frontier; ++Granule)
            {
                Stats.LargeBytes += GetKind(Granule) == LargeBlock ? size_t(Pages[Granule].NumGranules) << kGranuleShift : 0;
            }
        }

        TScopeLock Lock(ThreadLock);
        // Other threads go on using their caches while this reads them, so the figure is close rather than exact.
        for (FThreadCache* Cache = AllCaches; Cache != nullptr; Cache = Cache->Next)
        {
            Stats.ThreadCachedBytes += size_t(Cache->Runs.NumGranules) << kGranuleShift;
            for (uint32 SizeClass = 1; SizeClass <= kNumSizeClasses; ++SizeClass)
            {
                Stats.ThreadCachedBytes += size_t(Cache->Stacks[SizeClass].Top - Cache->GetBottom(SizeClass)) * kSizeClasses[SizeClass].BlockSize;
            }
        }
        return Stats;
    }

    void FPagedHeap::DumpStats(FILE* File)
    {
        const FHeapStats Stats = GetStats();
        constexpr double kMiB = 1024.0 * 1024.0;
        std::fprintf(File, "Heap MiB: %.1f reserved, %.1f committed, %.1f retained, %.1f in thread caches, %.1f in large blocks\n",
            Stats.ReservedBytes / kMiB, Stats.CommittedBytes / kMiB, Stats.RetainedBytes / kMiB, Stats.ThreadCachedBytes / kMiB, Stats.LargeBytes / kMiB);

        uint32 NumPages[kNumSizeClasses + 1] = {};
        {
            TScopeLock Lock(ArenaLock);
            for (uint32 Granule = 1; Granule < Frontier; ++Granule)
            {
                const uint8 Kind = GetKind(Granule);
                NumPages[Kind <= kNumSizeClasses ? Kind : Unused] += 1;
            }
        }

        std::fprintf(File, "%10s %10s %10s\n", "Block", "Blocks", "MiB");
        for (uint32 SizeClass = 1; SizeClass <= kNumSizeClasses; ++SizeClass)
        {
            if (NumPages[SizeClass] != 0)
            {
                const FSizeClassInfo& Info = kSizeClasses[SizeClass];
                std::fprintf(File, "%10u %10u %10.2f\n", Info.BlockSize, NumPages[SizeClass] / Info.NumGranules * Info.NumBlocks, double(size_t(NumPages[SizeClass]) << kGranuleShift) / kMiB);
            }
        }
    }
}
