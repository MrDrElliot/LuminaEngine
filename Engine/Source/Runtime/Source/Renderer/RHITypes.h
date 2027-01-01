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

namespace Lumina::RHI
{
    constexpr auto   kDefaultAlign    = 16;
    constexpr auto   kFramesInFlight  = 2;
    constexpr uint32 kInvalidHeapSlot = Constants::kIndexNoneU32;
    constexpr auto   kMaxInlineWrite  = 65536u;

    // Pointers every draw and dispatch of a list can read, next to the one passed with each call.
    constexpr uint32 kNumSharedRoots  = 4;

    struct FTexture;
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
    using FSemaphoreH       = THandle<FSemaphore>;
    using FCmdListH         = THandle<FCommandList>;
    using FSwapchainH       = THandle<FSwapchain>;
    using FSurfaceH         = THandle<FSurface>;
    using FQueryPoolH       = THandle<FQueryPool>;
    using FQueueH           = THandle<FQueue>;

    enum class EMemoryType : uint8
    {
        CPUWrite,
        CPURead,
        GPUOnly,

        Default = CPUWrite
    };
    constexpr uint32 kNumMemoryTypes = 3;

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

        Raster            = RasterColorOut | FragmentTests,
        AnyShader         = Compute | PixelShader | VertexShader | MeshShader,
    };

    ENUM_CLASS_FLAGS(EStageFlags);

    // Clockwise triangles face the camera, everywhere.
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
        ReadWrite = Read | Write,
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

        // Other textures may be created in this one's memory, so it never gets memory the driver ties to one image.
        SharedMemory        = BIT(8),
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

    // Named by how the shader's color relates to its alpha.
    namespace Blends
    {
        inline constexpr FBlendDesc Alpha
        {
            .bBlendEnable   = true,
            .SrcColorFactor = EFactor::SrcAlpha,
            .DstColorFactor = EFactor::OneMinusSrcAlpha,
            .DstAlphaFactor = EFactor::OneMinusSrcAlpha,
        };

        inline constexpr FBlendDesc Premultiplied
        {
            .bBlendEnable   = true,
            .DstColorFactor = EFactor::OneMinusSrcAlpha,
            .DstAlphaFactor = EFactor::OneMinusSrcAlpha,
        };

        inline constexpr FBlendDesc Additive
        {
            .bBlendEnable   = true,
            .DstColorFactor = EFactor::One,
            .DstAlphaFactor = EFactor::One,
        };

        inline constexpr FBlendDesc AlphaAdditive
        {
            .bBlendEnable   = true,
            .SrcColorFactor = EFactor::SrcAlpha,
            .DstColorFactor = EFactor::One,
            .DstAlphaFactor = EFactor::One,
        };
    }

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
        float               Clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    };

    constexpr uint32 kMaxColorAttachments = 8;

    struct FRenderPassDesc
    {
        // Used up to the first one without a texture.
        FRenderAttachment   Color[kMaxColorAttachments];
        FRenderAttachment   Depth;
        FRenderAttachment   Stencil;
        // Zero covers the whole of the first attachment.
        FUIntVector2        RenderArea = { 0u, 0u };
    };

    template<typename T>
    constexpr bool IsValid(THandle<T> Handle)
    {
        return Handle.Handle != 0;
    }
}
