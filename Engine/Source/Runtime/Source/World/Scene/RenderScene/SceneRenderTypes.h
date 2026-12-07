#pragma once

#include "Core/Math/Math.h"
#include "Core/Math/Half.h"

#include "Containers/StaticArray.h"
#include "Containers/Vector.h"
#include "Core/LuminaMacros.h"
#include "Core/Math/Color.h"
#include "Core/Threading/Thread.h"
#include "Platform/GenericPlatform.h"
#include "Renderer/MeshData.h"
#include "Renderer/GPUSpan.h"
#include "Renderer/RenderLayers.h"
#include "Renderer/MaterialTypes.h"
#include "Renderer/PrimitiveDrawInterface.h"
#include "Renderer/RenderResource.h"
#include "Renderer/RendererUtils.h"
#include "Renderer/ViewVolume.h"
#include "Renderer/RHI.h"
#include "Renderer/RHICore.h"
#include "World/Scene/RenderScene/EnvironmentRenderTypes.h"
#include "Shared/SharedConstants.h"
#include "Lumina.h"

#define SCENE_MAX_BOUNDS UINT64_MAX

#define VERIFY_SSBO_ALIGNMENT(Type) \
static_assert(sizeof(Type) % 16 == 0, #Type " must be 16-byte aligned")

// Screen pixels per light tile edge, fine enough that a tile's mask holds the lights its pixels can actually reach.
constexpr int LightTilePixels = 64;

constexpr int GShadowAtlasResolution    = 4096;

constexpr int GMaxCullViews             = MAX_CULL_VIEWS;

namespace Lumina
{
    // Light tiles per axis for a view, the tile widened until the grid fits LIGHT_MAX_TILES, and the depth bins it slices.
    inline FUIntVector4 ComputeLightGrid(FUIntVector2 ScreenSize)
    {
        const uint32 Width  = Math::Max(ScreenSize.x, 1u);
        const uint32 Height = Math::Max(ScreenSize.y, 1u);
        constexpr uint32 TileStep = 16;
        for (uint32 Tile = LightTilePixels; ; Tile += TileStep)
        {
            const uint32 X = RenderUtils::GetGroupCount(Width, Tile);
            const uint32 Y = RenderUtils::GetGroupCount(Height, Tile);
            if (X * Y <= LIGHT_MAX_TILES)
            {
                return FUIntVector4(X, Y, LIGHT_ZBIN_COUNT, 0);
            }
        }
    }

    class CMaterialInterface;
    struct FSourceVertex;
    class CMaterial;
    class CStaticMesh;
}

namespace Lumina
{

    template<typename T>
    using TRenderVector = TInlineVector<T, 100>;

    constexpr uint32 INVALID_MESH_RESOLVE_HANDLE = Constants::kIndexNoneU32;

    constexpr uint32 MESH_RESOLVE_STATE_STALE   = Constants::kIndexNoneU32;  // never resolved, or invalidated since
    constexpr uint32 MESH_RESOLVE_STATE_NO_MESH = 0u;   // settled with nothing to resolve

    constexpr uint32 MAX_MESHLETS_PER_SURFACE_LOD = (1u << MESHLET_DRAW_INDEX_BITS);

    // FGPUInstance::SurfaceDescIndex when the instance's LOD is fixed and no view may re-select it.
    constexpr uint32 kNoSurfaceDescIndex = NO_SURFACE_DESC_INDEX;

    // RetainedSlot of a CPU-fed skinned instance, out of range so it reads as not visible last frame and the late phase draws it.
    constexpr uint32 kNoRetainedSlot = Constants::kIndexNoneU32;

    // Mutually-exclusive debug viz; values must match DEBUG_MODE_* in Common.slang.
    enum class ERenderSceneDebugFlags : uint8
    {
        None                = 0,
        Unlit               = 1,
        Meshlets            = 2,
        WorldNormal         = 3,
        ShadingNormal       = 4,
        BaseColor           = 5,
        Roughness           = 6,
        Metallic            = 7,
        AmbientOcclusion    = 8,
        Emissive            = 9,
        UV                  = 10,
        LightComplexity     = 11,
        ClusterGrid         = 12,
        ShadowLevels        = 13,
        SunFarShadow        = 14,
        GTAO                = 15,
        MaterialID          = 16,
        TriangleID          = 17,
        OITAccumColor       = 18,
        OITTransmittance    = 20,
        OITLayerCount       = 21,
        ProbeInfluence      = 22,
        ProbeRadiance       = 23,
        Specular            = 24,
        ShadingModel        = 25,
        Clearcoat           = 26,
        ClearcoatRoughness  = 27,
        SelfShadow          = 28,
        WireframeOverlay    = 29,
        Velocity            = 30,
        QuadEfficiency      = 31,
        ScreenSpaceGI       = 32,
        ShadowRaster        = 33,
        BentNormal          = 34,
        DistanceFieldAO     = 35,
        WorldDistanceField  = 36,
        Num                 = 37,
    };

    constexpr FStringView RenderFlagsAsString(ERenderSceneDebugFlags Flags)
    {
        switch (Flags)
        {
            case ERenderSceneDebugFlags::None:              return "Lit";
            case ERenderSceneDebugFlags::Unlit:             return "Unlit";
            case ERenderSceneDebugFlags::Meshlets:          return "Meshlets";
            case ERenderSceneDebugFlags::WorldNormal:       return "World Normal";
            case ERenderSceneDebugFlags::ShadingNormal:     return "Shading Normal";
            case ERenderSceneDebugFlags::BaseColor:         return "Base Color";
            case ERenderSceneDebugFlags::Roughness:         return "Roughness";
            case ERenderSceneDebugFlags::Metallic:          return "Metallic";
            case ERenderSceneDebugFlags::AmbientOcclusion:  return "Ambient Occlusion";
            case ERenderSceneDebugFlags::Emissive:          return "Emissive";
            case ERenderSceneDebugFlags::UV:                return "UV";
            case ERenderSceneDebugFlags::LightComplexity:   return "Light Complexity";
            case ERenderSceneDebugFlags::ClusterGrid:       return "Light Clusters";
            case ERenderSceneDebugFlags::ShadowLevels:      return "Shadow Levels";
            case ERenderSceneDebugFlags::SunFarShadow:      return "Sun Far Shadow";
            case ERenderSceneDebugFlags::GTAO:              return "GTAO";
            case ERenderSceneDebugFlags::MaterialID:        return "Material ID";
            case ERenderSceneDebugFlags::TriangleID:        return "Triangle ID";
            case ERenderSceneDebugFlags::OITAccumColor:     return "OIT Accum Color";
            case ERenderSceneDebugFlags::OITTransmittance:  return "OIT Transmittance";
            case ERenderSceneDebugFlags::OITLayerCount:     return "OIT Layer Count";
            case ERenderSceneDebugFlags::ProbeInfluence:    return "Reflection Probe Influence";
            case ERenderSceneDebugFlags::ProbeRadiance:     return "Reflection Probe Radiance";
            case ERenderSceneDebugFlags::Specular:          return "Specular";
            case ERenderSceneDebugFlags::ShadingModel:      return "Shading Model";
            case ERenderSceneDebugFlags::Clearcoat:         return "Clearcoat";
            case ERenderSceneDebugFlags::ClearcoatRoughness:return "Clearcoat Roughness";
            case ERenderSceneDebugFlags::SelfShadow:        return "Self Shadow";
            case ERenderSceneDebugFlags::WireframeOverlay:  return "Wireframe Overlay";
            case ERenderSceneDebugFlags::Velocity:          return "Velocity";
            case ERenderSceneDebugFlags::QuadEfficiency:    return "Quad Efficiency";
            case ERenderSceneDebugFlags::ScreenSpaceGI:     return "Screen Space GI";
            case ERenderSceneDebugFlags::ShadowRaster:      return "Shadow Raster";
            case ERenderSceneDebugFlags::BentNormal:        return "Bent Normal";
            case ERenderSceneDebugFlags::DistanceFieldAO:   return "Distance Field AO";
            case ERenderSceneDebugFlags::WorldDistanceField: return "World Distance Field";
            default:                                        return "Lit";
        }
    }

    enum class ELightType : uint8
    {
        Directional,
        Point,
        Spot,

        Num,
    };
    
    enum class EGPUSceneSettingFlags : uint16
    {
        None    = 0,
        Unlit   = BIT(0),
        Lit     = BIT(1),
    };
    
    ENUM_CLASS_FLAGS(EGPUSceneSettingFlags);
    
    enum class EInstanceFlags : uint32
    {
        None                    = 0,
        Billboard               = BIT(0),
        Skinned                 = BIT(1),
        CastShadow              = BIT(2),
        ReceiveShadow           = BIT(3),
        TwoSided                = BIT(4),  // Skip backface cone cull.
        IgnoreOcclusionCulling  = BIT(5),
        Translucent             = BIT(6),
        Masked                  = BIT(7),

        Active                  = BIT(8),   // 0 = free slot; the cull skips it without reading its payload
        HasGeometry             = BIT(9),   // the mesh's meshlet header is resident

        ShadowOnly              = BIT(10),  // survives shadow views only; every camera view rejects it
        NoDecals                = BIT(11),  // decals pass over it, for things that move through them
        NoContactShadows        = BIT(12),  // thin geometry whose screen-space contact march only returns noise
        Impostor                = BIT(13),  // the mesh has a baked impostor, which every surface of the instance swaps to at once
        HasDistanceField        = BIT(14),  // the mesh carries a distance field, which the world distance field merges
        Foliage                 = BIT(15),  // scattered grass and painted foliage, which rain splashes pass through
    };

    ENUM_CLASS_FLAGS(EInstanceFlags);
    
    // Render space is world space minus Value, which keeps what the GPU works with near zero however far the camera is.
    struct FRenderOrigin
    {
        // Whole cells, so taking it from a float world position loses nothing.
        static constexpr float kCell = 1024.0f;

        FVector3 Value = FVector3(0.0f);

        FVector3 ToRender(const FVector3& World) const { return World - Value; }
        FVector3 ToWorld(const FVector3& Render) const { return Render + Value; }

        FMatrix4 ToRender(FMatrix4 LocalToWorld) const
        {
            LocalToWorld[3] -= FVector4(Value, 0.0f);
            return LocalToWorld;
        }

        // An affine pair, whose inverse keeps its linear part and only needs its translation taken again.
        void ToRender(FMatrix4& LocalToWorld, FMatrix4& WorldToLocal) const
        {
            LocalToWorld[3] -= FVector4(Value, 0.0f);
            WorldToLocal[3]  = FVector4(-(FMatrix3(WorldToLocal) * FVector3(LocalToWorld[3])), 1.0f);
        }

        // A world-space view matrix for code outside the renderer, from the render-space one.
        FMatrix4 ViewToWorld(const FMatrix4& RenderViewMatrix) const { return RenderViewMatrix * Math::Translate(FMatrix4(1.0f), -Value); }
        FMatrix4 InverseViewToWorld(const FMatrix4& RenderInverseView) const { return Math::Translate(FMatrix4(1.0f), Value) * RenderInverseView; }

        FViewVolume ToRender(FViewVolume View) const
        {
            View.SetViewPosition(View.GetViewPosition() - Value);
            return View;
        }

        // Moves only once the camera is well past the middle of the next cell, and never in height, which a float resolves anywhere worth flying.
        bool Follow(const FVector3& Camera)
        {
            bool bMoved = false;
            for (int32 Axis = 0; Axis < 3; Axis += 2)
            {
                if (Math::Abs(Camera[Axis] - Value[Axis]) > kCell * 1.5f)
                {
                    Value[Axis] = std::round(Camera[Axis] / kCell) * kCell;
                    bMoved = true;
                }
            }
            return bMoved;
        }
    };

    struct FCameraData
    {
        FVector4 Location          = {};
        FVector4 Up                = {};
        FVector4 Right             = {};
        FVector4 Forward           = {};
        FMatrix4 View              = {};
        FMatrix4 InverseView       = {};
        FMatrix4 Projection        = {};
        FMatrix4 InverseProjection = {};
        // Last frame's jittered view-projection, so reprojection lands on the pixel the history actually holds.
        FMatrix4 PrevViewProjection = {};
    };

    constexpr uint32 LIGHT_TYPE_MASK      = 0x0000FFFF; // lower 16 bits
    constexpr uint32 LIGHT_SHADOW_MASK    = 0xFFFF0000; // upper 16 bits
    constexpr int    LIGHT_SHADOW_SHIFT   = 16;

    // Mirrors ELightFlags in Common.slang.
    enum class ELightFlags : uint32
    {
        None        = 0,
        Directional = BIT(0),
        Point       = BIT(1),
        Spot        = BIT(2),
        CastShadow  = BIT(3),
        Volumetric  = BIT(4),
        // Screen-space contact trace on top of this light's shadow map; local lights only, reach at LIGHT_CONTACT_LENGTH_SHIFT.
        ContactShadow = BIT(5),
        // Masked by a light-function material whose atlas tile sits at LIGHT_FUNCTION_SLOT_SHIFT.
        LightFunction = BIT(6),
        // A one-sided rectangle. Angles holds its half width and height, and VolumetricScatteringRadius its packed right axis.
        Area        = BIT(7),
        // Bits 8-31 are not free, see LIGHT_FUNCTION_SLOT_SHIFT, LIGHT_CONTACT_LENGTH_SHIFT and kLightMinRoughnessShift.
    };

    ENUM_CLASS_FLAGS(ELightFlags);

    // Quantized minimum roughness rides the top byte of FLight::Flags, which keeps FLight one cache line.
    constexpr uint32 kLightMinRoughnessShift = 24;

    inline ELightFlags PackLightMinRoughness(ELightFlags Flags, float MinRoughness)
    {
        const uint32 Quantized = (uint32)(Math::Clamp(MinRoughness, 0.0f, 1.0f) * 255.0f + 0.5f);
        return (ELightFlags)((uint32)Flags | (Quantized << kLightMinRoughnessShift));
    }

    // Whole centimeters keep the reach in one byte of FLight::Flags, up to 2.55 m.
    inline ELightFlags PackLightContactShadow(ELightFlags Flags, bool bContactShadows, float LengthMeters)
    {
        if (!bContactShadows)
        {
            return Flags;
        }
        const uint32 Centimeters = (uint32)Math::Clamp(LengthMeters * 100.0f + 0.5f, 1.0f, (float)LIGHT_CONTACT_LENGTH_MASK);
        return (ELightFlags)((uint32)(Flags | ELightFlags::ContactShadow) | (Centimeters << LIGHT_CONTACT_LENGTH_SHIFT));
    }

    // Frees its texture when it goes out of scope, unless it is a borrow of an image owned elsewhere.
    struct FSceneImage
    {
        RHI::FTextureH      Texture;
        uint32              SampledSlot = RHI::kInvalidHeapSlot;
        TVector<uint32>     MipUAVSlots;
        RHI::FTextureDesc   Desc;

        bool                bOwned = false;

        FSceneImage() = default;
        ~FSceneImage() { Release(); }

        FSceneImage(const FSceneImage&) = delete;
        FSceneImage& operator=(const FSceneImage&) = delete;

        FSceneImage(FSceneImage&& Other) noexcept
        {
            *this = Move(Other);
        }

        FSceneImage& operator=(FSceneImage&& Other) noexcept
        {
            if (this != &Other)
            {
                Release();
                Texture     = Other.Texture;
                SampledSlot = Other.SampledSlot;
                MipUAVSlots = Move(Other.MipUAVSlots);
                Desc        = Other.Desc;
                bOwned      = Other.bOwned;
                Other.Forget();
            }
            return *this;
        }

        // The same texture and slots, which the owner alone frees.
        NODISCARD FSceneImage Borrow() const
        {
            FSceneImage Copy;
            Copy.Texture     = Texture;
            Copy.SampledSlot = SampledSlot;
            Copy.MipUAVSlots = MipUAVSlots;
            Copy.Desc        = Desc;
            return Copy;
        }

        // Hands an owned texture and its heap slots to the RHI's retirement queue, and empties the image either way.
        void Release()
        {
            if (bOwned && IsValid())
            {
                RHI::RetireSampledSlot(SampledSlot);
                for (uint32 Slot : MipUAVSlots)
                {
                    RHI::RetireStorageSlot(Slot);
                }
                RHI::Retire(Texture);
            }
            Forget();
        }

        bool IsValid() const { return RHI::IsValid(Texture); }
        explicit operator bool() const { return IsValid(); }

        int32  GetResourceID() const { return SampledSlot == RHI::kInvalidHeapSlot ? -1 : (int32)SampledSlot; }
        int32  GetMipUAVIndex(uint32 Mip) const { return Mip < (uint32)MipUAVSlots.Num() ? (int32)MipUAVSlots[Mip] : -1; }
        FUIntVector2 GetExtent() const { return FUIntVector2(Desc.Dimension.x, Desc.Dimension.y); }
        uint32 GetSizeX() const { return Desc.Dimension.x; }
        uint32 GetSizeY() const { return Desc.Dimension.y; }
        uint32 GetNumMips() const { return Desc.MipCount; }

    private:
        void Forget()
        {
            Texture     = {};
            SampledSlot = RHI::kInvalidHeapSlot;
            MipUAVSlots.Reset();
            Desc        = {};
            bOwned      = false;
        }
    };

    inline FSceneImage CreateSceneImage(const RHI::FTextureDesc& Desc, bool bSampled = true, bool bMipUAVs = false)
    {
        FSceneImage Out;
        Out.Desc    = Desc;
        Out.Texture = RHI::CreateTexture(Desc);
        Out.bOwned  = true;
        if (bSampled)
        {
            Out.SampledSlot = RHI::HeapWriteTexture(RHI::GetGlobalHeap(), Out.Texture);
        }
        if (bMipUAVs)
        {
            Out.MipUAVSlots.SetNum(Desc.MipCount);
            for (uint32 Mip = 0; Mip < Desc.MipCount; ++Mip)
            {
                Out.MipUAVSlots[Mip] = RHI::HeapWriteRWTexture(RHI::GetGlobalHeap(), Out.Texture, Mip);
            }
        }
        return Out;
    }

    // Reached only by device address, so without a name a GPU fault in one is an unattributed number.
    inline RHI::FGPUAllocation CreateSceneBuffer(uint64 Size, const char* DebugName = nullptr)
    {
        const RHI::FGPUAllocation Allocation = RHI::Malloc(Size, RHI::kDefaultAlign, RHI::EMemoryType::GPUOnly);
        if (Allocation.Gpu != 0 && DebugName != nullptr)
        {
            RHI::SetDebugName(Allocation.Gpu, DebugName);
        }
        return Allocation;
    }

    struct FShadowAtlasConfig
    {
        uint32 AtlasResolution    = GShadowAtlasResolution;    // The atlas is square.
        uint32 MaxTileResolution  = 1024;                      // Largest tile a single shadow can claim. Must be pow2.
        uint32 MinTileResolution  = 128;                       // Smallest leaf the quad-tree will subdivide to. Must be pow2.
    };

    struct FShadowTile
    {
        FVector2 UVOffset;     // Normalized origin (0-1 range) of this tile in the atlas.
        FVector2 UVScale;      // Normalized size, square so UVScale.x == UVScale.y.
    };

    // Quad-tree shadow atlas allocator. Tiles sized by projected radius; reset per-frame via FreeTiles().
    class FShadowAtlas
    {
    public:

        FShadowAtlas(const FShadowAtlasConfig& InConfig)
            : Config(InConfig)
        {
            MinLevel = Log2Floor(Config.MinTileResolution);
            MaxLevel = Log2Floor(Config.MaxTileResolution);
            NumLevels = (MaxLevel - MinLevel) + 1;
            FreeLists.SetNum(NumLevels);

            FreeTiles();
        }

        FShadowAtlas(const FShadowAtlas&) = delete;
        FShadowAtlas& operator=(const FShadowAtlas&) = delete;

        // Created on the first frame a spot or point light casts, so a scene lit only by the sun never holds it.
        void InitImage()
        {
            if (ShadowAtlas.IsValid())
            {
                return;
            }

            RHI::FTextureDesc Desc;
            Desc.Type      = RHI::ETextureType::Tex2D;
            Desc.Dimension = FUIntVector3(Config.AtlasResolution, Config.AtlasResolution, 1);
            Desc.Format    = EFormat::D32;
            Desc.Usage     = RHI::EImageUsageFlags::DepthAttachment | RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::TransferDst;

            ShadowAtlas = CreateSceneImage(Desc);
            RHI::SetDebugName(ShadowAtlas.Texture, "Scene.ShadowAtlas");
        }

        // Quantizes up to next pow2 and clamps to [Min,Max]. Returns Constants::kIndexNone if full.
        int32 AllocateTile(uint32 DesiredPixels)
        {
            FScopeLock Lock(AllocMutex);

            const uint32 ClampedSize = Math::Clamp(RoundUpPow2(DesiredPixels), Config.MinTileResolution, Config.MaxTileResolution);
            const uint32 StartLevel  = Log2Floor(ClampedSize) - MinLevel;

            for (uint32 Level = StartLevel; Level < NumLevels; ++Level)
            {
                if (!FreeLists[Level].IsEmpty())
                {
                    FTileRect Rect = FreeLists[Level].Last();
                    FreeLists[Level].Pop();

                    // Split down to StartLevel; return last quadrant, push siblings back.
                    while (Level > StartLevel)
                    {
                        const uint32 Half = Rect.Size / 2;
                        const uint32 ChildLevel = Level - 1;
                        FreeLists[ChildLevel].Emplace(Rect.X + Half, Rect.Y,        Half);
                        FreeLists[ChildLevel].Emplace(Rect.X,        Rect.Y + Half, Half);
                        FreeLists[ChildLevel].Emplace(Rect.X + Half, Rect.Y + Half, Half);
                        Rect = { Rect.X, Rect.Y, Half };
                        --Level;
                    }

                    const int32 Handle = Tiles.Num();
                    const float InvAtlas = 1.0f / (float)Config.AtlasResolution;
                    FShadowTile Tile;
                    Tile.UVOffset = FVector2(Rect.X * InvAtlas, Rect.Y * InvAtlas);
                    Tile.UVScale  = FVector2(Rect.Size * InvAtlas);
                    Tiles.Add(Tile);
                    AllocatedRects.Add(Rect);
                    return Handle;
                }
            }
            return Constants::kIndexNone;
        }

        // Returns a previously allocated tile's space to its level's free list. No coalescing, the atlas resets fully next frame via FreeTiles().
        void Free(int32 TileHandle)
        {
            FScopeLock Lock(AllocMutex);

            if (!AllocatedRects.IsValidIndex(TileHandle))
            {
                return;
            }

            const FTileRect& Rect = AllocatedRects[TileHandle];
            const uint32 Level = Log2Floor(Rect.Size) - MinLevel;
            FreeLists[Level].Add(Rect);
        }

        // Reseeds top-level free list with a grid of MaxTileResolution roots.
        void FreeTiles()
        {
            Tiles.Reset();
            AllocatedRects.Reset();
            for (TVector<FTileRect>& Q : FreeLists)
            {
                Q.Reset();   // keeps capacity so the free lists do not reallocate every frame
            }

            const uint32 RootSize = Config.MaxTileResolution;
            for (uint32 Y = 0; Y < Config.AtlasResolution; Y += RootSize)
            {
                for (uint32 X = 0; X < Config.AtlasResolution; X += RootSize)
                {
                    FreeLists[NumLevels - 1].Emplace(X, Y, RootSize);
                }
            }
        }

        const FShadowTile& GetTile(int32 TileIndex) const { return Tiles[TileIndex]; }
        const FSceneImage& GetImage() const { return ShadowAtlas; }

        const FShadowAtlasConfig& GetConfig() const { return Config; }
        const TVector<FShadowTile>& GetAllocatedTiles() const { return Tiles; }

    private:

        struct FTileRect
        {
            uint32 X;
            uint32 Y;
            uint32 Size;
        };

        static constexpr uint32 Log2Floor(uint32 V)
        {
            uint32 R = 0;
            while (V >>= 1) { ++R; }
            return R;
        }

        static constexpr uint32 RoundUpPow2(uint32 V)
        {
            if (V <= 1)
            {
                return 1;
            }
            --V;
            V |= V >> 1;  V |= V >> 2;  V |= V >> 4;
            V |= V >> 8;  V |= V >> 16;
            return V + 1;
        }

        FSceneImage ShadowAtlas;
        FShadowAtlasConfig Config;
        TVector<FShadowTile> Tiles;
        TVector<FTileRect> AllocatedRects;   // Parallel to Tiles, indexed by the same handle; lets Free() find a tile's rect and level.
        TVector<TVector<FTileRect>> FreeLists;   // Indexed by (log2(size) - MinLevel). Used LIFO; cleared (keeps capacity) per frame.
        FMutex AllocMutex;
        uint32 MinLevel  = 0;
        uint32 MaxLevel  = 0;
        uint32 NumLevels = 0;
    };
    
    struct FLightShadow
    {
        FVector2   AtlasUVOffset;
        FVector2   AtlasUVScale;

        int32       ShadowMapIndex;
        int32       LightIndex;
        int32       ShadowDataIndex;    // Index into FSceneLightData::Shadows[]
        int32       _Padding;           // std430 16-byte alignment.
    };

    VERIFY_SSBO_ALIGNMENT(FLightShadow);
    
    // Hot per-light data. Keeping it at 64 bytes cuts the L2 footprint of the inner loop ~10x.
    struct FLight
    {
        // Position and Radius share the first 16 bytes, so the clustered loop culls on one load.
        FVector3        Position;
        float           Radius;

        FVector3        Direction;   // from the surface toward the light, for sun and spot
        uint32          Color;

        float           Intensity;
        float           Falloff;
        FVector2        Angles;

        ELightFlags     Flags;
        int32           ShadowDataIndex;    // Constants::kIndexNone if no shadow

        float           VolumetricIntensity;
        float           VolumetricScatteringRadius;   // soft-core source radius (fraction of Radius) for spot/point fog
    };

    static_assert(sizeof(FLight) == 64, "FLight hot struct must fit a cache line");
    static_assert(std::is_trivially_copyable_v<FLight>);

    VERIFY_SSBO_ALIGNMENT(FLight);

    // Cold shadow-caster data; hot lighting loop never touches it.
    struct FLightShadowData
    {
        FMatrix4        ViewProjection[6];  // 384 B
        FLightShadow    Shadow[6];          // 192 B
    };

    static_assert(sizeof(FLightShadowData) == 576, "FLightShadowData layout must match shader");
    VERIFY_SSBO_ALIGNMENT(FLightShadowData);

    constexpr uint32 kAllCubeFaces = 0x3Fu;

    struct FShadowRequest
    {
        uint32      LightIndex;
        ELightType  Type;
        uint32      DesiredPixels;
        float       DistanceToCamera;
        FVector3    Position;
        FVector3    Direction;      // Spot only
        FVector3    Up;             // Spot only
        float       Attenuation;
        float       OuterFOVDegrees;
        // Point lights only, one bit per cube face that some view can see a receiver through.
        uint32      FaceMask = kAllCubeFaces;
    };

    // Frees any tile it already got rather than committing when the face allocation or MAX_SHADOWS slot budget fails.
    inline void AllocateShadowSlot(FShadowAtlas& ShadowAtlas, const FShadowRequest& Req, uint32 TileSize, TAtomic<uint32>& ShadowDataCount,
        TVector<FLight>& Lights, TArray<FLightShadowData, MAX_SHADOWS>& Shadows,
        TArray<TVector<FLightShadow>, (uint32)ELightType::Num>& PackedShadows)
    {
        if (Req.Type == ELightType::Point)
        {
            int32 FaceTileIndices[6] = { Constants::kIndexNone, Constants::kIndexNone, Constants::kIndexNone, Constants::kIndexNone, Constants::kIndexNone, Constants::kIndexNone };
            bool  bAllAllocated = true;
            for (uint32 Face = 0; Face < 6; ++Face)
            {
                if ((Req.FaceMask & (1u << Face)) == 0u)
                {
                    continue;
                }
                FaceTileIndices[Face] = ShadowAtlas.AllocateTile(TileSize);
                if (FaceTileIndices[Face] == Constants::kIndexNone)
                {
                    bAllAllocated = false;
                    break;
                }
            }
            const uint32 ShadowSlot = bAllAllocated ? ShadowDataCount.fetch_add(1, std::memory_order_acquire) : (uint32)MAX_SHADOWS;
            if (ShadowSlot >= (uint32)MAX_SHADOWS)
            {
                for (uint32 FreeFace = 0; FreeFace < 6; ++FreeFace)
                {
                    if (FaceTileIndices[FreeFace] != Constants::kIndexNone)
                    {
                        ShadowAtlas.Free(FaceTileIndices[FreeFace]);
                    }
                }
                return;
            }

            Lights[Req.LightIndex].ShadowDataIndex = (int32)ShadowSlot;
            FLightShadowData& ShadowData = Shadows[ShadowSlot];

            const float ShadowNear = Math::Max(Req.Attenuation * 0.01f, 0.1f);
            FViewVolume LightView(90.0f, 1.0f, ShadowNear, Req.Attenuation);

            auto SetFace = [&](uint32 Face)
            {
                switch (Face)
                {
                    case 0: LightView.SetView(Req.Position, FViewVolume::RightAxis,    FViewVolume::DownAxis);     break;
                    case 1: LightView.SetView(Req.Position, FViewVolume::LeftAxis,     FViewVolume::DownAxis);     break;
                    case 2: LightView.SetView(Req.Position, FViewVolume::UpAxis,       FViewVolume::ForwardAxis);  break;
                    case 3: LightView.SetView(Req.Position, FViewVolume::DownAxis,     FViewVolume::BackwardAxis); break;
                    case 4: LightView.SetView(Req.Position, FViewVolume::ForwardAxis,  FViewVolume::DownAxis);     break;
                    case 5: LightView.SetView(Req.Position, FViewVolume::BackwardAxis, FViewVolume::DownAxis);     break;
                }
            };

            for (uint32 Face = 0; Face < 6; ++Face)
            {
                SetFace(Face);
                ShadowData.ViewProjection[Face] = LightView.ToStandardDepthViewProjectionMatrix();

                // A face no view reaches keeps no tile, which the shaders read as unshadowed.
                FLightShadow& Shadow   = ShadowData.Shadow[Face];
                if (FaceTileIndices[Face] == Constants::kIndexNone)
                {
                    Shadow = FLightShadow{};
                    Shadow.ShadowMapIndex  = Constants::kIndexNone;
                    Shadow.LightIndex      = (int32)Req.LightIndex;
                    Shadow.ShadowDataIndex = (int32)ShadowSlot;
                    continue;
                }

                const FShadowTile& FaceTile = ShadowAtlas.GetTile(FaceTileIndices[Face]);
                Shadow.AtlasUVOffset   = FaceTile.UVOffset;
                Shadow.AtlasUVScale    = FaceTile.UVScale;
                Shadow.ShadowMapIndex  = FaceTileIndices[Face];
                Shadow.LightIndex      = (int32)Req.LightIndex;
                Shadow.ShadowDataIndex = (int32)ShadowSlot;
                Shadow._Padding        = 0;
            }

            PackedShadows[(uint32)ELightType::Point].Add(ShadowData.Shadow[0]);
        }
        else
        {
            const int32 TileIndex = ShadowAtlas.AllocateTile(TileSize);
            if (TileIndex == Constants::kIndexNone)
            {
                return;
            }

            const uint32 ShadowSlot = ShadowDataCount.fetch_add(1, std::memory_order_acquire);
            if (ShadowSlot >= (uint32)MAX_SHADOWS)
            {
                ShadowAtlas.Free(TileIndex);
                return;
            }

            Lights[Req.LightIndex].ShadowDataIndex = (int32)ShadowSlot;
            FLightShadowData& ShadowData = Shadows[ShadowSlot];
            const FShadowTile& Tile      = ShadowAtlas.GetTile(TileIndex);

            const float ShadowNear = Math::Max(Req.Attenuation * 0.01f, 0.1f);
            FViewVolume ViewVolume(Req.OuterFOVDegrees * 2.0f, 1.0f, ShadowNear, Req.Attenuation);
            ViewVolume.SetView(Req.Position, Req.Direction, Req.Up);
            ShadowData.ViewProjection[0] = ViewVolume.ToStandardDepthViewProjectionMatrix();

            FLightShadow& Shadow   = ShadowData.Shadow[0];
            Shadow.AtlasUVOffset   = Tile.UVOffset;
            Shadow.AtlasUVScale    = Tile.UVScale;
            Shadow.ShadowMapIndex  = TileIndex;
            Shadow.LightIndex      = (int32)Req.LightIndex;
            Shadow.ShadowDataIndex = (int32)ShadowSlot;
            Shadow._Padding        = 0;

            PackedShadows[(uint32)ELightType::Spot].Add(Shadow);
        }
    }

    // The plane a light function is projected through, indexed by the light's atlas tile.
    struct FLightFunction
    {
        // Spot and directional only. Right.w is the projection scale, 1/tan of the cone or 1/extent in meters.
        FVector4        Right;
        FVector4        Up;
    };

    static_assert(sizeof(FLightFunction) == 32, "FLightFunction layout must match shader");
    VERIFY_SSBO_ALIGNMENT(FLightFunction);

    struct FSkyLight
    {
        FVector4 Color;
    };

    // Shadow tuning forwarded to the lit shaders, the sun's and the local lights' filter, mirrored by FSunShadowParams in Common.slang.
    struct FSunShadowParams
    {
        float  NormalBias = 1.0f;
        float  DepthBias = 0.0f;
        float  FilterRadiusTexels = 1.0f;   // in virtual shadow texels
        float  DistanceFade = 0.1f;         // fraction of the shadowed range the shadow fades out over at its end
        float  TanSunRadius = 0.0f;         // tangent of the sun's angular radius, which sets the penumbra per meter of gap
        float  ShadowFar = 0.0f;            // view distance where sun shadows end
        uint32 FirstLevel = 0;
        uint32 LastLevel = 0;
        // A pixel at distance d takes level ceil(log2(d * this)), so its shadow texel matches its own footprint.
        float  FootprintScale = 0.0f;
        uint32 Frame = 0;
        float  LocalFilterRadiusTexels = 2.5f;  // spot and point light PCF radius in shadow atlas texels
        uint32 _Pad1 = 0;
    };

    static_assert(sizeof(FSunShadowParams) == 48, "FSunShadowParams layout must match FSunShadowParams in Common.slang");

    // Header only; the arrays hang off it by address so a frame uploads the live prefix, not the cap.
    struct FSceneLightData
    {
        // 1 when the environment IBL cubes are valid; 0 means skylight-only -> shader adds a flat ambient.
        uint32              bHasIBL{};
        // The true sun for the sky and atmosphere, which differs from SunDirection once moonlight takes over at night.
        FVector3           SkySunDirection{};

        FVector3           SunDirection{};   // to-light for surface lighting and shadows (== Lights[0].Direction)
        uint32              bHasSun{};

        FSunShadowParams   SunShadow{};

        FVector4           AmbientLight{};

        RHI::TGPUSpan<FLight>           Lights;
        RHI::TGPUSpan<FLightShadowData> Shadows;
        RHI::TGPUSpan<FLightFunction>   LightFunctions;

        // Bindless SRV of the light-function atlas, read only by lights flagged LightFunction.
        uint32                          LightFunctionAtlas{};
        // Render layers of the view this copy lights, matched against each retained light's layers in the light cull.
        uint32                          ViewLayerMask = ~0u;
        uint32                          _Pad[2]{};
    };

    static_assert(sizeof(FSceneLightData) == 160, "FSceneLightData layout must match FLightData in Common.slang");
    static_assert(offsetof(FSceneLightData, SunDirection) == 16, "SunDirection must sit at 16, matching the scalar layout in Common.slang");
    VERIFY_SSBO_ALIGNMENT(FSceneLightData);
    // Relaxed block layout rejects a vector straddling 16, so the spans must follow the last one.
    static_assert(offsetof(FSceneLightData, Lights) == 96, "Lights must sit at 96");
    
    struct FLineBatch
    {
        uint32  StartVertex;
        uint32  VertexCount;
        float   Thickness;
        bool    bDepthTest;
    };

    struct FSolidBatch
    {
        uint32          StartVertex;
        uint32          VertexCount;
        ESolidDrawMode  Mode;
    };

    // Tuning reaches the GTAO passes through their own push constants, so only the result lands here.
    struct FGTAOSettings
    {
        uint32 AOTextureIndex = Constants::kIndexNoneU32;
        // Sun occlusion traced past the virtual shadow, read pixel for pixel by the opaque lighting.
        uint32 SunShadowMaskIndex = Constants::kIndexNoneU32;
        // Half resolution bounced light in rgb and the hemisphere fraction it covers in a, set only on frames that traced it.
        uint32 IndirectDiffuseIndex = Constants::kIndexNoneU32;
        // Distance field sky visibility and its bent normal lean, set only on frames that traced it.
        uint32 SkyOcclusionIndex = Constants::kIndexNoneU32;
    };

    // 32 byte layout, must match FBillboardInstance in Common.slang.
    struct alignas(16) FBillboardInstance
    {
        FVector3        Position;
        float           Size;

        uint32          ColorPack;
        uint32          TextureIndex;
        uint32          EntityID;
        uint32          _Pad0 = 0;
    };
    static_assert(sizeof(FBillboardInstance) == 32, "FBillboardInstance layout must match shader");

    // World-space UI widget quad. Matches FWidgetInstance in Common.slang (96B, dense).
    struct alignas(16) FWidgetInstance
    {
        FMatrix4        Transform;      // entity world matrix
        FVector2        WorldSize;      // quad size in world units
        uint32          TextureIndex;   // bindless ResourceID of the widget RT
        uint32          Flags;          // bit0 = billboard (face camera)
        uint32          ColorPack;      // tint, PackColor()
        uint32          EntityID;
        uint32          Pad0;
        uint32          Pad1;
    };

    static constexpr uint32 WIDGET_FLAG_BILLBOARD = 1u << 0;

    struct alignas(16) FGPUGlyph
    {
        FVector3 Origin;   float Intensity;   // world anchor (entity origin), HDR color scale
        FVector3 Right;    float Pad1;   // world right axis * worldEmSize, only its length read by a billboard
        FVector3 Up;       float Pad2;   // world up axis * worldEmSize, only its length read by a billboard
        FVector4 UVRect;                 // u0, v0, u1, v1
        FVector2 PlaneMin;               // quad min in the text plane
        FVector2 PlaneMax;               // quad max in the text plane
        uint32   ColorPack;              // PackColor()
        uint32   EntityID;               // for the picker pass
        uint32   Flags;
        uint32   Pad5;
    };

    static constexpr uint32 GLYPH_FLAG_BILLBOARD = 1u << 0;

    static_assert(sizeof(FGPUGlyph) == 96, "FGPUGlyph layout must match TextCommon.slang");

    // World-space sprite quad. Matches FGPUSprite in SpriteCommon.slang (96B).
    struct alignas(16) FGPUSprite
    {
        FVector3 Origin;   float Pad0;   // world anchor (entity origin)
        FVector3 Right;    float Pad1;   // world right axis, unit length, unread by a billboard
        FVector3 Up;       float Pad2;   // world up axis, unit length, unread by a billboard
        FVector4 UVRect;                 // u0, v0, u1, v1, already flipped
        FVector2 PlaneMin;               // quad min in world units, relative to Origin
        FVector2 PlaneMax;               // quad max in world units, relative to Origin
        uint32   ColorPack;              // PackColor()
        uint32   EntityID;               // for the picker pass
        uint32   Flags;
        float    AlphaCutThreshold;
    };

    static_assert(sizeof(FGPUSprite) == 96, "FGPUSprite layout must match SpriteCommon.slang");

    static constexpr uint32 SPRITE_FLAG_ALPHA_CUT   = 1u << 0;
    static constexpr uint32 SPRITE_FLAG_BILLBOARD   = 1u << 1;
    static constexpr uint32 SPRITE_FLAG_Y_BILLBOARD = 1u << 2;

    struct alignas(16) FGPUDecal
    {
        FMatrix4    WorldToDecal;       // world -> decal-local ([-0.5,0.5]^3 inside the box)
        FMatrix4    DecalToWorld;       // decal-local cube -> world (entity transform)
        float       FadeAngleCos;       // cos(max angle) of surface normal vs decal forward; below => fades out
        float       Opacity;            // master coverage multiplier
        uint32      MaterialIndex;      // slot into the material uniform buffer
        float       EmissionEnergy;
        FVector4    UVTransform;        // xy scale and zw offset of the atlas cell shown
        FVector4    Modulate;           // rgb tint, a albedo mix
        FVector4    Fades;              // x distance fade begin (negative disables), y its length, z upper fade, w lower fade
        FVector4    Lifetime;           // x world time it is gone by, y reciprocal fade out duration (zero cuts), z nonzero when timed
    };

    static_assert(sizeof(FGPUDecal) == 208, "FGPUDecal layout must match DecalCommon.slang");
    VERIFY_SSBO_ALIGNMENT(FGPUDecal);

    struct alignas(16) FGPUReflectionProbe
    {
        FMatrix4 WorldToProbe;     // world -> unit probe space
        FMatrix4 ProbeToWorld;     // brings the parallax hit point back to world
        FVector4 CapturePosition;  // xyz = world-space capture origin (cube center); w unused
        // x = brightness, y = shape (0 box, 1 sphere), z = cube-array slice, w = blend fraction
        FVector4 Params;
    };

    static_assert(sizeof(FGPUReflectionProbe) == 160, "FGPUReflectionProbe layout must match ReflectionProbe.slang");
    VERIFY_SSBO_ALIGNMENT(FGPUReflectionProbe);

    struct FReflectionProbeCapture
    {
        FVector3 Position  = FVector3(0.0f);   // world-space capture origin (entity origin + CaptureOffset)
        float    NearPlane = 0.1f;
        float    FarPlane  = 500.0f;
        uint32   FaceSize  = 128u;             // per-probe capture resolution tier
        bool     bAlwaysUpdate = false;
        bool     bClearToColor = false;
        FVector3 ClearColor    = FVector3(0.0f);
        uint32   LayerMask     = RenderLayers::kAllMask;
    };

    // One water body. The water pass draws a procedural grid in [-0.5,0.5] (XZ) transformed by WaterToWorld
    struct alignas(16) FGPUWater
    {
        FMatrix4 WaterToWorld;      // local plane -> world (Extent baked into XZ scale)
        FMatrix4 WorldToWater;      // inverse
        FVector4 ShallowColor;      // rgb shallow tint
        FVector4 DeepColor;         // rgb deep tint
        FVector4 FoamColor;         // rgb foam tint
        FVector4 WindAndWave;       // xy = wind dir, z = wind speed, w = wave amplitude
        FVector4 WaveParams;        // x = choppiness, y = wave scale, z = wave count, w = detail strength
        FVector4 RefractReflect;    // x = refraction, y = reflection, z = roughness, w = fresnel power
        FVector4 FoamAbsorb;        // x = shoreline foam width, y = crest foam amount, z = depth fade, w = absorption
        FVector4 SSRSpecOpacity;    // x = ssr max dist, y = ssr step count, z = specular intensity, w = opacity
        FVector4 DetailParams;      // x = detail tiling, y = detail scroll speed, z = foam tiling, w = unused
        FVector4 InteractionParams; // x = interaction ripple scale, y = interaction foam scale, z = rain ripple scale, w = caustic strength
        FVector4 ShoreParams;       // x = shoal depth, y = breaker height, z = breaker wavenumber per meter of depth, w = breaker angular frequency
        uint32   DetailNormalIndex; // bindless 2D SRV, ~0u if none
        uint32   FoamTextureIndex;  // bindless 2D SRV, ~0u if none
        uint32   GridResolution;    // verts per side of the procedural grid
        float    HorizonScale;      // outer ring's distance as a multiple of the body's, 1 when it has no horizon skirt
    };

    static_assert(sizeof(FGPUWater) == 320, "FGPUWater layout must match Includes/Water.slang");
    VERIFY_SSBO_ALIGNMENT(FGPUWater);

    struct alignas(16) FWaterUnderwaterParams
    {
        FVector4 PlaneNormalAndHeight;  // xyz = surface up-normal, w = surface world Y under the camera
        FVector4 FogColorDensity;       // rgb = fog color, w = density (per meter)
        FVector4 TintDistortion;        // rgb = view tint, w = screen distortion amount
        FVector4 DeepColor;             // rgb = deep/absorption color
    };

    static_assert(sizeof(FWaterUnderwaterParams) == 64, "FWaterUnderwaterParams layout must match Includes/Water.slang");

    // One spline control point, world space (the entity transform is baked in at extract).
    struct alignas(16) FGPUSplinePoint
    {
        FVector3 Location;      float Roll;      // Roll in degrees
        FVector3 ArriveTangent; float _Pad0;
        FVector3 LeaveTangent;  float _Pad1;
        FVector3 Scale;         float _Pad2;
    };

    static_assert(sizeof(FGPUSplinePoint) == 64, "FGPUSplinePoint layout must match Includes/Spline.slang");
    VERIFY_SSBO_ALIGNMENT(FGPUSplinePoint);

    // Arc-length table entry, uniform in distance rather than curve key so SampleSplineAtDistance indexes with one divide.
    struct alignas(16) FGPUSplineSample
    {
        FVector3 Position; float DistanceAlong;
        FVector3 Tangent;  float Key;           // curve key (0..NumSegments) this sample landed on
        FVector3 Up;       float Roll;          // degrees
        FVector3 Scale;    float _Pad;
    };

    static_assert(sizeof(FGPUSplineSample) == 64, "FGPUSplineSample layout must match Includes/Spline.slang");
    VERIFY_SSBO_ALIGNMENT(FGPUSplineSample);

    static constexpr uint32 SPLINE_FLAG_CLOSED_LOOP = 1u << 0;

    // Header for one uploaded spline. Points and samples live in two shared arrays; this carries the slice.
    struct alignas(16) FGPUSpline
    {
        FMatrix4 LocalToWorld;      // entity transform the points were baked with
        FMatrix4 WorldToLocal;      // inverse, for anything projecting world positions back onto the curve
        uint32   PointOffset;       // first entry in the shared point array
        uint32   PointCount;
        uint32   SampleOffset;      // first entry in the shared sample array
        uint32   SampleCount;
        float    TotalLength;       // world-space arc length
        uint32   Flags;             // SPLINE_FLAG_*
        uint32   EntityID;          // owning entity, so a shader can correlate back
        uint32   _Pad;
    };

    static_assert(sizeof(FGPUSpline) == 160, "FGPUSpline layout must match Includes/Spline.slang");
    VERIFY_SSBO_ALIGNMENT(FGPUSpline);

    
    struct FLightClusterPC
    {
        FMatrix4 InverseProjection;
        FVector2 zNearFar;
        FUIntVector2 ScreenSize;
        FUIntVector4 GridSize;
    };

    struct alignas(16) FSurfaceDescGPU
    {
        uint32  LODMeshletOffset[MAX_MESH_LODS];
        uint32  LODMeshletCount[MAX_MESH_LODS];
        float   LODError[MAX_MESH_LODS];
        // A cluster slot's largest parent error.
        float   LODParentError[MAX_MESH_LODS];
        uint32  NumLODs;
        // SURFACE_DESC_* bits.
        uint32  Flags;
        // The mesh LOD distance scale, which every error above and the per-meshlet bounds are multiplied by at selection time.
        float   LODErrorMultiplier;
        uint32  _Pad1;
    };
    static_assert(sizeof(FSurfaceDescGPU) == 208, "FSurfaceDescGPU layout must match shader");
    VERIFY_SSBO_ALIGNMENT(FSurfaceDescGPU);

    // Which part of a bucket's draw region a pass rasterizes, mirroring MESHLET_SLICE_* in Shared/SharedConstants.h.
    enum class EMeshletSlice : uint32
    {
        Early = MESHLET_SLICE_EARLY,   // what the early cull phase appended
        Late  = MESHLET_SLICE_LATE,    // what the late phase added on top
        All   = MESHLET_SLICE_ALL,     // the whole region; final once both phases have run
    };
    constexpr uint32 kMeshletSliceCount = MESHLET_SLICE_COUNT;

    // Mirrors FRenderBucket in Common.slang; the CPU writes only the capacity seeds and BuildDrawPrefix owns the rest.
    struct FRenderBucketGPU
    {
        uint32 DrawBase;
        uint32 DrawCapacity;
        uint32 DrawCursor;
        uint32 BlockBase;
        uint32 BlockCapacity;
        uint32 BlockCursor;
        // Dense offset of this bucket's blocks in the flat cull dispatch, since blocks are sparse across the arena.
        uint32 CullWorkBase;
        uint32 DrawBudgetCursor;
        uint32 DrawDemand;
        uint32 BlockDemand;
        uint32 BlockBackCount;
        uint32 DrawBackCursor;
        uint32 _Pad0;
        uint32 _Pad1;
        uint32 _Pad2;
        // Per-slice (EMeshletSlice) view of the draw region, relative to DrawBase.
        uint32 SliceBase[kMeshletSliceCount];
        uint32 SliceCount[kMeshletSliceCount];
        // Read as the indirect draw count at offsetof(SubDrawCount) + slice * 4; keep last.
        uint32 SubDrawCount[kMeshletSliceCount];
    };
    static_assert(sizeof(FRenderBucketGPU) == 96, "FRenderBucketGPU layout must match FRenderBucket in Common.slang");

    // One meshlet sub-draw, read as mesh-task group counts or as an unindexed instanced draw, so both paths share one argument layout.
    struct FMeshletDrawArgs
    {
        uint32 Words[4];
    };
    static_assert(sizeof(FMeshletDrawArgs) == 16, "FMeshletDrawArgs must match BuildMeshletCullArgs.slang.");

    // A vertex-path sub-draw is one instanced draw, with no workgroup limit to split it under.
    constexpr uint32 kVertexPathMeshletsPerDraw = 1u << 30;
    // Shaders reach this with loadAligned<16>, which needs every element 16-aligned.
    static_assert(sizeof(FRenderBucketGPU) % 16 == 0, "FRenderBucketGPU stride must stay 16-byte aligned for loadAligned<16>");

    static_assert(offsetof(FRenderBucketGPU, SubDrawCount) % 4 == 0,
                  "SubDrawCount is used as a countBufferOffset, which must be 4-byte aligned");

    // One view of a multi-view shadow draw, mirroring FShadowRasterView in MeshletGeometry.slang.
    struct FShadowRasterViewGPU
    {
        int32 ShadowDataIndex = -1;
        int32 ViewIndex       = 0;
        float TileSize[2]     = {};
    };
    static_assert(sizeof(FShadowRasterViewGPU) == 16, "FShadowRasterViewGPU must match FShadowRasterView in MeshletGeometry.slang.");

    struct FTransform3x4
    {
        FVector4   Row0;
        FVector4   Row1;
        FVector4   Row2;
    };
    static_assert(sizeof(FTransform3x4) == 48, "FTransform3x4 must match shader");
    VERIFY_SSBO_ALIGNMENT(FTransform3x4);

    // 32 bytes rather than 48, with the 3x3 in halves error-bound by the mesh extent and the translation kept full.
    struct FPackedBoneTransform
    {
        uint32 Rot[5];   // 9 halves of the 3x3, row-major; the 10th is unused
        float  Tx;
        float  Ty;
        float  Tz;
    };
    static_assert(sizeof(FPackedBoneTransform) == 32, "FPackedBoneTransform must match shader");
    // Shaders reach this with loadAligned<16>, which needs every element 16-aligned.
    static_assert(sizeof(FPackedBoneTransform) % 16 == 0, "FPackedBoneTransform stride must stay 16-byte aligned for loadAligned<16>");


    using FBoneTransform = FPackedBoneTransform;

    FORCEINLINE FPackedBoneTransform PackBoneTransform(const FMatrix4& M)
    {
        FPackedBoneTransform Out;
        Out.Rot[0] = Math::PackHalf2x16(FVector2(M[0][0], M[1][0]));
        Out.Rot[1] = Math::PackHalf2x16(FVector2(M[2][0], M[0][1]));
        Out.Rot[2] = Math::PackHalf2x16(FVector2(M[1][1], M[2][1]));
        Out.Rot[3] = Math::PackHalf2x16(FVector2(M[0][2], M[1][2]));
        Out.Rot[4] = Math::PackHalf2x16(FVector2(M[2][2], 0.0f));
        Out.Tx     = M[3][0];
        Out.Ty     = M[3][1];
        Out.Tz     = M[3][2];
        return Out;
    }

    FORCEINLINE FPackedBoneTransform IdentityBoneTransform()
    {
        return PackBoneTransform(FMatrix4(1.0f));
    }

    // Drop the redundant 4th row of an affine matrix. p' = M*p == dot(Row_r, p4).
    FORCEINLINE FTransform3x4 PackTransform3x4(const FMatrix4& M)
    {
        return {
            FVector4(M[0][0], M[1][0], M[2][0], M[3][0]),
            FVector4(M[0][1], M[1][1], M[2][1], M[3][1]),
            FVector4(M[0][2], M[1][2], M[2][2], M[3][2]),
        };
    }

    // One splat standing in for a retained slot once it is too small for meshlets, in mesh space so the slot's transform places it.
    struct alignas(16) FInstanceProxy
    {
        FVector3    LocalCenter;
        // Half the side of a square as large as the surface's mean projected area, or on an impostor slot the radius of the mesh's sphere, negative on every surface but the one that draws it.
        float       SplatHalfSize;
        uint32      PackedNormal;       // PackNormal
        uint32      PackedUV;           // PackHalf2x16
        uint32      Color;              // PackColor
        // The foliage thinning start the cull widens survivors from, 0 never.
        float       ThinningStartDistance;
    };
    static_assert(sizeof(FInstanceProxy) == 32, "FInstanceProxy layout must match shader");
    VERIFY_SSBO_ALIGNMENT(FInstanceProxy);

    // Aligned to 16, since a float3-led struct otherwise strides differently in the material shaders than in the engine.
    struct alignas(16) FImpostorPoint
    {
        FVector3 Position;
        float    Scale;
        // PackImpostorRotation's smallest-three quaternion.
        uint32   Rotation;
        // Into the impostor types, IMPOSTOR_TYPE_NONE for a plant that draws nothing.
        uint32   Type;
        uint32   Reserved[2];
    };
    static_assert(sizeof(FImpostorPoint) == 32, "FImpostorPoint layout must match Common.slang");
    VERIFY_SSBO_ALIGNMENT(FImpostorPoint);

    // What every point of one foliage type shares, the impostor surface's proxy and material.
    struct alignas(16) FImpostorType
    {
        FInstanceProxy Proxy;
        uint32         MeshletHeaderSlot;
        uint32         MaterialIndex;
        uint32         EntityID;
        // IMPOSTOR_TYPE_FLAG_* bits.
        uint32         Flags;
        // 0 never distance-culls.
        float          MaxDrawDistance;
        uint32         Reserved[3];
    };
    static_assert(sizeof(FImpostorType) == 64, "FImpostorType layout must match Common.slang");
    VERIFY_SSBO_ALIGNMENT(FImpostorType);

    // Three components at 10 bits with the dropped largest one's index on top, the precision a far impostor needs.
    FORCEINLINE uint32 PackImpostorRotation(const FQuat& Q)
    {
        float C[4] = { Q.x, Q.y, Q.z, Q.w };
        uint32 Largest = 0;
        for (uint32 i = 1; i < 4; ++i)
        {
            Largest = Math::Abs(C[i]) > Math::Abs(C[Largest]) ? i : Largest;
        }
        const float Sign = C[Largest] < 0.0f ? -1.0f : 1.0f;
        uint32 Packed = Largest << 30;
        uint32 Shift  = 20;
        for (uint32 i = 0; i < 4; ++i)
        {
            if (i == Largest)
            {
                continue;
            }
            const float Unit = Math::Clamp(C[i] * Sign * 0.70710678f + 0.5f, 0.0f, 1.0f);
            Packed |= (uint32)(Unit * 1023.0f + 0.5f) << Shift;
            Shift  -= 10;
        }
        return Packed;
    }

    struct alignas(16) FInstanceCullEntry
    {
        FVector4    SphereBounds;       // world space; xyz = center, w = radius
        uint32      DrawIDAndFlags;     // PackDrawIDAndFlags; carries Active and HasGeometry
        uint32      SurfaceDescIndex;   // into the interned LOD tables
        float       MaxDrawDistance;    // 0 = never distance-culled
        uint32      FlagsAndThinning;   // PackFlagsAndThinning
    };
    static_assert(sizeof(FInstanceCullEntry) == 32, "FInstanceCullEntry layout must match shader");
    VERIFY_SSBO_ALIGNMENT(FInstanceCullEntry);

    // One instance cull workgroup, so a block the camera is too far from is skipped by the whole group at once.
    constexpr uint32 kInstanceCullBlockSize = INSTANCE_CULL_BLOCK_SIZE;

    // Conservative distance bounds of kInstanceCullBlockSize consecutive retained slots.
    struct alignas(16) FInstanceBlockBounds
    {
        FVector3    Min;            // of every live slot's sphere
        float       Reach;          // largest MaxDrawDistance in the block; negative when nothing in it can draw
        FVector3    Max;
        uint32      bAlwaysScan;    // a slot with no draw distance, or slots the GPU writes that the CPU never sees
    };
    static_assert(sizeof(FInstanceBlockBounds) == 32, "FInstanceBlockBounds layout must match CullInstances.slang");
    VERIFY_SSBO_ALIGNMENT(FInstanceBlockBounds);

    struct alignas(16) FInstanceStatic
    {
        uint32      MeshletHeaderSlot;      // into the process-wide slab; 0 = the null header
        uint32      CustomData;
        uint32      MaterialIndex;
        uint32      EntityID;
        // Into the skinned frame data for a skinned slot, kNoSkinnedIndex otherwise.
        uint32      SkinnedIndex;
        uint32      SkinnedVertexBase;
        // Assigned by FScenePrimitiveSet::AssignMeshletVisibility; kNoMeshletVisibility for none.
        uint32      MeshletVisibilityBase;
        // Read only when FlagsAndThinning carries INSTANCE_CUSTOM_LAYERS_BIT, so a zeroed payload still reads as Default.
        uint32      RenderLayers;
        // Past this camera distance the material's world position offset is skipped in every pass, 0 never.
        float       WPODisableDistance;
        // Slots back to the one holding this instance's transform, since a mesh's surfaces share the first surface's.
        uint32      TransformOffset;
        // Read only with INSTANCE_CUSTOM_LAYERS_BIT, the view capture filter slots the entity belongs to.
        uint32      CaptureFilterMask;
        uint32      Reserved;
    };
    // Word 0 is never handed out, so a zeroed payload reads as an instance with no meshlet visibility.
    constexpr uint32 kNoMeshletVisibility = 0u;
    static_assert(sizeof(FInstanceStatic) == 48, "FInstanceStatic layout must match shader");
    VERIFY_SSBO_ALIGNMENT(FInstanceStatic);

    struct FGPUInstance
    {
        FGPUInstance() noexcept {}

        FTransform3x4   Transform;              // offset   0
        FVector4        SphereBounds;           //         48
        uint32          MeshletHeaderSlot;      //         64  into the slab; 0 = the null header
        uint32          MeshletVisibilityBase;  //         68

        uint32          DrawIDAndFlags;         //         72
        uint32          SurfaceMeshletOffset;   //         76
        uint32          SurfaceMeshletCount;    //         80
        uint32          CustomData;             //         84

        uint32          BoneOffset;             //         88
        uint32          MaterialIndex;          //         92
        uint32          EntityID;               //         96
        uint32          SkinnedVertexBase;      //        100
        uint32          SurfaceDescIndex;       //        104
        uint32          MeshletTotalCount;      //        108
        uint32          RetainedSlot;           //        112
        uint32          RenderLayers;           //        116
        uint32          SkinnedBoundsBase;      //        120
        uint32          CustomDepthStencil;     //        124  PackCustomDepthStencil
    };

    static_assert(sizeof(FGPUInstance) == 128, "FGPUInstance layout must match shader");
    // Shaders reach this with loadAligned<16>, which needs every element 16-aligned.
    static_assert(sizeof(FGPUInstance) % 16 == 0, "FGPUInstance stride must stay 16-byte aligned for loadAligned<16>");

    // The shader mirror depends only on the 128-byte stride, not this alignment.
    static_assert(alignof(FGPUInstance) == 4, "Scalar layout: FGPUInstance is all 4-byte members");

    struct FPreSkinnedVertex
    {
        float       Px;
        float       Py;
        float       Pz;
        uint32      Normal;     // PackNormal
        uint32      Tangent;    // PackTangent
        uint32      UV;         // TEXCOORD_0
        uint32      UV1;        // TEXCOORD_1
        uint32      Color;
    };
    // 32 B lands every element on a sector boundary, so a warp's skinned writes fill whole sectors.
    static_assert(sizeof(FPreSkinnedVertex) == 32, "FPreSkinnedVertex must match shader");

    struct FPrevSkinnedPosition
    {
        float X;
        float Y;
        float Z;
    };
    static_assert(sizeof(FPrevSkinnedPosition) == 12, "FPrevSkinnedPosition must match Common.slang");
    // Shaders reach this with loadAligned<16>, which needs every element 16-aligned.
    static_assert(sizeof(FPreSkinnedVertex) % 16 == 0, "FPreSkinnedVertex stride must stay 16-byte aligned for loadAligned<16>");


    constexpr uint32 kNoPreSkinBase = Constants::kIndexNoneU32;
    // Set on a base that names another instance's skinned index, whose slice holds the same skinned vertices. Mirrors Common.slang.
    constexpr uint32 kPreSkinShareBit = 0x80000000u;
    // No per-frame skinned meshlet bounds, so the cull falls back to bind-pose spheres and distrusts them.
    constexpr uint32 kNoSkinnedBounds = Constants::kIndexNoneU32;

    // No slice in the per-frame bone arena; the blend falls back to identity rather than reading garbage.
    constexpr uint32 kNoBoneSlice = Constants::kIndexNoneU32;

    // Per-frame data for one skinned instance slot.
    struct FSkinnedFrameData
    {
        // CullData.MeshletDrawTag of the writing frame; any other value marks a stale slot, since the array is never cleared.
        uint32      FrameTag;
        uint32      SurfaceMeshletOffset;
        uint32      SurfaceMeshletCount;
        uint32      MeshletTotalCount;
        uint32      SkinnedVertexBase;          // kNoPreSkinBase = over budget, skin inline instead
        // Slice in the COMPACTED per-frame bone arena; kNoBoneSlice when the gather assigned none.
        uint32      BoneOffset;
        // Folds in the range start, so it indexes the bounds arena by a mesh-global meshlet index.
        uint32      SkinnedBoundsBase;
        // The instance this entry belongs to, since the array is indexed by skinned index rather than by slot.
        uint32      RetainedSlot;
    };
    static_assert(sizeof(FSkinnedFrameData) == 32, "FSkinnedFrameData must match shader");

    // Handed out per skinned binding, so the skinned frame data is as long as the live skinned instances.
    constexpr uint32 kNoSkinnedIndex = Constants::kIndexNoneU32;

    // The enable bit above the stencil byte, so zero means the instance draws no custom depth.
    constexpr uint32 PackCustomDepthStencil(bool bRenderCustomDepth, uint8 StencilValue)
    {
        return bRenderCustomDepth ? (CUSTOM_DEPTH_ENABLED_BIT | StencilValue) : 0u;
    }

    // The custom layer and shadow offset bits, the custom depth word, and the foliage thinning start distance as a half float in the high half.
    inline uint32 PackFlagsAndThinning(float ThinningStartDistance, uint32 RenderLayers = RENDER_LAYER_DEFAULT_MASK,
                                       uint32 CustomDepthStencil = 0u, bool bShadowWPO = true, bool bShadowCacheable = false,
                                       bool bCaptureFiltered = false)
    {
        // A capture filter rides the custom layer read, since both live in the static payload.
        const uint32 Layers = RenderLayers != RENDER_LAYER_DEFAULT_MASK || bCaptureFiltered ? INSTANCE_CUSTOM_LAYERS_BIT : 0u;
        const uint32 Shadow = (bShadowWPO ? 0u : INSTANCE_NO_SHADOW_WPO_BIT) | (bShadowCacheable ? INSTANCE_SHADOW_CACHEABLE_BIT : 0u);
        return Layers | Shadow | (CustomDepthStencil << INSTANCE_CUSTOM_DEPTH_SHIFT)
             | ((uint32)FHalf(Math::Clamp(ThinningStartDistance, 0.0f, 65000.0f)).Bits << 16);
    }

    constexpr uint32 PackDrawIDAndFlags(uint32 DrawID, EInstanceFlags Flags)
    {
        return (DrawID & 0xFFFFu) | (((uint32)Flags & 0xFFFFu) << 16);
    }

    // CPU FFrustum (rich, SoA tail) -> 96-byte GPU plane mirror, and back (rebuilds the SoA).
    FORCEINLINE FGPUFrustum AsGPU(const FFrustum& F)
    {
        FGPUFrustum G;
        for (int i = 0; i < FFrustum::NUM; ++i)
        {
            G.Planes[i] = F.Planes[i];
        }
        return G;
    }

    FORCEINLINE FFrustum FromGPU(const FGPUFrustum& G)
    {
        FFrustum F;
        for (int i = 0; i < FFrustum::NUM; ++i)
        {
            F.Planes[i] = G.Planes[i];
        }
        F.RebuildSoA();
        return F;
    }

    struct FCullData
    {
        FVector4 CullCameraPosition;
        FMatrix4 CullCameraView;
        FMatrix4 CullCameraProjection;

        FGPUFrustum Frustum;
        FGPUFrustum ShadowFrustum;

        uint32 bFrustumCull;
        uint32 bOcclusionCull;
        uint32 InstanceNum;
        uint32 bHasDirectional;

        float PyramidWidth;
        float PyramidHeight;

        float  ShadowMaxDistance;

        uint32 MeshletDrawTag;
        uint32 DebugMode;
        uint32 MeshletDrawListCapacity;
        // Bindless ResourceID of the depth pyramid; HZB tap goes through uBindlessTex2D.
        uint32 DepthPyramidIndex;

        uint32 BoneNum;

        // The cull camera clip range, so the sphere projection and the Hi-Z tap agree with CullCameraProjection.
        float  CullNearPlane;
        float  CullFarPlane;
        // Render layers the primary camera draws, for passes that cull without a cull view.
        uint32 CameraLayerMask = RENDER_LAYER_DEFAULT_MASK;
        // VG_FLAG_* bits, the project's virtual geometry toggles.
        uint32 VirtualGeometryFlags = 0;
        // Projected diameter in pixels under which an instance leaves the meshlet path for its far proxy.
        float  ProxyTransitionPixels = 0.0f;
        // The camera's LOD view, which cuts a skinned mesh on every cull view since its pre-skin slice holds only that cut.
        float  CameraLODErrorScale = 0.0f;
        // Projected diameter in pixels under which an instance whose mesh has an impostor swaps to it.
        float  ImpostorTransitionPixels = 0.0f;
        // Camera distance past which a caster's shadow drops its sway, 0 for never.
        float  ShadowSwayDistance = 0.0f;
        FVector4 CameraLODOriginAndFlags = FVector4(0.0f);
    };

    VERIFY_SSBO_ALIGNMENT(FCullData);

    // Bits inside FCullView::Flags. Must match CULL_VIEW_FLAG_* in Common.slang.
    namespace ECullViewFlags
    {
        enum Type : uint32
        {
            None            = 0,
            Frustum         = BIT(0),
            Cone            = BIT(1),
            Occlusion       = BIT(2),
            Distance        = BIT(3),
            CastShadowOnly  = BIT(4),
            SunAligned      = BIT(5),
            MeshletHiZ      = BIT(6),
            OrthographicLOD = BIT(9),
            NoFoliage       = BIT(10),
            CustomDepthOnly = BIT(11),
            ShadowCacheStatic  = BIT(12),
            ShadowCacheDynamic = BIT(13),
            VirtualShadow      = BIT(14),
            MoversOnly         = BIT(15),
        };
    }

    // Which side of the mid-frame pyramid rebuild a pass is on; shaders only see the EMeshletSlice it maps to.
    namespace ECullPhase
    {
        enum Type : uint32
        {
            Early = 0,
            Late  = 1,
        };
    }

    // Mirror of FCullView in Common.slang; one entry per render view.
    struct alignas(16) FCullView
    {
        FVector4   FrustumPlanes[6];           // 96 B
        FVector4   ViewOriginAndFlags;         // 16 B, xyz is origin and w is asfloat(flags)
        uint32      ShadowLevel;                // Virtual shadow level this view rasterizes; only read when Flags has VirtualShadow
        float       MinBoundsDiameter;          // Reject bounds thinner than this (world units); 0 = off
        float       LODErrorScale;              // MakeLODErrorScale; 0 keeps every instance at LOD 0
        uint32      LayerMask;                  // Render layers the view draws
        // Capture filter slots, an instance needs one of the include bits when any are set and none of the exclude bits.
        uint32      CaptureInclude;
        uint32      CaptureExclude;
        // Nonzero for a view capture, which cuts skinned clusters from its own camera and yields draw budget to the camera and shadows.
        uint32      bCaptureView;
        uint32      CapturePad;
    };

    FORCEINLINE uint32 GetCullViewFlags(const FCullView& View)
    {
        return std::bit_cast<uint32>(View.ViewOriginAndFlags.w);
    }

    static_assert(sizeof(FCullView) == 144, "FCullView layout must match shader");

    // Mirrors PassesCaptureFilter in Culling.slang.
    FORCEINLINE bool PassesCaptureFilter(const FCullView& View, uint32 CaptureMask)
    {
        return (View.CaptureInclude == 0u || (CaptureMask & View.CaptureInclude) != 0u) && (CaptureMask & View.CaptureExclude) == 0u;
    }
    VERIFY_SSBO_ALIGNMENT(FCullView);

    // Sim flag bitmask, must match constants in ParticleSimulate(.Template).slang
    static constexpr uint32 PARTICLE_SIM_FLAG_LOOP          = 1u << 0;
    static constexpr uint32 PARTICLE_SIM_FLAG_BURST_PENDING = 1u << 1;
    static constexpr uint32 PARTICLE_SIM_FLAG_LOCAL_SPACE   = 1u << 2;

    // Sentinel for "consumes no event list", must match ParticleSimCommon.slang.
    static constexpr uint32 PARTICLE_NO_EVENT_LIST = Constants::kIndexNoneU32;

    // Above the EParticleBlendMode byte of the sprite pass RenderFlags, must match ParticleSpriteCommon.slang.
    static constexpr uint32 PARTICLE_RENDER_FLAG_LIT = 1u << 8;

    // Must match FParticleSimParams in ParticleSimulate.slang / ParticleSimulateTemplate.slang.
    struct alignas(16) FParticleSimParamsGPU
    {
        FVector4  EmitterPosition;
        FVector4  EmitterForward;
        FVector4  EmitterRight;
        FVector4  EmitterUp;
        FUIntVector4 Counts;              // x=MaxParticles, y=SpawnCount, z=FrameSeed, w=SimFlags
        FUIntVector4 Modes;               // x=Shape, y=VelocityMode
        FVector4  ShapeSize;           // xyz dims; w=cone half-angle (radians)
        FVector4  VelocityMin;
        FVector4  VelocityMax;
        FVector4  SpeedAndLifetime;    // x=speedMin, y=speedMax, z=lifeMin, w=lifeMax
        FVector4  Gravity;             // xyz=gravity, w=drag
        FVector4  StartColor;
        FVector4  EndColor;
        FVector4  SizeRange;           // xy=start(min,max); zw=end(min,max)
        FVector4  RotationRange;       // xy=rot(min,max); zw=rotSpeed(min,max)
        FVector4  NoiseStrength;       // xyz=strength; w=scale
        FVector4  NoiseParams;         // x=speed
        FVector4  Timing;              // x=DeltaTime, y=TotalTime, z=SystemAge, w=EmitterScale
        FMatrix4  EmitterDelta;        // last frame's emitter transform to this frame's, for local space
        FVector4  EventParams;         // x=continuous events per second raised, y=parent velocity inherited
        FUIntVector4 EventInfo;        // x=event lists raised, y=list consumed, z=emission mesh slot, w=particles per event
        FUIntVector4 RibbonInfo;       // x=segments, y=head sample, z=head advanced this step
        FUIntVector4 GridInfo;         // x=width, y=height, z=PARTICLE_STAGE, w=PARTICLE_GRID_FLAG bits
        FVector4  GridParams;          // xy=world size, z=iteration within the stage
        FUIntVector4 GridTarget;       // x=render target storage slot, y=width, z=height
        FVector4  NeighborParams;      // x=cell size, y=cells per axis, z=indices per cell
    };
    static_assert(sizeof(FParticleSimParamsGPU) == 464, "FParticleSimParamsGPU layout must match shader");

    // Which part of a generated simulation a dispatch runs, in GridInfo.z, must match ParticleSimulateTemplate.slang.
    static constexpr uint32 PARTICLE_STAGE_PARTICLES = 0u;
    static constexpr uint32 PARTICLE_STAGE_TARGET    = Constants::kIndexNoneU32;
    static constexpr uint32 PARTICLE_STAGE_NEIGHBORS = Constants::kIndexNoneU32 - 1u;

    static constexpr uint32 PARTICLE_GRID_FLAG_ABSORB = 1u << 0;
    static constexpr uint32 PARTICLE_GRID_FLAG_WRAP   = 1u << 1;

    // Mirrors FParticleEvent in ParticleSimCommon.slang, and doubles as an EmitParticle call from script.
    struct alignas(16) FParticleEventGPU
    {
        FVector4  PositionSize;        // xyz position, w size
        FVector4  VelocityFlags;       // xyz velocity, w EParticleEmitFlags as float bits
        FVector4  Extra;               // a script emit's color, or a collision's surface normal in xyz and impact speed in w
    };
    static_assert(sizeof(FParticleEventGPU) == 48, "FParticleEventGPU layout must match shader");

    // An attractor or collider volume, rigid so its axes are unit length and Extent carries the scale.
    struct alignas(16) FParticleShapeGPU
    {
        FVector4  Center;              // xyz world center, w EParticleShapeType
        FVector4  AxisX;
        FVector4  AxisY;
        FVector4  AxisZ;
        FVector4  Extent;              // xyz half extents, x alone for a sphere's radius
        FVector4  Params;              // x strength, y attenuation, z directionality
    };
    static_assert(sizeof(FParticleShapeGPU) == 96, "FParticleShapeGPU layout must match shader");

    // 48 byte layout. must match FParticleRenderParams in ParticleVertex.slang.
    struct alignas(16) FParticleRenderParamsGPU
    {
        FUIntVector4 Flags;       // x=TextureIndex, y=BillboardToCamera
        FVector4  Tint;        // xyz=color, w=intensity
        FVector4  UVParams;    // reserved
    };
    static_assert(sizeof(FParticleRenderParamsGPU) == 48, "FParticleRenderParamsGPU layout must match shader");
    
    struct FGPUSceneSettings
    {
        EGPUSceneSettingFlags Flags;
    };

    // Defined in TerrainRenderTypes.h, which includes this header.
    struct FTerrainRecord;

    // One level of the sun's virtual shadow, mirrored by FVirtualShadowLevel in VirtualShadow.slang.
    struct FVirtualShadowLevelGPU
    {
        FMatrix4    ViewProjection = FMatrix4(1.0f);
        // The global page under the level's top left virtual page, so a page's identity survives the level scrolling.
        FIntVector2 PageOrigin = FIntVector2(0);
        float       TexelWorld = 0.0f;
        float       DepthRange = 0.0f;
        uint32      bInvalidate = 0;
        uint32      bActive = 0;
        uint32      _Pad0 = 0;
        uint32      _Pad1 = 0;
    };
    static_assert(sizeof(FVirtualShadowLevelGPU) == 96, "FVirtualShadowLevelGPU must match FVirtualShadowLevel in VirtualShadow.slang");

    // One virtual page, mirrored by FVirtualShadowPage in VirtualShadow.slang.
    struct FVirtualShadowPageGPU
    {
        uint32 Entry;
        uint32 Tag;
        uint32 LastRequested;
        uint32 State;
    };
    static_assert(sizeof(FVirtualShadowPageGPU) == 16, "FVirtualShadowPageGPU must match FVirtualShadowPage in VirtualShadow.slang");

    struct FSceneRoot
    {
        RHI::TGPUSpan<FBoneTransform>       Bones;
        // Last frame's pose and transforms, copied before this frame's uploads, so their counts can trail the live arrays.
        RHI::TGPUSpan<FBoneTransform>       PrevBones;
        RHI::TGPUSpan<FTransform3x4>        PrevRetainedTransforms;
        // Every local light in a stable slot, with free slots at zero radius.
        RHI::TGPUSpan<FLight>            RetainedLights;
        RHI::TGPUSpan<FVector4>          RetainedLightBounds;
        RHI::TGPUSpan<uint32>            RetainedLightLayers;
        // This view's visible lights sorted near to far behind slot 0, which holds the sun or an empty record.
        RHI::TGPUSpan<FLight>            ViewLights;
        RHI::TGPUSpan<uint32>            LightTileMasks;
        // The header, depth bins and visible list the light cull writes, at the LIGHT_GRID offsets.
        RHI::TGPUSpan<uint32>            LightGrid;
        FMaterialTableGPU                Materials;
        RHI::TGPUSpan<FMaterialCollectionUniforms> Collections;         // slot 0 is the reserved zero one
        RHI::TGPUSpan<FCullView>         CullViews;
        RHI::TGPUSpan<FUIntVector2>         MeshletDrawList;       // ring, GPU-written
        RHI::TGPUSpan<FPreSkinnedVertex>    PreSkinnedVertices;    // GPU-written
        RHI::TGPUSpan<FWidgetInstance>   Widgets;
        RHI::TGPUSpan<FGPUReflectionProbe>  ReflectionProbes;      // sorted by descending priority
        RHI::TGPUSpan<FGPUSpline>           Splines;               // one per component with bSendToGPU
        RHI::TGPUSpan<FGPUSplinePoint>      SplinePoints;          // headers carry the slice
        RHI::TGPUSpan<FGPUSplineSample>     SplineSamples;         // arc-length tables
        // Instances hold slots, so republishing this sole header address each frame lets the slab grow, see MeshletHeaderSlab.h.
        RHI::TGPUSpan<FMeshletHeaderGPU>    MeshletHeaders;

        // Bit N of a slot's uint is set when a pixel sampled mip N; empty disables the write, and its count keeps unvalidated slots out of the heap.
        RHI::TGPUSpan<uint32>               StreamingFeedback;
        // Object-space meshlet spheres for this frame's poses, written by SkinnedMeshletBounds.slang.
        RHI::TGPUSpan<FMeshletSphere>       SkinnedMeshletBounds;
        // Same index space as SkinnedMeshletBounds, so one base addresses both.
        RHI::TGPUSpan<FMeshletCone>         SkinnedMeshletCones;
        // Parallel to PreSkinnedVertices, and empty when no view wants motion vectors.
        RHI::TGPUSpan<FPrevSkinnedPosition> PreSkinnedPrevPositions;
        // Read by the draw path to resolve an instance that shares another's pre-skin slice.
        RHI::TGPUSpan<FSkinnedFrameData>    SkinnedFrameData;

        // The retained slot arrays, which the far proxy pass draws from directly since a proxy has no compacted instance.
        RHI::TGPUSpan<FTransform3x4>        RetainedTransforms;
        RHI::TGPUSpan<FInstanceStatic>      RetainedStatic;
        RHI::TGPUSpan<FInstanceProxy>       RetainedProxies;
        // Retained slots CullInstances turned into proxies this frame, in proxy draw order, with PROXY_ENTRY_POINT_BIT on impostor points.
        RHI::TGPUSpan<uint32>               ProxyList;
        // Far plants held as bare impostor points, and the per-type data they share.
        RHI::TGPUSpan<FImpostorPoint>       ImpostorPoints;
        RHI::TGPUSpan<FImpostorType>        ImpostorTypes;
        // One bit per retained slot the sun's shadow cache holds, empty while the cache is off.
        RHI::TGPUSpan<uint32>               ShadowCacheBits;
        // Every terrain the frame draws, in the order their VisID slot ranges follow.
        RHI::TGPUSpan<FTerrainRecord>       Terrains;
        // The sun's virtual shadow pages, level by level, each level's mask mips, and the levels themselves.
        RHI::TGPUSpan<FVirtualShadowPageGPU>  VirtualShadowPages;
        RHI::TGPUSpan<uint32>                 VirtualShadowMasks;
        RHI::TGPUSpan<FVirtualShadowLevelGPU> VirtualShadowLevels;

        uint32 BRDFLutIndex          = 0;
        uint32 SkyIrradianceIndex    = 0;
        uint32 SkyPrefilterIndex     = 0;
        uint32 ShadowAtlasIndex      = 0;  // bindless 2D SRV (spot/point atlas)
        uint32 SkyCubeIndex          = 0;  // bindless cube SRV (full-res sky; sharp near-mirror reflections)
        uint32 ProbeCubeArrayIndex   = 0;
        uint32 VirtualShadowPoolIndex   = 0;
        uint32 VirtualShadowPoolRWIndex = 0;
        // Page rows per layer of the pool, with the dynamic layer below the static one.
        uint32 VirtualShadowPoolRows    = 0;
        // The cull view whose visibility buffer this root's passes write and decode.
        uint32 VisCullView              = 0;
        uint32 LTCMatrixIndex           = 0;
        uint32 LTCAmplitudeIndex        = 0;
        // Where each cull view's region of the draw list starts, written by BuildDrawPrefix.
        RHI::TGPUSpan<uint32>             ViewDrawBases;
    };
    static_assert(sizeof(FSceneRoot) == 656, "FSceneRoot must match SceneGlobals.slang");

    struct FParallaxSettings
    {
        float SampleScale       = 1.0f;   // scales Min/Max sample counts; <= 0 disables POM outright
        float LODBias           = 0.0f;   // added to the LOD threshold; negative fades POM out nearer
        float ShadowSampleScale = 1.0f;   // scales self-shadow samples; 0 disables self-shadowing
        float _Pad0             = 0.0f;
    };

    // A water body the interaction field ripples. Mirrors FWeatherWaterBody in WeatherFieldSim.slang.
    struct FWeatherWaterBodyGPU
    {
        // Rows of the world to body transform that give local x and z, inside the body while both stay within half a unit.
        FVector4 WorldToWaterX;
        FVector4 WorldToWaterZ;
        // x = surface height, y = interaction ripple scale, z = interaction foam scale, w = rain ripple scale.
        FVector4 Params;
    };
    static_assert(sizeof(FWeatherWaterBodyGPU) == 48, "FWeatherWaterBodyGPU must match FWeatherWaterBody in WeatherFieldSim.slang.");

    // A contact sphere the interaction field reads. Mirrors FWeatherContact in WeatherFieldSim.slang.
    struct FWeatherContactGPU
    {
        FVector3 Position;
        float    Radius;
        FVector3 PrevPosition;
        float    SurfaceY;
        float    PrevSurfaceY;
        float    RippleStrength;
        float    FoamStrength;
        float    TrailStrength;
        uint32   Surface;
        uint32   _Pad[3];
    };
    static_assert(sizeof(FWeatherContactGPU) == 64, "FWeatherContactGPU must match FWeatherContact in WeatherFieldSim.slang.");

    // A contact striking water hard enough to splash. Mirrors FWeatherImpact in WeatherImpactSpawn.slang.
    struct FWeatherImpactGPU
    {
        FVector3 Position;
        float    Scale;
        FVector3 Normal;
        uint32   Surface;
        uint32   Seed;
        uint32   _Pad[3];
    };
    static_assert(sizeof(FWeatherImpactGPU) == 48, "FWeatherImpactGPU must match FWeatherImpact in WeatherImpactSpawn.slang.");

    // Mirrors FWeatherData in Common.slang. Absent unless a weather component plays or something disturbs the world's water.
    struct FWeatherGPU
    {
        FMatrix4 RainViewProjection;
        FMatrix4 RainInverseViewProjection;
        // xyz = fall direction, w = average fall speed in meters per second.
        FVector4 RainFall;
        // xy = integrated wind offset, z = wind influence, w = turbulence.
        FVector4 RainWind;
        // x = intensity, y = drops per cubic meter, z = drop size in mm, w = size variation.
        FVector4 RainDrops;
        // x = streak length, y = brightness, z = opacity, w = haze density.
        FVector4 RainLook;
        // rgb = tint, w = drop radius around the camera.
        FVector4 RainTint;
        // x = wetness, y = puddle level, z = puddle coverage, w = puddle scale.
        FVector4 Surface;
        // x = ripple intensity, y = drip intensity, z = wrapped weather time, w = splash size.
        FVector4 Surface2;
        // xy = current wind in meters per second, z = vertical fall offset, w = drop field tile size.
        FVector4 Motion;
        uint32   RainOcclusionIndex = Constants::kIndexNoneU32;
        // World depth range of the occlusion map, which turns its depth delta into meters.
        float    OcclusionDepthRange = 1.0f;
        float    OcclusionTexelWorld = 0.1f;
        uint32   NumDrops = 0;
        uint32   DebugMode = 0;
        // The ripple, foam and trail field around the camera, kIndexNoneU32 while nothing disturbs the world.
        uint32   InteractionField = Constants::kIndexNoneU32;
        // Slots in InteractorTable minus one, a power of two less one, so a probe wraps with a mask.
        uint32   InteractorTableMask = 0;
        uint32   _Pad0 = 0;
        // xy = world XZ of the field's first texel corner, z = one over the field width in meters, w = texel size in meters.
        FVector4 FieldParams = FVector4(0.0f);
        // x = ripple normal gain, y = foam gain, z = trail gain, w = unused.
        FVector4 FieldShading = FVector4(0.0f);
        // x = intensity, y = flakes per cubic meter, z = flake size in mm, w = size variation.
        FVector4 Snow = FVector4(0.0f);
        // x = fall speed, y = flutter in meters, z = wind influence, w = wrapped vertical fall offset.
        FVector4 SnowMotion = FVector4(0.0f);
        // x = brightness, y = opacity, z = flake radius around the camera, w = flake field tile size.
        FVector4 SnowLook = FVector4(0.0f);
        // x = cover, y = drift pattern size in meters, z = print depth, w = unused.
        FVector4 SnowSurface = FVector4(0.0f);
        // rgb = secondary tint, w = how far each drop picks toward it.
        FVector4 RainTint2 = FVector4(1.0f, 1.0f, 1.0f, 0.0f);
        // rgb = light the drops give off themselves, w = refraction strength.
        FVector4 RainEmissive = FVector4(0.0f);
        // x = rim reflection, y = glint toward lights, z = distant curtain density, w = splash mist.
        FVector4 RainOptics = FVector4(0.0f);
        // Entity id and record index pairs, open addressed by entity id, empty slots holding kIndexNoneU32.
        RHI::TGPUSpan<FUIntVector2>         InteractorTable;
        // x = root height, y = rain soak, z = water line above the root, w = wetness under the water line.
        RHI::TGPUSpan<FVector4>             Interactors;
    };
    static_assert(sizeof(FWeatherGPU) == 464,"FWeatherGPU must match FWeatherData in Common.slang.");

    // A wind blocker box as the extract placed it, matching FWindBlocker in Common.slang.
    struct FWindBlockerGPU
    {
        // Rows of the world to box transform, rotation and translation only, so the box space is still in meters.
        FVector4 WorldToBoxX = FVector4(1.0f, 0.0f, 0.0f, 0.0f);
        FVector4 WorldToBoxY = FVector4(0.0f, 1.0f, 0.0f, 0.0f);
        FVector4 WorldToBoxZ = FVector4(0.0f, 0.0f, 1.0f, 0.0f);
        // xyz = half size in meters, w = falloff in meters.
        FVector4 HalfExtent  = FVector4(1.0f);
        // x = share of the wind stopped, yzw unused.
        FVector4 Params      = FVector4(0.0f);
    };
    static_assert(sizeof(FWindBlockerGPU) == 80, "FWindBlockerGPU must match FWindBlocker in Common.slang.");

    // A runtime virtual texture as this frame placed it, matching FVirtualTextureData in Common.slang.
    struct FVirtualTextureGPU
    {
        uint32      Texture    = Constants::kIndexNoneU32;
        uint32      Resolution = 0;
        float       TexelSize  = 1.0f;
        float       _Pad0      = 0.0f;
        FIntVector2 Origin     = FIntVector2(0);
        // Where Origin sits from the render origin, in texels.
        FVector2    RenderOffset = FVector2(0.0f);
        FVector4    Clear      = FVector4(0.0f);
    };
    static_assert(sizeof(FVirtualTextureGPU) == 48 && offsetof(FVirtualTextureGPU, Clear) == 32, "FVirtualTextureGPU must match FVirtualTextureData in Common.slang.");

    struct FSceneGlobalData
    {
        FCameraData       CameraData;
        // What render space leaves out of world space, for the shader math that needs a true world position.
        FVector4          RenderOrigin = FVector4(0.0f);
        FUIntVector4      ScreenSize;
        FUIntVector4      GridSize;

        float           Time;
        float           PrevTime;
        float           DeltaTime;
        float           NearPlane;
        float           FarPlane;
        // This frame's projection jitter in UV units, so motion vectors measure from where a surface really is.
        float           TemporalJitterU = 0.0f;
        float           TemporalJitterV = 0.0f;
        // Added to every material texture's mip level, below zero while the view renders under the display resolution.
        float           TextureMipBias = 0.0f;

        FGTAOSettings   GTAOSettings;
        FCullData       CullData;
        FParallaxSettings ParallaxSettings;

        // Subsample index 0 or 1 that decorrelates screen-space noise. Stays 0 unless T2x is resolving.
        uint32          TemporalPhase     = 0;

        // Opaque scene depth, for the screen-space traces that run after the depth pass.
        uint32          SceneDepthIndex   = Constants::kIndexNoneU32;
        // This view's decal layers, ~0u when no decal rendered, so every opaque pass composites them.
        uint32          DBufferAIndex     = Constants::kIndexNoneU32;
        uint32          DBufferBIndex     = Constants::kIndexNoneU32;
        uint32          DBufferCIndex     = Constants::kIndexNoneU32;
        // Geometric specular antialiasing, off while the variance scale is zero.
        float           SpecularAAVariance  = 0.0f;
        float           SpecularAAThreshold = 0.0f;
        // ALPHA_TEST_HASHED_BIT and ALPHA_TEST_SHARPEN_BIT, how masked materials test their opacity this frame.
        uint32          AlphaTestFlags           = 0;

        // The translucent passes fog themselves, since the composite runs first and sees only opaque depth.
        FExponentialHeightFogParams FogParams = {};

        uint32          FogIntegratedIndex   = Constants::kIndexNoneU32;
        uint32          FogGridZ             = 0;
        float           FogNearPlane         = 0.05f;
        float           FogRange             = 200.0f;

        uint32          bFogEnabled          = 0;
        uint32          FogFarShaftSteps     = 0;
        float           FogFarShaftDistance  = 4000.0f;
        uint32          FogCloudShadowIndex  = Constants::kIndexNoneU32;

        FVector2        FogCloudShadowCenter = FVector2(0.0f, 0.0f);
        float           FogCloudShadowExtent = 0.0f;
        // The additive emission layer decals write, ~0u when no decal rendered.
        uint32          DBufferDIndex        = Constants::kIndexNoneU32;

        // Empty unless weather is rendering, which is the one check every surface pays.
        RHI::TGPUSpan<FWeatherGPU> Weather;

        // Every runtime virtual texture something wrote this frame.
        RHI::TGPUSpan<FVirtualTextureGPU> VirtualTextures;

        // xy = steady wind direction on XZ, z = steady speed in meters per second, w = gustiness.
        FVector4        WindDirection = FVector4(1.0f, 0.0f, 0.0f, 0.0f);
        // x = wrapped gust phase, y = gusts per second, zw unused.
        FVector4        WindGust      = FVector4(0.0f);
        // The blockers nearest the camera, empty when nothing shelters the wind.
        RHI::TGPUSpan<FWindBlockerGPU> WindBlockers;

        // The GBuffer's extension targets, which only pixels with extended lobes write or read.
        uint32          GBufferEIndex = Constants::kIndexNoneU32;
        uint32          GBufferFIndex = Constants::kIndexNoneU32;
        uint32          GBufferEUAV   = Constants::kIndexNoneU32;
        uint32          GBufferFUAV   = Constants::kIndexNoneU32;
    };
    static_assert(offsetof(FSceneGlobalData, WindDirection) == offsetof(FSceneGlobalData, VirtualTextures) + sizeof(FSceneGlobalData::VirtualTextures),
                  "WindDirection must follow VirtualTextures with no C++ padding, since the shader's scalar layout has none.");
    static_assert(offsetof(FSceneGlobalData, Weather) % 16 == 0, "Weather must follow DBufferDIndex with no C++ padding.");
    // alignas(16) here but 4-byte aligned in scalar layout, so C++ must not pad in front of it, which the 16 check alone cannot see.
    static_assert(offsetof(FSceneGlobalData, FogParams) % 16 == 0 &&
                  offsetof(FSceneGlobalData, FogParams) == offsetof(FSceneGlobalData, AlphaTestFlags) + sizeof(FSceneGlobalData::AlphaTestFlags),
                  "FogParams must follow the field before it with no C++ padding, since the shader's scalar layout has none.");

    struct FMeshPass
    {
        uint32 MeshDrawOffset;
        uint32 MeshDrawSize;
        uint32 IndirectDrawOffset;
    };
    
#if !defined(LE_SHIPPING)
    // The main view's counts r.Debug.Stats shows, filled only while it is on; the GPU ones arrive through the cull readback, frames late.
    struct FSceneRenderStats
    {
        uint32 NumDraws = 0;
        uint32 NumDispatches = 0;
        uint32 NumInstancesDrawn = 0;
        uint32 NumInstancesCulled = 0;
        uint32 NumMeshletsDrawn = 0;
        uint32 NumTrianglesDrawn = 0;
        uint32 NumImpostorsDrawn = 0;
        uint32 NumFarProxiesDrawn = 0;
        uint32 NumShadowMeshletsDrawn = 0;
    };
#endif
    
    // Recomputed by the renderer every extract, so it is deliberately not part of the world's settings.
    struct FSceneFrameFlags
    {
        uint8 bHasEnvironment:1  = false;
        uint8 bGTAO:1            = false;
    };

    
}
