#pragma once

#include "RHITypes.h"

namespace Lumina
{
    enum class EPresentMode : uint8;
}

namespace Lumina::RHI
{
    NODISCARD RUNTIME_API FSurfaceH    CreateSurface(void* WindowHandle);
    NODISCARD RUNTIME_API FSwapchainH  CreateSwapchain(FSurfaceH Surface, const FUIntVector2& Extent);
    RUNTIME_API void         RecreateSwapchain(FSwapchainH Swapchain, const FUIntVector2& Extent);

    RUNTIME_API void         SetPresentMode(EPresentMode Mode);
    RUNTIME_API EPresentMode GetPresentMode();
    NODISCARD RUNTIME_API FTextureH    AcquireNextImage(FSwapchainH Swapchain);   // invalid handle if out-of-date this call
    RUNTIME_API FUIntVector2 GetSwapchainExtent(FSwapchainH Swapchain);
    RUNTIME_API EFormat      GetSwapchainFormat(FSwapchainH Swapchain);
    // Takes effect at the next rebuild, which falls back to SDR where the surface offers no HDR10 format.
    RUNTIME_API void         SetSwapchainHDR(FSwapchainH Swapchain, bool bHDR);
    RUNTIME_API bool         IsSwapchainHDR(FSwapchainH Swapchain);
    RUNTIME_API void         CmdSwapchainBarrierToRender(FCmdListH CL, FSwapchainH Swapchain);
    // Split so the submit can sit inside the caller's ordering lock and the slow present call outside it.
    RUNTIME_API void         SubmitSwapchainFrame(FSwapchainH Swapchain, FCmdListH FinalCommandList, FSemaphoreH FrameSignal, uint64 FrameSignalValue,
                                                  FSemaphoreH ExtraWait = {}, uint64 ExtraWaitValue = 0);
    RUNTIME_API bool         QueueSwapchainPresent(FSwapchainH Swapchain);
}
