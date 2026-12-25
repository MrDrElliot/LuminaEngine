#pragma once

#include "RHI.h"

// Immediate destruction, reached only from the retire drain once the GPU is done with the object.
namespace Lumina::RHI::Internal
{
    // A buffer this large gets memory of its own rather than a place in a shared page.
    constexpr uint64 kDedicatedMemoryThreshold = 32 * Constants::kMiB;

    void PreloadDriver();
    void CreateDevice(const FDeviceDesc& Desc);
    void FreeDevice();

    // The lock that orders submits to one queue, shared by aliased queue types.
    void LockQueue(EQueueType Queue);
    void UnlockQueue(EQueueType Queue);

    // The raw queue submit, called with LockQueue held. Every public path routes through the queue timelines in RHICore.cpp instead.
    void Submit(EQueueType Queue, TSpan<const FCmdListH> CommandLists, TSpan<const FSemaphoreInfo> Waits, TSpan<const FSemaphoreInfo> Signals);

    // Spare hardware queues the device was created with, which RHICore hands out through AcquireQueue.
    constexpr uint32 kMaxUserQueues = 4;
    uint32     GetUserQueueCount();
    EQueueType GetUserQueueType(uint32 Slot);
    void       LockUserQueue(uint32 Slot);
    void       UnlockUserQueue(uint32 Slot);
    void       SubmitUserQueue(uint32 Slot, TSpan<const FCmdListH> CommandLists, TSpan<const FSemaphoreInfo> Waits, TSpan<const FSemaphoreInfo> Signals);

#if !defined(LE_SHIPPING)
    // Adds the draws and dispatches recorded into the list since it was opened.
    void AddCommandCounts(FCmdListH CommandList, uint32& InOutDraws, uint32& InOutDispatches);
#endif

    // The requested ring slice, shrunk to fit the CPU-visible aperture when ReBAR is off.
    uint64 ClampCPUWriteSlice(const char* RingName, uint64 DesiredSliceSize, uint32 SliceCount);

    // Once a frame slot's timelines are waited, so the slot's transient command buffers can be reused.
    void RetireSlot(uint32 Slot);

    // Lands the repoints and unbinds that were waiting for this frame slot's copy of the heap to go idle.
    void ApplyDeferredHeapWrites(uint32 Slot);

    // Anything that needs the present's images idle or the swapchain untouched waits here first.
    void WaitPendingPresent();

    void DestroyNow(const FGPUAllocation& Allocation);
    void DestroyNow(FTextureH Texture);
    void DestroyNow(FPipelineH Pipeline);
    void DestroyNow(FSemaphoreH Semaphore);
    void DestroyNow(FSwapchainH Swapchain);
    void DestroyNow(FSurfaceH Surface);
#if defined(LUMINA_WITH_GPU_PROFILING)
    void DestroyNow(FQueryPoolH Pool);
#endif
}
