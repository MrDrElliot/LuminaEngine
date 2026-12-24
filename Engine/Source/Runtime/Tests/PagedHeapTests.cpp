#include <gtest/gtest.h>

#include "Memory/PagedHeap.h"

#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

#include "Core/Math/Scalar.h"
#include "Lumina.h"

namespace PagedHeapTests
{
    using namespace Lumina;
    using namespace Lumina::Memory::HeapLayout;

    consteval bool EveryBlockIndexIsExact()
    {
        for (uint32 SizeClass = 1; SizeClass <= kNumSizeClasses; ++SizeClass)
        {
            const FSizeClassInfo& Info = kSizeClasses[SizeClass];
            for (uint32 Index = 0; Index < Info.NumBlocks; Index += Info.NumBlocks > 256 ? 61 : 1)
            {
                if (uint32((uint64(Index * Info.BlockSize) * Info.InverseBlockSize) >> 32) != Index)
                {
                    return false;
                }
            }
        }
        return true;
    }

    static_assert(GetSizeClass(1) == 1 && GetSizeClass(16) == 1 && GetSizeClass(17) == 2);
    static_assert(EveryBlockIndexIsExact());

    struct FBlock
    {
        uint8* Memory;
        size_t Size;
        uint8  Fill;
    };

    FBlock Make(size_t Size, uint8 Fill, size_t Alignment = 16)
    {
        uint8* Memory = static_cast<uint8*>(Memory::Malloc(Size, Alignment));
        std::memset(Memory, Fill, Size);
        return { Memory, Size, Fill };
    }

    bool IsIntact(const FBlock& Block)
    {
        for (size_t Index = 0; Index < Block.Size; ++Index)
        {
            if (Block.Memory[Index] != Block.Fill)
            {
                return false;
            }
        }
        return true;
    }

    TEST(PagedHeap, EverySizeFitsAndNoTwoBlocksOverlap)
    {
        std::vector<FBlock> Blocks;
        for (size_t Size = 0; Size <= 300 * 1024; Size += 1 + Size / 23)
        {
            for (uint32 Copy = 0; Copy < 3; ++Copy)
            {
                Blocks.push_back(Make(Size, uint8(Blocks.size() * 37 + 1)));
                EXPECT_GE(Memory::GetAllocationSize(Blocks.back().Memory), Size);
            }
        }
        for (FBlock& Block : Blocks)
        {
            EXPECT_TRUE(IsIntact(Block)) << Block.Size;
            Memory::Free(Block.Memory);
        }
    }

    TEST(PagedHeap, EveryAlignmentIsHonored)
    {
        for (size_t Alignment = 1; Alignment <= Constants::kMiB; Alignment *= 2)
        {
            for (const size_t Size : { size_t(1), size_t(40), Alignment - 1, Alignment, Alignment + 1, Alignment * 3 })
            {
                FBlock First  = Make(Size, 0x11, Alignment);
                FBlock Second = Make(Size, 0x22, Alignment);
                EXPECT_EQ(reinterpret_cast<uintptr_t>(First.Memory) % Alignment, 0u) << Size << " aligned to " << Alignment;
                EXPECT_EQ(reinterpret_cast<uintptr_t>(Second.Memory) % Alignment, 0u) << Size << " aligned to " << Alignment;
                EXPECT_TRUE(IsIntact(First)) << Size << " aligned to " << Alignment;
                Memory::Free(First.Memory);
                Memory::Free(Second.Memory);
            }
        }
    }

    TEST(PagedHeap, ReallocKeepsTheContentsAcrossEveryKindOfBlock)
    {
        FBlock Block = Make(24, 0x5a);
        for (const size_t Size : { 25, 200, 5000, 70'000, 3'000'000, 9'000'000, 80'000, 65'536, 100, 8 })
        {
            Block.Memory = static_cast<uint8*>(Memory::Realloc(Block.Memory, Size));
            Block.Size   = Math::Min(Block.Size, Size);
            EXPECT_TRUE(IsIntact(Block)) << Size;

            Block.Size = Size;
            std::memset(Block.Memory, Block.Fill, Size);
        }
        Memory::Free(Block.Memory);
    }

    TEST(PagedHeap, BlocksFreedByAnotherThreadAreUsedAgain)
    {
        constexpr uint32 kRounds = 40;
        constexpr uint32 kBlocks = 20'000;

        std::vector<FBlock> Blocks(kBlocks);
        size_t CommittedAfterFirst = 0;
        for (uint32 Round = 0; Round < kRounds; ++Round)
        {
            for (uint32 Index = 0; Index < kBlocks; ++Index)
            {
                Blocks[Index] = Make(16 + (Index * 48) % 1024, uint8(Index + Round));
            }

            std::atomic<uint32> NumBroken{ 0 };
            std::vector<std::thread> Threads;
            for (uint32 Thread = 0; Thread < 4; ++Thread)
            {
                Threads.emplace_back([&, Thread]
                {
                    for (uint32 Index = Thread; Index < kBlocks; Index += 4)
                    {
                        NumBroken += IsIntact(Blocks[Index]) ? 0 : 1;
                        Memory::Free(Blocks[Index].Memory);
                    }
                });
            }
            for (std::thread& Thread : Threads)
            {
                Thread.join();
            }
            EXPECT_EQ(NumBroken.load(), 0u);

            if (Round == 0)
            {
                CommittedAfterFirst = Memory::GetHeapStats().CommittedBytes;
            }
        }

        // Each round takes about 10 MiB, so losing them would show as hundreds.
        EXPECT_LT(Memory::GetHeapStats().CommittedBytes, CommittedAfterFirst + 64 * Constants::kMiB);
    }

#if !LUMINA_DEBUG_ALLOCATOR

    TEST(PagedHeap, EverySizeUsesTheSmallestClassThatHoldsIt)
    {
        for (size_t Size = 1; Size <= kMaxBlockSize; ++Size)
        {
            const uint32 SizeClass = GetSizeClass(Size);
            ASSERT_GE(kSizeClasses[SizeClass].BlockSize, Size);
            ASSERT_TRUE(SizeClass == 1 || kSizeClasses[SizeClass - 1].BlockSize < Size) << Size;
        }
    }

    TEST(PagedHeap, ThreadsThatEndLeaveTheirMemoryToTheNextOnes)
    {
        const auto RunThread = []
        {
            std::thread([]
            {
                std::vector<void*> Blocks;
                for (uint32 Index = 0; Index < 2000; ++Index)
                {
                    Blocks.push_back(Memory::Malloc(1000));
                }
                for (void* Block : Blocks)
                {
                    Memory::Free(Block);
                }
            }).join();
        };

        RunThread();
        const size_t Before = Memory::GetHeapStats().CommittedBytes;
        for (uint32 Index = 0; Index < 200; ++Index)
        {
            RunThread();
        }
        EXPECT_LT(Memory::GetHeapStats().CommittedBytes, Before + 32 * Constants::kMiB) << "200 threads used 2 MiB each";
    }

    TEST(PagedHeap, ALargeBlockGrowsIntoTheFreeMemoryAfterIt)
    {
        // A block this size needs memory nothing has used yet, so what follows it is free.
        FBlock Block = Make(300 * Constants::kMiB, 0x77);
        const bool bGrew = Memory::TryExpandInPlace(Block.Memory, Block.Size + 8 * Constants::kMiB);
        EXPECT_TRUE(bGrew);
        if (bGrew)
        {
            EXPECT_GE(Memory::GetAllocationSize(Block.Memory), Block.Size + 8 * Constants::kMiB);
            std::memset(Block.Memory + Block.Size, 0x78, 8 * Constants::kMiB);
        }
        EXPECT_EQ(Block.Memory[Block.Size - 1], Block.Fill);
        EXPECT_FALSE(Memory::TryExpandInPlace(Block.Memory, size_t(1) << 45));
        Memory::Free(Block.Memory);
    }

    TEST(PagedHeap, TrimReturnsUnusedMemoryAndItCanBeUsedAgain)
    {
        constexpr size_t kBytes = 64 * Constants::kMiB;

        // The first call starts a new stretch of time, and the second sees that nothing needed the block in between.
        FBlock Block = Make(kBytes, 0x33);
        Memory::Free(Block.Memory);
        (void)Memory::TakeUnusedHeapBytes();
        EXPECT_GE(Memory::TakeUnusedHeapBytes(), kBytes / 2);

        const size_t Before     = Memory::GetHeapStats().CommittedBytes;
        const size_t NumTrimmed = Memory::TrimHeap(kBytes / 2);
        EXPECT_GT(NumTrimmed, 0u);
        EXPECT_LE(NumTrimmed, kBytes / 2);
        EXPECT_LE(Memory::GetHeapStats().CommittedBytes, Before - NumTrimmed / 2);

        FBlock Again = Make(kBytes, 0x44);
        EXPECT_TRUE(IsIntact(Again));
        Memory::Free(Again.Memory);
    }

    TEST(PagedHeap, ASmallBlockWithAHugeAlignmentTakesNoMoreThanItNeeds)
    {
        void* Block = Memory::Malloc(40, 16 * Constants::kMiB);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(Block) % (16 * Constants::kMiB), 0u);
        EXPECT_LE(Memory::GetAllocationSize(Block), kGranuleSize);
        Memory::Free(Block);
    }

    // Returning the longest free run instead took the block in use away on every free.
    TEST(PagedHeap, ABlockUsedAgainAndAgainStaysBackedWhileOlderMemoryIsReturned)
    {
        constexpr size_t kPieceSize = Constants::kMiB;
        constexpr size_t kBlockSize = 8 * Constants::kMiB;

        // Every other piece is freed, so more than the heap retains is free and none of it can merge.
        std::vector<void*> Pieces(700);
        for (void*& Piece : Pieces)
        {
            Piece = Memory::Malloc(kPieceSize);
        }
        for (size_t Index = 0; Index < Pieces.size(); Index += 2)
        {
            Memory::Free(Pieces[Index]);
            Pieces[Index] = nullptr;
        }

        uint32 NumStillWritten = 0;
        for (uint32 Round = 0; Round < 10; ++Round)
        {
            uint8* Block = static_cast<uint8*>(Memory::Malloc(kBlockSize));
            NumStillWritten += Block[kBlockSize / 2] == 0xA5 ? 1 : 0;
            Block[kBlockSize / 2] = 0xA5;
            Memory::Free(Block);
        }
        for (void* Piece : Pieces)
        {
            Memory::Free(Piece);
        }
        EXPECT_EQ(NumStillWritten, 9u);
    }

    TEST(PagedHeap, StatisticsFollowALargeBlock)
    {
        constexpr size_t kBytes = 32 * Constants::kMiB;

        const size_t Before = Memory::GetHeapStats().LargeBytes;
        void* Block = Memory::Malloc(kBytes);
        const Memory::FHeapStats During = Memory::GetHeapStats();
        EXPECT_GE(During.LargeBytes + 4 * Constants::kMiB, Before + kBytes);
        EXPECT_GE(During.CommittedBytes, During.RetainedBytes + During.LargeBytes);
        EXPECT_GE(During.ReservedBytes, During.LargeBytes);
        Memory::Free(Block);
        EXPECT_LT(Memory::GetHeapStats().LargeBytes, Before + kBytes / 2);
    }

#endif
}
