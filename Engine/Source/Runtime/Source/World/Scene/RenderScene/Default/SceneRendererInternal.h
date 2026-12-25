#pragma once

#include "DefaultSceneRenderer.h"
#include "World/ECS/Registry.h"
#include <algorithm>
#include "Animation/SkeletalMeshUtils.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Config/EngineSettings.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Windows/Window.h"
#include "Memory/MemoryTracking.h"
#include "Paths/Paths.h"
#include "Platform/Process/PlatformProcess.h"
#include "Renderer/GPUProfiler.h"
#include "Renderer/MeshletHeaderSlab.h"
#include "Renderer/RendererUtils.h"
#include "Renderer/ShaderCompiler.h"
#include "Renderer/ShaderLibrary.h"
#include "Renderer/RHI.h"
#include "Renderer/RHIBarriers.h"
#include "Renderer/RHIDiagnostics.h"
#include "Renderer/RHICore.h"
#include "Renderer/RHITexture.h"
#include "Renderer/RenderManager.h"
#include "Renderer/TextureStreamingManager.h"
#include "TaskSystem/TaskSystem.h"
#include "UI/RmlUiBridge.h"
#include "World/World.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/BillboardComponent.h"
#include "World/Entity/Components/WidgetComponent.h"
#include "World/Entity/Components/Sprite3DComponent.h"
#include "World/Entity/Components/TextComponent.h"
#include "Tools/FontManager/FontManager.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/ExponentialHeightFogComponent.h"
#include "World/Entity/Components/LocalFogVolumeComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/AudioSourceComponent.h"
#include "World/Entity/Components/ParticleSystemComponent.h"
#include "World/Entity/Components/ParticleFieldComponents.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "World/Entity/Components/DecalComponent.h"
#include "World/Entity/Components/WaterComponent.h"
#include "World/Entity/Components/FollowerPoseComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/SkyLightComponent.h"
#include "World/Entity/Components/ReflectionProbeComponent.h"
#include "World/Entity/Components/SplineComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/FoliageComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/GrassComponent.h"
#include "Assets/AssetTypes/Foliage/GrassType.h"
#include "World/Scene/RenderScene/EnvironmentRenderTypes.h"
#include "World/Scene/RenderScene/MeshDrawCommand.h"
#include "World/Scene/RenderScene/MeshResolveCache.h"
#include "World/Terrain/TerrainStoreRegistry.h"
#include "World/Scene/RenderScene/TerrainRenderTypes.h"
#include "Core/Threading/Sync.h"
#include "Log/Log.h"
#include "Renderer/SkeletonResource.h"

namespace Lumina
{
    // Saturates instead of casting, since an out-of-range float to integer cast is undefined.
    inline uint32 ToClampedCount(float Value, uint32 Max)
    {
        if (!(Value > 0.0f))
        {
            return 0u;
        }
        return Value >= (float)Max ? Max : (uint32)Value;
    }

    // Raw bytes, so only for trivially copyable inputs of an extract cache key.
    template <typename T>
    uint64 HashExtractValue(const T& Value, uint64 Seed)
    {
        static_assert(std::is_trivially_copyable_v<T>, "Hashed as raw bytes.");
        return Hash::GetHash64(&Value, sizeof(T), Seed);
    }

    // Drops entries an extract did not touch, walking down so a swapped-in entry is already checked; free when every entry was visited.
    template <typename TEntry>
    void SweepUnseenExtractCache(ECS::TEntityMap<TEntry>& Cache, uint32 Serial, uint32 Visited)
    {
        if (Cache.Num() <= Visited)
        {
            return;
        }
        for (uint32 Dense = Cache.Num(); Dense-- > 0;)
        {
            if (Cache.GetValueAt(Dense).SeenSerial != Serial)
            {
                Cache.RemoveAt(Dense);
            }
        }
    }

    // About twice Godot's default 64-slice volume; FroxelResolutionScale raises it where the fog needs detail.
    inline constexpr uint32 GFroxelGridX = 96;
    inline constexpr uint32 GFroxelGridY = 54;
    inline constexpr uint32 GFroxelGridZ = 64;

    // Fixed by XeGTAO; the prefilter writes exactly these mips and the main pass clamps its lookup to them.
    inline constexpr uint32 GTAODepthMipLevels = 5;

    // Slices and steps per slice for quality levels low, medium, high and ultra.
    inline constexpr uint32 GGTAOSliceCounts[4]   = { 1, 2, 3, 9 };
    inline constexpr uint32 GGTAOStepsPerSlice[4] = { 2, 2, 3, 3 };

    // A value this large collapses the denoise weights onto the center tap, which is how it is disabled.
    inline constexpr float GGTAODenoiseDisabledBeta = 1e4f;
    inline constexpr float GGTAODenoiseBeta         = 1.2f;




    // Small because these are candidates rather than a sparse scan, so every entry works.
    inline constexpr uint32 GSkinnedEmitGrain = 16;

    // A multiple of the 8-wide batch, so a range never splits one mid-way into the scalar tail.
    inline constexpr uint32 GSkinnedCullGrain = 256;

    // Layout does far less per candidate than emit, so it wants wider chunks to stay worth splitting.
    inline constexpr uint32 GSkinnedLayoutGrain = 256;


    // Resolved once, so another process using VRAM never resizes the buffers sized from it.
    inline uint64 DeviceLocalVRAMMiB()
    {
        static const uint64 Resolved = []
        {
            RHI::FGPUMemoryStats Stats;
            RHI::GetGPUMemoryStats(Stats);

            uint64 DeviceLocalBytes = 0;
            for (const RHI::FGPUMemoryHeapStats& Heap : Stats.Heaps)
            {
                if (Heap.bDeviceLocal)
                {
                    DeviceLocalBytes = Math::Max(DeviceLocalBytes, Heap.BudgetBytes);
                }
            }
            return DeviceLocalBytes >> 20;
        }();

        return Resolved;
    }

    // A ceiling reserves nothing, so it scales with the card instead of risking a failed allocation on a small GPU.
    inline uint64 AutoPreSkinnedBudgetMiB()
    {
        static const uint64 Resolved = []
        {
            const uint64 MiB = Math::Clamp(DeviceLocalVRAMMiB() * 8ull / 100ull, 64ull, 2048ull);
            LOG_INFO("RenderScene: pre-skinned vertex budget auto-set to {} MiB, 8% of {} MiB device-local VRAM.",
                     MiB, DeviceLocalVRAMMiB());
            return MiB;
        }();

        return Resolved;
    }

    // Bounds VRAM, not correctness, since the claim and store both clamp and losers skin inline.
    inline uint32 GetMaxPreSkinnedVertices()
    {
        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        const int32 BudgetMiB = Settings != nullptr ? Settings->PreSkinnedVertexBudgetMiB : 0;

        const uint64 ResolvedMiB = BudgetMiB > 0 ? (uint64)BudgetMiB : AutoPreSkinnedBudgetMiB();
        const uint64 Vertices    = (ResolvedMiB * Constants::kMiB) / sizeof(FPreSkinnedVertex);
        return (uint32)Math::Min<uint64>(Vertices, 0xFFFFFFFFull);
    }

    // Read live from the project settings CDO, like SSR and the froxel grid; there is no per-world copy.
    inline ESMAAQuality GetSMAAQuality()
    {
        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        return Settings != nullptr ? Settings->SMAAQuality : ESMAAQuality::High;
    }

    inline bool IsSMAADepthEdgesEnabled()
    {
        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        return Settings != nullptr && Settings->bSMAADepthEdges;
    }

    inline bool IsGTAOEnabled()
    {
        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        return Settings != nullptr && Settings->bEnableGTAO;
    }

    // Only ultra traces every pixel; the lower levels trace a quarter of them and upsample, as Godot's default SSAO does.
    inline constexpr int32 GGTAOFullResolutionQuality = 3;

    inline bool IsGTAOHalfResolution()
    {
        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        return Settings == nullptr || Settings->GTAOQualityLevel < GGTAOFullResolutionQuality;
    }

    inline FUIntVector2 GetGTAOTraceExtent(const FUIntVector2& ViewExtent)
    {
        return IsGTAOHalfResolution() ? FUIntVector2((ViewExtent.x + 1u) / 2u, (ViewExtent.y + 1u) / 2u) : ViewExtent;
    }

    struct FShadowFilter
    {
        float  RadiusTexels;  // in virtual shadow texels, which are about a screen pixel each
        uint32 ContactSteps;  // most steps the sun's screen-space contact march takes, fewer where its reach spans few pixels, 0 when it is off
        float  LocalRadiusTexels;  // in shadow atlas texels for spot and point lights, where a half-integer radius is one exact tent
    };

    inline FShadowFilter GetShadowFilter()
    {
        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        switch (Settings != nullptr ? Settings->ShadowQuality : EShadowQuality::High)
        {
        case EShadowQuality::Low:    return { 0.0f, 0u, 1.5f };
        case EShadowQuality::Medium: return { 1.0f, 12u, 1.5f };
        case EShadowQuality::High:   return { 1.0f, 20u, 2.5f };
        case EShadowQuality::Ultra:  return { 1.5f, 24u, 3.5f };
        }
        return { 1.0f, 12u, 2.5f };
    }

    inline ESSRQuality GetSSRQuality()
    {
        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        return Settings != nullptr ? Settings->SSRQuality : ESSRQuality::Medium;
    }

    // Screen pixels per trace texel along each axis.
    inline uint32 GetSSRTraceScale()
    {
        return GetSSRQuality() >= ESSRQuality::High ? 1u : 2u;
    }

    // Hi-Z steps per ray, each either descending into a cell or skipping across one.
    inline uint32 GetSSRMaxIterations()
    {
        switch (GetSSRQuality())
        {
        case ESSRQuality::Low:    return 32u;
        case ESSRQuality::Medium: return 64u;
        case ESSRQuality::High:   return 64u;
        case ESSRQuality::Ultra:  return 128u;
        }
        return 64u;
    }

    inline FUIntVector2 GetSSRTraceExtent(const FUIntVector2& ViewExtent)
    {
        const uint32 Scale = GetSSRTraceScale();
        return FUIntVector2(Math::Max((ViewExtent.x + Scale - 1u) / Scale, 1u), Math::Max((ViewExtent.y + Scale - 1u) / Scale, 1u));
    }

    // Past this the coarsest cells are a handful of texels, which neither the Hi-Z walk nor the blur gains from.
    inline constexpr uint32 SSRMaxMipLevels = 9;

    inline uint32 GetSSRMipCount(const FUIntVector2& TraceExtent)
    {
        const uint32 Largest = Math::Max(Math::Max(TraceExtent.x, TraceExtent.y), 1u);
        uint32 Levels = 1;
        while ((Largest >> Levels) > 0u && Levels < SSRMaxMipLevels)
        {
            ++Levels;
        }
        return Levels;
    }

    // A zero grain would ask for an unbounded task split; floor it.

    struct FScopedGPUMarker
    {
        #if defined(TRACY_ENABLE)
        // First member, so the pass's CPU recording opens before its GPU marker and closes after it, under the same name.
        tracy::ScopedZone CpuZone;
        #endif
        RHI::FCmdListH CL;
        static void SerializeForTiming(RHI::FCmdListH InCL)
        {
            static const bool bSerialize = !Platform::GetEnvVariable("LUMINA_SERIAL_GPU_SCOPES").IsEmpty();
            if (bSerialize)
            {
                RHI::CmdBarrier(InCL, RHI::EStageFlags::AllCommands, RHI::EStageFlags::AllCommands);
            }
        }
        #if defined(TRACY_ENABLE)
        FScopedGPUMarker(RHI::FCmdListH InCL, const char* Name) : FScopedGPUMarker(InCL, Name, TracyIsConnected ? Profiler::NamedLocation(Name) : nullptr) {}
        FScopedGPUMarker(RHI::FCmdListH InCL, const char* Name, const tracy::SourceLocationData* CpuLocation)
            : CpuZone(CpuLocation, -1, CpuLocation != nullptr), CL(InCL) { SerializeForTiming(CL); RHI::CmdBeginMarker(CL, Name); }
        #else
        FScopedGPUMarker(RHI::FCmdListH InCL, const char* Name) : CL(InCL) { SerializeForTiming(CL); RHI::CmdBeginMarker(CL, Name); }
        #endif
        ~FScopedGPUMarker() { SerializeForTiming(CL); RHI::CmdEndMarker(CL); }
        FScopedGPUMarker(const FScopedGPUMarker&) = delete;
        FScopedGPUMarker& operator=(const FScopedGPUMarker&) = delete;
        FScopedGPUMarker(FScopedGPUMarker&&) = delete;
        FScopedGPUMarker& operator=(FScopedGPUMarker&&) = delete;
    };
    // Scopes finer than a pass cost timestamps every frame, so they are recorded only while a profiler reads them.
    inline bool IsGPUTimingObserved()
    {
        #if defined(TRACY_ENABLE)
        if (TracyIsConnected)
        {
            return true;
        }
        #endif
        #if defined(LUMINA_WITH_GPU_PROFILING)
        return FGPUProfiler::Get().IsEnabled();
        #else
        return false;
        #endif
    }

    #define SCENE_MARKER_CONCAT_INNER(A, B) A##B
    #define SCENE_MARKER_CONCAT(A, B) SCENE_MARKER_CONCAT_INNER(A, B)
    #if !defined(LE_SHIPPING)
    #define SCENE_GPU_SCOPE(InCL, Name) FScopedGPUMarker SCENE_MARKER_CONCAT(GpuMarker_, __LINE__)(InCL, Name)
    #else
    #define SCENE_GPU_SCOPE(InCL, Name) do {} while (false)
    #endif
    
    namespace Barriers = RHI::Barriers;
    using RHI::EStageFlags;

}
