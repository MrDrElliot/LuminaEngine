#include "RuntimePCH.h"
#include "MemoryTracking.h"
#include "Memory/DebugAllocator.h"
#include "Memory/Memory.h"
#include "Memory/PagedHeap.h"

#if LUMINA_MEMORY_TRACKING

#include <bit>
#include <cstring>
#include <cstdio>
#include <new>
#include "Containers/Algorithm.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"

#if defined(LE_PLATFORM_WINDOWS)
    #include <Windows.h>
    #include <dbghelp.h>
    #pragma comment(lib, "dbghelp.lib")
#endif

namespace Lumina::Memory
{
    namespace
    {
        // Interned category names; index 0 is always "Default", cached per call site.
        struct FCategory
        {
            char            Name[64];
            uint64          NameHash;

            // What threads have passed on. Each still holds up to kMaxPendingBytes either way, which a reader adds in.
            TAtomic<int64>  LiveBytes;
            TAtomic<uint64> PeakBytes;
            TAtomic<uint64> AllocsAtReset;
            TAtomic<uint64> FreesAtReset;
            TAtomic<FCountedCategoryReader> CountedReader;
        };

        constexpr uint32 kMaxCategories   = FPagedHeap::kMaxCategories;
        constexpr int64  kMaxPendingBytes = 64 * 1024;
        constexpr uint32 kMaxCatDepth   = 32;

        FCategory       gCategories[kMaxCategories];
        FMutex          gCategoryMutex;
        TAtomic<uint32> gCategoryCount;     // number of registered categories

        // Kept by the heap beside each block in use, so finding a block's owner is one load.
        struct FBlockTag
        {
            uint64 Size     : 38 = 0;
            uint64 Category : 8  = 0;
            uint64 CallSite : 17 = 0;       // index into gCallSites, 0 == none
            uint64 bLive    : 1  = 0;       // keeps the tag of an empty block from being zero
        };

        static_assert(kMaxCategories <= 1u << 8);

        FBlockTag SetTag(const void* Block, FBlockTag Tag)
        {
        #if LUMINA_DEBUG_ALLOCATOR
            return std::bit_cast<FBlockTag>(DebugAllocator::ExchangeTag(Block, std::bit_cast<uint64>(Tag)));
        #else
            return std::bit_cast<FBlockTag>(GetHeap().ExchangeTag(Block, std::bit_cast<uint64>(Tag)));
        #endif
        }

        // Visit returns the tag to leave in place of the one it is given.
        template <typename TVisit>
        void VisitTags(TVisit&& Visit)
        {
            const auto VisitBits = [&](uint64 Tag) { return std::bit_cast<uint64>(Visit(std::bit_cast<FBlockTag>(Tag))); };
        #if LUMINA_DEBUG_ALLOCATOR
            DebugAllocator::VisitTags(VisitBits);
        #else
            GetHeap().VisitTags(VisitBits);
        #endif
        }

        TAtomic<bool>   gEnabled{ true };

        struct FCallSite
        {
            uint64 Hash;                    // 0 == empty slot
            uint64 LiveBytes;
            uint64 LiveCount;
            uint64 TotalAllocs;
            uint32 CatId;
            uint16 FrameCount;
            void*  Frames[kMaxStackFrames];
        };

        constexpr uint32 kMaxCallSites = 131072;    // power of two; open-addressed by Hash, slot 0 is never used

        static_assert(kMaxCallSites <= 1u << 17);

        TAtomic<bool>   gCaptureStacks;
        TAtomic<uint64> gCallSiteOverflow;          // allocations that found the table full
        FMutex          gCallSiteMutex;
        FCallSite*      gCallSites   = nullptr;     // lazily allocated [kMaxCallSites]

        // Per-thread attribution scope stack.
        thread_local uint32 tlCategoryStack[kMaxCatDepth];
        thread_local int    tlCategoryDepth = 0;

        FORCEINLINE uint64 HashString(const char* S)
        {
            uint64 H = 1469598103934665603ull;      // FNV-1a
            for (; *S; ++S)
            {
                H = (H ^ (uint8)*S) * 1099511628211ull;
            }
            return H;
        }

        FORCEINLINE uint32 CurrentCategory()
        {
            const int Depth = tlCategoryDepth;
            return Depth > 0 ? tlCategoryStack[Math::Min(Depth, (int)kMaxCatDepth) - 1] : 0u;
        }

        // Caller must hold gCategoryMutex. Index 0 is reserved for "Default".
        void EnsureDefaultCategory()
        {
            if (gCategoryCount.load(Atomic::MemoryOrderRelaxed) == 0)
            {
                std::strncpy(gCategories[0].Name, "Default", sizeof(gCategories[0].Name) - 1);
                gCategories[0].NameHash = HashString("Default");
                gCategoryCount.store(1, Atomic::MemoryOrderRelease);
            }
        }

        FORCEINLINE void UpdatePeak(TAtomic<uint64>& Peak, uint64 Candidate)
        {
            uint64 Prev = Peak.load(Atomic::MemoryOrderRelaxed);
            while (Candidate > Prev && !Peak.compare_exchange_weak(Prev, Candidate, Atomic::MemoryOrderRelaxed))
            {
            }
        }

        template <typename T>
        FORCEINLINE void AddUnshared(std::atomic<T>& Count, T Amount)
        {
            Count.store(Count.load(std::memory_order_relaxed) + Amount, std::memory_order_relaxed);
        }

        FORCEINLINE void AddLiveBytes(FPagedHeap::FCategoryCounts& Counts, uint32 Category, int64 Bytes)
        {
            const int64 Pending = Counts.PendingBytes.load(std::memory_order_relaxed) + Bytes;
            if (Pending <= kMaxPendingBytes && Pending >= -kMaxPendingBytes) [[likely]]
            {
                Counts.PendingBytes.store(Pending, std::memory_order_relaxed);
                return;
            }
            Counts.PendingBytes.store(0, std::memory_order_relaxed);
            const int64 Live = gCategories[Category].LiveBytes.fetch_add(Pending, Atomic::MemoryOrderRelaxed) + Pending;
            UpdatePeak(gCategories[Category].PeakBytes, (uint64)Math::Max<int64>(Live, 0));
        }

        struct FCategoryTotals
        {
            int64  LiveBytes = 0;
            uint64 NumAllocs = 0;
            uint64 NumFrees  = 0;
        };

        // Sums over every thread that ever allocated, whose counts outlive it.
        void SumCategories(FCategoryTotals (&Totals)[kMaxCategories], uint32 Count)
        {
            for (uint32 i = 0; i < Count; ++i)
            {
                Totals[i].LiveBytes = gCategories[i].LiveBytes.load(Atomic::MemoryOrderRelaxed);
            }
            GetHeap().VisitThreadCounts([&](const FPagedHeap::FCategoryCounts* Counts)
            {
                for (uint32 i = 0; i < Count; ++i)
                {
                    Totals[i].LiveBytes += Counts[i].PendingBytes.load(std::memory_order_relaxed);
                    Totals[i].NumAllocs += Counts[i].NumAllocs.load(std::memory_order_relaxed);
                    Totals[i].NumFrees  += Counts[i].NumFrees.load(std::memory_order_relaxed);
                }
            });
        }

        // Returns the slot in gCallSites, or 0.
        FORCENOINLINE uint32 CaptureCallSite(size_t Size, uint32 CatId)
        {
#if defined(LE_PLATFORM_WINDOWS)
            void* Frames[kMaxStackFrames];
            ULONG BackHash = 0;
            // Skip CaptureCallSite, the hook and the Memory:: function so the top frame is the caller.
            const USHORT N = RtlCaptureStackBackTrace(3, (ULONG)kMaxStackFrames, Frames, &BackHash);
            if (N == 0)
            {
                return 0;
            }
            const uint64 H = BackHash ? (uint64)BackHash : 1ull;

            FScopeLock Lock(gCallSiteMutex);
            if (gCallSites == nullptr)
            {
                gCallSites = (FCallSite*)MallocUntracked(sizeof(FCallSite) * kMaxCallSites);
                if (gCallSites == nullptr)
                {
                    return 0;
                }
                std::memset(gCallSites, 0, sizeof(FCallSite) * kMaxCallSites);
            }

            const uint32 Mask = kMaxCallSites - 1;
            const uint32 Slot = (uint32)(H ^ (H >> 17)) & Mask;
            for (uint32 Probe = 0; Probe < kMaxCallSites; ++Probe)
            {
                const uint32 Index = (Slot + Probe) & Mask;
                if (Index == 0)
                {
                    continue;
                }
                FCallSite& C = gCallSites[Index];
                if (C.Hash == 0)
                {
                    C.Hash = H; C.CatId = CatId; C.FrameCount = N;
                    std::memcpy(C.Frames, Frames, sizeof(void*) * N);
                    C.LiveBytes = Size; C.LiveCount = 1; C.TotalAllocs = 1;
                    return Index;
                }
                if (C.Hash == H)
                {
                    C.LiveBytes += Size; C.LiveCount += 1; C.TotalAllocs += 1;
                    return Index;
                }
            }
            gCallSiteOverflow.fetch_add(1, Atomic::MemoryOrderRelaxed);
            return 0;
#else
            (void)Size; (void)CatId;
            return 0;
#endif
        }

        void ReleaseCallSite(uint32 CallSite, size_t Size)
        {
            if (CallSite == 0)
            {
                return;
            }
            FScopeLock Lock(gCallSiteMutex);
            if (gCallSites == nullptr)
            {
                return;
            }
            FCallSite& C = gCallSites[CallSite];
            C.LiveBytes = (C.LiveBytes >= Size) ? (C.LiveBytes - Size) : 0;
            if (C.LiveCount > 0) { --C.LiveCount; }
        }

        FORCEINLINE void CountFree(FBlockTag Tag)
        {
            if (FPagedHeap::FCategoryCounts* Counts = GetHeap().GetThreadCounts()) [[likely]]
            {
                AddUnshared<uint64>(Counts[Tag.Category].NumFrees, 1);
                AddLiveBytes(Counts[Tag.Category], uint32(Tag.Category), -int64(Tag.Size));
            }
            ReleaseCallSite(uint32(Tag.CallSite), Tag.Size);
        }

        // Inlined into the hooks, which CaptureCallSite counts on when it skips frames.
        FORCEINLINE void CountAlloc(void* Block, size_t Size, uint32 Category)
        {
            constexpr size_t kMaxSize = (size_t(1) << 38) - 1;
            Size = Math::Min(Size, kMaxSize);
            const uint32 CallSite = gCaptureStacks.load(Atomic::MemoryOrderRelaxed) ? CaptureCallSite(Size, Category) : 0;
            const FBlockTag Stale = SetTag(Block, FBlockTag{ .Size = Size, .Category = Category, .CallSite = CallSite, .bLive = 1 });
            if (Stale.bLive) [[unlikely]]
            {
                // The block was freed while tracking was off.
                CountFree(Stale);
            }
            if (FPagedHeap::FCategoryCounts* Counts = GetHeap().GetThreadCounts()) [[likely]]
            {
                AddUnshared<uint64>(Counts[Category].NumAllocs, 1);
                AddLiveBytes(Counts[Category], Category, int64(Size));
            }
        }
    }

    uint32 RegisterCategory(const char* Name)
    {
        if (Name == nullptr || Name[0] == '\0')
        {
            return 0;
        }
        const uint64 Hash = HashString(Name);

        FScopeLock Lock(gCategoryMutex);
        EnsureDefaultCategory();

        const uint32 Count = gCategoryCount.load(Atomic::MemoryOrderRelaxed);
        for (uint32 i = 0; i < Count; ++i)
        {
            if (gCategories[i].NameHash == Hash && std::strcmp(gCategories[i].Name, Name) == 0)
            {
                return i;
            }
        }
        if (Count >= kMaxCategories)
        {
            return 0;       // out of category slots; fall back to Default
        }

        std::strncpy(gCategories[Count].Name, Name, sizeof(gCategories[Count].Name) - 1);
        gCategories[Count].Name[sizeof(gCategories[Count].Name) - 1] = '\0';
        gCategories[Count].NameHash = Hash;
        gCategoryCount.store(Count + 1, Atomic::MemoryOrderRelease);
        return Count;
    }

    void SetTrackingEnabled(bool bEnabled) { gEnabled.store(bEnabled, Atomic::MemoryOrderRelease); }
    bool IsTrackingEnabled()               { return gEnabled.load(Atomic::MemoryOrderAcquire); }

    void ResetTracking()
    {
        // Without its tag a block is no longer counted when it is freed.
        VisitTags([](FBlockTag) { return FBlockTag{}; });

        // Keep category registrations (their ids are cached at call sites), and count from here on.
        const uint32 Count = gCategoryCount.load(Atomic::MemoryOrderAcquire);
        FCategoryTotals Totals[kMaxCategories];
        SumCategories(Totals, Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            gCategories[i].LiveBytes.fetch_sub(Totals[i].LiveBytes, Atomic::MemoryOrderRelaxed);
            gCategories[i].PeakBytes.store(0, Atomic::MemoryOrderRelaxed);
            gCategories[i].AllocsAtReset.store(Totals[i].NumAllocs, Atomic::MemoryOrderRelaxed);
            gCategories[i].FreesAtReset.store(Totals[i].NumFrees, Atomic::MemoryOrderRelaxed);
        }

        {
            FScopeLock Lock(gCallSiteMutex);
            if (gCallSites != nullptr)
            {
                FreeUntracked(gCallSites);
                gCallSites = nullptr;
            }
        }
    }

    void RegisterCountedCategory(const char* Name, FCountedCategoryReader Reader)
    {
        const uint32 Id = RegisterCategory(Name);
        if (Id != 0)
        {
            gCategories[Id].CountedReader.store(Reader, Atomic::MemoryOrderRelease);
        }
    }

    namespace
    {
        // Never reset with the ledger, since the owner's counts are absolute rather than relative to a baseline.
        FCountedCategoryStats SumCountedCategories()
        {
            FCountedCategoryStats Sum;
            const uint32 Count = gCategoryCount.load(Atomic::MemoryOrderAcquire);
            for (uint32 i = 0; i < Count; ++i)
            {
                if (const FCountedCategoryReader Reader = gCategories[i].CountedReader.load(Atomic::MemoryOrderAcquire))
                {
                    const FCountedCategoryStats Stats = Reader();
                    Sum.LiveBytes += Stats.LiveBytes;
                    Sum.LiveCount += Stats.LiveCount;
                }
            }
            return Sum;
        }
    }

    uint32 GetCategoryStats(FMemoryCategoryStats* Out, uint32 MaxOut)
    {
        {
            FScopeLock Lock(gCategoryMutex);
            EnsureDefaultCategory();
        }
        const uint32 Registered = gCategoryCount.load(Atomic::MemoryOrderAcquire);
        const uint32 Count = (Registered < MaxOut) ? Registered : MaxOut;
        FCategoryTotals Totals[kMaxCategories];
        SumCategories(Totals, Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            Out[i].Name        = gCategories[i].Name;
            Out[i].TotalAllocs = Totals[i].NumAllocs - gCategories[i].AllocsAtReset.load(Atomic::MemoryOrderRelaxed);
            Out[i].TotalFrees  = Totals[i].NumFrees - gCategories[i].FreesAtReset.load(Atomic::MemoryOrderRelaxed);

            // Threads go on counting while this adds them up, so a free can be seen without its allocation.
            Out[i].LiveBytes   = (uint64)Math::Max<int64>(Totals[i].LiveBytes, 0);
            Out[i].LiveCount   = (uint64)Math::Max<int64>((int64)(Out[i].TotalAllocs - Out[i].TotalFrees), 0);
            UpdatePeak(gCategories[i].PeakBytes, Out[i].LiveBytes);
            Out[i].PeakBytes   = gCategories[i].PeakBytes.load(Atomic::MemoryOrderRelaxed);

            if (const FCountedCategoryReader Reader = gCategories[i].CountedReader.load(Atomic::MemoryOrderAcquire))
            {
                const FCountedCategoryStats Counted = Reader();
                Out[i].LiveBytes   += Counted.LiveBytes;
                Out[i].LiveCount   += Counted.LiveCount;
                Out[i].TotalAllocs += Counted.TotalAllocs;
                Out[i].TotalFrees  += Counted.TotalFrees;

                // Only sampled here, since the owner keeps no high-water mark of its own.
                UpdatePeak(gCategories[i].PeakBytes, Out[i].LiveBytes);
                Out[i].PeakBytes = gCategories[i].PeakBytes.load(Atomic::MemoryOrderRelaxed);
            }
        }
        return Count;
    }

    uint64 GetTrackedLiveBytes()
    {
        FMemoryCategoryStats Stats[kMaxCategories];
        return Algo::Accumulate(Stats, Stats + GetCategoryStats(Stats, kMaxCategories), uint64(0), &FMemoryCategoryStats::LiveBytes);
    }

    uint64 GetTrackedLiveCount()
    {
        FMemoryCategoryStats Stats[kMaxCategories];
        return Algo::Accumulate(Stats, Stats + GetCategoryStats(Stats, kMaxCategories), uint64(0), &FMemoryCategoryStats::LiveCount);
    }

    void Hooks::PushCategory(uint32 CategoryId)
    {
        if (tlCategoryDepth < (int)kMaxCatDepth)
        {
            tlCategoryStack[tlCategoryDepth] = CategoryId;
        }
        else
        {
            LOG_WARN_ONCE("Memory category scopes nested past {} deep; deeper scopes are attributed to the innermost recorded one", kMaxCatDepth);
        }
        ++tlCategoryDepth;
    }

    void Hooks::PopCategory()
    {
        if (tlCategoryDepth > 0)
        {
            --tlCategoryDepth;
        }
    }

    void Hooks::OnAlloc(void* Ptr, size_t Size)
    {
        if (gEnabled.load(Atomic::MemoryOrderRelaxed) && Ptr != nullptr)
        {
            CountAlloc(Ptr, Size, CurrentCategory());
        }
    }

    void Hooks::OnFree(void* Ptr)
    {
        if (gEnabled.load(Atomic::MemoryOrderRelaxed) && Ptr != nullptr)
        {
            if (const FBlockTag Tag = SetTag(Ptr, {}); Tag.bLive)
            {
                CountFree(Tag);
            }
        }
    }

    uint64 Hooks::BeginRealloc(void* OldPtr)
    {
        const bool bTracked = gEnabled.load(Atomic::MemoryOrderRelaxed) && OldPtr != nullptr;
        return std::bit_cast<uint64>(bTracked ? SetTag(OldPtr, {}) : FBlockTag{});
    }

    void Hooks::EndRealloc(uint64 OldTag, void* OldPtr, void* NewPtr, size_t NewSize)
    {
        const FBlockTag Old = std::bit_cast<FBlockTag>(OldTag);
        if (NewPtr == nullptr)
        {
            // A reallocation that fails leaves the old block as it was.
            if (Old.bLive)
            {
                SetTag(OldPtr, Old);
            }
            return;
        }

        // Preserves the original category so memory stays attributed to whoever first requested it.
        if (Old.bLive)
        {
            CountFree(Old);
        }
        if (gEnabled.load(Atomic::MemoryOrderRelaxed))
        {
            CountAlloc(NewPtr, NewSize, Old.bLive ? uint32(Old.Category) : CurrentCategory());
        }
    }

    uint64 GetCallSiteOverflowCount() { return gCallSiteOverflow.load(Atomic::MemoryOrderRelaxed); }

    void SetCaptureCallstacks(bool bEnabled) { gCaptureStacks.store(bEnabled, Atomic::MemoryOrderRelease); }
    bool IsCapturingCallstacks()             { return gCaptureStacks.load(Atomic::MemoryOrderAcquire); }

    uint32 AnalyzeCategory(const char* CategoryName, FCategoryLedger& OutSummary, FLedgerAlloc* OutLargest, uint32 MaxLargest)
    {
        OutSummary = FCategoryLedger{};

        uint32 FilterCat = 0;
        bool   bFilter   = false;
        if (CategoryName != nullptr && CategoryName[0] != '\0')
        {
            FScopeLock Lock(gCategoryMutex);
            EnsureDefaultCategory();
            const uint64 Hash  = HashString(CategoryName);
            const uint32 Count = gCategoryCount.load(Atomic::MemoryOrderAcquire);
            for (uint32 i = 0; i < Count; ++i)
            {
                if (gCategories[i].NameHash == Hash && std::strcmp(gCategories[i].Name, CategoryName) == 0)
                {
                    FilterCat = i;
                    bFilter   = true;
                    break;
                }
            }
            if (!bFilter)
            {
                return 0;
            }
        }

        struct FTopEntry
        {
            uint64 Size    = 0;
            uint32 CallSite = 0;
        };

        FTopEntry    Top[kMaxLedgerTop];
        const uint32 Want = (OutLargest == nullptr) ? 0
                          : ((MaxLargest < kMaxLedgerTop) ? MaxLargest : kMaxLedgerTop);
        uint32       TopCount = 0;

        VisitTags([&](FBlockTag Tag)
        {
            if (bFilter && Tag.Category != FilterCat)
            {
                return Tag;
            }

            const uint64 Size = Tag.Size;
            OutSummary.LiveBytes += Size;
            ++OutSummary.LiveCount;
            if (Tag.CallSite == 0)
            {
                OutSummary.UnattributedBytes += Size;
                ++OutSummary.UnattributedCount;
            }

            const uint32 Bucket = uint32(std::bit_width(Size | 1)) - 1;
            OutSummary.BucketBytes[Bucket] += Size;
            OutSummary.BucketCount[Bucket] += 1;

            if (Want > 0 && (TopCount < Want || Size > Top[Want - 1].Size))
            {
                uint32 Pos = (TopCount < Want) ? TopCount : (Want - 1);
                while (Pos > 0 && Top[Pos - 1].Size < Size)
                {
                    Top[Pos] = Top[Pos - 1];
                    --Pos;
                }
                Top[Pos] = FTopEntry{ Size, uint32(Tag.CallSite) };
                TopCount = Math::Min(TopCount + 1, Want);
            }
            return Tag;
        });

        // Frames are copied afterwards, so the call site lock is never taken inside the heap's.
        for (uint32 i = 0; i < TopCount; ++i)
        {
            OutLargest[i]      = FLedgerAlloc{};
            OutLargest[i].Size = Top[i].Size;
        }
        if (TopCount > 0)
        {
            FScopeLock Lock(gCallSiteMutex);
            if (gCallSites != nullptr)
            {
                for (uint32 i = 0; i < TopCount; ++i)
                {
                    if (Top[i].CallSite == 0)
                    {
                        continue;
                    }
                    const FCallSite& C = gCallSites[Top[i].CallSite];
                    OutLargest[i].FrameCount = C.FrameCount;
                    std::memcpy(OutLargest[i].Frames, C.Frames, sizeof(void*) * C.FrameCount);
                }
            }
        }

        return TopCount;
    }

    uint32 GetTopCallSites(FCallSiteStat* Out, uint32 MaxOut, ECallSiteSort Sort, const char* CategoryName)
    {
        if (Out == nullptr || MaxOut == 0)
        {
            return 0;
        }

        uint32 FilterCat = 0;
        bool   bFilter   = false;
        if (CategoryName != nullptr && CategoryName[0] != '\0')
        {
            FScopeLock Lock(gCategoryMutex);
            EnsureDefaultCategory();
            const uint64 Hash  = HashString(CategoryName);
            const uint32 Count = gCategoryCount.load(Atomic::MemoryOrderAcquire);
            for (uint32 i = 0; i < Count; ++i)
            {
                if (gCategories[i].NameHash == Hash && std::strcmp(gCategories[i].Name, CategoryName) == 0)
                {
                    FilterCat = i;
                    bFilter   = true;
                    break;
                }
            }
            if (!bFilter)
            {
                return 0;
            }
        }

        const bool bByAllocs = (Sort == ECallSiteSort::TotalAllocs);
        auto KeyOf = [bByAllocs](const FCallSiteStat& S) -> uint64
        {
            return bByAllocs ? S.TotalAllocs : S.LiveBytes;
        };

        FScopeLock Lock(gCallSiteMutex);
        if (gCallSites == nullptr)
        {
            return 0;
        }

        uint32 Count = 0;
        for (uint32 i = 0; i < kMaxCallSites; ++i)
        {
            const FCallSite& C = gCallSites[i];
            const uint64 Key = bByAllocs ? C.TotalAllocs : C.LiveBytes;
            if (C.Hash == 0 || Key == 0)
            {
                continue;
            }
            if (bFilter && C.CatId != FilterCat)
            {
                continue;
            }
            if (Count == MaxOut && Key <= KeyOf(Out[MaxOut - 1]))
            {
                continue;
            }

            uint32 Pos = (Count < MaxOut) ? Count : (MaxOut - 1);
            while (Pos > 0 && KeyOf(Out[Pos - 1]) < Key)
            {
                Out[Pos] = Out[Pos - 1];
                --Pos;
            }

            FCallSiteStat& Dst = Out[Pos];
            Dst.CatName     = (C.CatId < kMaxCategories) ? gCategories[C.CatId].Name : "";
            Dst.LiveBytes   = C.LiveBytes;
            Dst.LiveCount   = C.LiveCount;
            Dst.TotalAllocs = C.TotalAllocs;
            Dst.FrameCount  = C.FrameCount;
            std::memcpy(Dst.Frames, C.Frames, sizeof(void*) * C.FrameCount);

            if (Count < MaxOut)
            {
                ++Count;
            }
        }
        return Count;
    }

    bool ResolveSymbol(void* Address, char* OutText, size_t OutTextSize)
    {
        if (OutText == nullptr || OutTextSize == 0)
        {
            return false;
        }
#if defined(LE_PLATFORM_WINDOWS)
        // DbgHelp is single-threaded; serialize and lazy-init once for the process.
        static FMutex SymMutex;
        static bool   bSymInit = false;
        FScopeLock Lock(SymMutex);

        HANDLE Process = GetCurrentProcess();
        if (!bSymInit)
        {
            SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME);
            SymInitialize(Process, nullptr, TRUE);
            bSymInit = true;
        }

        alignas(SYMBOL_INFO) char SymBuf[sizeof(SYMBOL_INFO) + 256];
        SYMBOL_INFO* Symbol = reinterpret_cast<SYMBOL_INFO*>(SymBuf);
        std::memset(Symbol, 0, sizeof(SymBuf));
        Symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        Symbol->MaxNameLen   = 255;

        auto FormatResolved = [&]()
        {
            IMAGEHLP_LINE64 LineInfo{};
            LineInfo.SizeOfStruct = sizeof(LineInfo);
            DWORD LineDisp = 0;
            if (SymGetLineFromAddr64(Process, (DWORD64)(uintptr_t)Address, &LineDisp, &LineInfo) && LineInfo.FileName)
            {
                const char* Leaf = LineInfo.FileName;
                for (const char* p = LineInfo.FileName; *p; ++p)
                {
                    if (*p == '\\' || *p == '/') { Leaf = p + 1; }
                }
                _snprintf_s(OutText, OutTextSize, _TRUNCATE, "%s  (%s:%lu)",
                    Symbol->Name, Leaf, (unsigned long)LineInfo.LineNumber);
            }
            else
            {
                _snprintf_s(OutText, OutTextSize, _TRUNCATE, "%s", Symbol->Name);
            }
        };

        DWORD64 Disp = 0;
        if (SymFromAddr(Process, (DWORD64)(uintptr_t)Address, &Disp, Symbol))
        {
            FormatResolved();
            return true;
        }

        // SymInitialize only saw the modules loaded then, so anything mapped later has no symbols.
        {
            static uint64 LastRefreshMs = 0;
            const uint64  NowMs = GetTickCount64();
            if (LastRefreshMs == 0 || NowMs - LastRefreshMs > 1000)
            {
                LastRefreshMs = NowMs;
                SymRefreshModuleList(Process);
                if (SymFromAddr(Process, (DWORD64)(uintptr_t)Address, &Disp, Symbol))
                {
                    FormatResolved();
                    return true;
                }
            }
        }

        // Naming the module and offset says WHERE an allocation came from even with no PDB.
        HMODULE Module = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                static_cast<LPCSTR>(Address), &Module) && Module != nullptr)
        {
            char ModulePath[MAX_PATH] = {};
            if (GetModuleFileNameA(Module, ModulePath, MAX_PATH) != 0)
            {
                const char* Leaf = ModulePath;
                for (const char* p = ModulePath; *p; ++p)
                {
                    if (*p == '\\' || *p == '/') { Leaf = p + 1; }
                }
                const uintptr_t Offset = (uintptr_t)Address - (uintptr_t)Module;
                _snprintf_s(OutText, OutTextSize, _TRUNCATE, "%s+0x%llX", Leaf, (unsigned long long)Offset);
                return false;
            }
        }

        _snprintf_s(OutText, OutTextSize, _TRUNCATE, "0x%016llX", (unsigned long long)(uintptr_t)Address);
        return false;
#else
        std::snprintf(OutText, OutTextSize, "0x%016llX", (unsigned long long)(uintptr_t)Address);
        return false;
#endif
    }
}

#endif // LUMINA_MEMORY_TRACKING
