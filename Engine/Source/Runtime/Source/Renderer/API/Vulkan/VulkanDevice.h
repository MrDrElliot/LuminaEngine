#pragma once

#include "Containers/HandleAllocator.h"
#include "Containers/HashTable.h"
#include "Containers/SegmentArray.h"
#include "Containers/StaticArray.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Sync.h"
#include "Core/Threading/Thread.h"
#include "Memory/SmartPtr.h"
#include "Renderer/API/Vulkan/VulkanAllocator.h"
#include "Renderer/API/Vulkan/VulkanBuffers.h"
#include "Renderer/API/Vulkan/VulkanConversions.h"
#include "Renderer/API/Vulkan/VulkanLoader.h"
#include "Renderer/API/Vulkan/VulkanMacros.h"
#include "Renderer/API/Vulkan/VulkanMemory.h"
#include "Renderer/ErrorHandling/Vulkan/VulkanBreadcrumbs.h"
#include "Renderer/ErrorHandling/Vulkan/VulkanCrashTracker.h"
#include "Renderer/RHIInternal.h"
#include "Renderer/RHINative.h"

// Tracy resolves its few entry points through the proc-address getters it is handed, since the RHI exports no vk symbols.
#define TRACY_VK_USE_SYMBOL_TABLE
#include "tracy/TracyVulkan.hpp"

// The backend's records and the helpers its files share. Nothing outside API/Vulkan includes this.
namespace Lumina::RHI
{
    struct FDeviceImpl;

    constexpr uint32 kMaxBlockNameLength = 64;

    // One VkBuffer covering many allocations, or one dedicated allocation when Suballocator is null.
    struct FMemoryBlock
    {
        VkBuffer                    Buffer = VK_NULL_HANDLE;
        Vulkan::FMemoryAllocation   Memory;
        TUniquePtr<FRangeAllocator> Suballocator;
        void*                       Host   = nullptr;
        GPUPtr                      Device = 0;
        uint64                      Size   = 0;
        EMemoryType                 MemType = EMemoryType::GPUOnly;
        uint64                      EmptySinceTrim = 0;
        // Where this page sits in its type's PageOrder, kept by whoever moves it.
        int32                       OrderSlot = 0;
    };

    // One entry per allocation, keyed by base address, so Free is a lookup and tools name tenants, not pages.
    struct FAllocationRecord
    {
        GPUPtr               Device;
        uint64               Size;
        EMemoryType          MemType;
        // Null for a dedicated block.
        FRangeAllocator*         Suballocator;
        FRangeAllocator::FHandle Range;
#if USING(WITH_EDITOR)
        char                 Name[kMaxBlockNameLength];
#endif
    };

#if USING(WITH_EDITOR)
    struct FFreedBlock
    {
        GPUPtr          Device;
        uint64          Size;
        uint64          SubmitOrdinal;
        char            Name[kMaxBlockNameLength];
    };

    struct FTextureRecord
    {
        uint64          Size;
        FTextureDesc    Desc;
        char            Name[kMaxBlockNameLength];
    };
#endif

    struct FTexture
    {
        VkImage Image;
        VkImageView DefaultImageView = VK_NULL_HANDLE;
        // Invalid for a swapchain image, whose memory the presentation engine owns.
        Vulkan::FMemoryAllocation Memory;
        FTextureDesc Desc;
        // Bound into another texture's memory, so only the image itself is this one's to destroy.
        bool bBorrowsMemory = false;

#if USING(WITH_EDITOR)
        // A tripwire for a destroy that skipped unbind, since the heap's SampledOwners is the authority.
        uint32 BoundSampledSlot = kInvalidHeapSlot;
#endif

        operator VkImage() const { return Image; }
        operator VkImageView() const { return DefaultImageView; }
    };

    // A live slot's new view, held until that copy's frame slot has waited out every reader of the old one.
    struct FDeferredSampledWrite
    {
        uint32      Slot = kInvalidHeapSlot;
        VkImageView View = VK_NULL_HANDLE;
        VkSampler   Sampler = VK_NULL_HANDLE;
    };

    struct FTextureHeap
    {
        // One copy per frame slot, so a slot can change texture without rewriting a set an in-flight frame reads.
        VkDescriptorSet     DescriptorSets[kFramesInFlight] = {};
        FHandleAllocator    SamplerSlots;
        FHandleAllocator    SampledImageSlots;
        FHandleAllocator    RWImageSlots;

        TVector<VkSampler>   Samplers;
        TVector<FTextureH>   SampledOwners;
        TVector<VkImageView> RWImageViews;
        VkImageView          FallbackView = VK_NULL_HANDLE;

        TVector<FDeferredSampledWrite> DeferredWrites[kFramesInFlight];

        // Where each slot's pending write sits in DeferredWrites, so a load registering thousands of textures stays linear.
        THashMap<uint64, uint32>       DeferredWriteIndex[kFramesInFlight];
    };

    struct FSemaphore
    {
        VkSemaphore Semaphore;

        operator VkSemaphore() const { return Semaphore; }
    };

    struct FPipeline
    {
        VkPipeline Pipeline;
        VkPipelineBindPoint BindPoint;

        operator VkPipeline() const { return Pipeline; }
    };

    struct FSurface
    {
        VkSurfaceKHR Surface = VK_NULL_HANDLE;
    };

#if defined(LUMINA_WITH_GPU_PROFILING)
    struct FQueryPool
    {
        VkQueryPool Pool     = VK_NULL_HANDLE;
        uint32      Capacity = 0;
    };
#endif

    struct FPresentSync
    {
        VkSemaphore Semaphore = VK_NULL_HANDLE;
        VkFence     Fence     = VK_NULL_HANDLE;
    };

    struct FSwapchain
    {
        VkSurfaceKHR            Surface;
        VkSwapchainKHR          Swapchain;
        FUIntVector2           Extent;
        TVector<FTextureH>     Images;             // external FTextures (one per swapchain image)
        TVector<VkSemaphore>   AcquireSemaphores;  // binary, ring
        TVector<VkSemaphore>   PresentSemaphores;  // binary, one per image, only without swapchain maintenance1
        TVector<FPresentSync>  PresentSyncFree;    // with maintenance1, pairs whose present has finished
        TVector<FPresentSync>  PresentSyncInFlight;
        uint32                 AcquireIndex;
        uint32                 CurrentImageIndex;
        VkSemaphore            CurrentAcquire;
        FPresentSync           SubmittedSync;      // signaled by the frame submit, waited by the present after it
        bool                   bHDRRequested = false;
        bool                   bHDR          = false;   // built as HDR10, which a surface without it never is
    };

    // What a GPU copy crosses, since host-sourced bytes are the ones that cost PCIe bandwidth every frame.
    enum class ECopyTraffic : uint8
    {
        HostToDevice,
        DeviceToHost,
        DeviceToDevice,
        Fill,
        Count
    };

#if defined(TRACY_ENABLE)
    constexpr uint32 kMaxGPUZoneDepth = 16;
#endif

#if defined(LUMINA_WITH_GPU_PROFILING)
    constexpr uint32 kMaxProfilerDepth = 32;
#endif

    // What the driver already holds for a list, so setting the same thing again records nothing.
    struct FBoundState
    {
        VkPipeline        GraphicsPipeline = VK_NULL_HANDLE;
        VkPipeline        ComputePipeline  = VK_NULL_HANDLE;
        FGPURange         Indices;
        VkIndexType       IndexType        = VK_INDEX_TYPE_MAX_ENUM;
        // Vulkan rejects a zero-width viewport and a negative scissor offset, so no real set matches these.
        VkViewport        Viewport         = {};
        VkRect2D          Scissor          = { { -1, -1 }, {} };
        VkCullModeFlags   CullMode         = VK_CULL_MODE_FLAG_BITS_MAX_ENUM;
        float             LineWidth        = 0.0f;
        FDepthStencilDesc DepthStencil;
        bool              bDepthStencilSet = false;
        // The texture heap and the shared root pointers, which the first pipeline of a list brings in.
        bool              bRootSet         = false;
    };

    struct FCommandList
    {
        FDeviceImpl&        Device;
        // The entry points and pipeline layout again, since nearly every command needs both.
        const Vulkan::FApi& Vk;
        VkPipelineLayout    Layout;
        VkCommandBuffer     CommandBuffer;
        VkCommandPool       Pool;
        EQueueType          Queue;

        FBoundState         Bound;
        GPUPtr              SharedRoots[kNumSharedRoots] = {};

#if defined(TRACY_ENABLE)
        alignas(tracy::VkCtxScope) uint8 GPUZoneStack[kMaxGPUZoneDepth * sizeof(tracy::VkCtxScope)];
        uint32 GPUZoneDepth = 0;
#endif

        uint32 BreadcrumbStack[FGpuBreadcrumbs::MaxDepth] = {};
        uint32 BreadcrumbDepth = 0;

#if defined(LUMINA_WITH_GPU_PROFILING)
        // Per list, so scopes recorded in parallel on other lists or queues never nest under this one's.
        int32  ProfilerScopes[kMaxProfilerDepth] = {};
        uint32 ProfilerDepth = 0;
#endif

        // Tracked per list, since a submitted list is not reset until its frame slot comes back around.
        bool bOpen = false;

#if !defined(LE_SHIPPING)
        // As recorded, an indirect command counting once, for RHI::Submit to sum while stats are collected.
        uint32 NumDraws      = 0;
        uint32 NumDispatches = 0;
#endif

        operator VkCommandBuffer() const { return CommandBuffer; }
    };

    // Brackets every submit with two timestamps, so the GPU's busy time is known without the profiler.
    struct FFrameTimer
    {
        static constexpr uint32 kMaxSubmits = 64;

        struct FSlot
        {
            VkQueryPool     Pool = VK_NULL_HANDLE;
            TAtomic<uint32> Claimed{0};
        };

        FSlot         Slots[kFramesInFlight];
        TAtomic<bool> bEnabled{false};
        float         LastMs = 0.0f;
    };

    struct FDeviceImpl
    {
        VkInstance                      Instance = VK_NULL_HANDLE;
        VkDebugUtilsMessengerEXT        DebugMessenger = VK_NULL_HANDLE;
        VkPhysicalDeviceProperties      Properties = {};
        TVector<const char*>            EnabledDeviceExtensions;
        FDeviceCaps                     Caps;
        // Non-zero when the mesh stage must be pinned at pipeline creation, see the shuffle note.
        uint32                          MeshRequiredSubgroupSize = 0;
        uint32                          ComputeRequiredSubgroupSize = 0;
        bool                            bSwapchainColorSpace = false;
        // Set with the instance, since swapchain maintenance1 cannot be enabled without it.
        bool                            bSurfaceMaintenance1 = false;
        bool                            bHostQueryReset = false;
        // Per EQueueType, from the family it resolves to, since a transfer-only family may report no timestamp bits.
        bool                            bQueueTimestamps[3] = {};
        bool                            bQueueResetsQueries[3] = {};
#if USING(WITH_EDITOR)
        bool                            bPipelineStats = false;
        // Capture the driver's internal representations too, which costs pipeline creation time.
        bool                            bCaptureShaderISA = false;
#endif
        TUniquePtr<FVulkanCrashTracker> CrashTracker;
        FGpuBreadcrumbs                 Breadcrumbs;

        VkDevice                        Device;
        VkPhysicalDevice                PhysicsDevice;
        // Bindless binding sizes after clamping to the device's descriptor indexing limits.
        uint32                          SampledHeapCapacity = 0;
        uint32                          StorageHeapCapacity = 0;
        // The device's entry points and memory, first and so last to go, since every other member is torn down through them.
        Vulkan::FApi                    Api;
        Vulkan::FDeviceMemoryAllocator  MemoryAllocator;
        TArray<VkQueue, 3>              Queues;
        TArray<uint32, 3>               QueueFamilies;

        // Spare queues of the compute and transfer families, which no frame submits to or waits on.
        struct FUserQueue
        {
            VkQueue    Queue = VK_NULL_HANDLE;
            EQueueType Type  = EQueueType::Compute;
            FMutex     Mutex;
        };
        TArray<FUserQueue, Internal::kMaxUserQueues> UserQueues;
        uint32                          NumUserQueues = 0;

        TArray<uint32, 3>               SharedQueueFamilies;
        uint32                          NumSharedQueueFamilies = 0;
        // Checked by the presentation entry points, so headless fails with a sentence, not a null dispatch.
        bool                            bHeadless = false;

        VkDescriptorPool                DescriptorPool;
        VkDescriptorSetLayout           DescriptorLayout;
        VkPipelineLayout                PipelineLayout;
        FTextureHeap                    TextureHeap;

        // Shared by every pipeline creation and internally synchronized, so workers compile against it concurrently.
        VkPipelineCache                 PipelineCache = VK_NULL_HANDLE;
        FString                         PipelineCachePath;
        FMutex                          PipelineCacheSaveMutex;
        // How large the cache was when its file was last read or written, and it only ever grows.
        size_t                          PipelineCacheFileBytes = 0;

        // Image-init transitions record into a bump ring per queue and frame slot, reset whole by RetireSlot.
        struct FTransientRing
        {
            VkCommandPool            Pool = VK_NULL_HANDLE;
            TVector<VkCommandBuffer> Buffers;
            uint32                   Used = 0;
        };
        FTransientRing                  TransientRings[3][kFramesInFlight];
        // Apart from the queue locks, so a slot reset does not wait out a present holding the graphics queue.
        FMutex                          TransientRingMutexes[3];
        // Published after the reset, so a concurrent submit never records into the ring being reset.
        TAtomic<uint32>                 CurrentRetireSlot{0};

        // Both lists are sorted by device address, and Malloc walks only the pages so dedicated blocks never lengthen that scan.
        TVector<FMemoryBlock>           MemoryPages;
        TVector<FMemoryBlock>           DedicatedBlocks;
        // Indices into MemoryPages per EMemoryType from fullest to emptiest, so Malloc fills full pages and lets light ones drain.
        TVector<int32>                  PageOrder[kNumMemoryTypes];

        // Pages plus dedicated blocks per EMemoryType, guarded by MemoryMutex like the lists themselves.
        uint64                          HeldBytes[kNumMemoryTypes] = {};
        uint64                          PeakHeldBytes[kNumMemoryTypes] = {};
        uint64                          TrimCount = 0;
        uint64                          ReleasedPages = 0;

        // Peak live is what the buffer count would be without pooling, so the pair reports the win.
#if USING(WITH_EDITOR)
        uint64                          MallocCount = 0;
        uint32                          LiveAllocations = 0;
        uint32                          PeakLiveAllocations = 0;
#endif

        THashMap<GPUPtr, FAllocationRecord> AllocationLedger;

#if USING(WITH_EDITOR)
        // Unsorted, since it is read once by the device-lost report where a linear scan is free.
        TVector<FFreedBlock>            FreedBlocks;
        uint32                          FreedBlockCursor = 0;
        // Relaxed, since it is a coarse age rather than a synchronizer.
        TAtomic<uint64>                 SubmitOrdinal{0};

        // Its own lock, since texture creation and buffer allocation both run on the streaming jobs.
        THashMap<uint64, FTextureRecord> TextureLedger;
        FMutex                           TextureLedgerMutex;
#endif

        // One frame of copy bytes by direction and destination, gathered only while RHI.LogCopyTraffic is nonzero.
        struct FCopyTraffic
        {
            struct FDest
            {
                char   Name[kMaxBlockNameLength];
                uint64 Bytes = 0;
                uint32 Count = 0;
            };
            uint64         Bytes[(uint32)ECopyTraffic::Count] = {};
            uint32         Count[(uint32)ECopyTraffic::Count] = {};
            TVector<FDest> Dests;
            FMutex         Mutex;
        };
        FCopyTraffic                    CopyTraffic;

        TSegmentMap<FSemaphore>         Semaphores;
        TSegmentMap<FPipeline>          Pipelines;
        TSegmentMap<FTexture>           Textures;
        TSegmentMap<FSwapchain>         Swapchains;
        TSegmentMap<FSurface>           Surfaces;
#if defined(LUMINA_WITH_GPU_PROFILING)
        TSegmentMap<FQueryPool>         QueryPools;
#endif
#if defined(TRACY_ENABLE)
        // Per EQueueType, an aliased compute queue sharing the graphics one.
        tracy::VkCtx*                   TracyContexts[3] = {};
#endif

        // Every list ever opened, reused through the free lists, both guarded by CommandPoolMutex.
        TVector<TUniquePtr<FCommandList>> CommandLists;
        TArray<TVector<FCmdListH>, 3>   FreeCommandLists;

        TAtomic<uint32>                 OpenCommandLists[3] = {};
        FFrameTimer                     FrameTimer;

        TVector<FTextureH>              UninitializedTextures;
        // Published under InitMutex, so Submit can skip the lock when no image is waiting.
        TAtomic<uint32>                 PendingImageInits{0};

        // Driver frees of whole blocks and images run here, since one large block takes the driver tens of milliseconds to free.
        struct FReleaseWorker
        {
            struct FItem
            {
                VkBuffer                  Buffer = VK_NULL_HANDLE;
                VkImage                   Image  = VK_NULL_HANDLE;
                VkImageView               View   = VK_NULL_HANDLE;
                Vulkan::FMemoryAllocation Memory;
                // A whole image block the allocator has already let go of.
                VkDeviceMemory            BlockMemory = VK_NULL_HANDLE;
            };
            TVector<FItem>     Items;
            FMutex             Mutex;
            FConditionVariable Wake;
            FThread            Thread;
            TAtomic<bool>      bStop{false};
            // When the driver last created a buffer block or an image, since a driver free beside an allocation stalls them both.
            TAtomic<uint64>    LastAllocCycles{0};
        };
        FReleaseWorker                  Release;

        FSharedMutex                    MemoryMutex;
        TArray<FMutex, 3>               QueueMutexes;
        TArray<uint32, 3>               QueueLockIndex;
        FMutex                          CommandPoolMutex;
        FMutex                          InitMutex;
        FMutex                          HeapMutex;

        operator VkDevice() const           { return Device; }
        operator VkPhysicalDevice() const   { return PhysicsDevice; }
    };

    // Null before CreateDevice and after FreeDevice.
    FDeviceImpl* GetDevice();

    FORCEINLINE const Vulkan::FApi& Vk() { return GetDevice()->Api; }

    // A list's handle is its address, since the device pools its lists and frees them only when it goes.
    FORCEINLINE FCommandList& ListOf(FCmdListH CL)
    {
        DEBUG_ASSERT(IsValid(CL), "Command recorded into an invalid command list.");
        return *reinterpret_cast<FCommandList*>(CL.Handle);
    }

    // Every engine buffer is non-sparse and carries STORAGE_BUFFER, so one constant covers every address.
    constexpr VkAddressCommandFlagsKHR kEngineAddressFlags =
        VK_ADDRESS_COMMAND_FULLY_BOUND_BIT_KHR | VK_ADDRESS_COMMAND_STORAGE_BUFFER_USAGE_BIT_KHR;

    FORCEINLINE VkDeviceAddressRangeKHR AddressRange(FGPURange Range)
    {
        return { .address = Range.Address, .size = Range.Size };
    }

    FORCEINLINE VkStridedDeviceAddressRangeKHR StridedRange(FGPURange Range, uint32 Count, uint32 Stride)
    {
        DEBUG_ASSERT((uint64)Count * Stride <= Range.Size, "Indirect draw reads past its argument range.");
        return { .address = Range.Address, .size = (uint64)Count * Stride, .stride = Stride };
    }

    //~ VulkanInstance.cpp

    void   CheckVulkanLoader(const FDeviceDesc& DeviceDesc);
    // Returns the validation layer's version, zero without one.
    uint32 CreateInstance(const FDeviceDesc& DeviceDesc);
    void   SelectPhysicalDevice(const FDeviceDesc& DeviceDesc);
    void   ShowVulkanInitFailure(const char* Title, const FString& Message);
    const TVector<Native::FDeviceCreationRequest>& PendingDeviceRequests();
    void   EnableRequiredFeatures(VkPhysicalDeviceFeatures& Features10, VkPhysicalDeviceVulkan11Features& Features11,
                                  VkPhysicalDeviceVulkan12Features& Features12, VkPhysicalDeviceVulkan13Features& Features13);

    //~ VulkanBuffers.cpp

    void StartReleaseWorker();
    void StopReleaseWorker();
    void QueueRelease(const FDeviceImpl::FReleaseWorker::FItem& Item);
    void NoteDriverAllocation();
    // Caller holds MemoryMutex, shared or exclusive.
    const FMemoryBlock* SearchMemory(GPUPtr Ptr);
    void FreeAllBuffers();
    [[noreturn]] void PanicOutOfGPUMemory(const char* What, VkResult Result);
    void CopyBlockName(char (&Dest)[kMaxBlockNameLength], const char* Name);
    void NameObject(VkObjectType Type, uint64 Handle, const char* Name);

    //~ VulkanTextures.cpp

    VkImageView CreateImageView(VkImage Image, VkImageViewType Type, VkFormat Format, const VkImageSubresourceRange& Range,
                                ETextureSwizzle Swizzle = ETextureSwizzle::Identity);
    VkCommandBuffer DrainPendingImageInits(EQueueType Queue);

    //~ VulkanTextureHeap.cpp

    void CreateBindlessLayout();
    void CreateTextureHeap();
    void DestroyTextureHeap();
    void PointSampledSlotAtFallback(FTextureHeap& HeapData, uint32 Slot);

    //~ VulkanPipelines.cpp

    void ReadPipelineCache(const FString& Path, TVector<uint8>& Data);
    void CreatePipelineCache(const FString& Path, TVector<uint8>& Data);

    //~ VulkanQueues.cpp

    constexpr uint32 kUserQueuesPerFamily = 2;
    static_assert(kUserQueuesPerFamily * 2 <= Internal::kMaxUserQueues, "The compute and transfer spares must fit the user queue slots.");

    void    BindQueues(uint32 GraphicsFamily, uint32 ComputeFamily, uint32 TransferFamily);
    void    BindUserQueues(uint32 Family, uint32 Spare, EQueueType Type);
    void    CreateTransientCommandPools();
    // The mutex owning the VkQueue that Type resolves to. Aliased types share the owner's lock.
    FMutex& QueueLockFor(EQueueType Type);
    bool    HasDedicatedQueue(EQueueType Type);
    // Only the owner of a lock index takes it, since aliased types would double-lock.
    void    LockAllQueues();
    void    UnlockAllQueues();

    class FAllQueuesLock
    {
    public:
        FAllQueuesLock()  { LockAllQueues(); }
        ~FAllQueuesLock() { UnlockAllQueues(); }

        FAllQueuesLock(const FAllQueuesLock&) = delete;
        FAllQueuesLock& operator=(const FAllQueuesLock&) = delete;
        FAllQueuesLock(FAllQueuesLock&&) = delete;
        FAllQueuesLock& operator=(FAllQueuesLock&&) = delete;
    };

    VkCommandBuffer BeginTransientCommandBuffer(EQueueType Queue);

    //~ VulkanCommands.cpp

    // Drops the stages Queue cannot run, or that the device has no hardware for.
    EStageFlags ClampStagesToQueue(EStageFlags Stages, EQueueType Queue);

    //~ VulkanCopies.cpp

    // One frame of copy bytes is gathered and logged only while RHI.LogCopyTraffic is nonzero.
    bool CopyTrafficArmed();
    void LogCopyTrafficFrame();

    //~ VulkanSwapchain.cpp

    void DestroySwapchainImages(FSwapchain& SC);

    //~ VulkanProfiling.cpp

    // Tracy's GPU zones, all three doing nothing in a build without Tracy.
    void CreateGPUZoneContexts();

    struct FSubmitTiming
    {
        // Runs ahead of the submit's own lists, or null when this submit is not timed.
        VkCommandBuffer Begin    = VK_NULL_HANDLE;
        VkQueryPool     Pool     = VK_NULL_HANDLE;
        uint32          EndQuery = 0;
    };
    FSubmitTiming BeginSubmitTiming(EQueueType Queue);
    // Reads the slot's frame back and arms it again, once nothing recorded into it is still running.
    void ResolveFrameTiming(uint32 Slot);
    void DestroyFrameTimer();
    void DestroyGPUZoneContexts();
    // Records the read back of finished zones into Cmd, for a queue that owns its context.
    void CollectGPUZones(EQueueType Queue, VkCommandBuffer Cmd);
}
