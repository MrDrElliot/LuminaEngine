#pragma once

#include "RHITypes.h"

namespace Lumina::RHI
{
    // What a renderer demands at device selection. A GPU that cannot provide one is skipped.
    enum class EDeviceFeature : uint32
    {
        None                  = 0,
        MeshShading           = BIT(0),
        DeviceAddressCommands = BIT(2),
        PipelineStatistics    = BIT(3),
        MemoryPriority        = BIT(4),
    };

    ENUM_CLASS_FLAGS(EDeviceFeature);

    struct FDeviceDesc
    {
        bool bValidation    = false;
        bool bDebugUtils    = true;
        bool bHeadless      = false;

        // Leave empty to take any GPU that can present.
        EDeviceFeature RequiredFeatures = EDeviceFeature::None;

        // Left off even where supported, which is how a launch flag exercises a fallback on capable hardware.
        EDeviceFeature DisabledFeatures = EDeviceFeature::None;

        // MiB of device-local memory a GPU must report to be considered. Zero takes any amount.
        uint32 MinDeviceLocalMemoryMiB = 0;

        // OS path of the driver pipeline cache, read at creation and written back by FreeDevice. Empty keeps it in memory only.
        FString PipelineCachePath;
    };

    // What the device is and can do, fixed once CreateDevice returns and all false or zero before it.
    struct FDeviceCaps
    {
        FString Name;       // Adapter name, e.g. "NVIDIA GeForce RTX 4080".
        FString APIName;    // Backend and version, e.g. "Vulkan 1.4.250".
        uint32  VendorID = 0;   // PCI vendor ID, 0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel.
        bool    bDiscrete = false;

        // Physical size of the memory the GPU renders out of. Not a budget, and not what is free.
        uint64  DeviceLocalMemoryBytes = 0;

        bool    bMeshShaders = false;
        uint32  MaxMeshWorkGroupCount = 0;

        // How many viewports one draw can address, which caps the views a multi-view shadow draw covers.
        uint32  MaxViewports = 1;

        // 64-bit atomics on storage buffers, which the compute rasterizer needs to keep the nearest depth and its ID together.
        bool    bBufferInt64Atomics = false;

        // Each is false when that queue type aliases the graphics queue.
        bool    bAsyncCompute = false;
        bool    bAsyncTransfer = false;

        // Present fences retire an old swapchain without idling every queue on the device.
        bool    bSwapchainMaintenance1 = false;

        // The CPU can write straight into an optimally tiled image, with no staging buffer and no copy pass.
        bool    bHostImageCopy = false;

        // False when the device cannot timestamp or GPU profiling is compiled out, which makes every timestamp call inert.
        bool    bTimestamps = false;
        double  TimestampPeriodNs = 0.0;
    };

    NODISCARD RUNTIME_API const FDeviceCaps& GetDeviceCaps();

    // Once per frame, after the retire queue drains. Gives back pages that have stayed empty for a while.
    RUNTIME_API void TrimMemoryPages();

    // The most one of SliceCount ring slices may take of a small CPU-visible aperture, or no limit with ReBAR.
    RUNTIME_API uint64         GetCPUWriteSliceCap(uint32 SliceCount);

    // Has the loader find and load the GPU drivers, from any thread, so the CreateDevice that follows meets them already in memory.
    RUNTIME_API void        PreloadDriver();

    RUNTIME_API void        CreateDevice(const FDeviceDesc& Desc = {});
    RUNTIME_API void        FreeDevice();

    // Writes the pipeline cache to FDeviceDesc::PipelineCachePath now, so a crash later does not lose the compiles so far.
    RUNTIME_API void        SavePipelineCache();
    RUNTIME_API void        WaitDeviceIdle();
    RUNTIME_API uint64      GetSemaphoreValue(FSemaphoreH Semaphore);
    RUNTIME_API void        WaitSemaphore(FSemaphoreH Semaphore, uint64 Value);

    NODISCARD RUNTIME_API FGPUAllocation Malloc(uint64 Size, uint64 Alignment = kDefaultAlign, EMemoryType Type = EMemoryType::Default);
    NODISCARD RUNTIME_API FGPUAllocation Malloc(uint64 Size, EMemoryType Type);

    RUNTIME_API void        SetDebugName(GPUPtr GPU, const char* Name);
    RUNTIME_API void        SetDebugName(FTextureH Texture, const char* Name);

    NODISCARD RUNTIME_API FPipelineH      CreateGraphicsPipeline(const FShaderSource& Vertex, const FShaderSource& Fragment, const FRasterDesc& Desc, TSpan<const FSpecializationConstant> Constants = {});
    NODISCARD RUNTIME_API FPipelineH      CreateComputePipeline(const FShaderSource& Compute, TSpan<const FSpecializationConstant> Constants = {});
    NODISCARD RUNTIME_API FPipelineH      CreateMeshShaderPipeline(const FShaderSource& Task, const FShaderSource& Mesh, const FShaderSource& Fragment, const FRasterDesc& Desc, TSpan<const FSpecializationConstant> Constants = {});
    NODISCARD RUNTIME_API FSemaphoreH     CreateTimelineSemaphore(uint64 Value);
    // A MemoryOwner made with SharedMemory lends its memory for as long as it lives, and each of its users then opens its turns with CmdDiscardTexture.
    NODISCARD RUNTIME_API FTextureH       CreateTexture(const FTextureDesc& Desc, FTextureH MemoryOwner = {});

    // Times each frame's GPU work in every build, off until asked for since it costs two timestamps a command list.
    RUNTIME_API void        SetFrameTiming(bool bEnabled);

    // Milliseconds the GPU was busy with the frame BeginFrame last waited out, overlapping queues counted once, or zero when unknown.
    RUNTIME_API float       GetFrameGPUMs();

    RUNTIME_API FTextureDesc    GetTextureDesc(FTextureH Texture);

    // Lists opened and neither submitted nor reset. While any are open, PushRetire fences past the queue's current value.
    RUNTIME_API uint32          GetOpenCommandListCount(EQueueType Queue);

    // The device has one heap of textures, storage views and samplers, and a shader indexes it by the slots these return.
    NODISCARD RUNTIME_API uint32      HeapWriteTexture(FTextureH Texture);

    // Sampled image slots the heap holds on this device, the engine ceiling or the driver's limit if lower.
    RUNTIME_API uint32      GetSampledHeapCapacity();
    // Repoint and unbind reach each frame slot's copy at its next BeginFrame, so no in-flight frame sees the change.
    RUNTIME_API void        HeapRepointTexture(uint32 Slot, FTextureH Texture);
    NODISCARD RUNTIME_API uint32      HeapWriteRWTexture(FTextureH Texture, uint32 Mip = 0);
    NODISCARD RUNTIME_API uint32      HeapWriteSampler(const FSamplerDesc& Desc);
    // Swaps the sampler behind a live slot, each frame copy at its next BeginFrame, and retires the old one.
    RUNTIME_API void        HeapRewriteSampler(uint32 Slot, const FSamplerDesc& Desc);
    RUNTIME_API void        HeapSetFallbackTexture(FTextureH Texture);
    RUNTIME_API void        HeapUnbindTexture(uint32 Slot);
    RUNTIME_API void        HeapFreeTexture(uint32 Slot);
    RUNTIME_API void        HeapFreeRWTexture(uint32 Slot);
    RUNTIME_API void        HeapFreeSampler(uint32 Slot);

    NODISCARD RUNTIME_API FCmdListH   OpenCommandList(EQueueType Type = EQueueType::Default);
    RUNTIME_API void        ResetCommandList(FCmdListH CommandList);

    RUNTIME_API void        CmdMemcpy(FCmdListH CL, FGPURange Dest, FGPURange Source);

    struct FBufferCopy
    {
        FGPURange Dest;
        FGPURange Source;

        // Not an aggregate, so a stale three-scalar { Dest, Source, Size } initializer fails to compile instead of brace-eliding into a zero-size copy.
        FBufferCopy(FGPURange InDest, FGPURange InSource) : Dest(InDest), Source(InSource) {}
    };
    RUNTIME_API void        CmdMemcpyBatch(FCmdListH CL, TSpan<const FBufferCopy> Copies);
    RUNTIME_API void        CmdMemset(FCmdListH CL, FGPURange Dest, uint32 Value = 0u);
    RUNTIME_API void        CmdWriteMemory(FCmdListH CL, FGPURange Dest, const void* Data);

    RUNTIME_API void        CmdCopyTexture(FCmdListH CL, FTextureH Source, const FTextureSlice& SourceSlice, FTextureH Dest, const FTextureSlice& DestSlice);
    RUNTIME_API void        CmdCopyMemoryToTexture(FCmdListH CL, FGPURange Source, uint32 RowLength, FTextureH Dest, const FTextureSlice& Slice = {});
    RUNTIME_API void        CmdCopyTextureToMemory(FCmdListH CL, FTextureH Source, const FTextureSlice& Slice, FGPURange Dest, uint32 RowLength = 0);

    // Unsynchronized host write, so the GPU must not be able to read Dest. False means nothing was written.
    RUNTIME_API bool        HostCopyToTextureUnsynchronized(FTextureH Dest, const FTextureSlice& Slice, const void* Data, uint32 RowLength = 0);
    RUNTIME_API void        CmdBlitTexture(FCmdListH CL, FTextureH Source, const FTextureSlice& SourceSlice, FTextureH Dest, const FTextureSlice& DestSlice, EFilter Filter = EFilter::Linear);
    RUNTIME_API void        CmdResolveTexture(FCmdListH CL, FTextureH Source, FTextureH Dest);
    // Forgets the contents and waits out whoever last wrote the memory. Graphics lists only.
    RUNTIME_API void        CmdDiscardTexture(FCmdListH CL, FTextureH Texture);
    RUNTIME_API void        CmdClearTexture(FCmdListH CL, FTextureH Texture, const float Value[4]);
    RUNTIME_API void        CmdClearTextureUInt(FCmdListH CL, FTextureH Texture, const uint32 Value[4]);

    // Everything the stages before may have written is visible to everything the stages after may touch.
    RUNTIME_API void        CmdBarrier(FCmdListH CL, EStageFlags Before, EStageFlags After);

    // A pair recorded on the giving and receiving queues, which a family reading another family's image writes needs.
    RUNTIME_API void        CmdReleaseTexture(FCmdListH CL, FTextureH Texture, EQueueType ToQueue);
    RUNTIME_API void        CmdAcquireTexture(FCmdListH CL, FTextureH Texture, EQueueType FromQueue);

    RUNTIME_API EQueueType  GetCommandListQueue(FCmdListH CL);

    // Every pass starts with its whole area in view, no depth or stencil test, no culling and one-pixel lines.
    RUNTIME_API void        CmdBeginRenderPass(FCmdListH CL, const FRenderPassDesc& Desc);
    RUNTIME_API void        CmdEndRenderPass(FCmdListH CL);

    RUNTIME_API void        CmdSetDepthStencil(FCmdListH CL, const FDepthStencilDesc& State);
    RUNTIME_API void        CmdSetCullMode(FCmdListH CL, ECullMode Mode);
    RUNTIME_API void        CmdSetLineWidth(FCmdListH CL, float Width);

    RUNTIME_API void        CmdSetPipeline(FCmdListH CL, FPipelineH Pipeline);

    RUNTIME_API void        CmdSetScissor(FCmdListH CL, const FRect& Rect);
    RUNTIME_API void        CmdSetViewport(FCmdListH CL, const FRect& Rect);
    // Viewport i and scissor i both cover Rects[i], for draws that pick a viewport per primitive.
    RUNTIME_API void        CmdSetViewportArray(FCmdListH CL, TSpan<const FRect> Rects);

    // Exactly kNumSharedRoots pointers, which stay set for the rest of the list. Pushed as constants, so a shader reads them without a fetch.
    RUNTIME_API void        CmdSetSharedRoots(FCmdListH CL, TSpan<const GPUPtr> Roots);

    // Args is the address of this call's own data, and zero leaves the previous one in place.
    RUNTIME_API void        CmdDispatch(FCmdListH CL, GPUPtr Args, uint32 GroupX, uint32 GroupY, uint32 GroupZ);
    RUNTIME_API void        CmdDispatchIndirect(FCmdListH CL, GPUPtr Args, FGPURange Arguments);

    RUNTIME_API void        CmdDraw(FCmdListH CL, GPUPtr Args, uint32 VertexCount, uint32 InstanceCount = 1, uint32 FirstVertex = 0, uint32 FirstInstance = 0);
    RUNTIME_API void        CmdDrawIndirect(FCmdListH CL, GPUPtr Args, FGPURange Arguments, uint32 DrawCount, uint32 Stride);
    RUNTIME_API void        CmdDrawIndirectCount(FCmdListH CL, GPUPtr Args, FGPURange Arguments, FGPURange Count, uint32 MaxDrawCount, uint32 Stride);

    RUNTIME_API void        CmdDrawIndexed(FCmdListH CL, GPUPtr Args, FGPURange Indices, uint32 IndexCount, uint32 InstanceCount = 1, uint32 FirstIndex = 0,
                                           int32 VertexOffset = 0, uint32 FirstInstance = 0, EIndexType Type = EIndexType::Uint32);
    RUNTIME_API void        CmdDrawIndexedIndirect(FCmdListH CL, GPUPtr Args, FGPURange Indices, FGPURange Arguments, uint32 DrawCount, uint32 Stride, EIndexType Type = EIndexType::Uint32);

    RUNTIME_API void        CmdDrawMeshTasks(FCmdListH CL, GPUPtr Args, uint32 GroupX, uint32 GroupY, uint32 GroupZ);
    RUNTIME_API void        CmdDrawMeshTasksIndirect(FCmdListH CL, GPUPtr Args, FGPURange Arguments, uint32 DrawCount, uint32 Stride);
    RUNTIME_API void        CmdDrawMeshTasksIndirectCount(FCmdListH CL, GPUPtr Args, FGPURange Arguments, FGPURange Count, uint32 MaxDrawCount, uint32 Stride);

#if !defined(LE_SHIPPING)
    RUNTIME_API void        CmdBeginMarker(FCmdListH CL, const char* Name);
    RUNTIME_API void        CmdEndMarker(FCmdListH CL);
    RUNTIME_API void        CmdBeginDebugLabel(FCmdListH CL, const char* Name);
    RUNTIME_API void        CmdEndDebugLabel(FCmdListH CL);
#else
    // Markers feed profilers, debuggers and crash breadcrumbs, none of which a shipping build carries.
    inline void             CmdBeginMarker(FCmdListH, const char*) {}
    inline void             CmdEndMarker(FCmdListH) {}
    inline void             CmdBeginDebugLabel(FCmdListH, const char*) {}
    inline void             CmdEndDebugLabel(FCmdListH) {}
#endif
}
