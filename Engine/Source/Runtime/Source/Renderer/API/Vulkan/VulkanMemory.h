#pragma once

#include "VulkanLoader.h"
#include "Containers/Vector.h"
#include "Core/Threading/Sync.h"
#include "Memory/Allocators/RangeAllocator.h"
#include "Memory/SmartPtr.h"
#include "Renderer/RHI.h"

namespace Lumina::Vulkan
{
    struct FSharedMemoryBlock;

    // What one buffer or image is bound to, all of a VkDeviceMemory or a range of a block images share.
    struct FMemoryAllocation
    {
        VkDeviceMemory           Memory    = VK_NULL_HANDLE;
        uint64                   Offset    = 0;
        uint64                   Size      = 0;
        // The host address of Offset, null for memory the host cannot see.
        void*                    Mapped    = nullptr;
        uint32                   TypeIndex = 0;
        // Null for memory of its own.
        FSharedMemoryBlock*      Block     = nullptr;
        FRangeAllocator::FHandle Range     = FRangeAllocator::kInvalidHandle;

        bool IsValid() const { return Memory != VK_NULL_HANDLE; }
    };

    // Like VMA, a type's first blocks are an eighth, a quarter and a half of the full size, so light use never holds a full block.
    constexpr uint64 GrowingBlockSize(uint64 FullSize, uint64 LargestExisting, uint64 Needed)
    {
        constexpr uint32 kMaxHalvings = 3;
        uint64 Size = FullSize;
        for (uint32 Halving = 0; Halving < kMaxHalvings; ++Halving)
        {
            const uint64 Smaller = Size / 2;
            if (Smaller <= LargestExisting || Smaller < Needed * 2)
            {
                break;
            }
            Size = Smaller;
        }
        return Size;
    }

    // One heap as the driver reports it, next to what this allocator holds in it.
    struct FHeapBudget
    {
        uint64 BudgetBytes     = 0;
        uint64 UsageBytes      = 0;
        uint64 BlockBytes      = 0;
        uint64 AllocationBytes = 0;
        uint32 BlockCount      = 0;
        uint32 AllocationCount = 0;

        bool IsOverBudget() const { return UsageBytes >= BudgetBytes; }
    };

    // Device memory for the RHI. Buffer pages are already large, so each gets memory of its own, and images share blocks unless they are large GPU-written targets or the driver wants them alone.
    class FDeviceMemoryAllocator
    {
    public:

        FDeviceMemoryAllocator();
        ~FDeviceMemoryAllocator();

        void Initialize(const FApi& InApi, VkPhysicalDevice InPhysicalDevice, VkDevice InDevice, bool bInMemoryBudget, bool bInMemoryPriority);
        void Shutdown();

        // Binds memory of its own, mapped when the type is host visible and addressable from shaders.
        bool AllocateBuffer(VkBuffer Buffer, RHI::EMemoryType Type, FMemoryAllocation& Out);

        // An attachment gets the highest residency priority, since the driver evicting a render target stalls every frame.
        bool AllocateImage(VkImage Image, VkImageUsageFlags Usage, bool bShareable, FMemoryAllocation& Out);

        // Binds Image into memory another image owns. False when it does not fit there, which leaves it unbound.
        bool BindToOwner(VkImage Image, const FMemoryAllocation& Owner) const;

        // Any thread, once whatever was bound to the memory is destroyed.
        void Free(FMemoryAllocation& Allocation);

        const VkPhysicalDeviceMemoryProperties& GetProperties() const { return Properties; }
        uint32 HeapOf(uint32 TypeIndex) const { return Properties.memoryTypes[TypeIndex].heapIndex; }
        void GetHeapBudgets(FHeapBudget (&Out)[VK_MAX_MEMORY_HEAPS]) const;

        // One line per shared image block, so slack in partly used blocks can be told apart from blocks held empty.
        void LogSharedBlocks(FStringView Label) const;

        // Takes out the image blocks empty for IdleTrims, keeping one spare per type up to MaxSpareBytes, or every empty one in a heap Budgets puts over its limit. The caller frees Out.
        void TakeIdleBlocks(uint64 Trim, uint64 IdleTrims, uint64 MaxSpareBytes, const FHeapBudget* Budgets, TVector<VkDeviceMemory>& Out);

    private:

        struct FCandidates
        {
            uint32 Types[VK_MAX_MEMORY_TYPES];
            uint32 Num = 0;
        };

        FCandidates RankTypes(uint32 TypeBits, RHI::EMemoryType Type) const;
        VkResult    AllocateMemory(uint64 Size, uint32 TypeIndex, const void* Next, float Priority, VkDeviceMemory& Out) const;
        bool        FitsBudget(uint32 TypeIndex, uint64 Size) const;
        bool        AllocateShared(const VkMemoryRequirements& Requirements, float Priority, FMemoryAllocation& Out);
        // Caller holds Mutex. Moves one block to its place in SharedBlocks, which runs from fullest to emptiest.
        void        ReorderBlockLocked(FSharedMemoryBlock* Block);
        bool        AllocateOwn(const VkMemoryRequirements& Requirements, RHI::EMemoryType Type, const void* Next, float Priority, bool bCheckBudget, FMemoryAllocation& Out);
        // Caller holds Mutex.
        void        NoteBlockLocked(uint32 TypeIndex, uint64 Bytes, bool bAdded);
        void        NoteAllocationLocked(uint32 TypeIndex, uint64 Bytes, bool bAdded);

        const FApi*                      Api            = nullptr;
        VkPhysicalDevice                 PhysicalDevice = VK_NULL_HANDLE;
        VkDevice                         Device         = VK_NULL_HANDLE;
        VkPhysicalDeviceMemoryProperties Properties     = {};
        bool                             bMemoryBudget   = false;
        bool                             bMemoryPriority = false;
        uint64                           SharedBlockSize[VK_MAX_MEMORY_HEAPS] = {};

        mutable FMutex                          Mutex;
        // Fullest first, so the first block with room is the one that keeps the others draining.
        TVector<TUniquePtr<FSharedMemoryBlock>> SharedBlocks;
        FHeapBudget                             Held[VK_MAX_MEMORY_HEAPS];
    };
}
