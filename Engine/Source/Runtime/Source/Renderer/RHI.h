#pragma once

#include "Format.h"
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Containers/SegmentArray.h"
#include "Containers/String.h"
#include "Core/LuminaMacros.h"
#include "Core/Math/Math.h"
#include "Platform/GenericPlatform.h"
#include "Lumina.h"

#include <cstddef>

namespace Lumina
{
    enum class EPresentMode : uint8;
}

namespace Lumina::RHI
{
    constexpr auto kDefaultAlign                = 16;
    
    constexpr auto kSamplerBindingSlot          = 0;
    constexpr auto kImageBindingSlot            = 1;
    constexpr auto kRWImageBindingSlot          = 2;

    constexpr auto kFramesInFlight              = 2;
    // Upper bounds for the bindless bindings, which the device limits can lower. Some drivers report UINT32_MAX, and every slot costs descriptor memory up front.
    constexpr uint32 kMaxSampledTextureHeapSize = 1u << 20;
    constexpr uint32 kMaxStorageTextureHeapSize = 1u << 16;
    constexpr auto kMaxNumSamplers              = 4000;
    constexpr auto kMaxNumTextureHeaps          = 1024;
    constexpr auto kDedicatedMemoryThreshold    = 32 * Constants::kMiB;
    constexpr uint32 kInvalidHeapSlot           = Constants::kIndexNoneU32;
    constexpr auto kMaxInlineWrite              = 65536u;

    constexpr auto kMeshWorkGroupSize           = 32u;   // MESHLET_MESH_GROUP_SIZE (MeshletGeometry.slang)
    constexpr auto kMeshMaxOutputVertices       = 64u;   // out vertices Verts[MESHLET_MAX_VERTICES]
    constexpr auto kMeshMaxOutputPrimitives     = 64u;   // out indices Tris[MESHLET_MAX_TRIANGLES]

    struct FTexture;
    struct FTextureHeap;
    struct FPipeline;
    struct FSemaphore;
    struct FCommandList;
    struct FSwapchain;
    struct FSurface;
    struct FQueryPool;
    struct FQueue;

    using GPUPtr            = uint64;

    // Every pointer handed to a shader as root data starts here, so shaders may read it in whole 16-byte loads.
    constexpr uint64 kRootDataAlign             = 16;
    static_assert(kDefaultAlign >= kRootDataAlign, "Transient blocks are root data, so their default alignment must cover it.");

    NODISCARD constexpr bool IsRootAligned(GPUPtr Address) { return (Address & (kRootDataAlign - 1)) == 0; }
    using FPipelineH        = THandle<FPipeline>;
    using FTextureH         = THandle<FTexture>;
    using FTextureHeapH     = THandle<FTextureHeap>;
    using FSemaphoreH       = THandle<FSemaphore>;
    using FCmdListH         = THandle<FCommandList>;
    using FSwapchainH       = THandle<FSwapchain>;
    using FSurfaceH         = THandle<FSurface>;
    using FQueryPoolH       = THandle<FQueryPool>;
    using FQueueH           = THandle<FQueue>;

    enum class EBackend : uint8
    {
        Vulkan,
        Metal,
        DX12,
        
        Default = Vulkan
    };
    
    enum class EMemoryType : uint8
    {
        CPUWrite,
        CPURead,
        GPUOnly,

        Default = CPUWrite
    };

    // Commands take a range rather than a bare GPUPtr so the extent they touch travels with the address and is checkable.
    struct FGPURange
    {
        GPUPtr Address = 0;
        uint64 Size    = 0;

        NODISCARD FGPURange Sub(uint64 Offset, uint64 Bytes) const { return { Address + Offset, Bytes }; }
        NODISCARD FGPURange Skip(uint64 Offset) const { return { Address + Offset, Size - Offset }; }

        explicit operator bool() const { return Address != 0 && Size != 0; }
    };

    // Cpu and Gpu name the same first byte, so one offset applies to either.
    struct FGPUAllocation
    {
        std::byte*  Cpu     = nullptr;      // null for EMemoryType::GPUOnly
        GPUPtr      Gpu     = 0;
        uint64      Size    = 0;            // the bytes asked for, without the allocator's rounding

        template<typename T>
        T* CpuAs() const { return reinterpret_cast<T*>(Cpu); }

        // Lossless, so a whole allocation passes straight to any command that takes a range.
        operator FGPURange() const { return { Gpu, Size }; }

        NODISCARD FGPURange Sub(uint64 Offset, uint64 Bytes) const { return { Gpu + Offset, Bytes }; }
        NODISCARD FGPURange Skip(uint64 Offset) const { return { Gpu + Offset, Size - Offset }; }

        explicit operator bool() const { return Gpu != 0; }
    };

    RUNTIME_API void Retire(const FGPUAllocation& Memory);

    // Retires its allocation when it goes out of scope, and only a move hands it on.
    struct FUniqueGPUAllocation : FGPUAllocation
    {
        FUniqueGPUAllocation() = default;

        // From a temporary only, so a named allocation someone else may free is never taken by accident.
        FUniqueGPUAllocation(FGPUAllocation&& Allocation) noexcept
            : FGPUAllocation(Allocation)
        {
        }

        ~FUniqueGPUAllocation() { Release(); }

        FUniqueGPUAllocation(const FUniqueGPUAllocation&) = delete;
        FUniqueGPUAllocation& operator=(const FUniqueGPUAllocation&) = delete;

        FUniqueGPUAllocation(FUniqueGPUAllocation&& Other) noexcept
            : FGPUAllocation(Other)
        {
            Other.Forget();
        }

        FUniqueGPUAllocation& operator=(FUniqueGPUAllocation&& Other) noexcept
        {
            if (this != &Other)
            {
                Release();
                static_cast<FGPUAllocation&>(*this) = Other;
                Other.Forget();
            }
            return *this;
        }

        void Release()
        {
            if (Gpu != 0)
            {
                Retire(static_cast<const FGPUAllocation&>(*this));
            }
            Forget();
        }

    private:
        void Forget()
        {
            static_cast<FGPUAllocation&>(*this) = {};
        }
    };

    // An owned allocation retires itself, so retiring it here would retire it twice once it releases.
    void Retire(const FUniqueGPUAllocation& Memory) = delete;

    enum class EQueueType : uint8
    {
        Graphics,
        Transfer,
        Compute,
        
        Default = Graphics
    };
    
    enum class EStageFlags : uint16
    {
        None              = 0,
        IndirectArguments = BIT(1),
        Transfer          = BIT(2),
        Compute           = BIT(3),
        RasterColorOut    = BIT(4),
        PixelShader       = BIT(5),
        FragmentTests     = BIT(6),
        VertexShader      = BIT(7),
        Host              = BIT(8),
        AllCommands       = BIT(9),
        MeshShader        = BIT(10),
    };
    
    ENUM_CLASS_FLAGS(EStageFlags);

    // Paired with EStageFlags on a barrier, with Any matching every access.
    enum class EAccessFlags : uint16
    {
        None              = 0,
        TransferRead      = BIT(0),
        TransferWrite     = BIT(1),
        ShaderRead        = BIT(2),
        ShaderWrite       = BIT(3),
        ColorRead         = BIT(4),
        ColorWrite        = BIT(5),
        DepthStencilRead  = BIT(6),
        DepthStencilWrite = BIT(7),
        IndirectRead      = BIT(8),
        IndexRead         = BIT(9),
        HostRead          = BIT(10),
        Any               = BIT(11),
    };

    ENUM_CLASS_FLAGS(EAccessFlags);
    
    enum class EFrontFace : uint8
    {
        CCW,
        CW,
    };
    
    enum class ECullMode : uint8
    {
        Front,
        Back,
        None,
    };
    
    enum class ELoadOp : uint8
    {
        Undefined,
        Load,
        Clear,
    };
    
    enum class EStoreOp : uint8
    {
        Undefined,
        Store,
        Discard,
    };
    
    enum class EDepthFlags : uint8
    {
        None,
        Read = BIT(1),
        Write = BIT(2),
    };
    
    ENUM_CLASS_FLAGS(EDepthFlags);
    
    enum class EOp : uint8
    {
        Never,
        Less,
        Equal,
        LessEqual,
        Greater,
        NotEqual,
        GreaterEqual,
        Always,
    };
    
    enum class ETopology : uint8
    {
        TriangleList,
        TriangleStrip,
        LineList,
    };
    
    enum class EBlend : uint8
    {
        Add,
        Subtract,
        RevSubtract,
        Min,
        Max
    };
    
    enum class EFactor : uint8
    {
        Zero,
        One,
        SrcColor,
        OneMinusSrcColor,
        DstColor,
        OneMinusDstColor,
        SrcAlpha,
        OneMinusSrcAlpha,
        DstAlpha,
        OneMinusDstAlpha,
    };

    enum class EIndexType : uint8
    {
        Uint32,
        Uint16,
    };

    enum class EFilter : uint8
    {
        Linear,
        Nearest,
    };

    enum class EAddressMode : uint8
    {
        Repeat,
        MirroredRepeat,
        ClampToEdge,
        ClampToBorder,
    };

    enum class EReduction : uint8
    {
        None,
        Min,
        Max,
    };
    
    enum class ETextureType : uint8
    {
        Tex1D,
        Tex2D,
        Tex3D,
        TexCube,
        Tex2DArray,
        TexCubeArray,
    };
    
    enum class EImageUsageFlags : uint16
    {
        None                = 0,
        Sampled             = BIT(1),
        Storage             = BIT(2),
        ColorAttachment     = BIT(3),
        DepthAttachment     = BIT(4),
        TransferSrc         = BIT(5),
        TransferDst         = BIT(6),

        // Costs an image its optimal layout on some drivers, so only a host-copy target asks for it.
        HostTransfer        = BIT(7),
    };
    
    ENUM_CLASS_FLAGS(EImageUsageFlags);
    
    enum class ESpecializationConstantType : uint8 
    {
        UInt8,
        UInt16,
        UInt32,
        Int8,
        Int16,
        Int32,
        Boolean,
        Float32,
    };
    
    enum class EStencilOp : uint8
    {
        Keep,
        Zero,
        Replace,
        IncrementAndClamp,
        DecrementAndClamp,
        Invert,
        IncrementAndWrap,
        DecrementAndWrap
    };
    
    struct FShaderSource
    {
        TSpan<const std::byte>  Source;
        FStringView             EntryPoint;
        FStringView             DebugName;
    };
    
    struct FSpecializationConstant
    {
        uint32 ConstantID;
        union
        {
            uint64  AsInt;
            float   AsFloat;
            bool    AsBool;
        };
        
        ESpecializationConstantType Type;
        
    };
    
    struct FRect
    {
        int MinX, MaxX;
        int MinY, MaxY;
    };
    
    struct FSemaphoreInfo
    {
        FSemaphoreH Semaphore;
        uint64      Value;
    };
    
    struct FDrawIndirectArguments
    {
        uint32 VertexCount;
        uint32 InstanceCount;
        uint32 FirstVertex;
        uint32 FirstInstance;
    };

    struct FDrawIndexedIndirectArguments
    {
        uint32 IndexCount;
        uint32 InstanceCount;
        uint32 FirstIndex;
        int32  VertexOffset;
        uint32 FirstInstance;
    };

    struct FDispatchIndirectArguments
    {
        uint32 GroupX;
        uint32 GroupY;
        uint32 GroupZ;
    };

    // Mirrors VkDrawMeshTasksIndirectCommandEXT, one mesh workgroup grid per indirect draw.
    struct FDrawMeshTasksIndirectArguments
    {
        uint32 GroupCountX;
        uint32 GroupCountY;
        uint32 GroupCountZ;
    };

    struct FTextureDesc
    {
        ETextureType Type = ETextureType::Tex2D;
        FUIntVector3 Dimension = {};
        uint32 MipCount = 1;
        uint32 LayerCount = 1;
        uint32 SampleCount = 1;
        EFormat Format = EFormat::UNKNOWN;
        ETextureSwizzle Swizzle = ETextureSwizzle::Identity;
        EImageUsageFlags Usage = EImageUsageFlags::None;
    };
    
    struct FBlendDesc
    {
        bool    bBlendEnable    = false;
        EBlend  ColorOp         = EBlend::Add;
        EFactor SrcColorFactor  = EFactor::One;
        EFactor DstColorFactor  = EFactor::Zero;
        EBlend  AlphaOp         = EBlend::Add;
        EFactor SrcAlphaFactor  = EFactor::One;
        EFactor DstAlphaFactor  = EFactor::Zero;
        uint8   ColorWriteMask  = 0xF;
    };

    struct FSamplerDesc
    {
        EFilter         MinFilter       = EFilter::Linear;
        EFilter         MagFilter       = EFilter::Linear;
        EFilter         MipFilter       = EFilter::Linear;
        EAddressMode    AddressU        = EAddressMode::Repeat;
        EAddressMode    AddressV        = EAddressMode::Repeat;
        EAddressMode    AddressW        = EAddressMode::Repeat;
        float           MaxAnisotropy   = 1.0f;
        float           MipBias         = 0.0f;
        EOp             CompareOp       = EOp::Never; // Never disables the compare
        EReduction      Reduction       = EReduction::None;
    };

    // A zero extent covers the whole mip.
    struct FTextureSlice
    {
        uint32          Mip         = 0;
        uint32          Layer       = 0;
        uint32          LayerCount  = 1;
        FUIntVector3    Offset      = {};
        FUIntVector3    Extent      = {};
    };
    
    struct FStencil
    {
        EOp         Test = EOp::Always;
        EStencilOp  FailOp = EStencilOp::Keep;
        EStencilOp  PassOp = EStencilOp::Keep;
        EStencilOp  DepthFailOp = EStencilOp::Keep;
        uint8       Reference = 0;
    };
    
    struct FDepthStencilDesc
    {
        EDepthFlags DepthMode = EDepthFlags::None;
        EOp         DepthTest = EOp::Always;
        float       DepthBias = 0.0f;
        float       DepthBiasSlopeFactor = 0.0f;
        float       DepthBiasClamp = 0.0f;
        uint8       StencilReadMask = 0xFF;
        uint8       StencilWriteMask = 0xFF;
        FStencil    StencilFront;
        FStencil    StencilBack;
    };
    
    struct FColorTarget
    {
        EFormat     Format;
        FBlendDesc  Blend;
    };
    
    struct FRasterDesc
    {
        ETopology   Topology = ETopology::TriangleList;
        bool        bAlphaToCoverage = false;
        bool        bWireframe = false;
        uint8       SampleCount = 1;
        EFormat     DepthFormat = EFormat::UNKNOWN;
        EFormat     StencilFormat = EFormat::UNKNOWN;
        TSpan<const FColorTarget> ColorTargets;
        const char* DebugName = nullptr;
    };
    
    struct FRenderAttachment
    {
        THandle<FTexture>   Texture;
        THandle<FTexture>   ResolveTexture; // MSAA resolve target, optional.
        ELoadOp             LoadOp  = ELoadOp::Undefined;
        EStoreOp            StoreOp = EStoreOp::Store;
        float               Color[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    };
    
    struct FRenderPassDesc
    {
        TSpan<const FRenderAttachment>  ColorAttachments;
        FRenderAttachment               DepthAttachment;
        FRenderAttachment               StencilAttachment;
        FUIntVector2                    RenderArea;
    };
    
    template<typename T>
    constexpr bool IsValid(THandle<T> Handle)
    {
        return Handle.Handle != 0;
    }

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

    // Set before CreateDevice. The handler fires on whichever thread the driver reports on, so it must be thread-safe.
    enum class EValidationSeverity : uint8 { Verbose, Info, Warning, Error };
    using FValidationHandlerFn = void (*)(EValidationSeverity Severity, const char* Message, void* UserData);
    RUNTIME_API void SetValidationHandler(FValidationHandlerFn Handler, void* UserData);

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

    struct FGPUMemoryHeapStats
    {
        uint32 HeapIndex       = 0;
        bool   bDeviceLocal    = false;
        bool   bHostVisible    = false;   // OR of all memory types pointing at this heap.
        bool   bReBAR          = false;   // CPU-writable VRAM (DeviceLocal+HostVisible) larger than the legacy 256MB BAR window.
        uint64 BudgetBytes     = 0;
        uint64 UsageBytes      = 0;
        uint64 AllocatedBytes  = 0;
        uint64 BlockBytes      = 0;
        uint32 BlockCount      = 0;
        uint32 AllocationCount = 0;
    };

    struct FGPUMemoryStats
    {
        uint64 TotalBudget      = 0;
        uint64 TotalUsage       = 0;
        uint64 TotalAllocated   = 0;
        uint64 TotalBlockBytes  = 0;
        uint32 TotalAllocations = 0;
        uint32 TotalBlocks      = 0;
        TInlineVector<FGPUMemoryHeapStats, 16> Heaps;   // VK_MAX_MEMORY_HEAPS == 16.
    };

    RUNTIME_API void           GetGPUMemoryStats(FGPUMemoryStats& Out);

    static constexpr uint32 kNumMemoryTypes = 3;

    // What the allocator holds per EMemoryType, with the most it has held at once since startup.
    struct FGPUPoolStats
    {
        uint64 PageBytes[kNumMemoryTypes]      = {};
        uint64 PageUsedBytes[kNumMemoryTypes]  = {};
        uint32 PageCount[kNumMemoryTypes]      = {};
        uint64 DedicatedBytes[kNumMemoryTypes] = {};
        uint64 PeakHeldBytes[kNumMemoryTypes]  = {};
        uint64 ReleasedPages                   = 0;
    };

    RUNTIME_API void GetGPUPoolStats(FGPUPoolStats& Out);
    RUNTIME_API void LogGPUPoolStats(FStringView Label);

    // Once per frame, after the retire queue drains. Gives back pages that have stayed empty for a while.
    RUNTIME_API void TrimMemoryPages();

#if USING(WITH_EDITOR)
    
    enum class EGPUAllocationKind : uint8
    {
        Buffer,     // From RHI::Malloc, reached from a shader by device address
        Texture,    // RHI::CreateTexture
    };

    static constexpr uint32 kMaxGPUAllocationName = 64;

    struct FGPUAllocationInfo
    {
        char                Name[kMaxGPUAllocationName] = {};   // empty when the site never named it
        uint64              Size    = 0;                        // bytes the allocator reserved
        EGPUAllocationKind  Kind    = EGPUAllocationKind::Buffer;
        EMemoryType         Memory  = EMemoryType::GPUOnly;     // buffers only
        FTextureDesc        Desc    = {};                       // textures only
    };

    // Takes the allocator locks and copies the whole ledger, so call it from tools and never per frame.
    RUNTIME_API void GetGPUAllocations(TVector<FGPUAllocationInfo>& Out);

#endif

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

    RUNTIME_API void        HandleDeviceLost();

    class ICrashTracker;
    RUNTIME_API ICrashTracker& GetCrashTracker();

    NODISCARD RUNTIME_API FGPUAllocation Malloc(uint64 Size, uint64 Alignment = kDefaultAlign, EMemoryType Type = EMemoryType::Default);
    NODISCARD RUNTIME_API FGPUAllocation Malloc(uint64 Size, EMemoryType Type);

    RUNTIME_API void        SetDebugName(GPUPtr GPU, const char* Name);
    RUNTIME_API void        SetDebugName(FTextureH Texture, const char* Name);

    RUNTIME_API FString     DescribeDeviceAddress(uint64 AddressLow, uint64 AddressHigh);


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

    struct FPipelineStat
    {
        FString Stage;              // executable name such as "Fragment Shader", one per compiled stage
        FString Name;               // driver's statistic name
        double  Value    = 0.0;     // widened to double, with bools as 0 or 1
        bool    bIsFloat = false;
    };

    RUNTIME_API bool            GetPipelineStatistics(FPipelineH Pipeline, TVector<FPipelineStat>& Out);

    // The driver's own disassembly of each executable, available only when -dumpshaderisa armed capture at creation.
    RUNTIME_API bool            GetPipelineDisassembly(FPipelineH Pipeline, TVector<FString>& Out);

    // Internal-representation capture costs pipeline creation time.
    RUNTIME_API bool            IsShaderISACaptureEnabled();

#if defined(LUMINA_WITH_GPU_PROFILING)

    // Timestamp indices are caller-assigned. Give each frame in flight its own pool so a read never races the next frame's writes.

    // While off, CmdWriteTimestamp is a relaxed load and a branch.
    RUNTIME_API void         SetTimestampCollection(bool bEnabled);
    RUNTIME_API bool         IsTimestampCollectionEnabled();

    NODISCARD RUNTIME_API FQueryPoolH  CreateTimestampPool(uint32 Capacity);

    // Vulkan requires a reset before any write, so record it first each frame.
    RUNTIME_API void         CmdResetTimestamps(FCmdListH CL, FQueryPoolH Pool, uint32 First, uint32 Count);

    // Host-side reset, legal anywhere a command reset inside a render pass is not. False when the device lacks hostQueryReset.
    RUNTIME_API bool         ResetTimestamps(FQueryPoolH Pool, uint32 First, uint32 Count);

    // No-op unless collection is armed.
    RUNTIME_API void         CmdWriteTimestamp(FCmdListH CL, FQueryPoolH Pool, uint32 Index, EStageFlags Stage);

    inline constexpr uint64  kTimestampUnavailable = ~0ull;

    // Returns false without blocking while any query is unwritten, and each of those reads as kTimestampUnavailable.
    RUNTIME_API bool         ReadTimestamps(FQueryPoolH Pool, uint32 First, uint32 Count, TSpan<uint64> OutTicks);

#endif

    NODISCARD RUNTIME_API FPipelineH      CreateGraphicsPipeline(const FShaderSource& Vertex, const FShaderSource& Fragment, const FRasterDesc& Desc, TSpan<const FSpecializationConstant> Constants = {});
    NODISCARD RUNTIME_API FPipelineH      CreateComputePipeline(const FShaderSource& Compute, TSpan<const FSpecializationConstant> Constants = {});
    NODISCARD RUNTIME_API FPipelineH      CreateMeshShaderPipeline(const FShaderSource& Task, const FShaderSource& Mesh, const FShaderSource& Fragment, const FRasterDesc& Desc, TSpan<const FSpecializationConstant> Constants = {});
    NODISCARD RUNTIME_API FSemaphoreH     CreateTimelineSemaphore(uint64 Value);
    NODISCARD RUNTIME_API FTextureH       CreateTexture(const FTextureDesc& Desc, GPUPtr Location = 0);
    NODISCARD RUNTIME_API FTextureHeapH   CreateTextureHeap(uint32 TextureCount, uint32 RWTextureCount, uint32 SamplerCount);

    RUNTIME_API FTextureDesc    GetTextureDesc(FTextureH Texture);

    // Lists opened and neither submitted nor reset. While any are open, PushRetire fences past the queue's current value.
    RUNTIME_API uint32          GetOpenCommandListCount(EQueueType Queue);

    NODISCARD RUNTIME_API uint32      HeapWriteTexture(FTextureHeapH Heap, FTextureH Texture);

    // Sampled image slots a heap can hold on this device, the engine ceiling or the driver's limit if lower.
    RUNTIME_API uint32      GetSampledHeapCapacity();
    // Repoint and unbind reach each frame slot's copy at its next BeginFrame, so no in-flight frame sees the change.
    RUNTIME_API void        HeapRepointTexture(FTextureHeapH Heap, uint32 Slot, FTextureH Texture);
    NODISCARD RUNTIME_API uint32      HeapWriteRWTexture(FTextureHeapH Heap, FTextureH Texture, uint32 Mip = 0);
    NODISCARD RUNTIME_API uint32      HeapWriteSampler(FTextureHeapH Heap, const FSamplerDesc& Desc);
    // Swaps the sampler behind a live slot, each frame copy at its next BeginFrame, and retires the old one.
    RUNTIME_API void        HeapRewriteSampler(FTextureHeapH Heap, uint32 Slot, const FSamplerDesc& Desc);
    RUNTIME_API void        HeapSetFallbackTexture(FTextureHeapH Heap, FTextureH Texture);
    RUNTIME_API void        HeapUnbindTexture(FTextureHeapH Heap, uint32 Slot);
    RUNTIME_API void        HeapFreeTexture(FTextureHeapH Heap, uint32 Slot);
    RUNTIME_API void        HeapFreeRWTexture(FTextureHeapH Heap, uint32 Slot);
    RUNTIME_API void        HeapFreeSampler(FTextureHeapH Heap, uint32 Slot);

    struct FHeapTextureInfo
    {
        uint32       Slot;
        FTextureDesc Desc;
    };
    RUNTIME_API void        GetTextureHeapTextures(FTextureHeapH Heap, TVector<FHeapTextureInfo>& OutTextures);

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
    // Copies sharing a source and destination buffer collapse into one command, so keep those entries adjacent.
    RUNTIME_API void        CmdMemcpyBatch(FCmdListH CL, TSpan<const FBufferCopy> Copies);
    RUNTIME_API void        CmdMemset(FCmdListH CL, FGPURange Dest, uint32 Value);
    RUNTIME_API void        CmdMemzero(FCmdListH CL, FGPURange Dest);
    RUNTIME_API void        CmdWriteMemory(FCmdListH CL, FGPURange Dest, const void* Data);

    RUNTIME_API void        CmdCopyTexture(FCmdListH CL, FTextureH Source, const FTextureSlice& SourceSlice, FTextureH Dest, const FTextureSlice& DestSlice);
    RUNTIME_API void        CmdCopyMemoryToTexture(FCmdListH CL, FGPURange Source, uint32 RowLength, FTextureH Dest, const FTextureSlice& Slice = {});
    RUNTIME_API void        CmdCopyTextureToMemory(FCmdListH CL, FTextureH Source, const FTextureSlice& Slice, FGPURange Dest, uint32 RowLength = 0);

    // Unsynchronized host write, so the GPU must not be able to read Dest. False means nothing was written.
    RUNTIME_API bool        HostCopyToTextureUnsynchronized(FTextureH Dest, const FTextureSlice& Slice, const void* Data, uint32 RowLength = 0);
    RUNTIME_API void        CmdBlitTexture(FCmdListH CL, FTextureH Source, const FTextureSlice& SourceSlice, FTextureH Dest, const FTextureSlice& DestSlice, EFilter Filter = EFilter::Linear);
    RUNTIME_API void        CmdResolveTexture(FCmdListH CL, FTextureH Source, FTextureH Dest);
    RUNTIME_API void        CmdClearTexture(FCmdListH CL, FTextureH Texture, const float Value[4]);
    RUNTIME_API void        CmdClearTextureUInt(FCmdListH CL, FTextureH Texture, const uint32 Value[4]);

    RUNTIME_API void        CmdBarrier(FCmdListH CL, EStageFlags Before, EAccessFlags BeforeAccess,
                                       EStageFlags After, EAccessFlags AfterAccess);

    // A pair recorded on the giving and receiving queues, which a family reading another family's image writes needs.
    RUNTIME_API void        CmdReleaseTexture(FCmdListH CL, FTextureH Texture, EQueueType ToQueue);
    RUNTIME_API void        CmdAcquireTexture(FCmdListH CL, FTextureH Texture, EQueueType FromQueue);

    RUNTIME_API EQueueType  GetCommandListQueue(FCmdListH CL);

    inline void CmdBarrier(FCmdListH CL, EStageFlags Before, EStageFlags After)
    {
        CmdBarrier(CL, Before, EAccessFlags::Any, After, EAccessFlags::Any);
    }

    namespace Barriers
    {
        // MeshShader belongs in the source mask, since a mesh shader that reads the draw list also writes.
        inline void RasterToRead(FCmdListH CL)
        {
            // Pixel and vertex stages too, or their storage writes lose the ShaderWrite bit to the stage clamp.
            CmdBarrier(CL,
                EStageFlags::RasterColorOut | EStageFlags::FragmentTests |
                EStageFlags::MeshShader | EStageFlags::PixelShader | EStageFlags::VertexShader,
                EAccessFlags::ColorWrite | EAccessFlags::DepthStencilWrite | EAccessFlags::ShaderWrite,
                EStageFlags::PixelShader | EStageFlags::VertexShader | EStageFlags::Compute |
                EStageFlags::MeshShader |
                EStageFlags::IndirectArguments |
                EStageFlags::RasterColorOut | EStageFlags::FragmentTests |
                EStageFlags::Transfer,
                EAccessFlags::ShaderRead | EAccessFlags::ShaderWrite | EAccessFlags::IndirectRead |
                EAccessFlags::ColorRead | EAccessFlags::ColorWrite |
                EAccessFlags::DepthStencilRead | EAccessFlags::DepthStencilWrite |
                EAccessFlags::TransferRead | EAccessFlags::TransferWrite);
        }

        inline void RasterToRaster(FCmdListH CL)
        {
            CmdBarrier(CL,
                EStageFlags::RasterColorOut | EStageFlags::FragmentTests,
                EAccessFlags::ColorWrite | EAccessFlags::DepthStencilWrite,
                EStageFlags::RasterColorOut | EStageFlags::FragmentTests,
                EAccessFlags::ColorRead | EAccessFlags::ColorWrite |
                EAccessFlags::DepthStencilRead | EAccessFlags::DepthStencilWrite);
        }

        inline void TransferToTransfer(FCmdListH CL)
        {
            CmdBarrier(CL, EStageFlags::Transfer, EAccessFlags::TransferWrite,
                           EStageFlags::Transfer, EAccessFlags::TransferRead | EAccessFlags::TransferWrite);
        }

        // Snapshots a scene target into a scratch copy, which only raster, shader and transfer writes reach.
        inline void SceneToTransfer(FCmdListH CL)
        {
            CmdBarrier(CL,
                EStageFlags::RasterColorOut | EStageFlags::PixelShader | EStageFlags::FragmentTests |
                EStageFlags::Compute | EStageFlags::Transfer,
                EAccessFlags::ColorWrite | EAccessFlags::ShaderWrite | EAccessFlags::DepthStencilWrite | EAccessFlags::TransferWrite,
                EStageFlags::Transfer, EAccessFlags::TransferRead | EAccessFlags::TransferWrite);
        }

        // Pairs with SceneToTransfer where the copy is only ever sampled, never fetched indirectly.
        inline void TransferToShaders(FCmdListH CL)
        {
            CmdBarrier(CL, EStageFlags::Transfer, EAccessFlags::TransferWrite,
                EStageFlags::PixelShader | EStageFlags::Compute, EAccessFlags::ShaderRead);
        }

        // Uploads and clears feeding the cull dispatches and geometry front end, only where every reader is in the destination.
        inline void TransferToCompute(FCmdListH CL)
        {
            // ShaderWrite in the destination because cleared counters are then bumped by atomics.
            CmdBarrier(CL, EStageFlags::Transfer, EAccessFlags::TransferWrite,
                EStageFlags::Compute | EStageFlags::MeshShader | EStageFlags::VertexShader | EStageFlags::PixelShader |
                EStageFlags::IndirectArguments,
                EAccessFlags::ShaderRead | EAccessFlags::ShaderWrite | EAccessFlags::IndirectRead);
        }

        // A cull dispatch whose output feeds later dispatches, the task and mesh stages, and indirect fetch.
        inline void ComputeToGeometry(FCmdListH CL)
        {
            CmdBarrier(CL, EStageFlags::Compute, EAccessFlags::ShaderWrite,
                EStageFlags::Compute | EStageFlags::MeshShader | EStageFlags::VertexShader | EStageFlags::PixelShader |
                EStageFlags::IndirectArguments,
                EAccessFlags::ShaderRead | EAccessFlags::ShaderWrite | EAccessFlags::IndirectRead);
        }

        inline void ComputeToCompute(FCmdListH CL)
        {
            CmdBarrier(CL, EStageFlags::Compute, EAccessFlags::ShaderWrite,
                           EStageFlags::Compute, EAccessFlags::ShaderRead | EAccessFlags::ShaderWrite);
        }

        // A dispatch that writes nothing but indirect arguments.
        inline void ComputeToIndirect(FCmdListH CL)
        {
            CmdBarrier(CL, EStageFlags::Compute, EAccessFlags::ShaderWrite,
                           EStageFlags::IndirectArguments, EAccessFlags::IndirectRead);
        }
    }

    RUNTIME_API void        CmdBeginRenderPass(FCmdListH CL, const FRenderPassDesc& Desc);
    RUNTIME_API void        CmdEndRenderPass(FCmdListH CL);

    RUNTIME_API void        CmdSetTextureHeap(FCmdListH CL, FTextureHeapH Heap);

    RUNTIME_API void        CmdSetDepthStencil(FCmdListH CL, const FDepthStencilDesc& State);
    RUNTIME_API void        CmdSetFrontFace(FCmdListH CL, EFrontFace Front);
    RUNTIME_API void        CmdSetCullMode(FCmdListH CL, ECullMode Mode);
    RUNTIME_API void        CmdSetLineWidth(FCmdListH CL, float Width);

    RUNTIME_API void        CmdSetPipeline(FCmdListH CL, FPipelineH Pipeline);

    RUNTIME_API void        CmdSetScissor(FCmdListH CL, const FRect& Rect);
    RUNTIME_API void        CmdSetViewport(FCmdListH CL, const FRect& Rect);
    // Viewport i and scissor i both cover Rects[i], for draws that pick a viewport per primitive.
    RUNTIME_API void        CmdSetViewportArray(FCmdListH CL, TSpan<const FRect> Rects);

    
    // Held in push constants rather than chased through memory. Re-issue whenever the view changes.
    struct FSceneBindings
    {
        GPUPtr Root      = 0;
        GPUPtr SceneData = 0;
        GPUPtr Instances = 0;
        GPUPtr Lights    = 0;
    };
    RUNTIME_API void        CmdSetSceneRoot(FCmdListH CL, const FSceneBindings& Bindings);
    RUNTIME_API void        CmdDispatch(FCmdListH CL, GPUPtr DrawArgs, uint32 GroupX, uint32 GroupY, uint32 GroupZ);

    RUNTIME_API void        CmdDraw(FCmdListH CL, GPUPtr DrawArgs, uint32 VertexCount, uint32 InstanceCount, uint32 FirstVertex, uint32 FirstInstance);
    RUNTIME_API void        CmdDrawIndexed(FCmdListH CL, FGPURange Indices, GPUPtr DrawArgs, uint32 IndexCount, uint32 InstanceCount, uint32 FirstIndex, int32 VertexOffset, uint32 FirstInstance, EIndexType IndexType = EIndexType::Uint32);
    RUNTIME_API void        CmdDrawIndexedIndirect(FCmdListH CL, FGPURange Indices, GPUPtr Args, FGPURange Arguments, uint32 DrawCount, uint32 Stride, EIndexType IndexType = EIndexType::Uint32);
    
    RUNTIME_API void        CmdDrawIndirect(FCmdListH CL, GPUPtr Args, FGPURange Arguments, uint32 DrawCount, uint32 Stride);
    RUNTIME_API void        CmdDrawIndirectCount(FCmdListH CL, GPUPtr Args, FGPURange Arguments, FGPURange CountRange, uint32 MaxDrawCount, uint32 Stride);
    RUNTIME_API void        CmdDispatchIndirect(FCmdListH CL, GPUPtr Args, FGPURange Arguments);

    RUNTIME_API void        CmdDrawMeshTasks(FCmdListH CL, GPUPtr DrawArgs, uint32 GroupCountX, uint32 GroupCountY, uint32 GroupCountZ);
    RUNTIME_API void        CmdDrawMeshTasksIndirect(FCmdListH CL, GPUPtr DrawArgs, FGPURange Arguments, uint32 DrawCount, uint32 Stride);
    RUNTIME_API void        CmdDrawMeshTasksIndirectCount(FCmdListH CL, GPUPtr DrawArgs, FGPURange Arguments, FGPURange CountRange, uint32 MaxDrawCount, uint32 Stride);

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
