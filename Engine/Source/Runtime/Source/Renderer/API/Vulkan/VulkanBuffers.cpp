#include "RuntimePCH.h"
#include "VulkanDevice.h"

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Profiler/Profile.h"
#include "Log/Log.h"
#include "Memory/MemoryTracking.h"
#include "Platform/Time/PlatformTime.h"
#include "Renderer/RHIUpload.h"
#include "Renderer/RHIDiagnostics.h"

namespace Lumina::RHI
{
    constexpr VkBufferUsageFlags kDefaultBufferUsages =
          VK_BUFFER_USAGE_INDEX_BUFFER_BIT
        | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
        | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
        | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
        | VK_BUFFER_USAGE_TRANSFER_DST_BIT
        | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
        | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
        | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

    // Indexed by EMemoryType. The host-visible classes stay small because a non-ReBAR aperture is ~256 MiB total.
    constexpr uint64 kMemoryPageSize[3] =
    {
        64  * Constants::kMiB,   // CPUWrite
        32  * Constants::kMiB,   // CPURead
        256 * Constants::kMiB,   // GPUOnly
    };

    constexpr uint64 kMinMemoryPageSize = 8 * Constants::kMiB;

    static void ReleaseNow(const FDeviceImpl::FReleaseWorker::FItem& Item)
    {
        if (Item.View != VK_NULL_HANDLE)
        {
            Vk().DestroyImageView(GetDevice()->Device, Item.View, Vulkan::HostAllocator());
        }
        if (Item.Image != VK_NULL_HANDLE)
        {
            Vk().DestroyImage(GetDevice()->Device, Item.Image, Vulkan::HostAllocator());
        }
        else if (Item.Buffer != VK_NULL_HANDLE)
        {
            Vk().DestroyBuffer(GetDevice()->Device, Item.Buffer, Vulkan::HostAllocator());
        }
        if (Item.BlockMemory != VK_NULL_HANDLE)
        {
            Vk().FreeMemory(GetDevice()->Device, Item.BlockMemory, Vulkan::HostAllocator());
        }
        Vulkan::FMemoryAllocation Memory = Item.Memory;
        GetDevice()->MemoryAllocator.Free(Memory);
    }

    // How long the driver goes without creating memory before the worker hands it the next free.
    static constexpr double kReleaseQuietSeconds = 0.25;
    static constexpr uint32 kReleaseQuietPollMs  = 10;
    // The longest a batch waits for quiet, so steady texture streaming cannot hold freed memory forever.
    static constexpr double kReleaseMaxHoldSeconds = 2.0;

    // Stamped on every buffer block or image creation, which the release worker waits out.
    void NoteDriverAllocation()
    {
        GetDevice()->Release.LastAllocCycles.store(PlatformTime::Cycles(), std::memory_order_relaxed);
    }

    void StartReleaseWorker()
    {
        FDeviceImpl::FReleaseWorker& Release = GetDevice()->Release;
        Release.bStop  = false;
        Release.Thread = FThread(FThreadOptions{ .Name = "RHI Release", .Priority = EThreadPriority::Background }, [&Release]()
        {
            TVector<FDeviceImpl::FReleaseWorker::FItem> Batch;
            for (;;)
            {
                {
                    FUniqueLock Lock(Release.Mutex);
                    Release.Wake.Wait(Lock, [&Release] { return Release.bStop || !Release.Items.IsEmpty(); });
                    if (Release.Items.IsEmpty())
                    {
                        return;
                    }
                    Batch = Move(Release.Items);
                    Release.Items.Reset();
                }

                const uint64 BatchStart = PlatformTime::Cycles();
                for (const FDeviceImpl::FReleaseWorker::FItem& Item : Batch)
                {
                    // Held while the frame is allocating, so a scene load's new buffers never queue behind an old one's free in the driver.
                    while (!Release.bStop
                        && PlatformTime::ToSeconds(PlatformTime::Cycles() - Release.LastAllocCycles.load(std::memory_order_relaxed)) < kReleaseQuietSeconds
                        && PlatformTime::ToSeconds(PlatformTime::Cycles() - BatchStart) < kReleaseMaxHoldSeconds)
                    {
                        PlatformTime::SleepMilliseconds(kReleaseQuietPollMs);
                    }
                    LUMINA_PROFILE_SECTION("RHI::ReleaseMemory");
                    ReleaseNow(Item);
                }
            }
        });
    }

    // Frees inline once the worker has stopped, so a release during teardown still reaches the driver.
    void QueueRelease(const FDeviceImpl::FReleaseWorker::FItem& Item)
    {
        FDeviceImpl::FReleaseWorker& Release = GetDevice()->Release;
        {
            FScopeLock Lock(Release.Mutex);
            if (Release.Thread.Joinable() && !Release.bStop)
            {
                Release.Items.Add(Item);
                Release.Wake.NotifyOne();
                return;
            }
        }
        ReleaseNow(Item);
    }

    // Drains what is queued before returning, since the allocator the frees go through is destroyed next.
    void StopReleaseWorker()
    {
        FDeviceImpl::FReleaseWorker& Release = GetDevice()->Release;
        {
            FScopeLock Lock(Release.Mutex);
            Release.bStop = true;
            Release.Wake.NotifyAll();
        }
        if (Release.Thread.Joinable())
        {
            Release.Thread.Join();
        }
    }

    // Bumped under the write lock on every insert, erase and clear, which is what can move a cached block.
    static TAtomic<uint64> GMemoryBlockGeneration{ 1 };

    // A copy rather than a pointer into the ledger, so a hit reads nothing the write lock guards.
    struct FBlockCacheEntry
    {
        GPUPtr   Device     = 0;
        uint64   Size       = 0;
        VkBuffer Buffer     = VK_NULL_HANDLE;
        uint64   Generation = 0;
    };

    // Indirect draws and staged copies resolve the same few buffers every call, so a tiny cache nearly always hits.
    static constexpr uint32 kBlockCacheSize = 4;

    struct FBlockCache
    {
        FBlockCacheEntry Entries[kBlockCacheSize];
        uint32           NextSlot = 0;
    };

    static FBlockCache& ThreadBlockCache()
    {
        static thread_local FBlockCache Cache;
        return Cache;
    }

    static const FMemoryBlock* SearchSorted(const TVector<FMemoryBlock>& Blocks, GPUPtr Ptr)
    {
        auto It = Algo::UpperBound(Blocks, Ptr, [](GPUPtr Value, const FMemoryBlock& Block) { return Value < Block.Device; });
        if (It == Blocks.begin())
        {
            return nullptr;
        }
        --It;
        if (Ptr - It->Device >= It->Size)
        {
            return nullptr;
        }
        return It;
    }

    const FMemoryBlock* SearchMemory(GPUPtr Ptr)
    {
        const FMemoryBlock* Found = SearchSorted(GetDevice()->MemoryPages, Ptr);
        return Found != nullptr ? Found : SearchSorted(GetDevice()->DedicatedBlocks, Ptr);
    }

#if USING(WITH_EDITOR)
    static constexpr uint32 kFreedBlockHistory = 4096;

    // Allocated once and overwritten forever after, since this runs on the free path.
    static void RecordFreedBlockLocked(GPUPtr Device, uint64 Size, const char* Name)
    {
        TVector<FFreedBlock>& Ring = GetDevice()->FreedBlocks;
        if (static_cast<uint32>(Ring.Num()) < kFreedBlockHistory)
        {
            Ring.SetNum(kFreedBlockHistory);
            for (FFreedBlock& Entry : Ring)
            {
                Entry.Device = 0;
                Entry.Size   = 0;
            }
        }

        FFreedBlock& Entry  = Ring[GetDevice()->FreedBlockCursor];
        Entry.Device        = Device;
        Entry.Size          = Size;
        Entry.SubmitOrdinal = GetDevice()->SubmitOrdinal.load(std::memory_order_relaxed);
        CopyBlockName(Entry.Name, Name);

        GetDevice()->FreedBlockCursor = (GetDevice()->FreedBlockCursor + 1u) % kFreedBlockHistory;
    }
#endif

    void CopyBlockName(char (&Dest)[kMaxBlockNameLength], const char* Name)
    {
        if (Name == nullptr)
        {
            Dest[0] = '\0';
            return;
        }

        std::snprintf(Dest, kMaxBlockNameLength, "%s", Name);
    }

    void GetGPUMemoryStats(FGPUMemoryStats& Out)
    {
        Out = FGPUMemoryStats{};
        if (GetDevice() == nullptr)
        {
            return;
        }

        VkPhysicalDeviceMemoryProperties MemProps{};
        Vk().GetPhysicalDeviceMemoryProperties(GetDevice()->PhysicsDevice, &MemProps);

        Vulkan::FHeapBudget Budgets[VK_MAX_MEMORY_HEAPS];
        GetDevice()->MemoryAllocator.GetHeapBudgets(Budgets);

        for (uint32 HeapIndex = 0; HeapIndex < MemProps.memoryHeapCount; ++HeapIndex)
        {
            const Vulkan::FHeapBudget& Budget = Budgets[HeapIndex];

            FGPUMemoryHeapStats Heap;
            Heap.HeapIndex       = HeapIndex;
            Heap.bDeviceLocal    = (MemProps.memoryHeaps[HeapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
            Heap.BudgetBytes     = Budget.BudgetBytes;
            Heap.UsageBytes      = Budget.UsageBytes;
            Heap.AllocatedBytes  = Budget.AllocationBytes;
            Heap.BlockBytes      = Budget.BlockBytes;
            Heap.BlockCount      = Budget.BlockCount;
            Heap.AllocationCount = Budget.AllocationCount;

            for (uint32 TypeIndex = 0; TypeIndex < MemProps.memoryTypeCount; ++TypeIndex)
            {
                if (MemProps.memoryTypes[TypeIndex].heapIndex != HeapIndex)
                {
                    continue;
                }
                if (MemProps.memoryTypes[TypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
                {
                    Heap.bHostVisible = true;
                }
            }
            Heap.bReBAR = Heap.bDeviceLocal && Heap.bHostVisible && MemProps.memoryHeaps[HeapIndex].size > (256ull << 20);

            Out.TotalBudget      += Heap.BudgetBytes;
            Out.TotalUsage       += Heap.UsageBytes;
            Out.TotalAllocated   += Heap.AllocatedBytes;
            Out.TotalBlockBytes  += Heap.BlockBytes;
            Out.TotalAllocations += Heap.AllocationCount;
            Out.TotalBlocks      += Heap.BlockCount;
            Out.Heaps.Add(Heap);
        }
    }

    static const char* MemoryTypeToString(EMemoryType Type)
    {
        switch (Type)
        {
        case EMemoryType::CPUWrite: return "CPUWrite";
        case EMemoryType::CPURead:  return "CPURead";
        case EMemoryType::GPUOnly:  return "GPUOnly";
        }
        return "Unknown";
    }

    void PanicOutOfGPUMemory(const char* What, VkResult Result)
    {
        FGPUMemoryStats Stats;
        GetGPUMemoryStats(Stats);

        LOG_CRITICAL("GPU OUT OF MEMORY allocating {}: {}", What, Vulkan::VkResultToString(Result));
        for (const FGPUMemoryHeapStats& Heap : Stats.Heaps)
        {
            const char* Kind = Heap.bReBAR      ? "Device (ReBAR)"
                             : Heap.bDeviceLocal ? (Heap.bHostVisible ? "Device (BAR)" : "Device")
                             : "Host";

            LOG_CRITICAL("  Heap {} {}: {} / {} MiB used, {} allocations across {} blocks.",
                Heap.HeapIndex, Kind, Heap.UsageBytes >> 20, Heap.BudgetBytes >> 20, Heap.AllocationCount, Heap.BlockCount);
        }

        PANIC("GPU out of memory allocating {}.", What);
        std::unreachable();
    }

    // Share of a small (non-ReBAR) CPU-visible VRAM aperture that any one CPU-write ring may reserve.
    static constexpr uint64 kCPUWriteApertureDivisor = 4;
    static constexpr uint64 kMinCPUWriteSlice        = 8 * Constants::kMiB;

    // Zero under ReBAR, and zero with no host-visible VRAM heap, where a CPU write already lands in system memory.
    static uint64 SmallCPUWriteAperture()
    {
        FGPUMemoryStats Stats;
        GetGPUMemoryStats(Stats);

        uint64 Aperture = 0;
        for (const FGPUMemoryHeapStats& Heap : Stats.Heaps)
        {
            if (!Heap.bDeviceLocal || !Heap.bHostVisible)
            {
                continue;
            }
            if (Heap.bReBAR)
            {
                return 0;
            }
            Aperture = Math::Max(Aperture, Heap.BudgetBytes);
        }
        return Aperture;
    }

    uint64 GetCPUWriteSliceCap(uint32 SliceCount)
    {
        if (GetDevice() == nullptr || SliceCount == 0)
        {
            return ~0ull;
        }

        const uint64 Aperture = SmallCPUWriteAperture();
        if (Aperture == 0)
        {
            return ~0ull;
        }

        const uint64 PerSlice = (Aperture / kCPUWriteApertureDivisor) / SliceCount;
        return Math::Max(kMinCPUWriteSlice, (PerSlice / Constants::kMiB) * Constants::kMiB);
    }

    uint64 Internal::ClampCPUWriteSlice(const char* RingName, uint64 DesiredSliceSize, uint32 SliceCount)
    {
        const uint64 Cap = GetCPUWriteSliceCap(SliceCount);
        if (Cap >= DesiredSliceSize)
        {
            return DesiredSliceSize;
        }

        LOG_DISPLAY("RHI: {} ring clamped {} MiB -> {} MiB/slice x{} (ReBAR off, {} MiB CPU-visible aperture).",
            RingName, DesiredSliceSize >> 20, Cap >> 20, SliceCount, SmallCPUWriteAperture() >> 20);
        return Cap;
    }

#if USING(WITH_EDITOR)
    void GetGPUAllocations(TVector<FGPUAllocationInfo>& Out)
    {
        Out.Reset();
        if (GetDevice() == nullptr)
        {
            return;
        }

        {
            FReadScopeLock Lock(GetDevice()->MemoryMutex);
            Out.Reserve(GetDevice()->AllocationLedger.Num());

            for (const auto& [Address, Record] : GetDevice()->AllocationLedger)
            {
                FGPUAllocationInfo& Alloc = Out.AddDefaultedGetRef();
                Alloc.Kind   = EGPUAllocationKind::Buffer;
                Alloc.Size   = Record.Size;
                Alloc.Memory = Record.MemType;
                std::snprintf(Alloc.Name, kMaxGPUAllocationName, "%s", Record.Name);
            }
        }

        {
            FScopeLock Lock(GetDevice()->TextureLedgerMutex);
            Out.Reserve(Out.Num() + GetDevice()->TextureLedger.Num());

            for (const auto& [Handle, Record] : GetDevice()->TextureLedger)
            {
                FGPUAllocationInfo& Alloc = Out.AddDefaultedGetRef();
                Alloc.Kind = EGPUAllocationKind::Texture;
                Alloc.Size = Record.Size;
                Alloc.Desc = Record.Desc;
                std::snprintf(Alloc.Name, kMaxGPUAllocationName, "%s", Record.Name);
            }
        }
    }
#endif

    // Creates the buffer, binds its memory and resolves the device address. Leaves Suballocator null.
    static bool CreateBackingBlock(uint64 Size, EMemoryType Type, FMemoryBlock& Out)
    {
        NoteDriverAllocation();

        VkBufferCreateInfo BufferInfo = {};
        BufferInfo.sType  = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        BufferInfo.size   = Size;
        BufferInfo.usage  = kDefaultBufferUsages;

        if (GetDevice()->NumSharedQueueFamilies > 1)
        {
            BufferInfo.sharingMode           = VK_SHARING_MODE_CONCURRENT;
            BufferInfo.queueFamilyIndexCount = GetDevice()->NumSharedQueueFamilies;
            BufferInfo.pQueueFamilyIndices   = GetDevice()->SharedQueueFamilies.GetData();
        }
        else
        {
            BufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        }

        VkBuffer Buffer = VK_NULL_HANDLE;
        if (Vk().CreateBuffer(GetDevice()->Device, &BufferInfo, Vulkan::HostAllocator(), &Buffer) != VK_SUCCESS)
        {
            return false;
        }

        Vulkan::FMemoryAllocation Memory;
        if (!GetDevice()->MemoryAllocator.AllocateBuffer(Buffer, Type, Memory))
        {
            Vk().DestroyBuffer(GetDevice()->Device, Buffer, Vulkan::HostAllocator());
            return false;
        }

        // GPU-read memory that fell out of the BAR means every shader/transfer read crosses PCIe.
        const VkMemoryPropertyFlags Props = GetDevice()->MemoryAllocator.GetProperties().memoryTypes[Memory.TypeIndex].propertyFlags;
        if (Type == EMemoryType::CPUWrite && (Props & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0)
        {
            LOG_WARN_ONCE("RHI: CPUWrite allocation ({} KiB) landed in host memory instead of the ReBAR heap (budget pressure or ReBAR disabled). GPU reads of it will cross PCIe.", Size / 1024);
        }

        const VkBufferDeviceAddressInfo AddressInfo
        {
            .sType  = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .pNext  = nullptr,
            .buffer = Buffer,
        };

        Out = FMemoryBlock
        {
            .Buffer       = Buffer,
            .Memory       = Memory,
            .Host         = Memory.Mapped,
            .Device       = Vk().GetBufferDeviceAddress(*GetDevice(), &AddressInfo),
            .Size         = Size,
            .MemType      = Type
        };

        return true;
    }

    static uint64 PageFreeBytes(int32 PageIndex)
    {
        return GetDevice()->MemoryPages[PageIndex].Suballocator->GetFreeBytes();
    }

    // Caller holds MemoryMutex exclusively. Indices shift whenever a page comes or goes, so the order is rebuilt then.
    static void RebuildPageOrderLocked()
    {
        for (TVector<int32>& Order : GetDevice()->PageOrder)
        {
            Order.Reset();
        }
        for (int32 PageIndex = 0; PageIndex < GetDevice()->MemoryPages.Num(); ++PageIndex)
        {
            GetDevice()->PageOrder[(uint32)GetDevice()->MemoryPages[PageIndex].MemType].Add(PageIndex);
        }
        for (TVector<int32>& Order : GetDevice()->PageOrder)
        {
            Algo::Sort(Order, [](int32 A, int32 B) { return PageFreeBytes(A) < PageFreeBytes(B); });
            for (int32 Slot = 0; Slot < Order.Num(); ++Slot)
            {
                GetDevice()->MemoryPages[Order[Slot]].OrderSlot = Slot;
            }
        }
    }

    // Caller holds MemoryMutex exclusively. Moves one page to its place after its free space changed.
    static void ReorderPageLocked(int32 PageIndex)
    {
        FMemoryBlock& Page = GetDevice()->MemoryPages[PageIndex];
        TVector<int32>& Order = GetDevice()->PageOrder[(uint32)Page.MemType];
        const uint64 FreeBytes = Page.Suballocator->GetFreeBytes();
        int32 Slot = Page.OrderSlot;
        while (Slot > 0 && PageFreeBytes(Order[Slot - 1]) > FreeBytes)
        {
            Order[Slot] = Order[Slot - 1];
            GetDevice()->MemoryPages[Order[Slot]].OrderSlot = Slot;
            --Slot;
        }
        while (Slot + 1 < Order.Num() && PageFreeBytes(Order[Slot + 1]) < FreeBytes)
        {
            Order[Slot] = Order[Slot + 1];
            GetDevice()->MemoryPages[Order[Slot]].OrderSlot = Slot;
            ++Slot;
        }
        Order[Slot] = PageIndex;
        Page.OrderSlot = Slot;
    }

    // Caller holds MemoryMutex exclusively.
    static FMemoryBlock* InsertBlockLocked(FMemoryBlock&& Block)
    {
        TVector<FMemoryBlock>& Blocks = Block.Suballocator.IsValid() ? GetDevice()->MemoryPages : GetDevice()->DedicatedBlocks;
        const int32 Pos = static_cast<int32>(Algo::LowerBound(Blocks, Block.Device, [](const FMemoryBlock& Existing, GPUPtr Value) { return Existing.Device < Value; }) - Blocks.begin());
        Blocks.Insert(Move(Block), Pos);
        FMemoryBlock* Inserted = &Blocks[Pos];
        if (Inserted->Suballocator.IsValid())
        {
            RebuildPageOrderLocked();
        }

        const uint32 TypeIndex = (uint32)Inserted->MemType;
        GetDevice()->HeldBytes[TypeIndex] += Inserted->Size;
        GetDevice()->PeakHeldBytes[TypeIndex] = Math::Max(GetDevice()->PeakHeldBytes[TypeIndex], GetDevice()->HeldBytes[TypeIndex]);
        GMemoryBlockGeneration.fetch_add(1, std::memory_order_release);
        return Inserted;
    }

    // Caller holds MemoryMutex exclusively. Null when even the smallest page could not be created.
    static FMemoryBlock* CreatePageLocked(EMemoryType Type, uint64 MinimumSize)
    {
        uint64 LargestExisting = 0;
        for (const FMemoryBlock& Existing : GetDevice()->MemoryPages)
        {
            LargestExisting = Existing.MemType == Type ? Math::Max(LargestExisting, Existing.Size) : LargestExisting;
        }
        const uint64 Floor = Math::Max(MinimumSize, kMinMemoryPageSize);
        uint64 PageSize = Math::Max(Vulkan::GrowingBlockSize(kMemoryPageSize[(uint32)Type], LargestExisting, MinimumSize), Floor);

        FMemoryBlock Page = {};
        while (!CreateBackingBlock(PageSize, Type, Page))
        {
            if (PageSize <= Floor)
            {
                return nullptr;
            }
            PageSize = Math::Max(PageSize / 2, Floor);
        }

        Page.Suballocator = MakeUnique<FRangeAllocator>(PageSize);

        char PageName[kMaxBlockNameLength];
        std::snprintf(PageName, kMaxBlockNameLength, "MemoryPage.%s.%llu",
                      MemoryTypeToString(Type), (unsigned long long)GetDevice()->MemoryPages.Num());
        NameObject(VK_OBJECT_TYPE_BUFFER, (uint64)Page.Buffer, PageName);

        LOG_INFO("RHI: new {} MiB {} memory page at {:#x}.", PageSize >> 20, MemoryTypeToString(Type), Page.Device);

        return InsertBlockLocked(Move(Page));
    }

    // Caller holds MemoryMutex exclusively.
    static void RecordAllocationLocked(const FGPUAllocation& Allocation, EMemoryType Type, FRangeAllocator* Suballocator, FRangeAllocator::FHandle Range)
    {
        FAllocationRecord& Record = GetDevice()->AllocationLedger[Allocation.Gpu];
        Record.Device            = Allocation.Gpu;
        Record.Size              = Allocation.Size;
        Record.MemType           = Type;
        Record.Suballocator      = Suballocator;
        Record.Range             = Range;
#if USING(WITH_EDITOR)
        Record.Name[0] = 0;
        ++GetDevice()->MallocCount;
        ++GetDevice()->LiveAllocations;
        GetDevice()->PeakLiveAllocations = Math::Max(GetDevice()->PeakLiveAllocations, GetDevice()->LiveAllocations);
#endif
    }

    // Caller holds MemoryMutex exclusively.
    static bool TrySuballocateLocked(FMemoryBlock& Page, uint64 Size, uint64 Reserved, uint64 Alignment, FGPUAllocation& Out)
    {
        FRangeAllocator::FHandle Handle = FRangeAllocator::kInvalidHandle;
        uint64                   Offset = 0;
        if (!Page.Suballocator->Allocate(Reserved, Alignment, Handle, Offset))
        {
            return false;
        }

        // An aligned offset only yields an aligned address when the page base is aligned too.
        const GPUPtr Address = Page.Device + Offset;
        if ((Address % Alignment) != 0)
        {
            Page.Suballocator->Free(Handle);
            return false;
        }

        Out = FGPUAllocation
        {
            .Cpu    = Page.Host != nullptr ? static_cast<std::byte*>(Page.Host) + Offset : nullptr,
            .Gpu    = Address,
            .Size   = Size,
        };
        RecordAllocationLocked(Out, Page.MemType, Page.Suballocator.Get(), Handle);

        return true;
    }

    FGPUAllocation Malloc(uint64 Size, uint64 Alignment, EMemoryType Type)
    {
        LUMINA_MEMORY_SCOPE("RHI");
        // A headless process never makes a device, and assets loading there still ask for GPU memory.
        if (Size == 0 || GetDevice() == nullptr)
        {
            return {};
        }

        const VkPhysicalDeviceLimits& Limits = GetDevice()->Properties.limits;
        Alignment = Math::Max<uint64>(Alignment, Math::Max<uint64>(Limits.optimalBufferCopyOffsetAlignment, Limits.nonCoherentAtomSize));
        Alignment = Math::Max<uint64>(Alignment, (uint64)kDefaultAlign);
        const uint64 Reserved = Math::AlignUp(Size, Alignment);

        FGPUAllocation Out = {};

        FWriteScopeLock Lock(GetDevice()->MemoryMutex);

        if (Reserved < Internal::kDedicatedMemoryThreshold)
        {
            // Pages too full to hold Reserved are skipped by the search, and a fragmented page falls through to the next emptiest.
            const TVector<int32>& Order = GetDevice()->PageOrder[(uint32)Type];
            const auto First = Algo::LowerBound(Order, Reserved, [](int32 PageIndex, uint64 Value) { return PageFreeBytes(PageIndex) < Value; });
            for (auto It = First; It != Order.end(); ++It)
            {
                const int32 PageIndex = *It;
                if (TrySuballocateLocked(GetDevice()->MemoryPages[PageIndex], Size, Reserved, Alignment, Out))
                {
                    ReorderPageLocked(PageIndex);
                    return Out;
                }
            }

            if (FMemoryBlock* Page = CreatePageLocked(Type, Reserved))
            {
                if (TrySuballocateLocked(*Page, Size, Reserved, Alignment, Out))
                {
                    ReorderPageLocked(static_cast<int32>(Page - GetDevice()->MemoryPages.GetData()));
                    return Out;
                }
            }
        }

        // Too large to pool, or no page could be created for it.
        FMemoryBlock Block = {};
        if (!CreateBackingBlock(Reserved, Type, Block))
        {
            PanicOutOfGPUMemory(*::Lumina::Format("a {} KiB {} buffer", Reserved / 1024, MemoryTypeToString(Type)), VK_ERROR_OUT_OF_DEVICE_MEMORY);
        }

        Out = FGPUAllocation
        {
            .Cpu    = static_cast<std::byte*>(Block.Host),
            .Gpu    = Block.Device,
            .Size   = Size,
        };
        InsertBlockLocked(Move(Block));
        RecordAllocationLocked(Out, Type, nullptr, FRangeAllocator::kInvalidHandle);

        return Out;
    }

    FGPUAllocation Malloc(uint64 Size, EMemoryType Type)
    {
        return Malloc(Size, kDefaultAlign, Type);
    }

    void NameObject(VkObjectType Type, uint64 Handle, const char* Name)
    {
        if (Vk().SetDebugUtilsObjectNameEXT == nullptr || Name == nullptr || Handle == 0)
        {
            return;
        }

        const VkDebugUtilsObjectNameInfoEXT Info
        {
            .sType        = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
            .pNext        = nullptr,
            .objectType   = Type,
            .objectHandle = Handle,
            .pObjectName  = Name
        };

        Vk().SetDebugUtilsObjectNameEXT(*GetDevice(), &Info);
    }

    void SetDebugName(GPUPtr GPU, const char* Name)
    {
        if (GetDevice() == nullptr)
        {
            return;
        }

        FWriteScopeLock Lock(GetDevice()->MemoryMutex);

        // A page's buffer is shared, so only a dedicated block's object name describes one allocation.
        const FMemoryBlock* Block = SearchMemory(GPU);
        if (Block != nullptr && !Block->Suballocator.IsValid())
        {
            NameObject(VK_OBJECT_TYPE_BUFFER, (uint64)Block->Buffer, Name);
        }

#if USING(WITH_EDITOR)
        if (auto It = GetDevice()->AllocationLedger.Find(GPU); It != nullptr)
        {
            CopyBlockName(It->Name, Name);
        }
#endif
    }

    // Long enough that a page emptied between two loads is reused rather than released and created again.
    static constexpr uint64 kPageIdleTrimsBeforeRelease = 120;

    // The driver's budget query is not free, so trims only ask it this often.
    static constexpr uint64 kTrimsPerBudgetCheck = 30;

    // An empty page or image block larger than this holds more memory than the churn it saves is worth, so it goes once idle.
    static constexpr uint64 kMaxKeptSpareBytes = 64ull << 20;

    // Caller holds MemoryMutex exclusively.
    static void ReleasePageLocked(int32 PageIndex)
    {
        const FMemoryBlock Page = Move(GetDevice()->MemoryPages[PageIndex]);
        GetDevice()->MemoryPages.RemoveAt(PageIndex);
        RebuildPageOrderLocked();
        GetDevice()->HeldBytes[(uint32)Page.MemType] -= Page.Size;
        ++GetDevice()->ReleasedPages;

        QueueRelease({ .Buffer = Page.Buffer, .Memory = Page.Memory });
        GMemoryBlockGeneration.fetch_add(1, std::memory_order_release);

        LOG_INFO("RHI: released an empty {} MiB {} memory page at {:#x}.", Page.Size >> 20, MemoryTypeToString(Page.MemType), Page.Device);
    }

    void TrimMemoryPages()
    {
        if (GetDevice() == nullptr)
        {
            return;
        }

        Vulkan::FHeapBudget Budgets[VK_MAX_MEMORY_HEAPS];
        const bool bCheckBudget = (GetDevice()->TrimCount + 1) % kTrimsPerBudgetCheck == 0;
        if (bCheckBudget)
        {
            GetDevice()->MemoryAllocator.GetHeapBudgets(Budgets);
        }

        FWriteScopeLock Lock(GetDevice()->MemoryMutex);
        const uint64 Trim = ++GetDevice()->TrimCount;

        TVector<VkDeviceMemory> IdleBlocks;
        GetDevice()->MemoryAllocator.TakeIdleBlocks(Trim, kPageIdleTrimsBeforeRelease, kMaxKeptSpareBytes, bCheckBudget ? Budgets : nullptr, IdleBlocks);
        for (VkDeviceMemory Block : IdleBlocks)
        {
            QueueRelease({ .BlockMemory = Block });
        }

        // One small empty page per type stays, so allocation churn around it never reaches the driver, unless its heap is over budget.
        bool bKeptSpare[kNumMemoryTypes] = {};
        for (int32 i = GetDevice()->MemoryPages.Num(); i-- > 0;)
        {
            FMemoryBlock& Page = GetDevice()->MemoryPages[i];
            if (!Page.Suballocator->IsEmpty())
            {
                Page.EmptySinceTrim = 0;
                continue;
            }

            if (Page.EmptySinceTrim == 0)
            {
                Page.EmptySinceTrim = Trim;
            }

            if (bCheckBudget && Budgets[GetDevice()->MemoryAllocator.HeapOf(Page.Memory.TypeIndex)].IsOverBudget())
            {
                ReleasePageLocked(i);
                continue;
            }

            const uint32 TypeIndex = (uint32)Page.MemType;
            if (!bKeptSpare[TypeIndex] && Page.Size <= kMaxKeptSpareBytes)
            {
                bKeptSpare[TypeIndex] = true;
                continue;
            }

            if (Trim - Page.EmptySinceTrim >= kPageIdleTrimsBeforeRelease)
            {
                ReleasePageLocked(i);
            }
        }
    }

    void GetGPUPoolStats(FGPUPoolStats& Out)
    {
        Out = {};
        if (GetDevice() == nullptr)
        {
            return;
        }

        FReadScopeLock Lock(GetDevice()->MemoryMutex);
        for (const FMemoryBlock& Page : GetDevice()->MemoryPages)
        {
            const uint32 TypeIndex = (uint32)Page.MemType;
            Out.PageBytes[TypeIndex]     += Page.Size;
            Out.PageUsedBytes[TypeIndex] += Page.Suballocator->GetUsedBytes();
            Out.PageCount[TypeIndex]     += 1;
        }
        for (const FMemoryBlock& Block : GetDevice()->DedicatedBlocks)
        {
            Out.DedicatedBytes[(uint32)Block.MemType] += Block.Size;
        }
        for (uint32 TypeIndex = 0; TypeIndex < kNumMemoryTypes; ++TypeIndex)
        {
            Out.PeakHeldBytes[TypeIndex] = GetDevice()->PeakHeldBytes[TypeIndex];
        }
        Out.ReleasedPages = GetDevice()->ReleasedPages;
    }

    void LogGPUPoolStats(FStringView Label)
    {
        FGPUPoolStats Stats;
        GetGPUPoolStats(Stats);

        for (uint32 TypeIndex = 0; TypeIndex < kNumMemoryTypes; ++TypeIndex)
        {
            LOG_DISPLAY("RHI pools [{}] {}: {} pages, {} MiB held, {} MiB used, {} MiB dedicated, {} MiB peak held.",
                Label, MemoryTypeToString((EMemoryType)TypeIndex), Stats.PageCount[TypeIndex],
                Stats.PageBytes[TypeIndex] >> 20, Stats.PageUsedBytes[TypeIndex] >> 20,
                Stats.DedicatedBytes[TypeIndex] >> 20, Stats.PeakHeldBytes[TypeIndex] >> 20);
        }
        LOG_DISPLAY("RHI pools [{}]: {} empty pages released so far.", Label, Stats.ReleasedPages);
        if (GetDevice() != nullptr)
        {
            GetDevice()->MemoryAllocator.LogSharedBlocks(Label);
        }
        Upload::LogStats(Label);
    }

    namespace
    {
        FAutoConsoleCommand GMemoryPoolsCommand(
            "RHI.MemoryPools",
            "Log the GPU memory pages, dedicated blocks and peak held bytes per memory type.",
            [] { LogGPUPoolStats("console"); });
    }

    void Internal::DestroyNow(const FGPUAllocation& Allocation)
    {
        if (GetDevice() == nullptr || Allocation.Gpu == 0)
        {
            return;
        }

        FWriteScopeLock Lock(GetDevice()->MemoryMutex);

        const auto Found = GetDevice()->AllocationLedger.Find(Allocation.Gpu);
        if (Found == nullptr)
        {
            LOG_ERROR("RHI: free of {:#x}, which no live allocation starts at.", Allocation.Gpu);
            return;
        }
        const FAllocationRecord Record = (*Found);
        GetDevice()->AllocationLedger.Remove(Allocation.Gpu);

#if USING(WITH_EDITOR)
        GetDevice()->LiveAllocations -= GetDevice()->LiveAllocations != 0 ? 1u : 0u;
        RecordFreedBlockLocked(Record.Device, Record.Size, Record.Name);
#endif

        if (Record.Suballocator != nullptr)
        {
            Record.Suballocator->Free(Record.Range);
            if (const FMemoryBlock* Page = SearchSorted(GetDevice()->MemoryPages, Record.Device))
            {
                ReorderPageLocked(static_cast<int32>(Page - GetDevice()->MemoryPages.GetData()));
            }
            return;
        }

        auto It = Algo::LowerBound(GetDevice()->DedicatedBlocks, Allocation.Gpu, [](const FMemoryBlock& Block, GPUPtr Value) { return Block.Device < Value; });
        if (It != GetDevice()->DedicatedBlocks.end() && It->Device == Allocation.Gpu)
        {
            GetDevice()->HeldBytes[(uint32)It->MemType] -= It->Size;
            QueueRelease({ .Buffer = It->Buffer, .Memory = It->Memory });
            GetDevice()->DedicatedBlocks.RemoveAt(static_cast<int32>(It - GetDevice()->DedicatedBlocks.begin()));
            GMemoryBlockGeneration.fetch_add(1, std::memory_order_release);
        }
    }

    FString DescribeDeviceAddress(uint64 AddressLow, uint64 AddressHigh)
    {
        #if USING(WITH_EDITOR)
        if (GetDevice() == nullptr || AddressHigh < AddressLow)
        {
            return {};
        }

        // Past this, the nearest allocation is just whichever was closest in a 40-bit address space.
        constexpr uint64 kNeighborWindow = 64 * Constants::kMiB;

        // try_lock, since a thread stuck mid-Malloc would turn a crash report into a hang.
        FReadScopeLock Lock(GetDevice()->MemoryMutex, TryToLock);
        if (!Lock.OwnsLock())
        {
            return "allocation ledger was locked by another thread; no attribution";
        }

        const uint64 CurrentSubmit = GetDevice()->SubmitOrdinal.load(std::memory_order_relaxed);

        // The fault address has only page precision, so an exact-address probe misses by up to a page.
        const auto Overlaps = [&](GPUPtr Base, uint64 Size)
        {
            return Size != 0ull && Base <= AddressHigh && AddressLow < Base + Size;
        };

        const auto NameOf = [](const char* Name) { return (Name != nullptr && Name[0] != '\0') ? Name : "<unnamed>"; };

        // An overrun lands past the end of a buffer and inside nobody, which containment misses.
        struct FNeighbor
        {
            bool        bValid   = false;
            bool        bFreed   = false;
            bool        bPastEnd = false;   // the allocation ends before the fault, an overrun off its end
            uint64      Distance = 0;
            GPUPtr      Base     = 0;
            uint64      Size     = 0;
            uint64      Submit   = 0;
            const char* Name     = nullptr;
        };

        FNeighbor Nearest;

        const auto ConsiderNeighbor = [&](GPUPtr Base, uint64 Size, const char* Name, bool bFreed, uint64 Submit)
        {
            if (Size == 0ull)
            {
                return;
            }

            bool   bPastEnd  = false;
            uint64 Distance  = 0;

            if (Base + Size <= AddressLow)
            {
                bPastEnd = true;
                Distance = AddressLow - (Base + Size);
            }
            else if (Base > AddressHigh)
            {
                Distance = Base - AddressHigh;
            }
            else
            {
                return;   // overlapping, so containment is reported instead
            }

            if (Distance > kNeighborWindow || (Nearest.bValid && Distance >= Nearest.Distance))
            {
                return;
            }

            Nearest = FNeighbor{ true, bFreed, bPastEnd, Distance, Base, Size, Submit, Name };
        };

        // This runs once on a dying device, so clarity beats a clever bound that a large block defeats.
        for (const auto& [Address, Record] : GetDevice()->AllocationLedger)
        {
            if (Overlaps(Record.Device, Record.Size))
            {
                return FString(*::Lumina::Format("LIVE \"{}\" [{:#x} +{:#x}], fault {:#x} into it",
                                           NameOf(Record.Name), Record.Device, Record.Size,
                                           AddressLow - Record.Device));
            }

            ConsiderNeighbor(Record.Device, Record.Size, Record.Name, false, 0ull);
        }

        for (const FFreedBlock& Entry : GetDevice()->FreedBlocks)
        {
            if (Overlaps(Entry.Device, Entry.Size))
            {
                return FString(*::Lumina::Format("FREED \"{}\" [{:#x} +{:#x}], fault {:#x} into it, freed {} submit(s) before the loss",
                                           NameOf(Entry.Name), Entry.Device, Entry.Size,
                                           AddressLow - Entry.Device,
                                           CurrentSubmit - Entry.SubmitOrdinal));
            }

            ConsiderNeighbor(Entry.Device, Entry.Size, Entry.Name, true, Entry.SubmitOrdinal);
        }

        if (!Nearest.bValid)
        {
            return FString(*::Lumina::Format("no live or freed allocation within {} MiB",
                                       kNeighborWindow / Constants::kMiB));
        }

        const char* Relation = Nearest.bPastEnd ? "past the end of" : "before the start of";

        if (Nearest.bFreed)
        {
            return FString(*::Lumina::Format("{:#x} {} FREED \"{}\" [{:#x} +{:#x}], freed {} submit(s) before the loss",
                                       Nearest.Distance, Relation, NameOf(Nearest.Name), Nearest.Base, Nearest.Size,
                                       CurrentSubmit - Nearest.Submit));
        }

        return FString(*::Lumina::Format("{:#x} {} LIVE \"{}\" [{:#x} +{:#x}]",
                                   Nearest.Distance, Relation, NameOf(Nearest.Name),
                                   Nearest.Base, Nearest.Size));
        #else
        (void)AddressLow;
        (void)AddressHigh;
        return {};
        #endif
    }

    void FreeAllBuffers()
    {
        LOG_INFO("RHI: {} buffers at shutdown ({} pooled pages, {} dedicated).",
                 GetDevice()->MemoryPages.Num() + GetDevice()->DedicatedBlocks.Num(), GetDevice()->MemoryPages.Num(), GetDevice()->DedicatedBlocks.Num());
#if USING(WITH_EDITOR)
        LOG_INFO("RHI: {} allocations over the session, {} live at peak.", GetDevice()->MallocCount, GetDevice()->PeakLiveAllocations);
#endif

        for (TVector<FMemoryBlock>* Blocks : { &GetDevice()->MemoryPages, &GetDevice()->DedicatedBlocks })
        {
            for (FMemoryBlock& Block : *Blocks)
            {
                Vk().DestroyBuffer(GetDevice()->Device, Block.Buffer, Vulkan::HostAllocator());
                GetDevice()->MemoryAllocator.Free(Block.Memory);
            }
        }
        GetDevice()->MemoryPages.Reset();
        for (TVector<int32>& Order : GetDevice()->PageOrder)
        {
            Order.Reset();
        }
        GetDevice()->DedicatedBlocks.Reset();
        GetDevice()->AllocationLedger.Reset();
        GMemoryBlockGeneration.fetch_add(1, std::memory_order_release);
    }
}

namespace Lumina::Vulkan
{
    // Lock-free on a hit. A block that moved or died since it was cached bumped the generation, and a pointer into a freed block is the caller's bug either way.
    FBufferRange ResolveBuffer(VkDeviceAddress Address)
    {
        using namespace RHI;

        FBlockCache& Cache = ThreadBlockCache();
        const uint64 Generation = GMemoryBlockGeneration.load(std::memory_order_acquire);
        for (const FBlockCacheEntry& Entry : Cache.Entries)
        {
            // Underflow when the address is below the base wraps past Size, so one compare covers both ends.
            if (Entry.Generation == Generation && Address - Entry.Device < Entry.Size)
            {
                return { Entry.Buffer, Address - Entry.Device };
            }
        }

        FReadScopeLock Lock(GetDevice()->MemoryMutex);
        const FMemoryBlock* Block = SearchMemory(Address);
        if (Block == nullptr)
        {
            return {};
        }

        // Stamped with the generation read under the lock, so no writer can have moved the block in between.
        Cache.Entries[Cache.NextSlot] = FBlockCacheEntry{ Block->Device, Block->Size, Block->Buffer,
                                                          GMemoryBlockGeneration.load(std::memory_order_relaxed) };
        Cache.NextSlot = (Cache.NextSlot + 1u) % kBlockCacheSize;
        return { Block->Buffer, Address - Block->Device };
    }
}
