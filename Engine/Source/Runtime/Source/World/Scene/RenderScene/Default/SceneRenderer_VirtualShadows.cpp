#include "RuntimePCH.h"
#include "SceneRendererInternal.h"

namespace Lumina
{
    namespace SceneRendererVirtualShadowInternal
    {
        // Mirrors the modes and counters of VirtualShadowPages.slang.
        constexpr uint32 kModeReset      = 0u;
        constexpr uint32 kModeInvalidate = 1u;
        constexpr uint32 kModeRelease    = 2u;
        constexpr uint32 kModeAllocate   = 3u;
        constexpr uint32 kModeFinish     = 4u;
        constexpr uint32 kModeMaskBase   = 5u;
        constexpr uint32 kModeMaskTop    = 6u;
        constexpr uint32 kModeInitialize = 7u;
        constexpr uint32 kModeCount      = 8u;

        constexpr uint32 kCausePages     = 9u;
        constexpr uint32 kCounterSlots   = kCausePages + VSM_CAUSE_COUNT;
        constexpr uint32 kFreeCount      = 0u;
        constexpr uint32 kStaticCount    = 2u;
        constexpr uint32 kRequestedCount = 3u;
        constexpr uint32 kAllocFailures  = 4u;
        // The static layer's count, with the dynamic layer's in the slot after it.
        constexpr uint32 kComputeRasterCount = 7u;
        // Below this many eligible meshlets the dispatches and barriers cost more than the hardware raster they replace.
        constexpr uint32 kMinComputeRasterMeshlets = 4096u;
        // Each camera meshlet saves about a nanosecond, so below this many the two fullscreen resolves cost more than they win back.
        constexpr uint32 kMinCameraRasterMeshlets = 1u << 17;

        // Texels past the filter's reach a pixel's request covers, for the normal offset the lighting adds.
        constexpr float  kMarkMarginTexels = 4.0f;
        // Pixels between the rays that ask for the fog's pages, and the texels around each sample that close the gaps between them.
        constexpr uint32 kFogRayStride     = 16u;
        constexpr float  kFogMarginTexels  = 12.0f;

        struct FPagePassPC
        {
            RHI::TGPUSpan<FVirtualShadowPageGPU>  Pages;
            RHI::TGPUSpan<FVirtualShadowLevelGPU> Levels;
            RHI::TGPUSpan<uint32>                 Masks;
            RHI::TGPUSpan<uint32>                 FreeStack;
            RHI::TGPUSpan<uint32>                 Counters;
            RHI::TGPUSpan<uint32>                 StaticList;
            RHI::TGPUSpan<uint32>                 RequestedList;
            RHI::TGPUSpan<FVirtualShadowTouch>    Touches;
            RHI::TGPUSpan<FUIntVector4>           FillArgs;
            uint32                                Mode = 0u;
            uint32                                Frame = 0u;
            uint32                                PoolPages = 0u;
            uint32                                NewCause = VSM_CAUSE_NEW;
        };
        static_assert(sizeof(FPagePassPC) == 160, "FPagePassPC must match VirtualShadowPages.slang.");

        struct FMarkPC
        {
            FMatrix4                             ScreenToWorld = FMatrix4(1.0f);
            FVector4                             CameraPosition = FVector4(0.0f);
            RHI::TGPUSpan<FVirtualShadowPageGPU> Pages;
            uint32                               Depth = 0u;
            uint32                               ScreenW = 0u;
            uint32                               ScreenH = 0u;
            uint32                               Frame = 0u;
            float                                MarginTexels = 0.0f;
            uint32                               Stride = 1u;
            float                                FogReach = 0.0f;
            uint32                               _Pad0 = 0u;
        };
        static_assert(sizeof(FMarkPC) == 128, "FMarkPC must match VirtualShadowMark.slang.");

        struct FFillPC
        {
            RHI::TGPUSpan<FVirtualShadowPageGPU> Pages;
            RHI::TGPUSpan<uint32>                List;
            RHI::TGPUSpan<uint32>                Counters;
            uint32                               Pool = 0u;
            uint32                               CountSlot = 0u;
            uint32                               bCopy = 0u;
            uint32                               _Pad0 = 0u;
        };
        static_assert(sizeof(FFillPC) == 64, "FFillPC must match VirtualShadowFill.slang.");

        constexpr uint32 kTotalPages = VSM_MAX_LEVELS * VSM_PAGES_PER_LEVEL;

        // The pool a view starts with, 64 MB across both layers, before its requests show what it needs.
        constexpr uint32 kInitialPoolPages = 512u;

        uint32 RoundToPoolRows(uint32 Pages)
        {
            return (Pages + VSM_POOL_PAGES_X - 1u) / VSM_POOL_PAGES_X * VSM_POOL_PAGES_X;
        }

        // A frame's requested pages plus half again and two rows, so pages the camera just left stay cached.
        uint32 PoolPagesForRequests(uint32 Requested)
        {
            return RoundToPoolRows(Requested + Requested / 2u + 2u * VSM_POOL_PAGES_X);
        }

        // One thread per item, folded into rows past the dispatch axis limit as the page shader unfolds it.
        FUIntVector2 FoldedGroups(uint32 Items)
        {
            const uint32 Groups = Math::Max(RenderUtils::GetGroupCount(Items, VSM_PAGE_GROUP_SIZE), 1u);
            return FUIntVector2(Math::Min(Groups, (uint32)MAX_DISPATCH_AXIS), RenderUtils::GetGroupCount(Groups, (uint32)MAX_DISPATCH_AXIS));
        }

        // How far along a view ray the fog reads the sun's shadow map, zero when it never does.
        float SunShadowedFogReach(const FDefaultSceneRenderer::FFrameData& Frame, const FMatrix4& Projection)
        {
            const auto& Volumetrics = Frame.Volumetrics;
            float Reach = 0.0f;
            if (Volumetrics.bHasFog)
            {
                Reach = (Volumetrics.bVolumetricFog ? Volumetrics.FogParams.VolumetricParams.z : 0.0f)
                      + (Volumetrics.FarShaftSteps > 0u ? Volumetrics.FarShaftDistance : 0.0f);
            }
            for (const FGPUGroundFogLayer& Layer : Frame.GroundFog.Layers)
            {
                Reach = Math::Max(Reach, Layer.Edge.z);
            }
            // The froxels end at a view depth, which a ray through the corner of the screen reaches last.
            return Reach * Math::Length(FVector3(1.0f / Projection[0][0], 1.0f / Projection[1][1], 1.0f));
        }

        void ComputeToCompute(RHI::FCmdListH CL)
        {
            RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::Compute | EStageFlags::IndirectArguments);
        }
    }

    bool FDefaultSceneRenderer::EnsureVirtualShadowResources(RHI::FCmdListH CL)
    {
        using namespace SceneRendererVirtualShadowInternal;

        auto& Res = VirtualShadowResources;
        const auto& Virtual = RenderFrame->Lighting.VirtualShadow;
        if (!Virtual.bActive || Virtual.PoolPages == 0u)
        {
            return false;
        }
        // Grows only and by half at least, since each resize throws away every cached page.
        const uint32 Current   = Res.bInitialized ? Res.PoolPages : 0u;
        const uint32 Wanted    = Math::Max(Res.WantedPages, kInitialPoolPages);
        const uint32 Grown     = Wanted > Current ? Math::Max(Wanted, Current + Current / 2u) : Current;
        const uint32 PoolPages = Math::Min(RoundToPoolRows(Grown), Virtual.PoolPages);
        if (Res.bInitialized && Res.PoolPages == PoolPages)
        {
            return true;
        }

        const uint32 PoolRows  = PoolPages / VSM_POOL_PAGES_X;
        Res.Pages.Allocate((uint64)kTotalPages * sizeof(FVirtualShadowPageGPU));
        Res.Masks.Allocate((uint64)VSM_MAX_LEVELS * VSM_MASK_CELLS_PER_LEVEL * sizeof(uint32));
        Res.FreeStack.Allocate((uint64)PoolPages * sizeof(uint32));
        Res.Counters.Allocate((uint64)kCounterSlots * sizeof(uint32));
        Res.StaticList.Allocate((uint64)PoolPages * sizeof(uint32));
        Res.RequestedList.Allocate((uint64)PoolPages * sizeof(uint32));
        Res.FillArgs.Allocate(2ull * sizeof(FUIntVector4));
        Res.ComputeRasterList.Allocate(2ull * VSM_COMPUTE_RASTER_CAPACITY * sizeof(FUIntVector2));

        // The static layer's rows, then the dynamic layer's below them.
        RHI::FTextureDesc Desc;
        Desc.Type      = RHI::ETextureType::Tex2D;
        Desc.Dimension = FUIntVector3(VSM_POOL_PAGES_X * VSM_PAGE_SIZE, PoolRows * VSM_PAGE_SIZE * 2u, 1u);
        Desc.Format    = EFormat::R32_UINT;
        Desc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage | RHI::EImageUsageFlags::TransferDst;
        Res.Pool = CreateSceneImage(Desc, /*bSampled*/ true, /*bMipUAVs*/ true);
        RHI::SetDebugName(Res.Pool.Texture, "VirtualShadow.Pool");
        if (!Res.Pages || !Res.Masks || !Res.FreeStack || !Res.Counters || !Res.Pool.IsValid())
        {
            return false;
        }

        // Empty masks keep the first frame's cull from reading garbage, and the page pass fills the table before anything else reads it.
        RHI::CmdMemset(CL, { Res.Masks.Gpu, Res.Masks.Size }, 0u);
        RHI::CmdMemset(CL, { Res.Counters.Gpu, Res.Counters.Size }, 0u);
        Barriers::TransferToCompute(CL);

        if (Res.bInitialized)
        {
            LOG_INFO("VirtualShadow: page pool grew from {} to {} pages ({} MiB) of the light's {}.",
                     Res.PoolPages, PoolPages, ((uint64)PoolPages * VSM_PAGE_SIZE * VSM_PAGE_SIZE * sizeof(uint32) * 2u) >> 20, Virtual.PoolPages);
        }

        Res.PoolPages    = PoolPages;
        Res.SettleFrames = RHI::kFramesInFlight;
        Res.bInitialized = true;
        Res.bNeedsTable  = true;
        return true;
    }

    void FDefaultSceneRenderer::GetVirtualShadowComputeRaster(RHI::FCmdListH CL, RHI::TGPUSpan<FUIntVector2>& OutList, RHI::TGPUSpan<uint32>& OutCursors,
                                                              RHI::TGPUSpan<uint32>& OutDebug)
    {
        using namespace SceneRendererVirtualShadowInternal;

        OutList    = {};
        OutCursors = {};
        OutDebug   = {};

        auto& Res = VirtualShadowResources;
        Res.bComputeRasterActive    = false;
        Res.bComputeRasterCounting  = false;
        Res.ComputeRasterDebugWords = 0u;

        // Recorded whether or not the compute raster runs, so the view shows hardware casters too.
        if (AnyViewIn(ESceneViewMode::ShadowRaster) && Res.bInitialized)
        {
            const uint32 Words = 2u * FrameVisibleInstanceCapacity;
            ReserveBuffer(CL, Res.ComputeRasterDebug, (SIZE_T)Math::Max(Words, 2u) * sizeof(uint32));
            if (Res.ComputeRasterDebug && Res.ComputeRasterDebug.CapacityOf<uint32>() >= Words)
            {
                RHI::CmdMemset(CL, { Res.ComputeRasterDebug.Gpu, (uint64)Words * sizeof(uint32) }, 0u);
                Barriers::TransferToCompute(CL);
                Res.ComputeRasterDebugWords = Words;
                OutDebug = { Res.ComputeRasterDebug, Words };
            }
        }

        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        if (Settings == nullptr || !Settings->bVirtualShadowComputeRaster || !Res.bInitialized || !Res.ComputeRasterList
            || ComputeRasterBatchSpan.Count == 0u)
        {
            return;
        }

        // An inactive frame still counts its candidates through a list with no room, so demand keeps being measured.
        Res.bComputeRasterCounting = true;
        Res.bComputeRasterActive   = Res.ComputeRasterDemand >= kMinComputeRasterMeshlets;
        OutList    = { Res.ComputeRasterList, 2u * VSM_COMPUTE_RASTER_CAPACITY };
        OutList.Count = Res.bComputeRasterActive ? OutList.Count : 0u;
        OutCursors    = GetVirtualShadowComputeCursors();
    }

    RHI::TGPUSpan<uint32> FDefaultSceneRenderer::GetVirtualShadowComputeCursors() const
    {
        return RHI::TGPUSpan<uint32>::FromAddress(VirtualShadowResources.Counters.Gpu + SceneRendererVirtualShadowInternal::kComputeRasterCount * sizeof(uint32), 2u);
    }

    void FDefaultSceneRenderer::PrepareComputeRaster(RHI::FCmdListH CL)
    {
        using namespace SceneRendererVirtualShadowInternal;

        ComputeRasterBatchBits.Reset();
        ComputeRasterBatchSpan = {};
        bCameraComputeRasterCounting = false;
        bCameraComputeRaster         = false;

        const FFrameData& Frame = *RenderFrame;
        const uint32 NumDraws = Math::Max(Frame.Views.NumDrawsPerView, 1u);
        ComputeRasterBatchBits.Init(0u, (int32)RenderUtils::GetGroupCount(NumDraws, 32u));
        bool bAny = false;
        for (uint32 OpaqueIdx : Frame.Geometry.OpaqueDrawList)
        {
            const FMeshDrawCommand& Batch = Frame.Geometry.DrawCommands[OpaqueIdx];
            const uint32 DrawID = Batch.IndirectDrawOffset;
            // The compute raster draws the bare mesh, so a caster that clips texels or moves vertices stays in hardware.
            if (Batch.bMasked || Batch.bWorldPositionOffset || DrawID >= NumDraws)
            {
                continue;
            }
            ComputeRasterBatchBits[DrawID >> 5u] |= 1u << (DrawID & 31u);
            bAny = true;
        }
        if (bAny)
        {
            ComputeRasterBatchSpan = RHI::CopyTransientArray(ComputeRasterBatchBits.GetData(), ComputeRasterBatchBits.Num());
        }

        // Wireframe draws edges the compute raster never produces, and a device without 64-bit buffer atomics cannot keep depth and ID together.
        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        const FSceneImage& VisRT = GetNamedImage(ENamedImage::VisBuffer);
        if (Settings == nullptr || !Settings->bVisBufferComputeRaster || !RHI::GetDeviceCaps().bBufferInt64Atomics || SceneViews[0].Settings.bWireframe
            || !VisRT.IsValid() || Frame.Views.CullViews.IsEmpty())
        {
            return;
        }

        if (!bAny)
        {
            return;
        }
        ReserveBuffer(CL, CameraRasterCursors, 2u * sizeof(uint32));
        if (!CameraRasterCursors)
        {
            return;
        }

        // Last frame's eligible meshlets decide this frame, since the cull only learns how many there are by counting them.
        const FUIntVector2 Size = VisRT.GetExtent();
        if (LastCameraRasterDemand >= kMinCameraRasterMeshlets)
        {
            ReserveBuffer(CL, CameraRasterList, (uint64)VISBUFFER_COMPUTE_RASTER_CAPACITY * sizeof(uint32));
            ReserveBuffer(CL, CameraRasterTarget, (uint64)Size.x * Size.y * sizeof(uint64));
            bCameraComputeRaster = CameraRasterList && CameraRasterTarget.CapacityOf<uint64>() >= (uint64)Size.x * Size.y;
        }

        // Published by the transfer barrier that follows the bucket reset.
        RHI::CmdMemset(CL, { CameraRasterCursors.Gpu, 2u * sizeof(uint32) }, 0u);
        CameraRasterSize             = Size;
        bCameraComputeRasterCounting = true;
    }

    void FDefaultSceneRenderer::VirtualShadowPagePass(RHI::FCmdListH CL)
    {
        using namespace SceneRendererVirtualShadowInternal;

        const FFrameData& Frame = *RenderFrame;
        const auto& Virtual = Frame.Lighting.VirtualShadow;
        auto& Res = VirtualShadowResources;
        static const FShaderH PageShader = FShaderLibrary::Get("VirtualShadowPages.slang");
        static const FShaderH MarkShader = FShaderLibrary::Get("VirtualShadowMark.slang");
        static const FShaderH FillShader = FShaderLibrary::Get("VirtualShadowFill.slang");
        if (!Virtual.bActive || !PageShader || !MarkShader || !FillShader || !EnsureVirtualShadowResources(CL))
        {
            return;
        }

        const uint32 PoolPages = Res.PoolPages;

        // This slot's last frame finished on the GPU before the slot could be reused, so its counters are settled.
        RHI::FUniqueGPUAllocation& Readback = Res.StatsReadback[CurrentFrameSlot];
        if (Readback.Gpu == 0)
        {
            Readback = RHI::Malloc(sizeof(uint32) * kCounterSlots, RHI::kDefaultAlign, RHI::EMemoryType::CPURead);
            RHI::SetDebugName(Readback.Gpu, "Readback.VirtualShadow");
            if (Readback.Cpu != nullptr)
            {
                Memory::Memzero(Readback.Cpu, sizeof(uint32) * kCounterSlots);
            }
        }
        else if (const uint32* Counters = Readback.CpuAs<const uint32>())
        {
            LUMINA_PROFILE_VALUE("Shadows/VirtualPagesRequested", (int64)Counters[kRequestedCount]);
            LUMINA_PROFILE_VALUE("Shadows/VirtualPagesDrawn",     (int64)Counters[kStaticCount]);
            LUMINA_PROFILE_VALUE("Shadows/VirtualPagesResident",  (int64)(PoolPages - Math::Min(Counters[kFreeCount], PoolPages)));
            LUMINA_PROFILE_VALUE("Shadows/VirtualPageFailures",   (int64)Counters[kAllocFailures]);
            #if !defined(LE_SHIPPING)
            ShadowRedraws.AddPages(TSpan<const uint32>(Counters + kCausePages, VSM_CAUSE_COUNT));
            #endif
            if (Res.SettleFrames > 0u)
            {
                --Res.SettleFrames;
            }
            else
            {
                const uint32 ForRequests = PoolPagesForRequests(Counters[kRequestedCount]);
                const uint32 ForFailures = Counters[kAllocFailures] > 0u ? PoolPages * 2u : 0u;
                Res.WantedPages = Math::Max(Res.WantedPages, Math::Max(ForRequests, ForFailures));
            }
            Res.ComputeRasterDemand = Counters[kComputeRasterCount] + Counters[kComputeRasterCount + 1u];
            LUMINA_PROFILE_VALUE("Shadows/ComputeRasterMeshlets", (int64)Res.ComputeRasterDemand);
        }

        FPagePassPC PC;
        PC.Pages         = { Res.Pages, kTotalPages };
        PC.Levels        = RHI::CopyTransientArray(Virtual.Levels, VSM_MAX_LEVELS);
        PC.Masks         = { Res.Masks, VSM_MAX_LEVELS * VSM_MASK_CELLS_PER_LEVEL };
        PC.FreeStack     = { Res.FreeStack, PoolPages };
        PC.Counters      = { Res.Counters, kCounterSlots };
        PC.StaticList    = { Res.StaticList, PoolPages };
        PC.RequestedList = { Res.RequestedList, PoolPages };
        PC.FillArgs      = { Res.FillArgs, 2u };
        PC.Frame         = Virtual.Frame;
        PC.PoolPages     = PoolPages;
        PC.NewCause      = Res.bNeedsTable ? VSM_CAUSE_RESIZED : VSM_CAUSE_NEW;

        const auto Run = [&](uint32 Mode, uint32 Items)
        {
            PC.Mode = Mode;
            const FUIntVector2 Groups = FoldedGroups(Items);
            DispatchCompute(CL, PageShader, PC, Groups.x, Groups.y);
            ComputeToCompute(CL);
        };

        {
            SCENE_GPU_SCOPE(CL, "Reset Pages");
            if (Res.bNeedsTable)
            {
                Run(kModeInitialize, Math::Max(kTotalPages, PoolPages));
                Res.bNeedsTable = false;
            }
            Run(kModeReset, 1u);
        }

        if (!Virtual.Touches.IsEmpty())
        {
            SCENE_GPU_SCOPE(CL, "Invalidate Pages");
            PC.Touches = RHI::CopyTransientArray(Virtual.Touches.GetData(), Virtual.Touches.Num(),
                [&](FVirtualShadowTouch& Touch) { Touch.Sphere -= FVector4(RenderFrame->Origin.Value, 0.0f); });
            Run(kModeInvalidate, (uint32)Virtual.Touches.Num() * VSM_MAX_LEVELS);
        }

        {
            SCENE_GPU_SCOPE(CL, "Mark Requested Pages");
            const auto Mark = [&](const FSceneImage& Depth, const FMatrix4& ScreenToWorld, const FSceneGlobalData& Globals)
            {
                FMarkPC Args;
                Args.ScreenToWorld  = ScreenToWorld;
                Args.CameraPosition = Globals.CameraData.Location;
                Args.Pages          = PC.Pages;
                Args.Depth          = (uint32)Depth.GetResourceID();
                Args.ScreenW        = Depth.GetSizeX();
                Args.ScreenH        = Depth.GetSizeY();
                Args.Frame          = Virtual.Frame;
                Args.MarginTexels   = kMarkMarginTexels;
                DispatchCompute(CL, MarkShader, Args, RenderUtils::GetGroupCount(Args.ScreenW, VSM_MARK_GROUP_SIZE),
                                RenderUtils::GetGroupCount(Args.ScreenH, VSM_MARK_GROUP_SIZE));

                Args.FogReach = IsOrthographicView(Globals) ? 0.0f : SunShadowedFogReach(Frame, Globals.CameraData.Projection);
                if (Args.FogReach > 0.0f)
                {
                    Args.Stride       = kFogRayStride;
                    Args.MarginTexels = kFogMarginTexels;
                    DispatchCompute(CL, MarkShader, Args, RenderUtils::GetGroupCount(Args.ScreenW, Args.Stride * VSM_MARK_GROUP_SIZE),
                                    RenderUtils::GetGroupCount(Args.ScreenH, Args.Stride * VSM_MARK_GROUP_SIZE));
                }
            };

            const FCameraData& Camera = Frame.SceneGlobalData.CameraData;
            Mark(GetNamedImage(ENamedImage::DepthAttachment), Camera.InverseView * Camera.InverseProjection, Frame.SceneGlobalData);

            // An interactive view beside the main one samples the same pages, so its last frame's depth asks for them too.
            for (const FFrameData::FCaptureViewData& Capture : Frame.Views.CaptureViews)
            {
                const FSceneView& View = SceneViews[Capture.SceneViewIndex];
                if (View.bInteractive && View.bEnabled && Capture.bHasLastDepth)
                {
                    const FCameraData& Last = Capture.SceneGlobalData.CameraData;
                    Mark(View.Images[(int)ENamedImage::DepthAttachment], Math::Inverse(Last.PrevViewProjection), Capture.SceneGlobalData);
                }
            }
            ComputeToCompute(CL);
        }

        {
            SCENE_GPU_SCOPE(CL, "Allocate Pages");
            Run(kModeCount, kTotalPages);
            Run(kModeRelease, kTotalPages);
            Run(kModeAllocate, kTotalPages);
            Run(kModeFinish, 1u);
        }

        {
            SCENE_GPU_SCOPE(CL, "Build Page Masks");
            Run(kModeMaskBase, kTotalPages);
            Run(kModeMaskTop, VSM_MAX_LEVELS * VSM_PAGE_GROUP_SIZE);
        }

        // Fresh and invalidated static pages start at the far plane before the raster fills them.
        SCENE_GPU_SCOPE(CL, "Clear Static Pages");
        FFillPC Fill;
        Fill.Pages     = PC.Pages;
        Fill.List      = PC.StaticList;
        Fill.Counters  = PC.Counters;
        Fill.Pool      = (uint32)Res.Pool.GetMipUAVIndex(0);
        Fill.CountSlot = kStaticCount;
        DispatchComputeIndirect(CL, FillShader, Fill, RHI::FGPURange{ Res.FillArgs.Gpu, sizeof(FUIntVector4) });
        RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::Compute | EStageFlags::PixelShader | EStageFlags::Transfer);
        RHI::CmdMemcpy(CL, { Readback.Gpu, sizeof(uint32) * kCounterSlots }, { Res.Counters.Gpu, sizeof(uint32) * kCounterSlots });
    }

    void FDefaultSceneRenderer::VirtualShadowRasterPass(RHI::FCmdListH CL)
    {
        using namespace SceneRendererVirtualShadowInternal;

        const FFrameData& Frame = *RenderFrame;
        const auto& Virtual = Frame.Lighting.VirtualShadow;
        auto& Res = VirtualShadowResources;
        static const FShaderH PixelShader = FShaderLibrary::Get("VirtualShadowPixel.slang");
        static const FShaderH FillShader  = FShaderLibrary::Get("VirtualShadowFill.slang");
        if (!Virtual.bActive || !Res.bInitialized || Virtual.ViewBase == Constants::kIndexNoneU32 || !PixelShader || !FillShader
            || Virtual.ShadowDataBase == Constants::kIndexNone)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Virtual Shadows");

        static const FShaderH ComputeRasterShader = FShaderLibrary::Get("VirtualShadowComputeRaster.slang");
        const bool bComputeRaster = ComputeRasterShader && Res.bComputeRasterActive;
        const auto ComputeRaster = [&](bool bStatic)
        {
            struct FComputeRasterPC
            {
                RHI::TGPUSpan<FUIntVector2> List;
                RHI::TGPUSpan<uint32>       Cursors;
                uint32                      bStatic = 0u;
                uint32                      _Pad0 = 0u;
                uint32                      _Pad1 = 0u;
                uint32                      _Pad2 = 0u;
            } PC;
            static_assert(sizeof(FComputeRasterPC) == 48, "FComputeRasterPC must match VirtualShadowComputeRaster.slang.");

            SCENE_GPU_SCOPE(CL, bStatic ? "Compute Raster Static" : "Compute Raster Dynamic");
            PC.List            = { Res.ComputeRasterList, 2u * VSM_COMPUTE_RASTER_CAPACITY };
            PC.Cursors         = GetVirtualShadowComputeCursors();
            PC.bStatic        = bStatic ? 1u : 0u;
            DispatchCompute(CL, ComputeRasterShader, PC, VSM_COMPUTE_RASTER_GROUPS, 1u, 1u);
            RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::Compute | EStageFlags::PixelShader);
        };

        const RHI::FRect   Full{ 0, (int32)VSM_VIRTUAL_SIZE, 0, (int32)VSM_VIRTUAL_SIZE };
        const FUIntVector2 Extent(VSM_VIRTUAL_SIZE, VSM_VIRTUAL_SIZE);

        // A compute pass, so it lists the point casters before the static layer's render pass opens.
        CullImpostorShadows(CL);

        // The static views draw into the static layer, then the requested pages copy it into the dynamic layer the movers draw over.
        for (uint32 Split = 0u; Split < 2u; ++Split)
        {
            FShadowViewRun& ViewRun = ShadowViewRunScratch;
            ViewRun.Reset();
            for (uint32 Level = Virtual.FirstLevel; Level <= Virtual.LastLevel; ++Level)
            {
                const uint32 View = Virtual.ViewBase + Split * Virtual.NumLevelViews + (Level - Virtual.FirstLevel);
                ViewRun.Add(View, Virtual.ShadowDataBase + (int32)(Level / 6u), (int32)(Level % 6u), Full);
            }

            RHI::FRenderPassDesc Pass;
            Pass.RenderArea = Extent;
            SCENE_GPU_SCOPE(CL, Split == 0u ? "Static Layer" : "Dynamic Layer");
            RHI::CmdBeginRenderPass(CL, Pass);

            if (!DrawShadowViewsTogether(CL, ViewRun, PixelShader, EFormat::UNKNOWN))
            {
                for (uint32 OpaqueIdx : Frame.Geometry.OpaqueDrawList)
                {
                    const FMeshDrawCommand& Batch = Frame.Geometry.DrawCommands[OpaqueIdx];
                    const bool bUseMesh = BindShadowBatchPipeline(CL, Batch, PixelShader, nullptr, EFormat::UNKNOWN);
                    for (int32 v = 0; v < ViewRun.Views.Num(); ++v)
                    {
                        RHI::CmdSetViewport(CL, Full);
                        RHI::CmdSetScissor(CL, Full);
                        DrawShadowBatch(CL, Batch, bUseMesh, ViewRun.FirstCullView + (uint32)v, ViewRun.Views[v].ShadowDataIndex,
                                        ViewRun.Views[v].ViewIndex, Extent);
                    }
                }
            }
            // Particles move every frame, so they draw only over the dynamic layer, while impostor points never move.
            if (Split == 1u)
            {
                ParticleShadowCasters(CL, Virtual.ShadowDataBase, Virtual.FirstLevel, Virtual.LastLevel);
            }
            else
            {
                DrawImpostorShadows(CL);
            }
            RHI::CmdEndRenderPass(CL);

            if (Split == 0u)
            {
                RHI::CmdBarrier(CL, EStageFlags::PixelShader, EStageFlags::Compute);
                if (bComputeRaster)
                {
                    ComputeRaster(/*bStatic*/ true);
                }
                SCENE_GPU_SCOPE(CL, "Copy Static Pages");
                FFillPC Fill;
                Fill.Pages     = { Res.Pages, kTotalPages };
                Fill.List      = { Res.RequestedList, Res.PoolPages };
                Fill.Counters  = { Res.Counters, kCounterSlots };
                Fill.Pool      = (uint32)Res.Pool.GetMipUAVIndex(0);
                Fill.CountSlot = kRequestedCount;
                Fill.bCopy     = 1u;
                DispatchComputeIndirect(CL, FillShader, Fill, RHI::FGPURange{ Res.FillArgs.Gpu + sizeof(FUIntVector4), sizeof(FUIntVector4) });
                RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::PixelShader);
            }
            else
            {
                if (bComputeRaster)
                {
                    RHI::CmdBarrier(CL, EStageFlags::PixelShader, EStageFlags::Compute);
                    ComputeRaster(/*bStatic*/ false);
                }

                // The page pass read the counters back before the cull filled these, and an inactive frame still needs its demand.
                if (Res.bComputeRasterCounting)
                {
                    const uint64 CountOffset = kComputeRasterCount * sizeof(uint32);
                    // Transfer too, since the page pass copied the whole block over these same words earlier in the frame.
                    RHI::CmdBarrier(CL, EStageFlags::Compute | EStageFlags::Transfer, EStageFlags::Transfer);
                    RHI::CmdMemcpy(CL, { Res.StatsReadback[CurrentFrameSlot].Gpu + CountOffset, 2u * sizeof(uint32) },
                                   { Res.Counters.Gpu + CountOffset, 2u * sizeof(uint32) });
                }
            }
        }
        Barriers::RasterToRead(CL);
    }
}
