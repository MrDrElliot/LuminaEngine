#include <gtest/gtest.h>

#include "Memory/MemoryTracking.h"

#include <thread>
#include <vector>

#include "Memory/Memory.h"

#if LUMINA_MEMORY_TRACKING

// Namespaced because the unity build merges this file with others that do "using namespace Lumina".
namespace LuminaMemoryTrackingTests
{
    using namespace Lumina;

    Memory::FMemoryCategoryStats GetStats(uint32 Category)
    {
        Memory::FMemoryCategoryStats Stats[256];
        return Category < Memory::GetCategoryStats(Stats, 256) ? Stats[Category] : Memory::FMemoryCategoryStats{};
    }

    uint64 TotalAllocs(uint32 Category)
    {
        return GetStats(Category).TotalAllocs;
    }

    TEST(MemoryTracking, ScopesNestedPastTheStackCapStillAttributeToTheInnermostRecordedCategory)
    {
        constexpr uint32 kNesting = 64;
        const uint32 Category = Memory::RegisterCategory("MemoryTrackingTests.Nested");
        const bool bWasEnabled = Memory::IsTrackingEnabled();
        Memory::SetTrackingEnabled(true);

        for (uint32 Depth = 0; Depth < kNesting; ++Depth)
        {
            Memory::Hooks::PushCategory(Category);
        }

        const uint64 Before = TotalAllocs(Category);
        void* Allocation = Memory::Malloc(16);
        const uint64 After = TotalAllocs(Category);
        Memory::Free(Allocation);

        for (uint32 Depth = 0; Depth < kNesting; ++Depth)
        {
            Memory::Hooks::PopCategory();
        }
        Memory::SetTrackingEnabled(bWasEnabled);

        EXPECT_EQ(After, Before + 1) << "an allocation under over-nested scopes lands in the pushed category, not Default";
    }

    TEST(MemoryTracking, ManyThreadsFreeingEachOthersBlocksStillAddUpExactly)
    {
        constexpr uint32 kThreads = 8;
        constexpr uint32 kBlocks  = 5000;
        const uint32 Category = Memory::RegisterCategory("MemoryTrackingTests.Threads");
        const Memory::FMemoryCategoryStats Before = GetStats(Category);

        std::vector<std::vector<void*>> Blocks(kThreads, std::vector<void*>(kBlocks));
        const auto RunThreads = [](auto&& Body)
        {
            std::vector<std::thread> Threads;
            for (uint32 Thread = 0; Thread < kThreads; ++Thread)
            {
                Threads.emplace_back(Body, Thread);
            }
            for (std::thread& Thread : Threads)
            {
                Thread.join();
            }
        };

        uint64 Bytes = 0;
        for (uint32 Index = 0; Index < kBlocks; ++Index)
        {
            Bytes += uint64(Index) * 7 % 3000 * kThreads;
        }
        RunThreads([&](uint32 Thread)
        {
            Memory::FMemoryScope Scope(Category);
            for (uint32 Index = 0; Index < kBlocks; ++Index)
            {
                Blocks[Thread][Index] = Memory::Malloc(uint64(Index) * 7 % 3000);
            }
        });
        const Memory::FMemoryCategoryStats During = GetStats(Category);
        EXPECT_EQ(During.LiveBytes - Before.LiveBytes, Bytes);
        EXPECT_EQ(During.LiveCount - Before.LiveCount, uint64(kThreads) * kBlocks);
        EXPECT_GE(During.PeakBytes, During.LiveBytes);

        Memory::FCategoryLedger Ledger;
        EXPECT_EQ(Memory::AnalyzeCategory("MemoryTrackingTests.Threads", Ledger, nullptr, 0), 0u);
        EXPECT_EQ(Ledger.LiveBytes, During.LiveBytes);
        EXPECT_EQ(Ledger.LiveCount, During.LiveCount);

        RunThreads([&](uint32 Thread)
        {
            for (void*& Block : Blocks[(Thread + 1) % kThreads])
            {
                Memory::Free(Block);
            }
        });
        const Memory::FMemoryCategoryStats After = GetStats(Category);
        EXPECT_EQ(After.LiveBytes, Before.LiveBytes);
        EXPECT_EQ(After.LiveCount, Before.LiveCount);
        EXPECT_EQ(After.TotalFrees - Before.TotalFrees, uint64(kThreads) * kBlocks);
    }

    TEST(MemoryTracking, ReallocationKeepsTheCategoryAndCountsTheNewSize)
    {
        const uint32 Category = Memory::RegisterCategory("MemoryTrackingTests.Realloc");
        const uint64 Before = GetStats(Category).LiveBytes;

        void* Block;
        {
            Memory::FMemoryScope Scope(Category);
            Block = Memory::Malloc(100);
        }
        for (const size_t Size : { 101, 5000, 200'000, 3'000'000, 40 })
        {
            Block = Memory::Realloc(Block, Size);
            EXPECT_EQ(GetStats(Category).LiveBytes - Before, Size);
            EXPECT_EQ(GetStats(Category).LiveCount, 1u);
        }
        Memory::Free(Block);
        EXPECT_EQ(GetStats(Category).LiveBytes, Before);
    }

    TEST(MemoryTracking, AResetForgetsBlocksFromBeforeItEvenWhenTheyAreFreedLater)
    {
        const uint32 Category = Memory::RegisterCategory("MemoryTrackingTests.Reset");
        Memory::FMemoryScope Scope(Category);

        void* Old = Memory::Malloc(1000);
        Memory::ResetTracking();
        EXPECT_EQ(GetStats(Category).LiveBytes, 0u);
        EXPECT_EQ(GetStats(Category).TotalAllocs, 0u);

        void* New = Memory::Malloc(300);
        Memory::Free(Old);
        const Memory::FMemoryCategoryStats Stats = GetStats(Category);
        EXPECT_EQ(Stats.LiveBytes, 300u);
        EXPECT_EQ(Stats.LiveCount, 1u);
        EXPECT_EQ(Stats.TotalFrees, 0u);

        Memory::Free(New);
        EXPECT_EQ(GetStats(Category).LiveCount, 0u);
    }
}

#endif
