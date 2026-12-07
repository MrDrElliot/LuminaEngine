#pragma once

#include "RHI.h"
#include "RHIUpload.h"
#include "RenderResource.h"
#include "Containers/Function.h"
#include "Containers/Name.h"
#include "Memory/Memcpy.h"

namespace Lumina::RHI
{
    struct FTransientAlloc
    {
        void*  Cpu  = nullptr;
        GPUPtr Gpu  = 0;
        uint64 Size = 0;

        operator FGPURange() const { return { Gpu, Size }; }
    };

    enum class EStockSampler : uint32
    {
        LinearWrap = 0,
        LinearClamp,
        LinearMirror,
        PointWrap,
        PointClamp,
        AnisoWrap,
        AnisoClamp,
        Shadow,
        MinReduction,
        MaxReduction,

        // Appended rather than grouped, since the slot index is the value and GlobalRHI.slang hardcodes it.
        PointMirror,
        AnisoMirror,

        Count
    };

    // Exported so a host without the engine's frame loop, RHITests or a dedicated server, can drive the ring.
    RUNTIME_API void BeginFrame(uint32 SlotIndex);

    // Blocks until all GPU work submitted into the slot, its present included, has finished.
    void WaitForSlotGPU(uint32 SlotIndex);

    // Returns the value signaled on GetQueueTimeline(Queue). Never reset a submitted list, since the frame ring recycles it.
    RUNTIME_API uint64 Submit(EQueueType Queue, TSpan<const FCmdListH> CommandLists, TSpan<const FSemaphoreInfo> Waits = {});

    RUNTIME_API FSemaphoreH GetQueueTimeline(EQueueType Queue);

    // A spare hardware queue of Type that no frame waits on, or invalid when the device has none left.
    NODISCARD RUNTIME_API FQueueH AcquireQueue(EQueueType Type);

    // Waits for the queue's submitted work, then hands it back for the next AcquireQueue.
    RUNTIME_API void ReleaseQueue(FQueueH& Queue);

    // Takes lists opened for the queue's type. Retire never waits on this queue, so anything they read must outlive the returned value.
    RUNTIME_API uint64 Submit(FQueueH Queue, TSpan<const FCmdListH> CommandLists, TSpan<const FSemaphoreInfo> Waits = {});

    RUNTIME_API FSemaphoreH GetQueueTimeline(FQueueH Queue);

    // Unexported on purpose, since FSwapchainTarget is what handles a rejected present.
    bool Present(FSwapchainH Swapchain, FCmdListH FinalCommandList);

    // Hands the submit and present to a worker, so the driver's present cost overlaps the next frame's update.
    void PresentAsync(FSwapchainH Swapchain, FCmdListH FinalCommandList);

    // True once after an async present was rejected, so the swapchain owner rebuilds.
    bool TakePresentRejected();

#if !defined(LE_SHIPPING)
    // What r.Debug.Stats turns on, which counts submitted commands and keeps the GPU profiler and the scene's stats pass running.
    RUNTIME_API void SetStatsCollection(bool bEnabled);
    RUNTIME_API bool IsCollectingStats();
    // Draws and dispatches submitted during the last whole frame, an indirect command counting once as issued.
    RUNTIME_API void GetLastFrameCommandCounts(uint32& OutDraws, uint32& OutDispatches);
#endif

    RUNTIME_API FTextureHeapH GetGlobalHeap();
    
    NODISCARD RUNTIME_API FTransientAlloc AllocTransient(uint64 Size, uint64 Alignment = kDefaultAlign);
    // Bytes the host wrote into the transient ring for the frame whose slot was just retired.
    RUNTIME_API uint64 TransientDemandLastFrame();

    template<typename T>
    GPUPtr CopyTransient(const T& Value)
    {
        FTransientAlloc Alloc = AllocTransient(sizeof(T), alignof(T) > kDefaultAlign ? alignof(T) : kDefaultAlign);
        Memory::Memcpy(Alloc.Cpu, &Value, sizeof(T));
        return Alloc.Gpu;
    }

    // Returns a range, since the byte count is exactly what was copied.
    template<typename T>
    FGPURange CopyTransientArray(const T* Data, uint64 Count)
    {
        const uint64 Bytes = sizeof(T) * Count;
        FTransientAlloc Alloc = AllocTransient(Bytes, alignof(T) > kDefaultAlign ? alignof(T) : kDefaultAlign);
        Memory::Memcpy(Alloc.Cpu, Data, Bytes);
        return { Alloc.Gpu, Bytes };
    }
    
    // Each element passes through Edit on its way up, for data the CPU keeps in one space and the GPU wants in another.
    template<typename T, typename TEdit>
    FGPURange CopyTransientArray(const T* Data, uint64 Count, TEdit&& Edit)
    {
        const uint64 Bytes = sizeof(T) * Count;
        FTransientAlloc Alloc = AllocTransient(Bytes, alignof(T) > kDefaultAlign ? alignof(T) : kDefaultAlign);
        for (uint64 Index = 0; Index < Count; ++Index)
        {
            T Item = Data[Index];
            Edit(Item);
            Memory::Memcpy(static_cast<uint8*>(Alloc.Cpu) + Index * sizeof(T), &Item, sizeof(T));
        }
        return { Alloc.Gpu, Bytes };
    }

    RUNTIME_API void Retire(FTextureH Texture);
    RUNTIME_API void Retire(FPipelineH Pipeline);
    RUNTIME_API void Retire(FSemaphoreH Semaphore);
    RUNTIME_API void Retire(FTextureHeapH Heap);
    RUNTIME_API void Retire(FSwapchainH Swapchain);
    RUNTIME_API void Retire(FSurfaceH Surface);
#if defined(LUMINA_WITH_GPU_PROFILING)
    RUNTIME_API void Retire(FQueryPoolH Pool);
#endif
    RUNTIME_API void RetireSampledSlot(uint32 HeapSlot);
    RUNTIME_API void RetireStorageSlot(uint32 HeapSlot);

    // Runs on the fence a buffer retired now would be freed on, for CPU state that must die with a GPU resource.
    RUNTIME_API void RetireCallback(TFunction<void()> Callback);

    // Rebuilds the anisotropic stock samplers in place, so every texture using them follows. Clamped to 1 to 16 and to the device.
    RUNTIME_API void SetMaxAnisotropy(float Anisotropy);
    RUNTIME_API float GetMaxAnisotropy();

    NODISCARD FPipelineH CreateGraphicsPipeline(const FName& VertexShader, const FName& PixelShader, const FRasterDesc& Desc);
    NODISCARD FPipelineH CreateComputePipeline(const FName& ComputeShader);

    // Writes the driver's disassembly beside the log, when -dumpshaderisa is set.
    RUNTIME_API void DumpPipelineISA(FPipelineH Pipeline, const FName& Name);
}
