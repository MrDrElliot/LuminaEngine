#include "RuntimePCH.h"
#include "RHICore.h"
#include "RHIInternal.h"
#include "GPUProfiler.h"
#include "Log/Log.h"
#include "Containers/Function.h"

#include "RenderResource.h"
#include "RHITexture.h"
#include "ShaderLibrary.h"
#include "Core/Math/Math.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"
#include "Core/Profiler/Profile.h"
#include "TaskSystem/TaskSystem.h"
#include "FileSystem/FileSystem.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

namespace Lumina::RHI
{
    static constexpr uint64 kTransientSliceRequest = 32 * Constants::kMiB;

    static uint64 GTransientSliceSize = kTransientSliceRequest;
    static uint64 GTransientSliceCap  = ~0ull;

    struct FTransientSlice
    {
        FGPUAllocation  Memory = {};
        uint64          Capacity = 0;
        uint32          LowStreak = 0;   // consecutive frames demand stayed below half capacity
        TAtomic<uint64> Cursor{0};
    };

    static constexpr uint32 kNumQueues = 3;   // EQueueType::Graphics / Transfer / Compute

    // Kinds rather than a queue each, so one place destroys a GPU resource and one invariant holds.
    struct FRetireItem
    {
        enum class EKind : uint8
        {
            Buffer, Texture, Pipeline, Semaphore, TextureHeap, Swapchain, Surface, QueryPool,
            SampledSlot, StorageSlot, Callback
        };

        EKind          Kind   = EKind::Buffer;
        FGPUAllocation Memory = {};
        // Every THandle is one uint64, so Kind alone says which map it indexes.
        uint64         Handle = 0;
        uint32         Slot   = kInvalidHeapSlot;
        // For state that must stop describing a resource at the exact moment that resource dies.
        TFunction<void()> Callback;

        // Timelines are monotonic, so waiting the next value covers a list mid-record at retire time.
        uint64     Fence[kNumQueues] = {};
    };

    struct FUserQueueState
    {
        struct FInFlightList
        {
            FCmdListH List;
            uint64    Value = 0;
        };

        FSemaphoreH            Timeline;
        uint64                 Submitted = 0;
        bool                   bAcquired = false;
        bool                   bTookTransferWait = false;
        TVector<FInFlightList> InFlight;
    };

    struct FCoreState
    {
        FTextureHeapH       GlobalHeap;

        FSemaphoreH         QueueTimeline[kNumQueues];
        // Written only under SubmitMutex, and atomic so PushRetire can read it without that lock.
        TAtomic<uint64>     QueueCounter[kNumQueues] = {};
        // This slot's high-water mark on each queue, waited independently in BeginFrame.
        uint64              SlotWaitValue[kFramesInFlight][kNumQueues] = {};

        uint64              PendingTransferWait = 0;
        bool                bQueueTookTransferWait[kNumQueues] = {};
        TVector<FCmdListH>  SlotCommandLists[kFramesInFlight];
        // Guarded by SubmitMutex, and outside every frame slot.
        FUserQueueState     UserQueues[Internal::kMaxUserQueues];
        FTransientSlice     Slices[kFramesInFlight];
        uint64              LastTransientDemand = 0;

        TAtomic<uint32>     CurrentSlot{0};
        FMutex              SubmitMutex;

        TVector<FRetireItem> RetireQueues[kFramesInFlight];
        FMutex               RetireMutex;

        Jobs::FTaskEvent     PendingPresent;
        bool                 bPresentPending = false;
        FMutex               PendingPresentMutex;
        TAtomic<bool>        bPresentRejected{false};

#if !defined(LE_SHIPPING)
        TAtomic<bool>       bCollectStats{false};
        // Summed under SubmitMutex, and published by BeginFrame as the last frame's.
        uint32              FrameDraws = 0;
        uint32              FrameDispatches = 0;
        uint32              LastFrameDraws = 0;
        uint32              LastFrameDispatches = 0;
#endif

        bool                bInitialized = false;
    };

    static FCoreState GCore;

    // What the anisotropic stock samplers were last built with, so a setting read every frame rebuilds only on change.
    static float GMaxAnisotropy = 16.0f;

    static FSamplerDesc AnisotropicDesc(EAddressMode Address)
    {
        FSamplerDesc Desc{};
        Desc.MaxAnisotropy = GMaxAnisotropy;
        Desc.AddressU = Desc.AddressV = Desc.AddressW = Address;
        return Desc;
    }

    static void DestroyRetired(const FRetireItem& Item);

    // Called with SubmitMutex held.
    static void CountSubmitted(TSpan<const FCmdListH> CommandLists)
    {
#if !defined(LE_SHIPPING)
        if (GCore.bCollectStats.load(std::memory_order_relaxed))
        {
            for (FCmdListH CommandList : CommandLists)
            {
                Internal::AddCommandCounts(CommandList, GCore.FrameDraws, GCore.FrameDispatches);
            }
        }
#endif
    }

    static void InitializeCore()
    {
        // Both at the device cap, since thumbnails fill the sampled half and every renderer's mip UAVs fill the storage half.
        GCore.GlobalHeap = CreateTextureHeap(kMaxSampledTextureHeapSize, kMaxStorageTextureHeapSize, 64);

        for (FSemaphoreH& Timeline : GCore.QueueTimeline)
        {
            Timeline = CreateTimelineSemaphore(0);
        }
        for (uint32 Slot = 0; Slot < Internal::GetUserQueueCount(); ++Slot)
        {
            GCore.UserQueues[Slot].Timeline = CreateTimelineSemaphore(0);
        }

        Upload::Initialize();

        GTransientSliceSize = Internal::ClampCPUWriteSlice("Transient", kTransientSliceRequest, kFramesInFlight);
        GTransientSliceCap  = GetCPUWriteSliceCap(kFramesInFlight);

        for (FTransientSlice& Slice : GCore.Slices)
        {
            Slice.Memory = Malloc(GTransientSliceSize, kDefaultAlign, EMemoryType::CPUWrite);
            SetDebugName(Slice.Memory.Gpu, "Transient.RingSlice");
            Slice.Capacity = GTransientSliceSize;
            Slice.Cursor.store(0, std::memory_order_relaxed);
        }

        auto AddSampler = [](EStockSampler Expected, const FSamplerDesc& Desc)
        {
            const uint32 Slot = HeapWriteSampler(GCore.GlobalHeap, Desc);
            ASSERT(Slot == (uint32)Expected, "Stock sampler slot mismatch");
        };

        FSamplerDesc Linear{};

        FSamplerDesc Desc = Linear;
        AddSampler(EStockSampler::LinearWrap, Desc);

        Desc = Linear;
        Desc.AddressU = Desc.AddressV = Desc.AddressW = EAddressMode::ClampToEdge;
        AddSampler(EStockSampler::LinearClamp, Desc);

        Desc = Linear;
        Desc.AddressU = Desc.AddressV = Desc.AddressW = EAddressMode::MirroredRepeat;
        AddSampler(EStockSampler::LinearMirror, Desc);

        Desc = Linear;
        Desc.MinFilter = Desc.MagFilter = Desc.MipFilter = EFilter::Nearest;
        AddSampler(EStockSampler::PointWrap, Desc);

        Desc.AddressU = Desc.AddressV = Desc.AddressW = EAddressMode::ClampToEdge;
        AddSampler(EStockSampler::PointClamp, Desc);

        AddSampler(EStockSampler::AnisoWrap, AnisotropicDesc(EAddressMode::Repeat));
        AddSampler(EStockSampler::AnisoClamp, AnisotropicDesc(EAddressMode::ClampToEdge));

        Desc = Linear;
        Desc.AddressU = Desc.AddressV = Desc.AddressW = EAddressMode::ClampToEdge;
        Desc.CompareOp = EOp::Less;
        AddSampler(EStockSampler::Shadow, Desc);

        Desc = Linear;
        Desc.AddressU = Desc.AddressV = Desc.AddressW = EAddressMode::ClampToEdge;
        Desc.Reduction = EReduction::Min;
        AddSampler(EStockSampler::MinReduction, Desc);

        Desc.Reduction = EReduction::Max;
        AddSampler(EStockSampler::MaxReduction, Desc);

        Desc = Linear;
        Desc.MinFilter = Desc.MagFilter = Desc.MipFilter = EFilter::Nearest;
        Desc.AddressU = Desc.AddressV = Desc.AddressW = EAddressMode::MirroredRepeat;
        AddSampler(EStockSampler::PointMirror, Desc);

        AddSampler(EStockSampler::AnisoMirror, AnisotropicDesc(EAddressMode::MirroredRepeat));

        GCore.bInitialized = true;

        Textures::Initialize();
    }

    float GetMaxAnisotropy()
    {
        return GMaxAnisotropy;
    }

    void SetMaxAnisotropy(float Anisotropy)
    {
        Anisotropy = Math::Clamp(Anisotropy, 1.0f, 16.0f);
        if (!GCore.bInitialized || Anisotropy == GMaxAnisotropy)
        {
            return;
        }

        GMaxAnisotropy = Anisotropy;
        HeapRewriteSampler(GCore.GlobalHeap, (uint32)EStockSampler::AnisoWrap, AnisotropicDesc(EAddressMode::Repeat));
        HeapRewriteSampler(GCore.GlobalHeap, (uint32)EStockSampler::AnisoClamp, AnisotropicDesc(EAddressMode::ClampToEdge));
        HeapRewriteSampler(GCore.GlobalHeap, (uint32)EStockSampler::AnisoMirror, AnisotropicDesc(EAddressMode::MirroredRepeat));
    }

    static void ShutdownCore()
    {
        if (!GCore.bInitialized)
        {
            return;
        }

        WaitDeviceIdle();

#if defined(LUMINA_WITH_GPU_PROFILING)
        FGPUProfiler::Get().Shutdown();
#endif

        Upload::Shutdown();
        Textures::Shutdown();

        // The device is idle, and this runs before the heap is freed below so slot retirements still resolve.
        {
            FScopeLock Lock(GCore.RetireMutex);
            for (TVector<FRetireItem>& Queue : GCore.RetireQueues)
            {
                for (const FRetireItem& Item : Queue)
                {
                    DestroyRetired(Item);
                }
                Queue.Reset();
            }
        }

        for (FTransientSlice& Slice : GCore.Slices)
        {
            Internal::DestroyNow(Slice.Memory);
            Slice.Memory = {};
            Slice.Cursor.store(0, std::memory_order_relaxed);
        }

        for (TVector<FCmdListH>& Lists : GCore.SlotCommandLists)
        {
            Lists.Reset();
        }

        for (FSemaphoreH& Timeline : GCore.QueueTimeline)
        {
            Internal::DestroyNow(Timeline);
        }
        for (uint32 Slot = 0; Slot < Internal::GetUserQueueCount(); ++Slot)
        {
            Internal::DestroyNow(GCore.UserQueues[Slot].Timeline);
            GCore.UserQueues[Slot] = {};
        }
        Internal::DestroyNow(GCore.GlobalHeap);
        GCore.bInitialized = false;
    }

    // The single point in the engine that destroys a GPU resource.
    static void DestroyRetired(const FRetireItem& Item)
    {
        LUMINA_PROFILE_SCOPE();
        
        switch (Item.Kind)
        {
        case FRetireItem::EKind::Buffer:
            Internal::DestroyNow(Item.Memory);
            break;
        case FRetireItem::EKind::Texture:
            Internal::DestroyNow(FTextureH{ Item.Handle });
            break;
        case FRetireItem::EKind::Pipeline:
            Internal::DestroyNow(FPipelineH{ Item.Handle });
            break;
        case FRetireItem::EKind::Semaphore:
            Internal::DestroyNow(FSemaphoreH{ Item.Handle });
            break;
        case FRetireItem::EKind::TextureHeap:
            Internal::DestroyNow(FTextureHeapH{ Item.Handle });
            break;
        case FRetireItem::EKind::Swapchain:
            Internal::DestroyNow(FSwapchainH{ Item.Handle });
            break;
        case FRetireItem::EKind::Surface:
            Internal::DestroyNow(FSurfaceH{ Item.Handle });
            break;
        case FRetireItem::EKind::QueryPool:
#if defined(LUMINA_WITH_GPU_PROFILING)
            Internal::DestroyNow(FQueryPoolH{ Item.Handle });
#endif
            break;
        case FRetireItem::EKind::SampledSlot:
            // After Shutdown the heap itself is gone, so its slots died with it.
            if (GCore.bInitialized) { RHI::HeapFreeTexture(GCore.GlobalHeap, Item.Slot); }
            break;
        case FRetireItem::EKind::StorageSlot:
            if (GCore.bInitialized) { RHI::HeapFreeRWTexture(GCore.GlobalHeap, Item.Slot); }
            break;
        case FRetireItem::EKind::Callback:
            if (Item.Callback) { Item.Callback(); }
            break;
        }
    }

    static void PushRetire(FRetireItem Item)
    {
        // With no frames in flight there is nothing to wait for, and the drain will never run again.
        if (!GCore.bInitialized)
        {
            DestroyRetired(Item);
            return;
        }

        for (uint32 QueueIndex = 0; QueueIndex < kNumQueues; ++QueueIndex)
        {
            // Open lists first, since a submit bumps the counter before dropping this and the sum over-reads.
            const uint32 Open = GetOpenCommandListCount((EQueueType)QueueIndex);

            // Reaches past what is submitted, to cover an open recording that may already name the resource.
            Item.Fence[QueueIndex] = GCore.QueueCounter[QueueIndex].load(std::memory_order_acquire) + Open;
        }

        const uint32 Slot = GCore.CurrentSlot.load(std::memory_order_acquire);

        FScopeLock Lock(GCore.RetireMutex);
        GCore.RetireQueues[Slot].Add(Move(Item));
    }

    // Metered, since a destroy can reach the driver free and a streaming burst retires hundreds.
    static constexpr uint32 kMaxDestroysPerDrain = 64;

    // Past this the backlog is itself VRAM the frame is trying to allocate, so the cap widens to a share of it.
    static constexpr int32 kRetireBacklogHighWater = 512;

    // A quarter a drain clears a streaming burst in a few frames instead of stalling one on thousands of frees.
    static constexpr int32 kRetireBacklogShareDivisor = 4;

    // A pooled buffer goes back to its page without reaching the driver, so holding it back only keeps memory from being reused.
    static bool IsMeteredDestroy(const FRetireItem& Item)
    {
        return Item.Kind != FRetireItem::EKind::Buffer || Item.Memory.Size >= kDedicatedMemoryThreshold;
    }

    static void DrainRetireQueue(uint32 Slot)
    {
        LUMINA_PROFILE_SECTION("RHI::DrainRetireQueue");

        // Sampled under the submit lock, so the pair is never observed mid-submission.
        uint64 Submitted[kNumQueues];
        uint32 OpenNow[kNumQueues];
        {
            FScopeLock Lock(GCore.SubmitMutex);
            for (uint32 QueueIndex = 0; QueueIndex < kNumQueues; ++QueueIndex)
            {
                Submitted[QueueIndex] = GCore.QueueCounter[QueueIndex].load(std::memory_order_relaxed);
                OpenNow[QueueIndex]   = GetOpenCommandListCount((EQueueType)QueueIndex);
            }
        }

        uint64 Signaled[kNumQueues];
        for (uint32 QueueIndex = 0; QueueIndex < kNumQueues; ++QueueIndex)
        {
            Signaled[QueueIndex] = GetSemaphoreValue(GCore.QueueTimeline[QueueIndex]);
        }

        auto HasRetired = [&](const FRetireItem& Item)
        {
            for (uint32 QueueIndex = 0; QueueIndex < kNumQueues; ++QueueIndex)
            {
                if (Signaled[QueueIndex] >= Item.Fence[QueueIndex])
                {
                    continue;
                }
                
                if (OpenNow[QueueIndex] == 0 && Signaled[QueueIndex] >= Submitted[QueueIndex])
                {
                    continue;
                }

                return false;
            }
            return true;
        };

        static thread_local TVector<FRetireItem> Ready;
        Ready.Reset();

        size_t Backlog = 0;
        {
            FScopeLock Lock(GCore.RetireMutex);
            TVector<FRetireItem>& Queue = GCore.RetireQueues[Slot];

            // A callback is paired with the resource beside it, so metering some kinds fires it a drain early.
            const int32 Cap = Queue.Num() > kRetireBacklogHighWater
                ? Math::Max(kRetireBacklogHighWater / 2, Queue.Num() / kRetireBacklogShareDivisor)
                : kMaxDestroysPerDrain;

            // Compacted in place rather than swap-popped, so retire order is destroy order.
            int32 Write = 0;
            int32 Metered = 0;
            for (int32 Read = 0; Read < Queue.Num(); ++Read)
            {
                const bool bUnderCap = Metered < Cap;
                if (bUnderCap && HasRetired(Queue[Read]))
                {
                    Metered += IsMeteredDestroy(Queue[Read]) ? 1 : 0;
                    Ready.Add(Move(Queue[Read]));
                    continue;
                }

                if (Write != Read)
                {
                    Queue[Write] = Move(Queue[Read]);
                }
                ++Write;
            }
            Queue.SetNum(Write);

            Backlog = Queue.Num();
        }

        // A backlog that does not fall between frames means retires are outrunning destroys.
        LUMINA_PROFILE_VALUE("RHI/RetireBacklog", Backlog);
        LUMINA_PROFILE_VALUE("RHI/RetireDestroyed", Ready.Num());

        // Outside the lock, since the destroy paths take their own backend locks.
        for (const FRetireItem& Item : Ready)
        {
            DestroyRetired(Item);
        }

        // Parked storage keeps its capacity, but a callback's captures must die here rather than next drain.
        Ready.Reset();
    }

    void Retire(const FGPUAllocation& Memory)
    {
        if (Memory.Gpu == 0)
        {
            return;
        }

        Upload::CancelBuffer(Memory);

        FRetireItem Item;
        Item.Kind   = FRetireItem::EKind::Buffer;
        Item.Memory = Memory;
        PushRetire(Item);
    }

    static void RetireHandle(FRetireItem::EKind Kind, uint64 Handle)
    {
        if (Handle == 0)
        {
            return;
        }

        FRetireItem Item;
        Item.Kind   = Kind;
        Item.Handle = Handle;
        PushRetire(Item);
    }

    void Retire(FTextureH Texture)           { RetireHandle(FRetireItem::EKind::Texture, Texture.Handle); }
    void Retire(FPipelineH Pipeline)         { RetireHandle(FRetireItem::EKind::Pipeline, Pipeline.Handle); }
    void Retire(FSemaphoreH Semaphore)       { RetireHandle(FRetireItem::EKind::Semaphore, Semaphore.Handle); }
    void Retire(FTextureHeapH Heap)          { RetireHandle(FRetireItem::EKind::TextureHeap, Heap.Handle); }
    void Retire(FSwapchainH Swapchain)       { RetireHandle(FRetireItem::EKind::Swapchain, Swapchain.Handle); }
    void Retire(FSurfaceH Surface)           { RetireHandle(FRetireItem::EKind::Surface, Surface.Handle); }
#if defined(LUMINA_WITH_GPU_PROFILING)
    void Retire(FQueryPoolH Pool)            { RetireHandle(FRetireItem::EKind::QueryPool, Pool.Handle); }
#endif

    void RetireCallback(TFunction<void()> Callback)
    {
        if (!Callback)
        {
            return;
        }

        FRetireItem Item;
        Item.Kind     = FRetireItem::EKind::Callback;
        Item.Callback = Move(Callback);
        PushRetire(Move(Item));
    }

    void RetireSampledSlot(uint32 HeapSlot)
    {
        if (HeapSlot == kInvalidHeapSlot)
        {
            return;
        }
        
        if (GCore.bInitialized)
        {
            RHI::HeapUnbindTexture(GCore.GlobalHeap, HeapSlot);
        }

        FRetireItem Item;
        Item.Kind = FRetireItem::EKind::SampledSlot;
        Item.Slot = HeapSlot;
        PushRetire(Item);
    }

    void RetireStorageSlot(uint32 HeapSlot)
    {
        if (HeapSlot == kInvalidHeapSlot)
        {
            return;
        }

        FRetireItem Item;
        Item.Kind = FRetireItem::EKind::StorageSlot;
        Item.Slot = HeapSlot;
        PushRetire(Item);
    }

    void PreloadDriver()
    {
        Internal::PreloadDriver();
    }

    void CreateDevice(const FDeviceDesc& Desc)
    {
        Internal::CreateDevice(Desc);
        InitializeCore();
    }

    void FreeDevice()
    {
        Internal::WaitPendingPresent();
        ShutdownCore();
        Internal::FreeDevice();
    }

    uint64 TransientDemandLastFrame()
    {
        return GCore.LastTransientDemand;
    }

    // Every queue that submitted into this slot, not just the last one to do so.
    static void WaitSlotFence(uint32 Slot)
    {
        for (uint32 QueueIndex = 0; QueueIndex < kNumQueues; ++QueueIndex)
        {
            const uint64 WaitValue = GCore.SlotWaitValue[Slot][QueueIndex];
            if (WaitValue != 0)
            {
                WaitSemaphore(GCore.QueueTimeline[QueueIndex], WaitValue);
                GCore.SlotWaitValue[Slot][QueueIndex] = 0;
            }
        }
    }

    void WaitForSlotGPU(uint32 SlotIndex)
    {
        if (!GCore.bInitialized)
        {
            return;
        }

        LUMINA_PROFILE_SECTION_COLORED("RHI::WaitForSlotGPU", tracy::Color::Crimson);

        // The async present submits the slot's last graphics value, so it must have run before that value is read.
        Internal::WaitPendingPresent();
        WaitSlotFence(SlotIndex % kFramesInFlight);
    }

    // Never waits, so work still running on a user queue keeps its lists until a later frame.
    static void RecycleUserQueueLists()
    {
        TVector<FCmdListH> Finished;
        {
            FScopeLock Lock(GCore.SubmitMutex);
            for (uint32 Slot = 0; Slot < Internal::GetUserQueueCount(); ++Slot)
            {
                FUserQueueState& State = GCore.UserQueues[Slot];
                if (State.InFlight.IsEmpty())
                {
                    continue;
                }

                const uint64 Signaled = GetSemaphoreValue(State.Timeline);
                int32 Write = 0;
                for (const FUserQueueState::FInFlightList& Pending : State.InFlight)
                {
                    if (Pending.Value <= Signaled)
                    {
                        Finished.Add(Pending.List);
                    }
                    else
                    {
                        State.InFlight[Write++] = Pending;
                    }
                }
                State.InFlight.SetNum(Write);
            }
        }

        for (FCmdListH CommandList : Finished)
        {
            ResetCommandList(CommandList);
        }
    }

    void BeginFrame(uint32 SlotIndex)
    {
        if (!GCore.bInitialized)
        {
            return;
        }

        LUMINA_PROFILE_SCOPE();
        
        const uint32 Slot = SlotIndex % kFramesInFlight;

        {
            // Present writes this slot's last value, so the wait absorbs display pacing too.
            LUMINA_PROFILE_SECTION_COLORED("RHI::SlotFence (GPU/Present)", tracy::Color::Crimson);
            WaitSlotFence(Slot);
        }
        
        Internal::ApplyDeferredHeapWrites(Slot);
        DrainRetireQueue(Slot);
        GCore.LastTransientDemand = GCore.Slices[Slot].Cursor.load(std::memory_order_relaxed);
        Internal::RetireSlot(Slot);
        RHI::TrimMemoryPages();

#if defined(LUMINA_WITH_GPU_PROFILING)
        // After the slot wait, so last cycle's timestamps in this pool are guaranteed readable.
        FGPUProfiler::Get().BeginFrame(Slot);
#endif

        
        FShaderLibrary::FlushPendingReleases();

        for (FCmdListH CommandList : GCore.SlotCommandLists[Slot])
        {
            ResetCommandList(CommandList);
        }
        GCore.SlotCommandLists[Slot].Reset();
        RecycleUserQueueLists();

        // Released after CurrentSlot advances, so they land on the slot gated by the upload's timeline.
        static thread_local TVector<FGPUAllocation> UploadStaging;
        UploadStaging.Reset();

        {
            {
                FScopeLock Lock(GCore.SubmitMutex);

                // Kept when graphics never submitted, so a frame with no submit and no present cannot drop the wait.
                if (GCore.bQueueTookTransferWait[(uint32)EQueueType::Graphics])
                {
                    GCore.PendingTransferWait = 0;
                }
                for (bool& bTook : GCore.bQueueTookTransferWait)
                {
                    bTook = false;
                }
                for (FUserQueueState& UserQueue : GCore.UserQueues)
                {
                    UserQueue.bTookTransferWait = false;
                }

#if !defined(LE_SHIPPING)
                GCore.LastFrameDraws      = GCore.FrameDraws;
                GCore.LastFrameDispatches = GCore.FrameDispatches;
                GCore.FrameDraws      = 0;
                GCore.FrameDispatches = 0;
#endif
            }

            const bool bAsyncTransfer = GetDeviceCaps().bAsyncTransfer;
            const bool bHasUploads    = Upload::HasQueuedOps();

            const FCmdListH ImageCL  = bHasUploads ? OpenCommandList(EQueueType::Graphics) : FCmdListH{};
            const FCmdListH BufferCL = bHasUploads && bAsyncTransfer ? OpenCommandList(EQueueType::Transfer) : ImageCL;

            uint64 Batch = 0;
            const uint32 Used = bHasUploads ? Upload::FlushSplit(BufferCL, ImageCL, UploadStaging, &Batch) : 0u;

            auto SubmitUpload = [&](EQueueType Queue, FCmdListH CL) -> uint64
            {
                const uint32 QueueIndex = (uint32)Queue;

                // Buffer uploads rewrite live tables in place, so the copy engine must not start while graphics still reads them.
                constexpr uint32 GraphicsIndex = (uint32)EQueueType::Graphics;
                uint64 Value = 0;
                FSemaphoreInfo GraphicsWait{};
                bool bWaitGraphics = false;
                {
                    FScopeLock Lock(GCore.SubmitMutex);
                    Value = GCore.QueueCounter[QueueIndex].fetch_add(1, std::memory_order_release) + 1;

                    const uint64 GraphicsSubmitted = GCore.QueueCounter[GraphicsIndex].load(std::memory_order_acquire);
                    GraphicsWait  = FSemaphoreInfo{ GCore.QueueTimeline[GraphicsIndex], GraphicsSubmitted };
                    bWaitGraphics = Queue == EQueueType::Transfer && GraphicsSubmitted != 0;

                    GCore.SlotWaitValue[Slot][QueueIndex] = Value;
                    GCore.SlotCommandLists[Slot].Add(CL);
                    if (Queue == EQueueType::Transfer)
                    {
                        GCore.PendingTransferWait = Value;
                    }

                    Internal::LockQueue(Queue);
                }

                const FSemaphoreInfo Signal { GCore.QueueTimeline[QueueIndex], Value };
                Internal::Submit(Queue, TSpan<const FCmdListH>{&CL, 1},
                                 bWaitGraphics ? TSpan<const FSemaphoreInfo>{&GraphicsWait, 1} : TSpan<const FSemaphoreInfo>{},
                                 TSpan<const FSemaphoreInfo>{&Signal, 1});
                Internal::UnlockQueue(Queue);

                Upload::NoteFlushSubmitted(Batch, Queue, GCore.QueueTimeline[QueueIndex], Value);
                return Value;
            };

            if (bAsyncTransfer && (Used & 1u) != 0u)
            {
                SubmitUpload(EQueueType::Transfer, BufferCL);
            }
            else if (bAsyncTransfer && IsValid(BufferCL))
            {
                ResetCommandList(BufferCL);
            }

            // When not split, ImageCL carries both halves.
            const uint32 GraphicsBit = bAsyncTransfer ? 2u : 3u;

            if ((Used & GraphicsBit) != 0u)
            {
                SubmitUpload(EQueueType::Graphics, ImageCL);
            }
            else if (IsValid(ImageCL))
            {
                ResetCommandList(ImageCL);
            }
        }

        {
            FTransientSlice& Slice = GCore.Slices[Slot];
            const uint64 Demand = Slice.Cursor.load(std::memory_order_relaxed);

            // Past the cap a burst overflows into its own allocations instead of keeping the slice large.
            const uint64 MaxCapacity = Math::Max(GTransientSliceSize, GTransientSliceCap);

            uint64 NewCapacity = Slice.Capacity;
            if (Demand > Slice.Capacity && Slice.Capacity < MaxCapacity)
            {
                NewCapacity = Math::Min(MaxCapacity, Math::AlignUp(Demand + Demand / 2, Constants::kMiB));
                Slice.LowStreak = 0;
            }
            else if (Slice.Capacity > GTransientSliceSize && Demand * 2 < Slice.Capacity && ++Slice.LowStreak >= 64)
            {
                NewCapacity = Math::Max(GTransientSliceSize, Math::AlignUp(Demand + Demand / 2, Constants::kMiB));
                Slice.LowStreak = 0;
            }
            else if (Demand * 2 >= Slice.Capacity)
            {
                Slice.LowStreak = 0;
            }

            if (NewCapacity != Slice.Capacity)
            {
                Retire(Slice.Memory);
                Slice.Memory = Malloc(NewCapacity, kDefaultAlign, EMemoryType::CPUWrite);
                SetDebugName(Slice.Memory.Gpu, "Transient.RingSlice");
                Slice.Capacity = NewCapacity;
            }

            Slice.Cursor.store(0, std::memory_order_relaxed);
        }

        GCore.CurrentSlot.store(Slot, std::memory_order_release);

        // Retiring earlier queues on the previous slot, which waits a value older than that submit.
        for (const FGPUAllocation& Staging : UploadStaging)
        {
            Retire(Staging);
        }

        Upload::PublishProfileCounters();

        // A retire landing on the previous slot would be gated by a value older than this frame's work.
        Textures::TickPendingSwaps();
    }

    // Called with SubmitMutex held, so a queue's first submit after an upload waits for that upload to land.
    static TSpan<const FSemaphoreInfo> WithTransferWait(TSpan<const FSemaphoreInfo> Waits, FSemaphoreInfo (&Storage)[8], bool& bTookTransferWait)
    {
        if (GCore.PendingTransferWait == 0 || bTookTransferWait || static_cast<size_t>(Waits.Num()) >= std::size(Storage))
        {
            return Waits;
        }

        SIZE_T Count = 0;
        for (const FSemaphoreInfo& Wait : Waits)
        {
            Storage[Count++] = Wait;
        }
        Storage[Count++] = FSemaphoreInfo{ GCore.QueueTimeline[(uint32)EQueueType::Transfer], GCore.PendingTransferWait };

        bTookTransferWait = true;
        return TSpan<const FSemaphoreInfo>(Storage, IntCastChecked<int32>(Count));
    }

    uint64 Submit(EQueueType Queue, TSpan<const FCmdListH> CommandLists, TSpan<const FSemaphoreInfo> Waits)
    {
        const uint32 QueueIndex = (uint32)Queue;

        uint64 Value = 0;
        FSemaphoreInfo WaitStorage[8];
        TSpan<const FSemaphoreInfo> EffectiveWaits = Waits;
        {
            FScopeLock Lock(GCore.SubmitMutex);

            Value = GCore.QueueCounter[QueueIndex].fetch_add(1, std::memory_order_release) + 1;

            if (Queue != EQueueType::Transfer)
            {
                EffectiveWaits = WithTransferWait(Waits, WaitStorage, GCore.bQueueTookTransferWait[QueueIndex]);
            }

            // Relaxed, since only BeginFrame writes this and both run on the frame thread.
            const uint32 Slot = GCore.CurrentSlot.load(std::memory_order_relaxed);
            GCore.SlotWaitValue[Slot][QueueIndex] = Value;
            for (FCmdListH CommandList : CommandLists)
            {
                GCore.SlotCommandLists[Slot].Add(CommandList);
            }
            CountSubmitted(CommandLists);

            // Taken before the ordering lock drops, so values still reach each queue in the order they were handed out.
            Internal::LockQueue(Queue);
        }

        // The driver submit runs outside SubmitMutex, so another queue's submit or an async present is not held behind it.
        const FSemaphoreInfo Signal { GCore.QueueTimeline[QueueIndex], Value };
        Internal::Submit(Queue, CommandLists, EffectiveWaits, TSpan<const FSemaphoreInfo>{&Signal, 1});
        Internal::UnlockQueue(Queue);

        return Value;
    }

    FSemaphoreH GetQueueTimeline(EQueueType Queue)
    {
        return GCore.QueueTimeline[(uint32)Queue];
    }

    static uint32 UserQueueSlot(FQueueH Queue)
    {
        const uint32 Slot = static_cast<uint32>(Queue.Handle) - 1;
        ASSERT(Queue && Slot < Internal::GetUserQueueCount() && GCore.UserQueues[Slot].bAcquired, "Not a queue AcquireQueue handed out.");
        return Slot;
    }

    FQueueH AcquireQueue(EQueueType Type)
    {
        FScopeLock Lock(GCore.SubmitMutex);
        for (uint32 Slot = 0; Slot < Internal::GetUserQueueCount(); ++Slot)
        {
            FUserQueueState& State = GCore.UserQueues[Slot];
            if (!State.bAcquired && Internal::GetUserQueueType(Slot) == Type)
            {
                State.bAcquired = true;
                return FQueueH{ Slot + 1ull };
            }
        }
        return {};
    }

    void ReleaseQueue(FQueueH& Queue)
    {
        if (!Queue)
        {
            return;
        }

        FUserQueueState& State = GCore.UserQueues[UserQueueSlot(Queue)];
        uint64 Submitted = 0;
        {
            FScopeLock Lock(GCore.SubmitMutex);
            Submitted = State.Submitted;
        }
        WaitSemaphore(State.Timeline, Submitted);

        TVector<FUserQueueState::FInFlightList> InFlight;
        {
            FScopeLock Lock(GCore.SubmitMutex);
            swap(InFlight, State.InFlight);
            State.bAcquired = false;
        }
        for (const FUserQueueState::FInFlightList& Pending : InFlight)
        {
            ResetCommandList(Pending.List);
        }
        Queue = {};
    }

    uint64 Submit(FQueueH Queue, TSpan<const FCmdListH> CommandLists, TSpan<const FSemaphoreInfo> Waits)
    {
        const uint32 Slot = UserQueueSlot(Queue);
        FUserQueueState& State = GCore.UserQueues[Slot];

        uint64 Value = 0;
        FSemaphoreInfo WaitStorage[8];
        TSpan<const FSemaphoreInfo> EffectiveWaits = Waits;
        {
            FScopeLock Lock(GCore.SubmitMutex);
            Value = ++State.Submitted;
            EffectiveWaits = WithTransferWait(Waits, WaitStorage, State.bTookTransferWait);
            for (FCmdListH CommandList : CommandLists)
            {
                State.InFlight.Add({ CommandList, Value });
            }

            // Taken before the ordering lock drops, so values reach the queue in the order they were handed out.
            Internal::LockUserQueue(Slot);
        }

        const FSemaphoreInfo Signal { State.Timeline, Value };
        Internal::SubmitUserQueue(Slot, CommandLists, EffectiveWaits, TSpan<const FSemaphoreInfo>{&Signal, 1});
        Internal::UnlockUserQueue(Slot);

        return Value;
    }

    FSemaphoreH GetQueueTimeline(FQueueH Queue)
    {
        return GCore.UserQueues[UserQueueSlot(Queue)].Timeline;
    }

#if !defined(LE_SHIPPING)
    void SetStatsCollection(bool bEnabled)
    {
        GCore.bCollectStats.store(bEnabled, std::memory_order_relaxed);
    }

    bool IsCollectingStats()
    {
        return GCore.bCollectStats.load(std::memory_order_relaxed);
    }

    void GetLastFrameCommandCounts(uint32& OutDraws, uint32& OutDispatches)
    {
        FScopeLock Lock(GCore.SubmitMutex);
        OutDraws      = GCore.LastFrameDraws;
        OutDispatches = GCore.LastFrameDispatches;
    }
#endif

    // Slot is the frame the list was recorded in, which an async present must not read back after BeginFrame moved on.
    static bool PresentOnSlot(FSwapchainH Swapchain, FCmdListH CommandList, uint32 Slot)
    {
        // Present submits and presents on the graphics queue, so it rides that queue's timeline.
        constexpr uint32 GraphicsIndex = (uint32)EQueueType::Graphics;

        {
            FScopeLock Lock(GCore.SubmitMutex);

            const uint64 Value = GCore.QueueCounter[GraphicsIndex].fetch_add(1, std::memory_order_release) + 1;

            // A frame that renders no world never reaches RHI::Submit, so this is the only place its uploads get waited on.
            uint64 TransferWait = 0;
            if (GCore.PendingTransferWait != 0 && !GCore.bQueueTookTransferWait[GraphicsIndex])
            {
                TransferWait = GCore.PendingTransferWait;
                GCore.bQueueTookTransferWait[GraphicsIndex] = true;
            }

            SubmitSwapchainFrame(Swapchain, CommandList, GCore.QueueTimeline[GraphicsIndex], Value,
                                 GCore.QueueTimeline[(uint32)EQueueType::Transfer], TransferWait);

            GCore.SlotWaitValue[Slot][GraphicsIndex] = Value;
            GCore.SlotCommandLists[Slot].Add(CommandList);
            CountSubmitted(TSpan<const FCmdListH>{&CommandList, 1});
        }

        // Outside the submit lock, since the driver's present call is slow and orders nothing the timelines track.
        return QueueSwapchainPresent(Swapchain);
    }

    bool Present(FSwapchainH Swapchain, FCmdListH CommandList)
    {
        Internal::WaitPendingPresent();
        return PresentOnSlot(Swapchain, CommandList, GCore.CurrentSlot.load(std::memory_order_relaxed));
    }

    void PresentAsync(FSwapchainH Swapchain, FCmdListH CommandList)
    {
        Internal::WaitPendingPresent();

        const uint32 Slot = GCore.CurrentSlot.load(std::memory_order_relaxed);
        FScopeLock Lock(GCore.PendingPresentMutex);
        GCore.PendingPresent.Reset();
        GCore.bPresentPending = true;
        Jobs::Spawn(Jobs::EJobPriority::High, GCore.PendingPresent, [](FSwapchainH Chain, FCmdListH List, uint32 FrameSlot) -> Jobs::TTask<void>
        {
            LUMINA_PROFILE_SECTION("Async Present");
            if (!PresentOnSlot(Chain, List, FrameSlot))
            {
                GCore.bPresentRejected.store(true, std::memory_order_release);
            }
            co_return;
        }, Swapchain, CommandList, Slot);
    }

    // The wait helps the pool, so it must not hold the mutex while it runs other tasks.
    void Internal::WaitPendingPresent()
    {
        {
            FScopeLock Lock(GCore.PendingPresentMutex);
            if (!GCore.bPresentPending)
            {
                return;
            }
        }
        {
            LUMINA_PROFILE_SECTION("Wait Pending Present");
            GCore.PendingPresent.Wait();
        }
        FScopeLock Lock(GCore.PendingPresentMutex);
        GCore.bPresentPending = false;
    }

    bool TakePresentRejected()
    {
        return GCore.bPresentRejected.exchange(false, std::memory_order_acq_rel);
    }

    FTextureHeapH GetGlobalHeap()
    {
        return GCore.GlobalHeap;
    }

    FTransientAlloc AllocTransient(uint64 Size, uint64 Alignment)
    {
        FTransientSlice& Slice = GCore.Slices[GCore.CurrentSlot.load(std::memory_order_acquire)];

        Alignment = Math::Max<uint64>(Alignment, (uint64)kDefaultAlign);

        // Rounded to whole root-data chunks, so a 16-byte load of the last field never reads past the block.
        const uint64 ChunkedSize = Math::AlignUp(Size, kRootDataAlign);
        const uint64 Padded      = ChunkedSize + Alignment;
        const uint64 RawOffset = Slice.Cursor.fetch_add(Padded, std::memory_order_relaxed);
        
        if (RawOffset + Padded > Slice.Capacity)
        {
            const FGPUAllocation Mem = Malloc(ChunkedSize, Alignment, EMemoryType::CPUWrite);
            // An overflow visible in the memory tool signals an undersized ring slice, and naming is cheap.
            SetDebugName(Mem.Gpu, "Transient.Overflow");
            Retire(Mem);
            return FTransientAlloc{ .Cpu = Mem.Cpu, .Gpu = Mem.Gpu, .Size = Size };
        }

        const uint64 AlignedGpu = Math::AlignUp(Slice.Memory.Gpu + RawOffset, Alignment);
        const uint64 Skew = AlignedGpu - (Slice.Memory.Gpu + RawOffset);

        return FTransientAlloc
        {
            .Cpu = Slice.Memory.Cpu + RawOffset + Skew,
            .Gpu = AlignedGpu,
            .Size = Size
        };
    }

    FPipelineH CreateGraphicsPipeline(const FName& VertexShader, const FName& PixelShader, const FRasterDesc& Desc)
    {
        const FShaderEntry* Vertex = FShaderLibrary::Resolve(FShaderLibrary::Get(VertexShader));
        const FShaderEntry* Pixel   = FShaderLibrary::Resolve(FShaderLibrary::Get(PixelShader));

        if (Vertex == nullptr || !Vertex->IsValid() || Pixel == nullptr || !Pixel->IsValid())
        {
            LOG_ERROR("RHICore: missing shaders for pipeline ({} / {})", *VertexShader, *PixelShader);
            return {};
        }

        return RHI::CreateGraphicsPipeline(Vertex->Source(), Pixel->Source(), Desc);
    }

    // Written next to the log so a run with -dumpshaderisa leaves the driver's disassembly on disk.
    void DumpPipelineISA(FPipelineH Pipeline, const FName& Name)
    {
        if (!RHI::IsShaderISACaptureEnabled())
        {
            return;
        }

        TVector<FString> Blocks;

        // NVIDIA withholds the disassembly half of the extension, so per-executable statistics are all it can report there.
        if (!RHI::GetPipelineDisassembly(Pipeline, Blocks))
        {
            TVector<FPipelineStat> Stats;
            if (!RHI::GetPipelineStatistics(Pipeline, Stats) || Stats.IsEmpty())
            {
                LOG_WARN("ShaderISA: driver gave neither disassembly nor statistics for '{}'.", *Name);
                return;
            }

            FString StatText = "; no internal representation from this driver, statistics only\n";
            for (const FPipelineStat& Stat : Stats)
            {
                StatText += Stat.bIsFloat ? Lumina::Format("{} / {} = {}\n", Stat.Stage, Stat.Name, Stat.Value)
                                          : Lumina::Format("{} / {} = {}\n", Stat.Stage, Stat.Name, (int64)Stat.Value);
            }
            Blocks.Add(Move(StatText));
        }

        // Beside the live log, which is already the per-project place diagnostics land.
        FString Dir = Logging::GetLogFilePath();
        Lumina::Paths::ReplaceFilename(Dir, "");
        Dir += "ShaderISA";

        // Platform filesystem, not the VFS, because this is an absolute OS path outside every mount.
        Filesystem::MakeDirectoryTree(Dir);

        FString Text;
        for (const FString& Block : Blocks)
        {
            Text += Block;
            Text += "\n";
        }

        // The shader name is a virtual path, so flatten the separators into one legal filename.
        FString Leaf = *Name.ToString();
        for (char& C : Leaf)
        {
            if (C == '/' || C == '\\' || C == ':')
            {
                C = '_';
            }
        }

        const FString Path = Dir + "/" + Leaf + ".isa.txt";
        const TSpan<const uint8> Bytes(reinterpret_cast<const uint8*>(Text.GetData()), Text.Len());
        if (Filesystem::WriteFile(Path, Bytes))
        {
            LOG_DISPLAY("ShaderISA: wrote '{}' ({} bytes).", Path, (uint64)Text.Len());
        }
        else
        {
            LOG_WARN("ShaderISA: could not write '{}'.", Path);
        }
    }

    FPipelineH CreateComputePipeline(const FName& ComputeShader)
    {
        const FShaderEntry* Compute = FShaderLibrary::Resolve(FShaderLibrary::Get(ComputeShader));

        if (Compute == nullptr || !Compute->IsValid())
        {
            LOG_ERROR("RHICore: missing compute shader {}", *ComputeShader);
            return {};
        }
        
        const FPipelineH Pipeline = RHI::CreateComputePipeline(Compute->Source());
        DumpPipelineISA(Pipeline, ComputeShader);
        return Pipeline;
    }
}
