#include "RuntimePCH.h"
#include "SceneRendererInternal.h"
#include "FileSystem/FileSystem.h"
#include "Platform/Time/PlatformTime.h"
#include "Renderer/SMAA/AreaTex.h"
#include "Renderer/SMAA/SearchTex.h"
#include "Renderer/LTC/LTCTables.h"
#include "Tools/Import/TextureImport.h"
#include <bit>

namespace Lumina
{

    #if !defined(LE_SHIPPING)
    // Development only. Off is for measuring; on is what proves no pass reads memory nothing wrote.
    static TConsoleVar CVarPoisonUninitializedBuffers("r.Buffers.PoisonUninitialized", true,
        "Fill a grown scene buffer with a poison pattern so a read of unwritten memory shows as garbage.");
    static constexpr uint32 kUninitializedBufferPoison = 0xDEADBEEFu;
    #endif

    namespace
    {
        FScenePipelineCache& ScenePipelines() { return Render().GetScenePipelineCache(); }
    }

    FDefaultSceneRenderer::FDefaultSceneRenderer(CWorld* InWorld)
        : IRenderScene(InWorld)
        , ShadowAtlas(FShadowAtlasConfig())
    {
    }

        void FDefaultSceneRenderer::Init()
    {
        LUMINA_MEMORY_SCOPE("Render Scene");

        RHI::WaitDeviceIdle();

        // Pipelines outlive a world, so a new one is a natural point to drop those a shader recompile orphaned.
        ScenePipelines().PurgeStale();

        // Shared (view-independent) buffers + images first.
        InitBuffers();

        InitSharedResources();

        AppliedIBLResolution = FIBLBakeResolution{};
        InitSkyCube(AppliedIBLResolution.SkyCube);
        InitIBLConvolutionTargets(AppliedIBLResolution);

        SceneViews.Reserve(MaxSceneViews);

        // Primary view (index 0) tracks the swapchain size.
        AddSceneView(Windowing::GetPrimaryWindowHandle()->GetExtent(), /*bPrimary*/ true);
        // So what the world draws while it starts up has somewhere to go before the first extract.
        RefreshViewSettings();

        SwapchainResizedHandle = FRenderManager::OnSwapchainResized.AddMember(this, &FDefaultSceneRenderer::SwapchainResized);

        if (World != nullptr)
        {
            ECS::FRegistry& Registry = World->GetEntityRegistry();

            ScenePrimitives.Reset();
            LightSet.Attach(Registry);
            AttachRecordSets(Registry);
        }
    }

    FDefaultSceneRenderer::FSceneView& FDefaultSceneRenderer::AddSceneView(const FUIntVector2& Size, bool bPrimary)
    {
        SceneViews.Emplace();
        FSceneView& View = SceneViews.Last();
        View.bIsPrimary  = bPrimary;
        View.DisplaySize = Math::Max(Size, FUIntVector2(1));
        // Captures and probe faces render at their own size with nothing to upscale them.
        View.Upscaler    = bPrimary ? SelectUpscaler() : nullptr;
        View.Size        = bPrimary ? Upscaling::ScaleExtent(View.DisplaySize, ComputeRenderScales(View.DisplaySize, View.Upscaler).Largest) : View.DisplaySize;

        InitViewImages(View);

        return View;
    }

    int32 FDefaultSceneRenderer::RegisterCaptureView(const FUIntVector2& Size)
    {
        const FUIntVector2 ClampedSize = Math::Max(Size, FUIntVector2(1));
        int32 Released = -1;
        for (int32 i = 1; i < SceneViews.Num(); ++i)
        {
            FSceneView& View = SceneViews[i];
            if (View.bEnabled || View.bReservedForProbeBake || View.bCapturePool)
            {
                continue;
            }
            if (View.Size == ClampedSize)
            {
                View.bReleasePending = false;
                return i;
            }
            if (Released < 0 && View.Size == FUIntVector2(0u))
            {
                Released = i;
            }
        }

        if (Released >= 0)
        {
            FSceneView& View = SceneViews[Released];
            View.Size        = ClampedSize;
            View.DisplaySize = ClampedSize;
            InitViewImages(View);
            return Released;
        }

        if (static_cast<uint32>(SceneViews.Num()) >= MaxSceneViews)
        {
            return -1;
        }

        const int32 Handle = SceneViews.Num();
        AddSceneView(ClampedSize, /*bPrimary*/ false);
        return Handle;
    }

    bool FDefaultSceneRenderer::SetCaptureView(int32 Handle, const FViewVolume& View, bool bEnabled, const SSceneViewSettings* Settings, bool bInteractive)
    {
        if (Handle <= 0 || Handle >= SceneViews.Num())
        {
            return false;
        }
        SceneViews[Handle].PendingViewVolume = View;
        SceneViews[Handle].bEnabled          = bEnabled;
        SceneViews[Handle].bInteractive      = bInteractive;
        SceneViews[Handle].PendingSettings   = Settings != nullptr ? TOptional<SSceneViewSettings>(*Settings) : TOptional<SSceneViewSettings>();
        return true;
    }

    void FDefaultSceneRenderer::ForEachExtraView(TFunctionRef<void(const FViewVolume&, const SSceneViewSettings&)> Visit) const
    {
        for (const FSceneView& View : SceneViews)
        {
            if (!View.bIsPrimary && View.bEnabled && View.PendingSettings.IsSet())
            {
                Visit(View.PendingViewVolume, *View.PendingSettings);
            }
        }
    }

    void FDefaultSceneRenderer::SetDebugTextTopInset(float Pixels, int32 ViewHandle)
    {
        if (ViewHandle >= 0 && ViewHandle < SceneViews.Num())
        {
            SceneViews[ViewHandle].DebugTextTopInset = Pixels;
        }
    }

    FDebugDrawRenderer* FDefaultSceneRenderer::GetDebugDraw(ESceneOverlay Overlay)
    {
        return EnumHasAnyFlags(ShownOverlays, Overlay) ? DebugSinks[SceneOverlayIndex(Overlay)].get() : nullptr;
    }

    void FDefaultSceneRenderer::BeginDebugDraw()
    {
        for (const TUniquePtr<FDebugDrawRenderer>& Sink : DebugSinks)
        {
            if (Sink != nullptr)
            {
                Sink->BeginFrame();
            }
        }
    }

    void FDefaultSceneRenderer::CloseDebugDraw()
    {
        for (const TUniquePtr<FDebugDrawRenderer>& Sink : DebugSinks)
        {
            if (Sink != nullptr)
            {
                Sink->CloseFrame();
            }
        }
    }

    void FDefaultSceneRenderer::ReleaseCaptureView(int32 Handle)
    {
        if (Handle <= 0 || Handle >= SceneViews.Num() || SceneViews[Handle].bCapturePool || SceneViews[Handle].bReservedForProbeBake)
        {
            return;
        }
        SceneViews[Handle].bEnabled        = false;
        SceneViews[Handle].bReleasePending = true;
    }

    int32 FDefaultSceneRenderer::GetCaptureDisplayResourceID(int32 Handle) const
    {
        if (Handle <= 0 || Handle >= SceneViews.Num())
        {
            return -1;
        }
        return SceneViews[Handle].Output.GetResourceID();
    }

    void FDefaultSceneRenderer::InitSharedResources()
    {
        FSharedRenderResources& Shared = Render().GetSharedRenderResources();

        if (!Shared.bInitialized)
        {
            BakeBRDFLUT();

            Shared.SMAAArea = RHI::Textures::Create(RHI::FManagedTextureDesc{ .Width = AREATEX_WIDTH, .Height = AREATEX_HEIGHT, .Format = EFormat::RG8_UNORM,
                                                                        .DebugName = "Shared.SMAAArea" });
            RHI::Textures::Upload(Shared.SMAAArea, 0, areaTexBytes, AREATEX_SIZE, AREATEX_WIDTH);

            Shared.SMAASearch = RHI::Textures::Create(RHI::FManagedTextureDesc{ .Width = SEARCHTEX_WIDTH, .Height = SEARCHTEX_HEIGHT, .Format = EFormat::R8_UNORM,
                                                                          .DebugName = "Shared.SMAASearch" });
            RHI::Textures::Upload(Shared.SMAASearch, 0, searchTexBytes, SEARCHTEX_SIZE, SEARCHTEX_WIDTH);

            Shared.LTCMatrix = RHI::Textures::Create(RHI::FManagedTextureDesc{ .Width = LTC::kTableSize, .Height = LTC::kTableSize, .Format = EFormat::RGBA32_FLOAT,
                                                                         .DebugName = "Shared.LTCMatrix" });
            RHI::Textures::Upload(Shared.LTCMatrix, 0, LTC::kMatrixTable, sizeof(LTC::kMatrixTable), LTC::kTableSize);

            Shared.LTCAmplitude = RHI::Textures::Create(RHI::FManagedTextureDesc{ .Width = LTC::kTableSize, .Height = LTC::kTableSize, .Format = EFormat::RG32_FLOAT,
                                                                            .DebugName = "Shared.LTCAmplitude" });
            RHI::Textures::Upload(Shared.LTCAmplitude, 0, LTC::kAmplitudeTable, sizeof(LTC::kAmplitudeTable), LTC::kTableSize);

            #if USING(WITH_EDITOR)
            const FString Dir = Paths::GetEngineResourceDirectory();
            const char* IconFiles[FSharedRenderResources::kEditorIconCount] =
            {
                "/Textures/PointLight.png", "/Textures/DirectionalLight.png", "/Textures/SkyLight.png",
                "/Textures/SpotLight.png", "/Textures/CameraIcon.png", "/Textures/PersonIcon.png",
                "/Textures/Molecule.png", "/Textures/AudioSource.png", "/Textures/AudioListener.png",
                "/Textures/TerrainModifier.png"
            };
            for (int i = 0; i < FSharedRenderResources::kEditorIconCount; ++i)
            {
                if (auto Imported = Import::Textures::ImportTexture(Dir + IconFiles[i], false))
                {
                    const FString IconName = FString("Shared.EditorIcon") + IconFiles[i];
                    Shared.EditorIcons[i] = RHI::Textures::Create(RHI::FManagedTextureDesc
                    {
                        .Width  = Imported->Dimensions.x,
                        .Height = Imported->Dimensions.y,
                        .Format = Imported->Format,
                        .DebugName = *IconName
                    });
                    RHI::Textures::Upload(Shared.EditorIcons[i], 0, Imported->Pixels.GetData(), Imported->Pixels.Num(), Imported->Dimensions.x);
                }
                else
                {
                    LOG_WARN("Editor icon '{}' failed to import; its billboard draws blank.", IconFiles[i]);
                }
            }
            #endif

            Shared.bInitialized = true;
        }

        auto Alias = [](const RHI::FManagedTexture& Managed, EFormat Format, const FUIntVector2& Extent)
        {
            FSceneImage Image;
            Image.Texture        = Managed.Texture;
            Image.SampledSlot    = Managed.SampledSlot;
            Image.Desc.Type      = RHI::ETextureType::Tex2D;
            Image.Desc.Dimension = FUIntVector3(Extent.x, Extent.y, 1);
            Image.Desc.Format    = Format;
            return Image;
        };

        FSharedRenderResources& SharedNow = Render().GetSharedRenderResources();
        NamedImages[(int)ENamedImage::BRDFLut]    = Alias(SharedNow.BRDFLut, EFormat::RG16_FLOAT, FUIntVector2(256, 256));
        NamedImages[(int)ENamedImage::BRDFLut].MipUAVSlots.Add(SharedNow.BRDFLutUAV);
        NamedImages[(int)ENamedImage::SMAAArea]   = Alias(SharedNow.SMAAArea, EFormat::RG8_UNORM, FUIntVector2(AREATEX_WIDTH, AREATEX_HEIGHT));
        NamedImages[(int)ENamedImage::SMAASearch] = Alias(SharedNow.SMAASearch, EFormat::R8_UNORM, FUIntVector2(SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT));

        #if USING(WITH_EDITOR)
        const ENamedImage IconSlots[FSharedRenderResources::kEditorIconCount] =
        {
            ENamedImage::PointLightIcon, ENamedImage::DirectionalLightIcon, ENamedImage::SkyLightIcon,
            ENamedImage::SpotLightIcon, ENamedImage::CameraIcon, ENamedImage::CharacterIcon,
            ENamedImage::ParticleSystemIcon, ENamedImage::AudioSourceIcon, ENamedImage::AudioListenerIcon,
            ENamedImage::TerrainModifierIcon
        };
        for (int i = 0; i < FSharedRenderResources::kEditorIconCount; ++i)
        {
            NamedImages[(int)IconSlots[i]] = Alias(SharedNow.EditorIcons[i], EFormat::RGBA8_UNORM, FUIntVector2(1, 1));
        }
        #endif

        NameOwnedImages(NamedImages);
    }

    FDefaultSceneRenderer::~FDefaultSceneRenderer()
    {
        JoinInstanceBlockBounds();
        RHI::WaitDeviceIdle();

        FRenderManager::OnSwapchainResized.Remove(SwapchainResizedHandle);

        if (!SceneViews.IsEmpty() && SceneViews[0].Upscaler != nullptr)
        {
            SceneViews[0].Upscaler->ReleaseViewResources(this);
        }
        SceneViews.Reset();

        if (World != nullptr)
        {
            ScenePrimitives.Reset();
            LightSet.Detach();
            DetachRecordSets();
        }
    }

    void FDefaultSceneRenderer::PrepareRender(uint8 /*FrameIndex*/)
    {
        LUMINA_PROFILE_SCOPE();

        FFrameData& Frame = FrameData;
        if (!Frame.bExtractedThisFrame)
        {
            return;
        }

        SyncIBLResolution(Frame.Volumetrics.IBLResolution);

        // Same reason, since the scratch cube may need resizing for this frame's bake.
        if (Frame.ReflectionProbes.BakingProbe >= 0)
        {
            SyncProbeCaptureCube(Frame.ReflectionProbes.BakeFaceSize);
        }
    }

    namespace
    {
        // High and Ultra reflections keep sixteen bits per normal axis, since ten band every reflection on a mirror coat.
        EFormat GBufferNormalFormat()
        {
            const CRendererSettings* Settings = GetDefault<CRendererSettings>();
            return Settings != nullptr && Settings->ReflectionQuality >= EReflectionQuality::High ? EFormat::RGBA16_UNORM : EFormat::R10G10B10A2_UNORM;
        }

        TConsoleVar<bool> CVarAsyncCompute(
            "r.AsyncCompute",
            true,
            "Run the GTAO trace on the async compute queue, overlapping the shadow raster.");

        bool IsAsyncComputeEnabled()
        {
            return CVarAsyncCompute.GetValue() && RHI::GetDeviceCaps().bAsyncCompute;
        }

        TConsoleVar<bool> CVarAsyncFrameCull(
            "r.AsyncCompute.FrameCull",
            true,
            "Run the frame-head GPU cull on the compute queue, where it overlaps the previous frame's shading.");
    }

    void FDefaultSceneRenderer::RenderView(uint8 FrameIndex)
    {
        LUMINA_PROFILE_SCOPE();
        LUMINA_MEMORY_SCOPE("Render Scene");

        const uint8 Slot = (uint8)(FrameIndex % RHI::kFramesInFlight);
        RenderFrame = &FrameData;
        FFrameData& Frame = FrameData;

        if (!Frame.bExtractedThisFrame)
        {
            // Nothing has composited yet, so the viewport is showing undefined Output contents.
            if (FramesComposited == 0 && !bWarnedNoComposite)
            {
                bWarnedNoComposite = true;
                LOG_WARN("RenderView skipped before any frame composited (no extract this frame); ticking={}, "
                         "suspended={}. The viewport reads its cleared Output until a frame lands.",
                         World != nullptr && World->IsTickingThisFrame(),
                         World != nullptr && World->IsSuspended());
            }
            RenderFrame = nullptr;
            return;
        }

        PrewarmRecordedPipelines();

        CurrentFrameSlot = Slot;

        // Advanced before the first PointAtView so every view this frame stamps the same tick.
        ++OptionalImageTick;

        // BuildViewSceneRoot publishes its address to the primary view's shaders, so a regrow lands before any pass writes.
        EnsureStreamingFeedbackBuffer();

        // IBL cube reconciliation already ran serially in PrepareRender (it issues WaitDeviceIdle).

        PointAtView(SceneViews[0]);
        CurrentCameraEarlyView = 0u;                                // primary's early/frustum cull view

        LUMINA_PROFILE_VALUE("View/Width",  GetNamedImage(ENamedImage::DepthAttachment).GetSizeX());
        LUMINA_PROFILE_VALUE("View/Height", GetNamedImage(ENamedImage::DepthAttachment).GetSizeY());

        Frame.SceneGlobalData.CullData.PyramidWidth      = (float)GetNamedImage(ENamedImage::DepthPyramid).GetSizeX();
        Frame.SceneGlobalData.CullData.PyramidHeight     = (float)GetNamedImage(ENamedImage::DepthPyramid).GetSizeY();
        Frame.SceneGlobalData.CullData.DepthPyramidIndex = (uint32)GetNamedImage(ENamedImage::DepthPyramid).GetResourceID();

        DropStaleFrozenOcclusion(Frame);

#if !defined(LE_SHIPPING)
        if (RHI::IsCollectingStats())
        {
            RHI::GetLastFrameCommandCounts(RenderStats.NumDraws, RenderStats.NumDispatches);
        }
#endif

        FFrameSegments Segments = BeginFrameSegments(Frame);
        RenderGeometrySegment(Segments);
        BeginComputeSegment(Segments);
        RenderComputeSegment(Segments);
        BeginOverlapSegment(Segments);
        RenderOverlapSegment(Segments);
        BeginShadingSegment(Segments);
        RenderShadingSegment(Segments);
        BeginPostSegment(Segments);
        RenderPostSegment(Segments);
        SubmitFrameSegments(Segments);

        if (FramesComposited == 0)
        {
            LOG_TRACE("First frame composited into Output ({}x{}, slot {}).",
                      SceneViews[0].Size.x, SceneViews[0].Size.y, SceneViews[0].Output.GetResourceID());
        }
        ++FramesComposited;

        RenderFrame = nullptr;
    }

    FDefaultSceneRenderer::FFrameSegments FDefaultSceneRenderer::BeginFrameSegments(const FFrameData& Frame)
    {
        LUMINA_PROFILE_SCOPE();
        FFrameSegments Segments;
        Segments.CL                = RHI::OpenCommandList(RHI::EQueueType::Graphics);
        // Compute carries only the GTAO trace, and without it the queue handoff costs more than the overlap it buys.
        Segments.bAsyncCompute     = IsAsyncComputeEnabled() && IsGTAOEnabled();
        Segments.bCullOnCompute    = Segments.bAsyncCompute && ShouldCullOnCompute(Frame);
        Segments.bLateSceneReaders = !Frame.Views.CaptureViews.IsEmpty() || Frame.ReflectionProbes.BakingProbe >= 0
                                  || HasRenderCallbacks(ERenderStage::AfterPostProcess) || HasRenderCallbacks(ERenderStage::Overlay);
        bVirtualShadowsThisFrame = false;

        Segments.CullCL = Segments.CL;
        if (Segments.bCullOnCompute)
        {
            LUMINA_PROFILE_SECTION("Async Compute Handoff");
            Segments.CullCL = RHI::OpenCommandList(RHI::EQueueType::Compute);
            RHI::CmdBeginMarker(Segments.CullCL, "RenderView Frame Cull");
        }

        BeginFrameScratch(Segments.CullCL, Frame);
        GrassCursorCursor = 0;
        return Segments;
    }

    void FDefaultSceneRenderer::RenderGeometrySegment(FFrameSegments& Segments)
    {
        LUMINA_PROFILE_SCOPE();
        RHI::FCmdListH  CL             = Segments.CL;
        RHI::FCmdListH  CullCL         = Segments.CullCL;
        const bool      bCullOnCompute = Segments.bCullOnCompute;

        RHI::CmdBeginMarker(CL, "RenderView Geometry");
        OpenResizedImages(CL, *CurrentView);

        if (FUIManager* Pages = FUIManager::TryGet())
        {
            // World-space widget RTs rasterize before the scene's widget pass samples them.
            SCENE_GPU_SCOPE(CL, "UI Widgets");
            Pages->RenderWidgets(*World, CL);
        }

        ResetPass_Render(CL);

        {
            SCENE_GPU_SCOPE(CullCL, "Compile Draw Commands");
            CompileDrawCommands_Render(CullCL);
        }

        if (bCullOnCompute)
        {
            LUMINA_PROFILE_SECTION("Async Compute Handoff");
            RHI::CmdEndMarker(CullCL);
            RHI::CmdSetSharedRoots(CL, SceneBindings);
        }

        PrepareSceneColorForCallbacks(CL);
        RunRenderCallbacks(CL, ERenderStage::FrameStart);

        AtmosphereLUTPass(CL);
        {
            // On graphics, since the sky pass below reads the same LUTs before the compute queue is waited on.
            SCENE_GPU_SCOPE(CL, "Aerial Perspective");
            AerialPerspectivePass(CL);
        }
        SkyCubeCapturePass(CL);
        TexturePaintPass(CL);
        TerrainUpdatePass(CL);
        VirtualTexturePass(CL);
        TerrainCullPass(CL);


        SkinningPass(CL);

        {
            SCENE_GPU_SCOPE(CL, "VisBuffer Early");
            VisBufferPass(CL, CurrentCameraEarlyView, /*bClear*/ true, ECullPhase::Early);
        }
        // Merged before the pyramid, so the late cull occludes against what compute drew as well.
        VisBufferComputeRasterPass(CL, /*bLate*/ false);

        // Before the pyramid, so custom geometry occludes the late cull like terrain does.
        CallbackDepthPass(CL);

        if (!FrameSettings.bFreezeCulling)
        {
            SCENE_GPU_SCOPE(CL, "Depth Pyramid (Mid)");
            DepthPyramidPass(CL);
        }

        MeshletCullPass(CL, EMeshletSlice::Late);

        {
            SCENE_GPU_SCOPE(CL, "VisBuffer Late");
            VisBufferPass(CL, CurrentCameraEarlyView, /*bClear*/ false, ECullPhase::Late);
        }
        VisBufferComputeRasterPass(CL, /*bLate*/ true);

        CustomDepthStencilPass(CL);

        // Shadow levels cull only now, against the pages the finished depth asks for, and ahead of GTAO so it cannot starve them.
        if (bVirtualShadowsThisFrame)
        {
            {
                SCENE_GPU_SCOPE(CL, "Virtual Shadow Pages");
                VirtualShadowPagePass(CL);
            }
            SCENE_GPU_SCOPE(CL, "Shadow Meshlet Cull");
            MeshletCullPass(CL, EMeshletSlice::Late, /*bShadowPhase*/ true);
        }
        #if !defined(LE_SHIPPING)
        RenderStatsPass(CL);
        #endif
        CopyCullTotalsForReadback(CL);

        // GTAO's prefilter is the last reader of depth before shading, so compute only ever needs GTAO's own working depth.
        Segments.bGTAOPrefiltered = GTAOPass(CL, EGTAOStage::Prefilter);
        if (Segments.bGTAOPrefiltered)
        {
            Segments.ToCompute.Add(GetNamedImage(ENamedImage::GTAOWorkingDepth).Texture);
        }

        // On graphics before the working depth goes to compute, and long before the lighting reads it.
        if (Segments.bGTAOPrefiltered && IsScreenSpaceGITraced())
        {
            SCENE_GPU_SCOPE(CL, "Screen Space GI");
            ScreenSpaceGIPass(CL);
        }
        else
        {
            // A skipped frame, such as a camera cut, leaves the accumulation describing a view that is gone.
            CurrentView->bScreenSpaceGIAccumValid = false;
        }
    }

    void FDefaultSceneRenderer::BeginComputeSegment(FFrameSegments& Segments)
    {
        Segments.ComputeCL = Segments.CL;
        if (!Segments.bAsyncCompute)
        {
            return;
        }

        LUMINA_PROFILE_SECTION("Async Compute Handoff");
        for (RHI::FTextureH Texture : Segments.ToCompute)
        {
            RHI::CmdReleaseTexture(Segments.CL, Texture, RHI::EQueueType::Compute);
        }
        RHI::CmdEndMarker(Segments.CL);
        Segments.GeometryCL = Segments.CL;

        Segments.ComputeCL = RHI::OpenCommandList(RHI::EQueueType::Compute);
        RHI::CmdSetSharedRoots(Segments.ComputeCL, SceneBindings);
        RHI::CmdBeginMarker(Segments.ComputeCL, "RenderView Async Compute");
        for (RHI::FTextureH Texture : Segments.ToCompute)
        {
            RHI::CmdAcquireTexture(Segments.ComputeCL, Texture, RHI::EQueueType::Graphics);
        }
    }

    void FDefaultSceneRenderer::RenderComputeSegment(FFrameSegments& Segments)
    {
        LUMINA_PROFILE_SCOPE();
        // Only what graphics reads goes back; GTAO's scratch images stay on compute and are rewritten each frame.
        if (Segments.bGTAOPrefiltered && GTAOPass(Segments.ComputeCL, EGTAOStage::Trace))
        {
            Segments.ToGraphics.Add(GetNamedImage(ENamedImage::GTAOBlur).Texture);
        }
    }

    void FDefaultSceneRenderer::BeginOverlapSegment(FFrameSegments& Segments)
    {
        if (!Segments.bAsyncCompute)
        {
            return;
        }

        LUMINA_PROFILE_SECTION("Async Compute Handoff");
        for (RHI::FTextureH Texture : Segments.ToGraphics)
        {
            RHI::CmdReleaseTexture(Segments.ComputeCL, Texture, RHI::EQueueType::Graphics);
        }
        RHI::CmdEndMarker(Segments.ComputeCL);

        Segments.CL = RHI::OpenCommandList(RHI::EQueueType::Graphics);
        RHI::CmdSetSharedRoots(Segments.CL, SceneBindings);
        RHI::CmdBeginMarker(Segments.CL, "RenderView Overlap");
    }

    void FDefaultSceneRenderer::RenderOverlapSegment(FFrameSegments& Segments)
    {
        LUMINA_PROFILE_SCOPE();
        RHI::FCmdListH CL = Segments.CL;

        // Nothing up to the lighting reads AO, and the light grid is built here because the fog below needs it before the wait.
        {
            SCENE_GPU_SCOPE(CL, "Light Cull");
            LightCullPass(CL);
        }

        PointShadowPass(CL);
        SpotShadowPass(CL);
        VirtualShadowRasterPass(CL);

        WeatherOcclusionPass(CL);
        WeatherInteractionPass(CL);
        GroundFogObstaclePass(CL);
        GroundFogSimPass(CL);

        LightFunctionPass(CL);

        WorldDistanceFieldPass(CL);
        SunFarShadowPass(CL);

        IrradianceConvolutionPass(CL);
        PrefilterEnvMapPass(CL);
        DecalPass(CL);

        // Shares the cloud noise volume with the clouds below, so both stay on the queue that baked it.
        CloudShadowMapPass(CL);

        {
            SCENE_GPU_SCOPE(CL, "Environment");
            EnvironmentPass(CL);
        }

        // Camera-only base for terrain and sky; the material pass then overwrites its own pixels.
        if (IsVelocityWanted())
        {
            SCENE_GPU_SCOPE(CL, "Velocity");
            VelocityPass(CL);
        }

        VisBufferClassifyPass(CL);
        MaterialGBufferPass(CL);
        SunContactShadowPass(CL);
        // After the GBuffer for its smooth normals, which depth alone would facet.
        DistanceFieldAOPass(CL);
        VolumetricCloudPass(CL);
        FroxelInjectPass(CL);
        FroxelIntegratePass(CL);
        FogShaftPass(CL);
        GroundFogMarchPass(CL);

        // Here rather than at the end, since nothing later reads the past and the next frame's cull may rewrite the present after this.
        RHI::CmdBarrier(CL, EStageFlags::Compute | EStageFlags::Transfer, EStageFlags::Transfer | EStageFlags::Compute);
        SnapshotMotionState(CL);
    }

    void FDefaultSceneRenderer::BeginShadingSegment(FFrameSegments& Segments)
    {
        LUMINA_PROFILE_SCOPE();
        RHI::CmdEndMarker(Segments.CL);

        // Its own submission, since the wait on the compute queue belongs only to the work that reads its outputs.
        if (Segments.bAsyncCompute)
        {
            LUMINA_PROFILE_SECTION("Async Compute Handoff");
            // The retained re-send and its staging fills have to land before the first segment runs.
            WaitDeferredStageFills();

            // The cull waits for last frame's readers of what it rewrites, and the geometry waits for the cull.
            RHI::FSemaphoreInfo CullWait = {};
            if (Segments.bCullOnCompute)
            {
                const RHI::FSemaphoreInfo Gate = { RHI::GetQueueTimeline(RHI::EQueueType::Graphics), FrameCullGateValue };
                const uint64 CullValue = RHI::Submit(RHI::EQueueType::Compute, TSpan<const RHI::FCmdListH>{&Segments.CullCL, 1},
                                                     FrameCullGateValue != 0 ? TSpan<const RHI::FSemaphoreInfo>{&Gate, 1}
                                                                             : TSpan<const RHI::FSemaphoreInfo>{});
                CullWait = { RHI::GetQueueTimeline(RHI::EQueueType::Compute), CullValue };
            }

            const uint64 GeometryValue = RHI::Submit(RHI::EQueueType::Graphics, TSpan<const RHI::FCmdListH>{&Segments.GeometryCL, 1},
                                                     Segments.bCullOnCompute ? TSpan<const RHI::FSemaphoreInfo>{&CullWait, 1}
                                                                             : TSpan<const RHI::FSemaphoreInfo>{});
            Segments.AsyncComputeWait = { RHI::GetQueueTimeline(RHI::EQueueType::Graphics), GeometryValue };
            const uint64 ComputeValue = RHI::Submit(RHI::EQueueType::Compute, TSpan<const RHI::FCmdListH>{&Segments.ComputeCL, 1},
                                                    TSpan<const RHI::FSemaphoreInfo>{&Segments.AsyncComputeWait, 1});
            Segments.AsyncComputeWait = { RHI::GetQueueTimeline(RHI::EQueueType::Compute), ComputeValue };

            RHI::Submit(RHI::EQueueType::Graphics, TSpan<const RHI::FCmdListH>{&Segments.CL, 1});
            Segments.CL = RHI::OpenCommandList(RHI::EQueueType::Graphics);
            RHI::CmdSetSharedRoots(Segments.CL, SceneBindings);
        }

        RHI::CmdBeginMarker(Segments.CL, "RenderView Shading");
        if (Segments.bAsyncCompute)
        {
            LUMINA_PROFILE_SECTION("Async Compute Handoff");
            for (RHI::FTextureH Texture : Segments.ToGraphics)
            {
                RHI::CmdAcquireTexture(Segments.CL, Texture, RHI::EQueueType::Compute);
            }
        }
    }

    void FDefaultSceneRenderer::RenderShadingSegment(FFrameSegments& Segments)
    {
        LUMINA_PROFILE_SCOPE();
        RHI::FCmdListH CL = Segments.CL;

        {
            DeferredLightingPass(CL);

            #if USING(WITH_EDITOR)
            PickerResolvePass(CL);
            #endif
            #if !defined(LE_SHIPPING)
            SceneDebugViewPass(CL);
            #endif
        }

        #if !defined(LE_SHIPPING)
        VelocityDebugPass(CL);
        #endif

        RunRenderCallbacks(CL, ERenderStage::AfterOpaque);

        ScreenSpaceReflectionsPass(CL);

        // Lit opaque color before the atmosphere fogs it, which is what next frame's indirect diffuse bounces.
        if (WantsScreenSpaceGI(*CurrentView))
        {
            SCENE_GPU_SCOPE(CL, "Screen Space GI History");
            CaptureScreenSpaceGIHistory(CL);
        }

        FogScatterPass(CL);

        // Before translucency, which fogs itself in BasePixelPass; this sees only opaque depth.
        {
            SCENE_GPU_SCOPE(CL, "Atmosphere Composite");
            AtmosphereCompositePass(CL);
        }

        // After the composite, which would take water with nothing beneath it for sky; the water hazes itself.
        WaterPass(CL);
        TransparentPass(CL);
        OITResolvePass(CL);
        UnorderedTranslucentPass(CL);
        DebugDrawPass(CL);

        ParticleSimulatePass(CL);
        ParticleSortPass(CL);
        ParticleRenderPass(CL);

        WeatherDrawPass(CL);
        ReleaseIdleWeatherResources();
        ReleaseIdleGroundFogResources();

        {
            SCENE_GPU_SCOPE(CL, "Billboards");
            BillboardPass(CL);
        }

        SpritePass(CL);

        // World-space text, pre-tone-map into HDR + Picker (one MRT pass), like billboards.
        {
            SCENE_GPU_SCOPE(CL, "Text");
            TextPass(CL);
        }

        #if USING(WITH_EDITOR)
        WidgetPickerPass(CL);
        // After the last picker RT write; readback happens lazily in GetEntityAtPixel.
        IssuePickerReadback(CL);
        #endif

        RunRenderCallbacks(CL, ERenderStage::AfterTranslucency);

        UnderwaterPass(CL);
        DepthOfFieldPass(CL);
        BloomPass(CL);
        AutoExposurePass(CL);
    }

    // The next frame's compute cull starts here, beside the upscale, unless something after it renders the scene again or it culls on graphics.
    void FDefaultSceneRenderer::BeginPostSegment(FFrameSegments& Segments)
    {
        if (!Segments.bCullOnCompute || Segments.bLateSceneReaders)
        {
            return;
        }

        LUMINA_PROFILE_SECTION("Async Compute Handoff");
        RHI::CmdEndMarker(Segments.CL);
        WaitDeferredStageFills();
        FrameCullGateValue = RHI::Submit(RHI::EQueueType::Graphics, TSpan<const RHI::FCmdListH>{&Segments.CL, 1},
                                         TSpan<const RHI::FSemaphoreInfo>{&Segments.AsyncComputeWait, 1});
        Segments.bShadingWaitSubmitted = true;
        Segments.CL = RHI::OpenCommandList(RHI::EQueueType::Graphics);
        RHI::CmdSetSharedRoots(Segments.CL, SceneBindings);
        RHI::CmdBeginMarker(Segments.CL, "RenderView Post");
    }

    void FDefaultSceneRenderer::RenderPostSegment(FFrameSegments& Segments)
    {
        LUMINA_PROFILE_SCOPE();
        RHI::FCmdListH CL = Segments.CL;

        // After exposure, which an upscaler such as DLSS reads, and before anything runs at display resolution.
        if (IsUpscalingView(*CurrentView))
        {
            SCENE_GPU_SCOPE(CL, "Upscale");
            UpscalePass(CL);
        }

        {
            SCENE_GPU_SCOPE(CL, "Tone Mapping");
            ToneMappingPass(CL);
        }

        PostProcessMaterialPass(CL);

        RunRenderCallbacks(CL, ERenderStage::AfterPostProcess);

        if (IsSMAAEnabledFor(*CurrentView))
        {
            SCENE_GPU_SCOPE(CL, "SMAA");
            SMAAEdgeDetectionPass(CL);
            SMAABlendWeightPass(CL);
            SMAANeighborhoodBlendPass(CL);
        }

        // Before the outline and the widgets, which own the resolved output and must not be blended.
        if (IsSMAAT2xEnabled())
        {
            SCENE_GPU_SCOPE(CL, "Temporal Resolve");
            TemporalResolvePass(CL);
        }

        #if USING(WITH_EDITOR)
        // After the temporal resolve, since its lines are anti-aliased analytically and jitter would only blur them.
        {
            SCENE_GPU_SCOPE(CL, "Editor Grid");
            EditorGridPass(CL);
        }

        // After SMAA so the neighborhood blend cannot smear the outline, before Widgets so UI wins.
        SelectionOutlinePass(CL);
        #endif

        RunRenderCallbacks(CL, ERenderStage::Overlay);

        WidgetPass(CL);

        #if !defined(LE_SHIPPING)
        DebugTextPass(CL);
        #endif

        RenderViewCaptures(CL);

        ReflectionProbeBakePass(CL);

        if (FUIManager* Pages = FUIManager::TryGet())
        {
            // Screen-space world UI composites onto the primary display-referred output.
            SCENE_GPU_SCOPE(CL, "UI");
            Pages->RenderWorld(*World, CL);
        }

        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::SubmitFrameSegments(FFrameSegments& Segments)
    {
        LUMINA_PROFILE_SCOPE();
        RHI::CmdEndMarker(Segments.CL);

        // After every material lane has run, so the accumulated mask is this frame's complete demand.
        CollectStreamingFeedback(Segments.CL);

        WaitDeferredStageFills();
        const bool bWaitCompute = Segments.bAsyncCompute && !Segments.bShadingWaitSubmitted;
        const uint64 FinalValue = RHI::Submit(RHI::EQueueType::Graphics, TSpan<const RHI::FCmdListH>{&Segments.CL, 1},
                    bWaitCompute ? TSpan<const RHI::FSemaphoreInfo>{&Segments.AsyncComputeWait, 1} : TSpan<const RHI::FSemaphoreInfo>{});

        if (!Segments.bShadingWaitSubmitted)
        {
            FrameCullGateValue = FinalValue;
        }
    }

    FSceneGlobalData FDefaultSceneRenderer::MakeSecondaryViewGlobals(const FSceneGlobalData& ViewGlobals)
    {
        FSceneGlobalData Globals = ViewGlobals;

        const FCullData& Primary = RenderFrame->SceneGlobalData.CullData;
        Globals.CullData.MeshletDrawTag            = Primary.MeshletDrawTag;
        Globals.CullData.MeshletDrawListCapacity   = Primary.MeshletDrawListCapacity;
        Globals.CullData.InstanceNum               = Primary.InstanceNum;
        Globals.CullData.BoneNum                   = Primary.BoneNum;

        // This view's OWN camera, since a capture culls from where it is looking.
        Globals.CullData.CullCameraPosition        = Globals.CameraData.Location;
        Globals.CullData.CullCameraView            = Globals.CameraData.View;
        Globals.CullData.CullCameraProjection      = Globals.CameraData.Projection;
        Globals.CullData.CullNearPlane             = Globals.NearPlane;
        Globals.CullData.CullFarPlane              = Globals.FarPlane;

        // The pyramid is built from the primary's depth, so fog culled by it would leave this view's fog missing in the primary's shapes.
        Globals.CullData.DepthPyramidIndex = Constants::kIndexNoneU32;

        // This view's own depth, since the sky pass discards wherever that depth holds geometry.
        Globals.SceneDepthIndex = (uint32)CurrentView->Images[(int)ENamedImage::DepthAttachment].GetResourceID();

        // Every screen-space term is traced from the primary camera's depth, so another view would stamp the primary's image onto its own.
        Globals.GTAOSettings.AOTextureIndex       = Constants::kIndexNoneU32;
        Globals.GTAOSettings.SunShadowMaskIndex   = Constants::kIndexNoneU32;
        Globals.GTAOSettings.SkyOcclusionIndex    = Constants::kIndexNoneU32;
        Globals.GTAOSettings.IndirectDiffuseIndex = Constants::kIndexNoneU32;

        // This view writes its own extension targets, so lighting has to read those and not the primary's.
        if (Globals.GBufferEIndex != Constants::kIndexNoneU32)
        {
            Globals.GBufferEIndex = (uint32)CurrentView->Images[(int)ENamedImage::GBufferE].GetResourceID();
            Globals.GBufferFIndex = (uint32)CurrentView->Images[(int)ENamedImage::GBufferF].GetResourceID();
        }

        PublishFogGlobals(Globals);
        PublishWeatherGlobals(Globals);
        PublishVirtualTextureGlobals(Globals);

        return Globals;
    }

    void FDefaultSceneRenderer::RenderCaptureView(RHI::FCmdListH CL)
    {
        using ECaptureFeature = FFrameData::ECaptureFeature;
        const bool bSky          = CaptureHas(ECaptureFeature::Sky);
        const bool bVolumetrics  = CaptureHas(ECaptureFeature::Volumetrics);
        const bool bTranslucency = CaptureHas(ECaptureFeature::Translucency);
        const bool bPostProcess  = CaptureHas(ECaptureFeature::PostProcess);

        // The passes below fill these for this view, and one a capture skips must not hand the composite the last view's textures.
        AtmosphereTerms = {};

        // Clouds read the transmittance and sky view tables too, so a capture with clouds over a plain background still builds them.
        if (bSky || bVolumetrics)
        {
            AtmosphereLUTPass(CL);
        }
        if (CaptureHas(ECaptureFeature::Terrain))
        {
            TerrainCullPass(CL);
        }
        {
            SCENE_GPU_SCOPE(CL, "VisBuffer Early");
            VisBufferPass(CL, CurrentCameraEarlyView, /*bClear*/ true);
        }
        LightCullPass(CL);
        LightFunctionPass(CL);
        {
            SCENE_GPU_SCOPE(CL, "Environment");
            EnvironmentPass(CL);
        }
        if (CaptureHas(ECaptureFeature::Decals))
        {
            DecalPass(CL);
        }
        if (bVolumetrics)
        {
            CloudShadowMapPass(CL);
        }
        VisBufferClassifyPass(CL);
        MaterialGBufferPass(CL);
        DeferredLightingPass(CL);
        #if USING(WITH_EDITOR)
        // The selection outline reads the picker as well.
        if (CurrentView->bInteractive || ShowsEditorOverlays())
        {
            PickerResolvePass(CL);
        }
        #endif
        #if !defined(LE_SHIPPING)
        SceneDebugViewPass(CL);
        #endif
        if (CaptureHas(ECaptureFeature::Reflections))
        {
            ScreenSpaceReflectionsPass(CL);
        }
        if (bSky)
        {
            SCENE_GPU_SCOPE(CL, "Aerial Perspective");
            AerialPerspectivePass(CL);
        }
        if (bVolumetrics)
        {
            VolumetricCloudPass(CL);
            FroxelInjectPass(CL);
            FroxelIntegratePass(CL);
            FogShaftPass(CL);
            GroundFogMarchPass(CL);
        }
        if (bSky)
        {
            SCENE_GPU_SCOPE(CL, "Atmosphere Composite");
            AtmosphereCompositePass(CL);
        }
        if (bTranslucency)
        {
            WaterPass(CL);
            TransparentPass(CL);
            OITResolvePass(CL);
            UnorderedTranslucentPass(CL);
        }

        // A view the editor asked for shows what the scene holds, its particles and world text among it, which a capture component leaves out.
        if (CurrentCapture == nullptr)
        {
            DebugDrawPass(CL);
            ParticleRenderPass(CL);
            {
                SCENE_GPU_SCOPE(CL, "Billboards");
                BillboardPass(CL);
            }
            SpritePass(CL);
            TextPass(CL);
            #if USING(WITH_EDITOR)
            if (CurrentView->bInteractive)
            {
                IssuePickerReadback(CL);
            }
            #endif
        }
        if (bPostProcess)
        {
            DepthOfFieldPass(CL);
            BloomPass(CL);
            AutoExposurePass(CL);
        }
        {
            SCENE_GPU_SCOPE(CL, "Tone Mapping");
            ToneMappingPass(CL);
        }
        if (bPostProcess)
        {
            PostProcessMaterialPass(CL);
        }

        // No T2x on a capture; it has no jitter sequence of its own and would resolve against another view.
        if (CaptureHas(ECaptureFeature::AntiAliasing) && IsSMAAEnabledFor(*CurrentView))
        {
            SCENE_GPU_SCOPE(CL, "SMAA");
            SMAAEdgeDetectionPass(CL);
            SMAABlendWeightPass(CL);
            SMAANeighborhoodBlendPass(CL);
        }

        #if USING(WITH_EDITOR)
        EditorGridPass(CL);
        SelectionOutlinePass(CL);
        #endif
        #if !defined(LE_SHIPPING)
        DebugTextPass(CL);
        #endif
    }

    void FDefaultSceneRenderer::SwapchainResized(FVector2 NewSize)
    {
        // A scene whose view is driven by an editor panel does not care how big the window got.
        if (!bPrimaryTracksSwapchain)
        {
            return;
        }

        PendingPrimarySize     = FUIntVector2((uint32)Math::Max(NewSize.x, 1.0f), (uint32)Math::Max(NewSize.y, 1.0f));
        bHasPendingPrimarySize = true;
    }

    // Each apply is a full image realloc, so a moving panel keeps the last size stretched over it and applies the exact one once it settles.
    void FDefaultSceneRenderer::SetPrimaryViewSize(const FUIntVector2& SizePixels)
    {
        bPrimaryTracksSwapchain = false;

        if (SceneViews.IsEmpty())
        {
            return;
        }

        // Timed rather than counted, since a fast editor runs through a frame count between two steps of one drag.
        constexpr double kSettleSeconds = 0.25;

        const double Now = PlatformTime::Seconds();
        const FUIntVector2 Exact(Math::Max(SizePixels.x, 1u), Math::Max(SizePixels.y, 1u));
        if (Exact != LastRequestedPrimarySize)
        {
            LastRequestedPrimarySize  = Exact;
            PrimarySizeChangedSeconds = Now;
        }

        // A view that was never sized has nothing worth stretching, so it takes the size at once.
        const FUIntVector2 Current = SceneViews[0].DisplaySize;
        const bool bUnsized = Current.x <= 1u || Current.y <= 1u;
        if ((Now - PrimarySizeChangedSeconds >= kSettleSeconds || bUnsized) && Exact != Current)
        {
            // Resizing here would drop the last good frame of a world that cannot repaint; Extract applies it.
            PendingPrimarySize     = Exact;
            bHasPendingPrimarySize = true;
        }
    }

    void FDefaultSceneRenderer::ApplyPendingPrimarySize()
    {
        if (!bHasPendingPrimarySize)
        {
            return;
        }

        bHasPendingPrimarySize = false;
        if (PendingPrimarySize != SceneViews[0].DisplaySize)
        {
            ResizePrimaryView(PendingPrimarySize);
        }
    }

    Upscaling::FUpscaleRequest FDefaultSceneRenderer::GetPrimaryRequest(const FUIntVector2& DisplaySize)
    {
        return Upscaling::LimitToLines(Upscaling::GetRequest(), DisplaySize.y, GetDefault<CRendererSettings>()->MaxRenderLines);
    }

    FRenderScaleRange FDefaultSceneRenderer::ComputeRenderScales(const FUIntVector2& DisplaySize, const IUpscaler* Upscaler) const
    {
        const Upscaling::FUpscaleRequest Request = GetPrimaryRequest(DisplaySize);
        return Upscaler != nullptr ? Upscaler->GetRenderScales(DisplaySize, Request.Resolution, Request.Scale, WantsDynamicSize())
                                   : FRenderScaleRange{ .Largest = Request.Scale };
    }

    bool FDefaultSceneRenderer::WantsDynamicSize() const
    {
        return World != nullptr && World->IsGameWorld() && Render().GetDynamicResolution().IsEnabled();
    }

    IUpscaler* FDefaultSceneRenderer::SelectUpscaler()
    {
        const EAntiAliasingMethod Method = Upscaling::GetMethod();
        if (!Upscaling::IsTemporal(Method))
        {
            return nullptr;
        }
        IUpscaler* Registered = Method != EAntiAliasingMethod::TAA ? FUpscalerRegistry::Find(Method) : nullptr;
        return Registered != nullptr && Registered->IsSupported() ? Registered : &BuiltInTemporalAA;
    }

    void FDefaultSceneRenderer::RefreshPrimaryRenderSize()
    {
        if (SceneViews.IsEmpty())
        {
            return;
        }

        FSceneView& Primary = SceneViews[0];
        IUpscaler* const Upscaler = SelectUpscaler();
        if (Upscaler != Primary.Upscaler)
        {
            if (Primary.Upscaler != nullptr)
            {
                Primary.Upscaler->ReleaseViewResources(this);
            }
            Primary.Upscaler = Upscaler;
            Primary.bTemporalHistoryValid = false;
        }

        const FRenderScaleRange Scales = ComputeRenderScales(Primary.DisplaySize, Primary.Upscaler);
        if (Upscaling::ScaleExtent(Primary.DisplaySize, Scales.Largest) != Primary.MaxSize || WantsDynamicSize() != Primary.bDynamicSize)
        {
            ResizePrimaryView(Primary.DisplaySize);
        }
        if (Primary.bDynamicSize)
        {
            // A capture that has to come out the same every time draws at the full size.
            const float Scale = FrameSettings.bExactCapture ? Scales.Largest : Render().GetDynamicResolution().ChooseScale(Scales.Largest, Scales.Smallest);
            const FUIntVector2 Size = Upscaling::ScaleExtent(Primary.DisplaySize, Scale);
            if (Size != Primary.Size)
            {
                ChangeRenderSize(Primary, Size);
            }
        }
        if (World != nullptr && World->IsGameWorld())
        {
            Render().GetDynamicResolution().NoteDrawnScale((float)Primary.Size.y / (float)Primary.DisplaySize.y);
        }
    }

    void FDefaultSceneRenderer::ResizePrimaryView(const FUIntVector2& NewSize)
    {
        // Only the primary view is resized here; capture views keep their own size.
        FSceneView& Primary = SceneViews[0];
        Primary.DisplaySize = FUIntVector2(Math::Max(NewSize.x, 1u), Math::Max(NewSize.y, 1u));
        Primary.MaxSize      = Upscaling::ScaleExtent(Primary.DisplaySize, ComputeRenderScales(Primary.DisplaySize, Primary.Upscaler).Largest);
        Primary.Size         = Primary.MaxSize;
        Primary.bDynamicSize = WantsDynamicSize();
        Primary.bTemporalHistoryValid = false;

        LOG_TRACE("Primary view resized to {}x{}, rendering at {}x{}; Output texture replaced.",
                  Primary.DisplaySize.x, Primary.DisplaySize.y, Primary.Size.x, Primary.Size.y);

        InitFrameResources();

        // New depth targets, so whatever the pyramid holds is from the old extent.
        bDepthPyramidValid.store(false, std::memory_order_release);

        #if USING(WITH_EDITOR)
        // Drop old readback slots; sized to previous extent so pixel grid no longer matches clicks.
        PickerReadbackRing = {};
        SurfaceSnapshot = {};
        #endif
    }

    bool FDefaultSceneRenderer::ShouldCullOnCompute(const FFrameData& Frame) const
    {
        if (!CVarAsyncFrameCull.GetValue() || FrameSettings.bFreezeCulling)
        {
            return false;
        }

        // Grass scatter runs inside the cull and samples terrain images that only graphics owns.
        return !HasGrassScatter(Frame);
    }

    bool FDefaultSceneRenderer::HasGrassScatter(const FFrameData& Frame)
    {
        for (const FFrameData::FTerrainExtract& Terrain : Frame.Extracts.TerrainExtracts)
        {
            if (!Terrain.Grass.IsEmpty() && Terrain.GrassMaxInstances != 0u)
            {
                return true;
            }
        }
        return false;
    }

    void FDefaultSceneRenderer::ResetPass_Render(RHI::FCmdListH CL)
    {
        // Every target is cleared by the render pass that first writes it; nothing is transfer-cleared here.
        bLocalAtlasClearedThisFrame = false;
    }

    RHI::ELoadOp FDefaultSceneRenderer::TakeLocalAtlasLoadOp()
    {
        const RHI::ELoadOp Op = bLocalAtlasClearedThisFrame ? RHI::ELoadOp::Load : RHI::ELoadOp::Clear;
        bLocalAtlasClearedThisFrame = true;
        return Op;
    }

    void FDefaultSceneRenderer::BeginFrameScratch(RHI::FCmdListH CL, const FFrameData& Frame)
    {
        LUMINA_PROFILE_SCOPE();
        uint32 GrassCursors = 0;
        for (const FFrameData::FTerrainExtract& Terrain : Frame.Extracts.TerrainExtracts)
        {
            GrassCursors += (uint32)Terrain.Grass.Num();
        }

        const uint64 UsedBytes = kScratchGrassCursorsOffset + (uint64)GrassCursors * sizeof(uint32);
        ReserveBuffer(CL, FrameScratchRing[CurrentFrameSlot], UsedBytes);

        RHI::CmdMemset(CL, { FrameScratchRing[CurrentFrameSlot].Gpu, UsedBytes });
        Barriers::TransferToCompute(CL);
    }

    FDefaultSceneRenderer::ENamedImage FDefaultSceneRenderer::GetTemporalCurrentImage() const
    {
        const uint32 Parity = CurrentView != nullptr ? (CurrentView->TemporalFrameIndex & 1u) : 0u;
        return Parity == 0u ? ENamedImage::TemporalHistoryA : ENamedImage::TemporalHistoryB;
    }

    FDefaultSceneRenderer::ENamedImage FDefaultSceneRenderer::GetTemporalHistoryImage() const
    {
        const uint32 Parity = CurrentView != nullptr ? (CurrentView->TemporalFrameIndex & 1u) : 0u;
        return Parity == 0u ? ENamedImage::TemporalHistoryB : ENamedImage::TemporalHistoryA;
    }

    FDefaultSceneRenderer::ENamedImage FDefaultSceneRenderer::GetTemporalAAWrittenImage() const
    {
        const uint32 Parity = CurrentView != nullptr ? (CurrentView->TemporalFrameIndex & 1u) : 0u;
        return Parity == 0u ? ENamedImage::TemporalAAHistoryA : ENamedImage::TemporalAAHistoryB;
    }

    FDefaultSceneRenderer::ENamedImage FDefaultSceneRenderer::GetTemporalAAReadImage() const
    {
        const uint32 Parity = CurrentView != nullptr ? (CurrentView->TemporalFrameIndex & 1u) : 0u;
        return Parity == 0u ? ENamedImage::TemporalAAHistoryB : ENamedImage::TemporalAAHistoryA;
    }

    FVector2 FDefaultSceneRenderer::GetTemporalJitterNDC(const FSceneView& View, uint32 FrameIndex)
    {
        if (View.Size.x == 0 || View.Size.y == 0)
        {
            return FVector2(0.0f);
        }

        if (IsTemporalUpscalerFor(View))
        {
            const FVector2 Offset = Upscaling::HaltonJitter(FrameIndex, GetTemporalPhaseCount(View));
            return FVector2((Offset.x * 2.0f) / (float)View.Size.x,
                            (Offset.y * 2.0f) / (float)View.Size.y);
        }

        // Main diagonal in screen space, which is the pair the AreaTex T2x slices were generated against.
        const FVector2 kSubsamples[2] = { FVector2(-0.25f, -0.25f), FVector2(0.25f, 0.25f) };

        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        const float Scale = Settings != nullptr ? Math::Clamp(Settings->SMAAT2xJitterScale, 0.0f, 1.0f) : 1.0f;

        const FVector2 Offset = kSubsamples[FrameIndex & 1u] * Scale;
        return FVector2((Offset.x * 2.0f) / (float)View.Size.x,
                        (Offset.y * 2.0f) / (float)View.Size.y);
    }

    uint32 FDefaultSceneRenderer::GetTemporalPhaseCount(const FSceneView& View)
    {
        if (IsTemporalUpscalerFor(View))
        {
            return Math::Max(View.Upscaler->GetJitterPhaseCount(View.Size, View.DisplaySize), 1u);
        }
        return 2u;
    }

    void FDefaultSceneRenderer::InitBuffers()
    {

        // GPU pre-skinning output, written by Skinning.slang and read by every draw VS via BDA.
        PreSkinnedVerticesBuffer.Allocate(sizeof(FPreSkinnedVertex) * 64 * 1024);

        for (uint32 Slot = 0; Slot < RHI::kFramesInFlight; ++Slot)
        {
            // Sized for real in CompileDrawCommands_Render.
            MeshletDrawListRing[Slot].Allocate(sizeof(uint32) * 2);
            RenderBucketRing[Slot].Allocate(sizeof(FRenderBucketGPU));
            MeshletBlockRing[Slot].Allocate(sizeof(uint32) * 2);
            SkinWorkBaseRing[Slot].Allocate(sizeof(uint32) * 2);
            SkinWorkEntryRing[Slot].Allocate(sizeof(uint32) * 2);
            VisibleInstanceRing[Slot].Allocate(sizeof(FGPUInstance));

            // Fixed size, one grid each, rewritten every frame.
            BlockDispatchArgsRing[Slot].Allocate(sizeof(RHI::FDispatchIndirectArguments));
            SkinDispatchArgsRing[Slot].Allocate(sizeof(RHI::FDispatchIndirectArguments));
            // Three dispatch words, then the blocks each meshlet cull group takes.
            MeshletCullDispatchArgsRing[Slot].Allocate(sizeof(RHI::FDispatchIndirectArguments) + sizeof(uint32));

            TotalsRing[Slot].Allocate(sizeof(uint32) * (kTotalsSlots + kRenderStatsWords));
            TotalsZeroed[Slot] = false;

            if (MeshletBoundReadback[Slot].Gpu == 0)
            {
                MeshletBoundReadback[Slot] = RHI::Malloc(sizeof(uint32) * (kReadbackSlots + kRenderStatsWords),
                                                         RHI::kDefaultAlign, RHI::EMemoryType::CPURead);
                RHI::SetDebugName(MeshletBoundReadback[Slot].Gpu, "Readback.MeshletBounds");

                if (void* Host = MeshletBoundReadback[Slot].Cpu)
                {
                    Memory::Memzero(Host, sizeof(uint32) * (kReadbackSlots + kRenderStatsWords));
                }
            }
        }
    }

    static uint32 PreviousPow2(uint32 v)
    {
        uint32 r = 1;
        while (r * 2 < v)
        {
            r *= 2;
        }
        return r;
    }

    void FDefaultSceneRenderer::ReleaseViewImages(FSceneView& View)
    {
        for (FSceneImage& Image : View.Images)
        {
            Image.Release();
        }
        for (FSceneImageSizes& Sizes : View.SizedImages)
        {
            Sizes.Release();
        }
        View.HistoryCarries.Reset();
        View.bImageStale.Fill(false);
        View.Output.Release();
        View.ImageLastUsedTick.Fill(0);
        View.SkyViewLUTKey = 0;
        View.AtmosphereLUTAerosol = -1.0f;
    }

    static const char* ENamedImageToString(FDefaultSceneRenderer::ENamedImage Image)
    {
        using ENamedImage = FDefaultSceneRenderer::ENamedImage;
        switch (Image)
        {
        case ENamedImage::HDR:                return "Scene.HDR";
        case ENamedImage::LDR:                return "Scene.LDR";
        case ENamedImage::PostProcessScratch: return "Scene.PostProcessScratch";
        case ENamedImage::SMAAEdges:          return "Scene.SMAAEdges";
        case ENamedImage::SMAABlend:          return "Scene.SMAABlend";
        case ENamedImage::SMAAEdgeMask:       return "Scene.SMAAEdgeMask";
        case ENamedImage::SMAAArea:           return "Scene.SMAAArea";
        case ENamedImage::SMAASearch:         return "Scene.SMAASearch";
        case ENamedImage::BloomChain:         return "Scene.BloomChain";
        case ENamedImage::GTAOWorkingDepth:   return "Scene.GTAOWorkingDepth";
        case ENamedImage::GTAOEdges:          return "Scene.GTAOEdges";
        case ENamedImage::GTAO:               return "Scene.GTAO";
        case ENamedImage::GTAODenoise:        return "Scene.GTAODenoise";
        case ENamedImage::GTAOBlur:           return "Scene.GTAOBlur";
        case ENamedImage::ScreenSpaceGITrace: return "Scene.ScreenSpaceGITrace";
        case ENamedImage::ScreenSpaceGIBlur:  return "Scene.ScreenSpaceGIBlur";
        case ENamedImage::ScreenSpaceGI:      return "Scene.ScreenSpaceGI";
        case ENamedImage::ScreenSpaceGIHistory: return "Scene.ScreenSpaceGIHistory";
        case ENamedImage::ScreenSpaceGIAccumA: return "Scene.ScreenSpaceGIAccumA";
        case ENamedImage::ScreenSpaceGIAccumB: return "Scene.ScreenSpaceGIAccumB";
        case ENamedImage::ScreenSpaceGIDepthA: return "Scene.ScreenSpaceGIDepthA";
        case ENamedImage::ScreenSpaceGIDepthB: return "Scene.ScreenSpaceGIDepthB";
        case ENamedImage::SunFarShadowMask:   return "Scene.SunFarShadowMask";
        case ENamedImage::DistanceFieldAOTrace: return "Scene.DistanceFieldAOTrace";
        case ENamedImage::DistanceFieldAO:    return "Scene.DistanceFieldAO";
        case ENamedImage::SSRTrace:           return "Scene.SSRTrace";
        case ENamedImage::SSRPyramid:         return "Scene.SSRPyramid";
        case ENamedImage::SSRSurface:         return "Scene.SSRSurface";
        case ENamedImage::SSRMipLevel:        return "Scene.SSRMipLevel";
        case ENamedImage::FogShaft:           return "Scene.FogShaft";
        case ENamedImage::FogShaftDepth:      return "Scene.FogShaftDepth";
        case ENamedImage::GroundFog:          return "Scene.GroundFog";
        case ENamedImage::GroundFogDepth:     return "Scene.GroundFogDepth";
        case ENamedImage::GroundFogRaw:       return "Scene.GroundFogRaw";
        case ENamedImage::DepthAttachment:    return "Scene.DepthAttachment";
        case ENamedImage::DepthPyramid:       return "Scene.DepthPyramid";
        case ENamedImage::Picker:             return "Scene.Picker";
        case ENamedImage::PickerFoliage:      return "Scene.PickerFoliage";
        case ENamedImage::VisBuffer:          return "Scene.VisBuffer";
        case ENamedImage::GBufferA:           return "Scene.GBufferA";
        case ENamedImage::GBufferB:           return "Scene.GBufferB";
        case ENamedImage::GBufferC:           return "Scene.GBufferC";
        case ENamedImage::GBufferD:           return "Scene.GBufferD";
        case ENamedImage::GBufferE:           return "Scene.GBufferE";
        case ENamedImage::GBufferF:           return "Scene.GBufferF";
        case ENamedImage::MaterialSlot:       return "Scene.MaterialSlot";
        case ENamedImage::Accum:              return "Scene.Accum";
        case ENamedImage::Revealage:          return "Scene.Revealage";
        case ENamedImage::WaterRefraction:    return "Scene.WaterRefraction";
        case ENamedImage::SceneDepthCopy:     return "Scene.SceneDepthCopy";
        case ENamedImage::DBufferA:           return "Scene.DBufferA";
        case ENamedImage::DBufferB:           return "Scene.DBufferB";
        case ENamedImage::DBufferC:           return "Scene.DBufferC";
        case ENamedImage::DBufferD:           return "Scene.DBufferD";
        case ENamedImage::AdaptedLuminance:   return "Scene.AdaptedLuminance";
        case ENamedImage::FroxelScatter:      return "Scene.FroxelScatter";
        case ENamedImage::FroxelScatterHistory: return "Scene.FroxelScatterHistory";
        case ENamedImage::FroxelIntegrated:   return "Scene.FroxelIntegrated";
        case ENamedImage::AerialInScatter:    return "Scene.AerialInScatter";
        case ENamedImage::AerialTransmittance: return "Scene.AerialTransmittance";
        case ENamedImage::AtmosphereTransmittance: return "Scene.AtmosphereTransmittance";
        case ENamedImage::AtmosphereMultiScatter:  return "Scene.AtmosphereMultiScatter";
        case ENamedImage::SkyView:            return "Scene.SkyView";
        case ENamedImage::CloudNoise:         return "Scene.CloudNoise";
        case ENamedImage::CloudWeather:       return "Scene.CloudWeather";
        case ENamedImage::CloudScatter:       return "Scene.CloudScatter";
        case ENamedImage::CloudDepth:         return "Scene.CloudDepth";
        case ENamedImage::CloudScatterHistory: return "Scene.CloudScatterHistory";
        case ENamedImage::CloudDepthHistory:  return "Scene.CloudDepthHistory";
        case ENamedImage::CloudMarch:         return "Scene.CloudMarch";
        case ENamedImage::CloudShadow:        return "Scene.CloudShadow";
        case ENamedImage::BRDFLut:            return "Scene.BRDFLut";
        case ENamedImage::SkyCube:            return "Scene.SkyCube";
        case ENamedImage::SkyIrradiance:      return "Scene.SkyIrradiance";
        case ENamedImage::SkyPrefilter:       return "Scene.SkyPrefilter";
        case ENamedImage::ProbeCaptureCube:   return "Scene.ProbeCaptureCube";
        case ENamedImage::ProbePrefiltered:   return "Scene.ProbePrefiltered";
        case ENamedImage::Velocity:           return "Scene.Velocity";
        case ENamedImage::TemporalHistoryA:   return "Scene.TemporalHistoryA";
        case ENamedImage::TemporalHistoryB:   return "Scene.TemporalHistoryB";
        case ENamedImage::TemporalAAHistoryA: return "Scene.TemporalAAHistoryA";
        case ENamedImage::TemporalAAHistoryB: return "Scene.TemporalAAHistoryB";
        case ENamedImage::UpscaledHDR:        return "Scene.UpscaledHDR";
        case ENamedImage::CustomDepth:        return "Scene.CustomDepth";
        case ENamedImage::CustomDepthVis:     return "Scene.CustomDepthVis";
        case ENamedImage::CustomStencil:      return "Scene.CustomStencil";

        #if USING(WITH_EDITOR)
        case ENamedImage::PointLightIcon:       return "Scene.PointLightIcon";
        case ENamedImage::DirectionalLightIcon: return "Scene.DirectionalLightIcon";
        case ENamedImage::SkyLightIcon:         return "Scene.SkyLightIcon";
        case ENamedImage::SpotLightIcon:        return "Scene.SpotLightIcon";
        case ENamedImage::CameraIcon:           return "Scene.CameraIcon";
        case ENamedImage::CharacterIcon:        return "Scene.CharacterIcon";
        case ENamedImage::ParticleSystemIcon:   return "Scene.ParticleSystemIcon";
        case ENamedImage::AudioSourceIcon:      return "Scene.AudioSourceIcon";
        case ENamedImage::AudioListenerIcon:    return "Scene.AudioListenerIcon";
        case ENamedImage::TerrainModifierIcon:  return "Scene.TerrainModifierIcon";
        #endif

        case ENamedImage::Num:                break;
        }
        return "Scene.Unknown";
    }

    void FDefaultSceneRenderer::NameOwnedImages(TArray<FSceneImage, (int)ENamedImage::Num>& Images)
    {
        for (int i = 0; i < (int)ENamedImage::Num; ++i)
        {
            if (Images[i].bOwned && Images[i].IsValid())
            {
                RHI::SetDebugName(Images[i].Texture, ENamedImageToString((ENamedImage)i));
            }
        }
    }

    bool FDefaultSceneRenderer::IsOptionalNamedImage(ENamedImage Image)
    {
        switch (Image)
        {
        case ENamedImage::Accum:
        case ENamedImage::Revealage:
        case ENamedImage::WaterRefraction:
        case ENamedImage::SceneDepthCopy:
        case ENamedImage::DBufferA:
        case ENamedImage::DBufferB:
        case ENamedImage::DBufferC:
        case ENamedImage::DBufferD:
        case ENamedImage::Velocity:
        case ENamedImage::TemporalHistoryA:
        case ENamedImage::TemporalHistoryB:
        case ENamedImage::TemporalAAHistoryA:
        case ENamedImage::TemporalAAHistoryB:
        case ENamedImage::UpscaledHDR:
        case ENamedImage::GTAOWorkingDepth:
        case ENamedImage::GTAOEdges:
        case ENamedImage::GTAO:
        case ENamedImage::GTAODenoise:
        case ENamedImage::GTAOBlur:
        case ENamedImage::ScreenSpaceGITrace:
        case ENamedImage::ScreenSpaceGIBlur:
        case ENamedImage::ScreenSpaceGI:
        case ENamedImage::ScreenSpaceGIHistory:
        case ENamedImage::ScreenSpaceGIAccumA:
        case ENamedImage::ScreenSpaceGIAccumB:
        case ENamedImage::ScreenSpaceGIDepthA:
        case ENamedImage::ScreenSpaceGIDepthB:
        case ENamedImage::SunFarShadowMask:
        case ENamedImage::DistanceFieldAOTrace:
        case ENamedImage::DistanceFieldAO:
        case ENamedImage::SSRTrace:
        case ENamedImage::SSRPyramid:
        case ENamedImage::SSRSurface:
        case ENamedImage::SSRMipLevel:
        case ENamedImage::FogShaft:
        case ENamedImage::FogShaftDepth:
        case ENamedImage::GroundFog:
        case ENamedImage::GroundFogDepth:
        case ENamedImage::GroundFogRaw:
        case ENamedImage::CustomDepth:
        case ENamedImage::CustomDepthVis:
        case ENamedImage::CustomStencil:
            return true;
        default:
            return false;
        }
    }

    namespace
    {
        // Blitted from one size to the next when the render resolution changes, so what it gathered is not thrown away.
        constexpr RHI::EImageUsageFlags kHistoryUsage = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage
                                                      | RHI::EImageUsageFlags::TransferSrc | RHI::EImageUsageFlags::TransferDst;

        // Made with the view, unlike the ones EnsureOptionalViewImages adds on first use.
        constexpr FDefaultSceneRenderer::ENamedImage kRequiredSizedImages[] =
        {
            FDefaultSceneRenderer::ENamedImage::HDR,
            FDefaultSceneRenderer::ENamedImage::DepthAttachment,
            FDefaultSceneRenderer::ENamedImage::DepthPyramid,
            #if USING(WITH_EDITOR)
            FDefaultSceneRenderer::ENamedImage::Picker,
            FDefaultSceneRenderer::ENamedImage::PickerFoliage,
            #endif
            FDefaultSceneRenderer::ENamedImage::VisBuffer,
            FDefaultSceneRenderer::ENamedImage::GBufferA,
            FDefaultSceneRenderer::ENamedImage::GBufferB,
            FDefaultSceneRenderer::ENamedImage::GBufferC,
            FDefaultSceneRenderer::ENamedImage::GBufferD,
            FDefaultSceneRenderer::ENamedImage::GBufferE,
            FDefaultSceneRenderer::ENamedImage::GBufferF,
            FDefaultSceneRenderer::ENamedImage::MaterialSlot,
            FDefaultSceneRenderer::ENamedImage::CloudScatter,
            FDefaultSceneRenderer::ENamedImage::CloudScatterHistory,
            FDefaultSceneRenderer::ENamedImage::CloudDepth,
            FDefaultSceneRenderer::ENamedImage::CloudDepthHistory,
            FDefaultSceneRenderer::ENamedImage::CloudMarch,
            FDefaultSceneRenderer::ENamedImage::BloomChain,
        };
    }

    static FUIntVector2 GetViewImageExtent(const FDefaultSceneRenderer::FSceneView& View, FDefaultSceneRenderer::ENamedImage Image, const FUIntVector2& RenderSize)
    {
        using ENamedImage = FDefaultSceneRenderer::ENamedImage;
        switch (Image)
        {
        // Everything after the upscale.
        case ENamedImage::TemporalHistoryA:
        case ENamedImage::TemporalHistoryB:
        case ENamedImage::TemporalAAHistoryA:
        case ENamedImage::TemporalAAHistoryB:
        case ENamedImage::UpscaledHDR:
            return View.DisplaySize;

        // Read across frames by screen position rather than by pixel, so one size serves every resolution.
        case ENamedImage::DepthPyramid:
        case ENamedImage::ScreenSpaceGIHistory:
            return View.MaxSize;

        default:
            return RenderSize;
        }
    }

    void FDefaultSceneRenderer::SelectViewImage(FSceneView& View, ENamedImage Image)
    {
        RHI::FTextureDesc Desc;
        if (!MakeViewImageDesc(Image, GetViewImageExtent(View, Image, View.Size), Desc))
        {
            return;
        }

        FSceneImage& Slot = View.Images[(int)Image];
        if (Slot.IsValid() && FSceneImageSizes::SameShape(Slot.Desc, Desc))
        {
            return;
        }

        RHI::FTextureDesc LargestDesc;
        MakeViewImageDesc(Image, GetViewImageExtent(View, Image, View.MaxSize), LargestDesc);
        if (View.bDynamicSize)
        {
            LargestDesc.Usage |= RHI::EImageUsageFlags::SharedMemory;
        }
        Slot = View.SizedImages[(int)Image].Select(Desc, LargestDesc, ENamedImageToString(Image)).Borrow();
        View.bImageStale[(int)Image] = View.bDynamicSize;
    }

    // Written and Spare take turns from frame to frame, so the new size of Written moves into the memory of Spare.
    void FDefaultSceneRenderer::CarryHistory(FSceneView& View, ENamedImage Written, ENamedImage Spare, RHI::EFilter Filter)
    {
        const RHI::FTextureH Old = View.Images[(int)Written].Texture;
        View.SwapImages(Written, Spare);
        SelectViewImage(View, Written);
        SelectViewImage(View, Spare);
        View.HistoryCarries.Add({ .From = Old, .To = View.Images[(int)Written].Texture, .Filter = Filter });
        View.bImageStale[(int)Written] = false;
    }

    void FDefaultSceneRenderer::ChangeRenderSize(FSceneView& View, const FUIntVector2& Size)
    {
        View.Size = Size;
        if (View.bCloudHistoryValid)
        {
            CarryHistory(View, ENamedImage::CloudScatter, ENamedImage::CloudScatterHistory, RHI::EFilter::Linear);
            CarryHistory(View, ENamedImage::CloudDepth,   ENamedImage::CloudDepthHistory,   RHI::EFilter::Nearest);
        }
        if (View.bScreenSpaceGIAccumValid)
        {
            const bool bWritesB = (View.ScreenSpaceGIFrameIndex & 1u) != 0u;
            CarryHistory(View, bWritesB ? ENamedImage::ScreenSpaceGIAccumA : ENamedImage::ScreenSpaceGIAccumB,
                               bWritesB ? ENamedImage::ScreenSpaceGIAccumB : ENamedImage::ScreenSpaceGIAccumA, RHI::EFilter::Linear);
            CarryHistory(View, bWritesB ? ENamedImage::ScreenSpaceGIDepthA : ENamedImage::ScreenSpaceGIDepthB,
                               bWritesB ? ENamedImage::ScreenSpaceGIDepthB : ENamedImage::ScreenSpaceGIDepthA, RHI::EFilter::Nearest);
        }

        for (int32 i = 0; i < (int32)ENamedImage::Num; ++i)
        {
            if (View.SizedImages[i].Largest.IsValid())
            {
                SelectViewImage(View, (ENamedImage)i);
            }
        }

        #if USING(WITH_EDITOR)
        // Taken on the old pixel grid, which clicks no longer match.
        PickerReadbackRing = {};
        SurfaceSnapshot = {};
        #endif
    }

    void FDefaultSceneRenderer::OpenResizedImages(RHI::FCmdListH CL, FSceneView& View)
    {
        if (!View.HistoryCarries.IsEmpty())
        {
            RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::Transfer);
            for (const FSceneView::FHistoryCarry& Carry : View.HistoryCarries)
            {
                RHI::CmdDiscardTexture(CL, Carry.To);
                RHI::CmdBlitTexture(CL, Carry.From, RHI::FTextureSlice{}, Carry.To, RHI::FTextureSlice{}, Carry.Filter);
                RHI::CmdBarrier(CL, EStageFlags::Transfer, EStageFlags::Transfer | EStageFlags::Compute | EStageFlags::PixelShader);
            }
            View.HistoryCarries.Reset();
        }

        for (int32 i = 0; i < (int32)ENamedImage::Num; ++i)
        {
            if (View.bImageStale[i])
            {
                RHI::CmdDiscardTexture(CL, View.Images[i].Texture);
                View.bImageStale[i] = false;
            }
        }
    }

    bool FDefaultSceneRenderer::MakeViewImageDesc(ENamedImage Image, const FUIntVector2& Extent, RHI::FTextureDesc& OutDesc)
    {
        OutDesc           = RHI::FTextureDesc{};
        OutDesc.Type      = RHI::ETextureType::Tex2D;
        OutDesc.Dimension = FUIntVector3(Extent.x, Extent.y, 1);
        OutDesc.Usage     = RHI::EImageUsageFlags::ColorAttachment | RHI::EImageUsageFlags::Sampled;

        switch (Image)
        {
        // Storage as well, because the deferred lighting pass writes HDR from compute.
        case ENamedImage::HDR:
            OutDesc.Format = EFormat::RGBA16_FLOAT;
            OutDesc.Usage |= RHI::EImageUsageFlags::Storage | RHI::EImageUsageFlags::TransferSrc;
            return true;

        // Transfer-dst for the no-occluder clear, transfer-src for the copy the water samples.
        case ENamedImage::DepthAttachment:
            OutDesc.Format = EFormat::D32;
            OutDesc.Usage  = RHI::EImageUsageFlags::DepthAttachment | RHI::EImageUsageFlags::Sampled |
                             RHI::EImageUsageFlags::TransferDst | RHI::EImageUsageFlags::TransferSrc;
            return true;

        // R16_FLOAT HZB, reverse-Z [0,1], min-reduced, with conservative quantization error.
        case ENamedImage::DepthPyramid:
            OutDesc.Dimension = FUIntVector3(PreviousPow2(Extent.x), PreviousPow2(Extent.y), 1);
            OutDesc.Format    = EFormat::R16_FLOAT;
            OutDesc.MipCount  = RenderUtils::CalculateMipCount(OutDesc.Dimension.x, OutDesc.Dimension.y);
            OutDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            return true;

        // Transfer sources for the click readback, and the visibility ids for an impostor bake reading the surface back.
        case ENamedImage::VisBuffer:
        case ENamedImage::Picker:
        case ENamedImage::PickerFoliage:
            OutDesc.Format = Image == ENamedImage::PickerFoliage ? EFormat::R8_UINT : EFormat::R32_UINT;
            OutDesc.Usage |= RHI::EImageUsageFlags::TransferSrc;
            return true;

        // Never cleared, since lighting walks the same compacted list.
        case ENamedImage::GBufferA:
        case ENamedImage::GBufferB:
        case ENamedImage::GBufferC:
        case ENamedImage::GBufferD:
        case ENamedImage::GBufferE:
        case ENamedImage::GBufferF:
        // Each pixel's deferred slot plus one, which 16 bits hold up to MATERIAL_MAX_SLOTS.
        case ENamedImage::MaterialSlot:
            OutDesc.Format = Image == ENamedImage::GBufferB     ? GBufferNormalFormat()
                           : Image == ENamedImage::GBufferD     ? EFormat::R11G11B10_FLOAT
                           : Image == ENamedImage::MaterialSlot ? EFormat::R16_UINT
                                                                : EFormat::RGBA8_UNORM;
            OutDesc.Usage  = RHI::EImageUsageFlags::Storage | RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::TransferSrc;
            return true;

        // The scene depth each half-res texel was marched against goes along, so the composite can upsample by depth.
        case ENamedImage::CloudScatter:
        case ENamedImage::CloudScatterHistory:
        case ENamedImage::CloudDepth:
        case ENamedImage::CloudDepthHistory:
        {
            const bool bDepth = Image == ENamedImage::CloudDepth || Image == ENamedImage::CloudDepthHistory;
            OutDesc.Dimension = FUIntVector3(Math::Max(Extent.x / 2u, 1u), Math::Max(Extent.y / 2u, 1u), 1);
            OutDesc.Format    = bDepth ? EFormat::R32_FLOAT : EFormat::RGBA16_FLOAT;
            OutDesc.Usage     = kHistoryUsage;
            return true;
        }

        // One texel per 2x2 scatter block, so the resolve can read every fresh march sample while it rewrites the scatter.
        case ENamedImage::CloudMarch:
            OutDesc.Dimension = FUIntVector3((Math::Max(Extent.x / 2u, 1u) + 1u) / 2u, (Math::Max(Extent.y / 2u, 1u) + 1u) / 2u, 1);
            OutDesc.Format    = EFormat::RGBA16_FLOAT;
            OutDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            return true;

        case ENamedImage::BloomChain:
            OutDesc.Dimension = FUIntVector3(Math::Max(Extent.x / 2u, 1u), Math::Max(Extent.y / 2u, 1u), 1);
            OutDesc.Format    = EFormat::R11G11B10_FLOAT;
            OutDesc.MipCount  = Math::Min(BLOOM_MIP_COUNT, RenderUtils::CalculateMipCount(OutDesc.Dimension.x, OutDesc.Dimension.y));
            OutDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            return true;

        case ENamedImage::Accum:
            OutDesc.Format = EFormat::RGBA16_FLOAT;
            return true;

        // The product of every translucent layer's transparency, multiplied down from 1 by the blend.
        case ENamedImage::Revealage:
            OutDesc.Format = EFormat::R16_FLOAT;
            return true;

        // Never rendered into, since WaterPass copies HDR here and samples it.
        case ENamedImage::WaterRefraction:
            OutDesc.Format = EFormat::RGBA16_FLOAT;
            OutDesc.Usage  = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::TransferDst;
            return true;

        // Opaque depth as it stood before the water, which the water samples while it writes the real buffer.
        case ENamedImage::SceneDepthCopy:
            OutDesc.Format = EFormat::D32;
            OutDesc.Usage  = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::TransferDst;
            return true;

        case ENamedImage::DBufferA:
        case ENamedImage::DBufferB:
        case ENamedImage::DBufferC:
            OutDesc.Format = EFormat::RGBA8_UNORM;
            return true;

        // Emission only ever adds, so it needs HDR range and no transmittance channel.
        case ENamedImage::DBufferD:
            OutDesc.Format = EFormat::R11G11B10_FLOAT;
            return true;

        // Signed screen-space offset in UV units, so it needs float rather than the usual unorm.
        case ENamedImage::Velocity:
            OutDesc.Format = EFormat::RG16_FLOAT;
            // Storage as well, because the material pass overwrites its own pixels from compute.
            OutDesc.Usage  = RHI::EImageUsageFlags::ColorAttachment | RHI::EImageUsageFlags::Sampled |
                             RHI::EImageUsageFlags::Storage;
            return true;

        // Post-tonemap display-referred color, matching the view output the resolve writes.
        case ENamedImage::TemporalHistoryA:
        case ENamedImage::TemporalHistoryB:
            OutDesc.Format = EFormat::RGBA8_UNORM;
            return true;

        // Display resolution linear HDR that TAA writes from compute and reads back the next frame.
        case ENamedImage::TemporalAAHistoryA:
        case ENamedImage::TemporalAAHistoryB:
            OutDesc.Format = EFormat::RGBA16_FLOAT;
            OutDesc.Usage  = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            return true;

        // Display resolution linear HDR, written by an upscaler from compute, a raster pass or a clear, as NGX issues.
        case ENamedImage::UpscaledHDR:
            OutDesc.Format = EFormat::RGBA16_FLOAT;
            OutDesc.Usage  = RHI::EImageUsageFlags::ColorAttachment | RHI::EImageUsageFlags::Sampled |
                             RHI::EImageUsageFlags::Storage | RHI::EImageUsageFlags::TransferDst | RHI::EImageUsageFlags::TransferSrc;
            return true;

        // Storage for the compute stages, which trace at the quality level's size while GTAOBlur stays full size.
        case ENamedImage::GTAOEdges:
        case ENamedImage::GTAO:
        case ENamedImage::GTAODenoise:
        case ENamedImage::GTAOBlur:
        {
            const FUIntVector2 Size = (Image == ENamedImage::GTAOBlur) ? Extent : GetGTAOTraceExtent(Extent);
            OutDesc.Dimension = FUIntVector3(Size.x, Size.y, 1);
            // Visibility in r and the bent normal's world-space lean in gba, the edges alone being one channel.
            OutDesc.Format    = (Image == ENamedImage::GTAOEdges) ? EFormat::R8_UNORM : EFormat::RGBA8_UNORM;
            OutDesc.Usage     = RHI::EImageUsageFlags::ColorAttachment | RHI::EImageUsageFlags::Sampled |
                                RHI::EImageUsageFlags::Storage;
            return true;
        }

        // The trace, its blur and the history it gathers from run at half resolution, then upsample into a full size ScreenSpaceGI.
        case ENamedImage::ScreenSpaceGITrace:
        case ENamedImage::ScreenSpaceGIBlur:
        case ENamedImage::ScreenSpaceGI:
        case ENamedImage::ScreenSpaceGIHistory:
            if (Image != ENamedImage::ScreenSpaceGI)
            {
                OutDesc.Dimension = FUIntVector3((Extent.x + 1u) / 2u, (Extent.y + 1u) / 2u, 1);
            }
            OutDesc.Format    = EFormat::RGBA16_FLOAT;
            OutDesc.Usage     = RHI::EImageUsageFlags::Sampled | ((Image == ENamedImage::ScreenSpaceGIHistory)
                                    ? RHI::EImageUsageFlags::TransferDst : RHI::EImageUsageFlags::Storage);
            return true;

        case ENamedImage::ScreenSpaceGIAccumA:
        case ENamedImage::ScreenSpaceGIAccumB:
        case ENamedImage::ScreenSpaceGIDepthA:
        case ENamedImage::ScreenSpaceGIDepthB:
        {
            const bool bDepth = Image == ENamedImage::ScreenSpaceGIDepthA || Image == ENamedImage::ScreenSpaceGIDepthB;
            OutDesc.Dimension = FUIntVector3((Extent.x + 1u) / 2u, (Extent.y + 1u) / 2u, 1);
            OutDesc.Format    = bDepth ? EFormat::RG16_FLOAT : EFormat::RGBA16_FLOAT;
            OutDesc.Usage     = kHistoryUsage;
            return true;
        }

        // Red is the mask the lighting reads, green the contact trace the resolve boxes.
        case ENamedImage::SunFarShadowMask:
            OutDesc.Format = EFormat::RG8_UNORM;
            OutDesc.Usage  = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            return true;

        // Sky visibility in r and the bent normal's world-space lean in gba, traced at half resolution and upsampled against depth.
        case ENamedImage::DistanceFieldAOTrace:
        case ENamedImage::DistanceFieldAO:
            if (Image == ENamedImage::DistanceFieldAOTrace)
            {
                OutDesc.Dimension = FUIntVector3((Extent.x + 1u) / 2u, (Extent.y + 1u) / 2u, 1);
            }
            OutDesc.Format = EFormat::RGBA8_UNORM;
            OutDesc.Usage  = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            return true;

        // At the trace resolution, the traced reflection and the blur chain the resolve picks a level from by roughness.
        case ENamedImage::SSRTrace:
        // At the trace resolution, the closest depth of each block and the coarser cells the trace skips empty space with.
        case ENamedImage::SSRPyramid:
        {
            const FUIntVector2 Size = GetSSRTraceExtent(Extent);
            OutDesc.Dimension = FUIntVector3(Size.x, Size.y, 1);
            OutDesc.Format    = (Image == ENamedImage::SSRTrace) ? EFormat::RGBA16_FLOAT : EFormat::R32_FLOAT;
            OutDesc.MipCount  = GetSSRMipCount(Size);
            OutDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            return true;
        }

        // At the trace resolution, the normal and roughness of the pixel each pyramid texel kept, and each texel's blur level.
        case ENamedImage::SSRSurface:
        case ENamedImage::SSRMipLevel:
        {
            const FUIntVector2 Size = GetSSRTraceExtent(Extent);
            OutDesc.Dimension = FUIntVector3(Size.x, Size.y, 1);
            OutDesc.Format    = (Image == ENamedImage::SSRMipLevel) ? EFormat::R16_FLOAT : EFormat::RGBA16_FLOAT;
            OutDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            return true;
        }

        // Half resolution, the far-field fog segment AtmosphereComposite upsamples by the depth each texel marched against.
        case ENamedImage::FogShaft:
        case ENamedImage::FogShaftDepth:
        case ENamedImage::GroundFog:
        case ENamedImage::GroundFogDepth:
        case ENamedImage::GroundFogRaw:
            OutDesc.Dimension = FUIntVector3((Extent.x + 1u) / 2u, (Extent.y + 1u) / 2u, 1);
            OutDesc.Format    = (Image == ENamedImage::FogShaftDepth || Image == ENamedImage::GroundFogDepth) ? EFormat::R32_FLOAT : EFormat::RGBA16_FLOAT;
            OutDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            return true;

        // Reverse-Z like the scene depth, so the two compare directly.
        case ENamedImage::CustomDepth:
            OutDesc.Format = EFormat::D32;
            OutDesc.Usage  = RHI::EImageUsageFlags::DepthAttachment | RHI::EImageUsageFlags::Sampled;
            return true;

        // The visibility ids the custom depth geometry drew, which the stencil resolve turns into stencil values.
        case ENamedImage::CustomDepthVis:
            OutDesc.Format = EFormat::R32_UINT;
            return true;

        case ENamedImage::CustomStencil:
            OutDesc.Format = EFormat::R8_UINT;
            return true;

        case ENamedImage::GTAOWorkingDepth:
        {
            const FUIntVector2 Size = GetGTAOTraceExtent(Extent);
            OutDesc.Dimension = FUIntVector3(Size.x, Size.y, 1);
            OutDesc.Format    = EFormat::R32_FLOAT;
            OutDesc.MipCount  = GTAODepthMipLevels;
            OutDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            return true;
        }

        default:
            return false;
        }
    }

    void FDefaultSceneRenderer::EnsureOptionalViewImages(FSceneView& View)
    {
        if (RenderFrame == nullptr || View.Size.x == 0 || View.Size.y == 0)
        {
            return;
        }

        const FFrameData& Frame = *RenderFrame;

        // Its format follows the reflection quality.
        SelectViewImage(View, ENamedImage::GBufferB);

        // Exactly the conditions the consuming passes early-out on, so a target exists when needed.
        const bool bTranslucency = !Frame.Geometry.TranslucentDrawList.IsEmpty();
        const bool bDecals       = !Frame.Primitives.DecalBatches.IsEmpty();
        const bool bWater        = !Frame.Water.GridResolutions.IsEmpty();
        const SPostProcessSettings* PostSettings = Frame.PostProcess.bHasActivePostProcess ? &Frame.PostProcess.ActivePostProcessStorage : nullptr;
        const bool bDepthOfField = PostSettings != nullptr && PostSettings->bEnabled && PostSettings->DepthOfFieldFStop > 0.0f;
        const bool bRainLens     = Frame.Weather.bActive && Frame.Weather.bDrops && Frame.Weather.State.Params.Rain.Refraction > 0.0f;

        auto Want = [this, &View](ENamedImage Image, bool bNeeded)
        {
            if (bNeeded)
            {
                View.ImageLastUsedTick[(int)Image] = OptionalImageTick;
                // GTAO's and SSR's trace resolutions follow their quality levels, so a level change resizes those targets here.
                SelectViewImage(View, Image);
            }
        };

        Want(ENamedImage::Accum,           bTranslucency);
        Want(ENamedImage::Revealage,       bTranslucency);
        const CRendererSettings* RendererSettings = GetDefault<CRendererSettings>();
        const bool bSSR = RendererSettings != nullptr && RendererSettings->bScreenSpaceReflections;
        // Depth of field and refracting rain borrow the copy as well, so they need the image without water too.
        Want(ENamedImage::WaterRefraction, bWater || bDepthOfField || bRainLens);
        Want(ENamedImage::SceneDepthCopy,  bWater);
        Want(ENamedImage::DBufferA,        bDecals);
        Want(ENamedImage::DBufferB,        bDecals);
        Want(ENamedImage::DBufferC,        bDecals);
        Want(ENamedImage::DBufferD,        bDecals);

        const bool bTemporal = IsSMAAT2xEnabledFor(View);
        const bool bHadTemporalTargets = View.Images[(int)ENamedImage::TemporalHistoryA].IsValid()
                                      && View.Images[(int)ENamedImage::TemporalHistoryB].IsValid();
        // Storage slots too, since the material pass writes each moving surface's own motion over the camera-only base.
        Want(ENamedImage::Velocity,         bTemporal || IsTemporalUpscalerFor(View) || View.Settings.Mode == ESceneViewMode::Velocity);
        Want(ENamedImage::TemporalHistoryA, bTemporal);
        Want(ENamedImage::TemporalHistoryB, bTemporal);

        const bool bBuiltInTAA = View.Upscaler == &BuiltInTemporalAA;
        const bool bHadTAATargets = View.Images[(int)ENamedImage::TemporalAAHistoryA].IsValid()
                                 && View.Images[(int)ENamedImage::TemporalAAHistoryB].IsValid();
        Want(ENamedImage::TemporalAAHistoryA, bBuiltInTAA);
        Want(ENamedImage::TemporalAAHistoryB, bBuiltInTAA);
        // A freshly created pair holds whatever the allocator handed back, which is not a previous frame.
        if (bBuiltInTAA && !bHadTAATargets)
        {
            View.bTemporalHistoryValid = false;
        }
        Want(ENamedImage::UpscaledHDR,      IsUpscalingView(View) && !bBuiltInTAA);

        const bool bGTAO = IsGTAOEnabled();
        Want(ENamedImage::GTAOWorkingDepth, bGTAO);
        Want(ENamedImage::GTAOEdges,        bGTAO);
        Want(ENamedImage::GTAO,             bGTAO);
        Want(ENamedImage::GTAODenoise,      bGTAO);
        Want(ENamedImage::GTAOBlur,         bGTAO);

        // A new or resized history holds whatever the allocator handed back, which is not a previous frame.
        const bool           bScreenSpaceGI = WantsScreenSpaceGI(View);
        const RHI::FTextureH OldGIHistory   = View.Images[(int)ENamedImage::ScreenSpaceGIHistory].Texture;
        Want(ENamedImage::ScreenSpaceGITrace,   bScreenSpaceGI);
        Want(ENamedImage::ScreenSpaceGIBlur,    bScreenSpaceGI);
        Want(ENamedImage::ScreenSpaceGI,        bScreenSpaceGI);
        Want(ENamedImage::ScreenSpaceGIHistory, bScreenSpaceGI);
        if (!bScreenSpaceGI || View.Images[(int)ENamedImage::ScreenSpaceGIHistory].Texture != OldGIHistory)
        {
            View.bScreenSpaceGIHistoryValid = false;
        }

        const RHI::FTextureH OldGIAccum = View.Images[(int)ENamedImage::ScreenSpaceGIAccumA].Texture;
        for (ENamedImage Image : { ENamedImage::ScreenSpaceGIAccumA, ENamedImage::ScreenSpaceGIAccumB,
                                   ENamedImage::ScreenSpaceGIDepthA, ENamedImage::ScreenSpaceGIDepthB })
        {
            Want(Image, bScreenSpaceGI);
        }
        if (!bScreenSpaceGI || View.Images[(int)ENamedImage::ScreenSpaceGIAccumA].Texture != OldGIAccum)
        {
            View.bScreenSpaceGIAccumValid = false;
        }

        Want(ENamedImage::SunFarShadowMask, View.bIsPrimary && WantsSunFarShadowMask());
        const bool bDistanceFieldAO = WantsDistanceFieldAO(View);
        Want(ENamedImage::DistanceFieldAOTrace, bDistanceFieldAO);
        Want(ENamedImage::DistanceFieldAO,      bDistanceFieldAO);
        Want(ENamedImage::SSRTrace,         bSSR);
        Want(ENamedImage::SSRPyramid,       bSSR);
        Want(ENamedImage::SSRSurface,       bSSR);
        Want(ENamedImage::SSRMipLevel,      bSSR);

        const bool bFogShafts = Frame.Volumetrics.bHasFog && Frame.Volumetrics.FarShaftSteps > 0u;
        Want(ENamedImage::FogShaft,         bFogShafts);
        Want(ENamedImage::FogShaftDepth,    bFogShafts);

        const bool bGroundFog = !Frame.GroundFog.Layers.IsEmpty();
        Want(ENamedImage::GroundFog,        bGroundFog);
        Want(ENamedImage::GroundFogDepth,   bGroundFog);
        Want(ENamedImage::GroundFogRaw,     bGroundFog);

        const bool bCustomDepth = View.bIsPrimary && Frame.Views.CustomDepthCullView != Constants::kIndexNoneU32;
        Want(ENamedImage::CustomDepth,      bCustomDepth);
        Want(ENamedImage::CustomDepthVis,   bCustomDepth);
        Want(ENamedImage::CustomStencil,    bCustomDepth);

        // A freshly created pair holds whatever the allocator handed back, which is not a previous frame.
        if (bTemporal && !bHadTemporalTargets)
        {
            View.bTemporalHistoryValid = false;
        }

        ReleaseIdleOptionalImages(View);
    }

    void FDefaultSceneRenderer::ReleaseIdleOptionalImages(FSceneView& View)
    {
        // Long enough to survive walking past glass, short enough that empty levels stop paying.
        constexpr uint64 kIdleTicksBeforeRelease = 600;   // ~10s at 60fps

        if (OptionalImageTick < kIdleTicksBeforeRelease)
        {
            return;
        }

        for (int32 i = 0; i < (int32)ENamedImage::Num; ++i)
        {
            const ENamedImage Image = (ENamedImage)i;
            if (!IsOptionalNamedImage(Image))
            {
                continue;
            }

            FSceneImage& Slot = View.Images[i];
            if (!Slot.IsValid())
            {
                continue;
            }

            if (OptionalImageTick - View.ImageLastUsedTick[i] >= kIdleTicksBeforeRelease)
            {
                // Frame-deferred, since a frame already recorded against this image is still in flight.
                Slot.Release();
                View.SizedImages[i].Release();
                View.bImageStale[i] = false;
            }
        }
    }

    void FDefaultSceneRenderer::PointAtView(FSceneView& View)
    {
        LUMINA_PROFILE_SCOPE();
        CurrentView = &View;
        EnsureOptionalViewImages(View);
    }

    void FDefaultSceneRenderer::InitViewImages(FSceneView& View)
    {
        const FUIntVector2 DisplayExtent = View.DisplaySize;
        if (!View.bDynamicSize)
        {
            View.MaxSize = View.Size;
        }

        // A view taken over by a new owner, or resized, has no last camera worth reprojecting through.
        View.bPrevViewProjectionValid = false;
        View.bCloudHistoryValid       = false;
        View.bFroxelHistoryValid      = false;
        View.bAdaptedLuminanceValid   = false;
        for (int i = 0; i < (int)ENamedImage::Num; ++i)
        {
            View.Images[i] = NamedImages[i].Borrow();
        }

        RHI::FTextureDesc Desc;
        Desc.Type      = RHI::ETextureType::Tex2D;
        Desc.Dimension = FUIntVector3(DisplayExtent.x, DisplayExtent.y, 1);

        Desc.Format = EFormat::RGBA8_UNORM;
        Desc.Usage  = RHI::EImageUsageFlags::ColorAttachment | RHI::EImageUsageFlags::Sampled |
                      RHI::EImageUsageFlags::TransferDst | RHI::EImageUsageFlags::TransferSrc;
        View.Output = CreateSceneImage(Desc);

        // Everything after tonemapping runs at display resolution, the anti-aliasing included.

        // LDR + post-process ping-pong scratch; both copy source/dest in the PP chain hand-off.
        Desc.Format = EFormat::RGBA8_UNORM;
        Desc.Usage  = RHI::EImageUsageFlags::ColorAttachment | RHI::EImageUsageFlags::Sampled |
                      RHI::EImageUsageFlags::TransferSrc | RHI::EImageUsageFlags::TransferDst;
        View.Images[(int)ENamedImage::LDR]                = CreateSceneImage(Desc);
        View.Images[(int)ENamedImage::PostProcessScratch] = CreateSceneImage(Desc);

        Desc.Usage  = RHI::EImageUsageFlags::ColorAttachment | RHI::EImageUsageFlags::Sampled;

        Desc.Format = EFormat::RG8_UNORM;
        View.Images[(int)ENamedImage::SMAAEdges] = CreateSceneImage(Desc);

        Desc.Format = EFormat::RGBA8_UNORM;
        View.Images[(int)ENamedImage::SMAABlend] = CreateSceneImage(Desc);

        // Depth set only where an edge was found, so the blend-weight pass early-Z rejects every other pixel.
        Desc.Format = EFormat::D16;
        Desc.Usage  = RHI::EImageUsageFlags::DepthAttachment;
        View.Images[(int)ENamedImage::SMAAEdgeMask] = CreateSceneImage(Desc);

        for (ENamedImage Image : kRequiredSizedImages)
        {
            SelectViewImage(View, Image);
        }

        {
            float FroxelScale = 1.0f;
            if (const CRendererSettings* RS = GetDefault<CRendererSettings>())
            {
                FroxelScale = Math::Clamp(RS->FroxelResolutionScale, 0.25f, 2.0f);
            }
            FroxelGridSize = FUIntVector3(
                Math::Max(1u, (uint32)(GFroxelGridX * FroxelScale + 0.5f)),
                Math::Max(1u, (uint32)(GFroxelGridY * FroxelScale + 0.5f)),
                Math::Max(1u, (uint32)(GFroxelGridZ * FroxelScale + 0.5f)));

            RHI::FTextureDesc FroxelDesc;
            FroxelDesc.Type      = RHI::ETextureType::Tex3D;
            FroxelDesc.Dimension = FroxelGridSize;
            FroxelDesc.Format    = EFormat::RGBA16_FLOAT;
            FroxelDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            View.Images[(int)ENamedImage::FroxelScatter]    = CreateSceneImage(FroxelDesc);
            View.Images[(int)ENamedImage::FroxelIntegrated] = CreateSceneImage(FroxelDesc);
            // Only the primary view carries a previous view projection to reproject through.
            if (View.bIsPrimary)
            {
                View.Images[(int)ENamedImage::FroxelScatterHistory] = CreateSceneImage(FroxelDesc);
            }
            View.bFroxelHistoryValid = false;
        }

        {
            RHI::FTextureDesc AerialDesc;
            AerialDesc.Type      = RHI::ETextureType::Tex3D;
            AerialDesc.Dimension = FUIntVector3(kAerialLUTSize, kAerialLUTSize, kAerialLUTSlices);
            AerialDesc.Format    = EFormat::RGBA16_FLOAT;
            AerialDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            View.Images[(int)ENamedImage::AerialInScatter]     = CreateSceneImage(AerialDesc);
            View.Images[(int)ENamedImage::AerialTransmittance] = CreateSceneImage(AerialDesc);
        }

        {
            RHI::FTextureDesc LUTDesc;
            LUTDesc.Type   = RHI::ETextureType::Tex2D;
            LUTDesc.Format = EFormat::RGBA16_FLOAT;
            LUTDesc.Usage  = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;

            LUTDesc.Dimension = FUIntVector3(SKY_TRANSMITTANCE_LUT_WIDTH, SKY_TRANSMITTANCE_LUT_HEIGHT, 1);
            View.Images[(int)ENamedImage::AtmosphereTransmittance] = CreateSceneImage(LUTDesc);
            LUTDesc.Dimension = FUIntVector3(SKY_MULTISCATTER_LUT_SIZE * 2u, SKY_MULTISCATTER_LUT_SIZE, 1);
            View.Images[(int)ENamedImage::AtmosphereMultiScatter]  = CreateSceneImage(LUTDesc);
            LUTDesc.Dimension = FUIntVector3(SKY_VIEW_LUT_WIDTH * 2u, SKY_VIEW_LUT_HEIGHT, 1);
            View.Images[(int)ENamedImage::SkyView]                 = CreateSceneImage(LUTDesc);
            View.AtmosphereLUTAerosol = -1.0f;
        }

        {
            RHI::FTextureDesc CloudDesc;
            CloudDesc.Type      = RHI::ETextureType::Tex3D;
            CloudDesc.Dimension = FUIntVector3(kCloudNoiseSize, kCloudNoiseSize, kCloudNoiseSize);
            CloudDesc.Format    = EFormat::RGBA8_UNORM;
            CloudDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            View.Images[(int)ENamedImage::CloudNoise] = CreateSceneImage(CloudDesc);
            View.bCloudNoiseBaked = false;

            RHI::FTextureDesc WeatherDesc;
            WeatherDesc.Type      = RHI::ETextureType::Tex2D;
            WeatherDesc.Dimension = FUIntVector3(kCloudNoiseSize, kCloudNoiseSize, 1);
            WeatherDesc.Format    = EFormat::RGBA16_FLOAT;
            WeatherDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            View.Images[(int)ENamedImage::CloudWeather] = CreateSceneImage(WeatherDesc);

            int32 CloudShadowRes = 512;
            if (const CRendererSettings* RS = GetDefault<CRendererSettings>())
            {
                CloudShadowRes = Math::Clamp(RS->CloudShadowResolution, 128, 2048);
            }
            RHI::FTextureDesc CloudShadowDesc;
            CloudShadowDesc.Type      = RHI::ETextureType::Tex2D;
            CloudShadowDesc.Dimension = FUIntVector3((uint32)CloudShadowRes, (uint32)CloudShadowRes, 1);
            CloudShadowDesc.Format    = EFormat::R16_FLOAT;
            CloudShadowDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            View.Images[(int)ENamedImage::CloudShadow] = CreateSceneImage(CloudShadowDesc);
        }

        {
            // Auto-exposure adapted luminance, a 1x1 persistent R32F carried across frames.
            RHI::FTextureDesc AdaptedDesc;
            AdaptedDesc.Type      = RHI::ETextureType::Tex2D;
            AdaptedDesc.Dimension = FUIntVector3(1, 1, 1);
            AdaptedDesc.Format    = EFormat::R32_FLOAT;
            AdaptedDesc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            View.Images[(int)ENamedImage::AdaptedLuminance] = CreateSceneImage(AdaptedDesc);
        }

        NameOwnedImages(View.Images);
        RHI::SetDebugName(View.Output.Texture, "View.Output");
    }

    void FDefaultSceneRenderer::BakeBRDFLUT()
    {
        constexpr uint32 BRDFLutSize = 256u;

        FSharedRenderResources& Shared = Render().GetSharedRenderResources();

        Shared.BRDFLut = RHI::Textures::Create(RHI::FManagedTextureDesc
        {
            .Width    = BRDFLutSize,
            .Height   = BRDFLutSize,
            .Format   = EFormat::RG16_FLOAT,
            .bStorage = true,
            .DebugName = "Shared.BRDFLut"
        });
        Shared.BRDFLutUAV = RHI::Textures::StorageSlot(Shared.BRDFLut, 0);

        static const FShaderH ComputeShader = FShaderLibrary::Get("BRDFIntegration.slang");
        if (!ComputeShader)
        {
            return;
        }

        const FShaderEntry* ComputeEntry = FShaderLibrary::Resolve(ComputeShader);
        if (ComputeEntry == nullptr)
        {
            return;
        }

        RHI::FPipelineH Pipeline = RHI::CreateComputePipeline(ComputeEntry->Source());

        RHI::FCmdListH CL = RHI::OpenCommandList();
        RHI::CmdSetPipeline(CL, Pipeline);

        struct FBRDFArgs { uint32 OutUAV; uint32 Width; uint32 Height; uint32 _Pad0; };
        const FBRDFArgs Args{ Shared.BRDFLutUAV, BRDFLutSize, BRDFLutSize, 0 };
        const RHI::GPUPtr ArgsPtr = RHI::CopyTransient(Args);

        constexpr uint32 BRDFLutTile = 8u;
        const uint32 Groups = RenderUtils::GetGroupCount(BRDFLutSize, BRDFLutTile);
        RHI::CmdDispatch(CL, ArgsPtr, Groups, Groups, 1);
        RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::PixelShader | EStageFlags::Compute);

        const uint64 BakeValue = RHI::Submit(RHI::EQueueType::Graphics, TSpan<const RHI::FCmdListH>{&CL, 1});
        RHI::WaitSemaphore(RHI::GetQueueTimeline(RHI::EQueueType::Graphics), BakeValue);
        RHI::Retire(Pipeline);
    }

    void FDefaultSceneRenderer::InitSkyCube(uint32 FaceSize)
    {
        bSkyTargetsBlack = false;
        RHI::FTextureDesc Desc;
        Desc.Type       = RHI::ETextureType::TexCube;
        Desc.Dimension  = FUIntVector3(FaceSize, FaceSize, 1);
        Desc.LayerCount = 6;
        Desc.Format     = EFormat::R11G11B10_FLOAT;
        Desc.Usage      = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage | RHI::EImageUsageFlags::TransferDst;

        NamedImages[(int)ENamedImage::SkyCube] = CreateSceneImage(Desc);
    }

    void FDefaultSceneRenderer::InitIBLConvolutionTargets(const FIBLBakeResolution& Resolution)
    {
        {
            RHI::FTextureDesc Desc;
            Desc.Type       = RHI::ETextureType::TexCube;
            Desc.Dimension  = FUIntVector3(Resolution.Irradiance, Resolution.Irradiance, 1);
            Desc.LayerCount = 6;
            Desc.Format     = EFormat::R11G11B10_FLOAT;
            Desc.Usage      = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage | RHI::EImageUsageFlags::TransferDst;

            NamedImages[(int)ENamedImage::SkyIrradiance] = CreateSceneImage(Desc);
        }

        {
            RHI::FTextureDesc Desc;
            Desc.Type       = RHI::ETextureType::TexCube;
            Desc.Dimension  = FUIntVector3(Resolution.Prefilter, Resolution.Prefilter, 1);
            Desc.LayerCount = 6;
            Desc.MipCount   = Resolution.Mips;
            Desc.Format     = EFormat::R11G11B10_FLOAT;
            Desc.Usage      = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage | RHI::EImageUsageFlags::TransferDst;

            NamedImages[(int)ENamedImage::SkyPrefilter] = CreateSceneImage(Desc);
        }

        NameOwnedImages(NamedImages);
    }

    void FDefaultSceneRenderer::SyncReflectionProbeArray(uint32 FaceSize, uint32 NumProbes)
    {
        const bool bMatches = NamedImages[(int)ENamedImage::ProbePrefiltered].IsValid()
                           && FaceSize == ProbeArrayFaceSize && NumProbes == ProbeArrayProbes;
        if (FaceSize == 0 || NumProbes == 0 || bMatches)
        {
            return;
        }

        NamedImages[(int)ENamedImage::ProbePrefiltered].Release();
        ProbeArrayFaceSize = FaceSize;
        ProbeArrayProbes   = NumProbes;

        // Down to an eight texel face whatever the top size, so the roughest mip stays as blurry as it always was.
        uint32 MipCount = 1;
        for (uint32 Size = FaceSize; Size > 8u; Size >>= 1)
        {
            ++MipCount;
        }

        {
            RHI::FTextureDesc Desc;
            Desc.Type       = RHI::ETextureType::TexCubeArray;
            Desc.Dimension  = FUIntVector3(FaceSize, FaceSize, 1);
            Desc.LayerCount = NumProbes * 6;
            Desc.MipCount   = MipCount;
            Desc.Format     = EFormat::R11G11B10_FLOAT;
            Desc.Usage      = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage | RHI::EImageUsageFlags::TransferDst;

            NamedImages[(int)ENamedImage::ProbePrefiltered] = CreateSceneImage(Desc);
        }

        RHI::FCmdListH CL = RHI::OpenCommandList();
        const float Black[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        RHI::CmdBarrier(CL, EStageFlags::PixelShader | EStageFlags::Compute, EStageFlags::Transfer);
        RHI::CmdClearTexture(CL, NamedImages[(int)ENamedImage::ProbePrefiltered].Texture, Black);
        Barriers::TransferToShaders(CL);
        const uint64 ClearValue = RHI::Submit(RHI::EQueueType::Graphics, TSpan<const RHI::FCmdListH>{&CL, 1});
        RHI::WaitSemaphore(RHI::GetQueueTimeline(RHI::EQueueType::Graphics), ClearValue);

        NameOwnedImages(NamedImages);
    }

    void FDefaultSceneRenderer::SyncProbeCaptureCube(uint32 FaceSize)
    {
        if (FaceSize == 0 || FaceSize == ProbeCaptureCubeSize)
        {
            return;
        }

        NamedImages[(int)ENamedImage::ProbeCaptureCube].Release();

        RHI::FTextureDesc Desc;
        Desc.Type       = RHI::ETextureType::TexCube;
        Desc.Dimension  = FUIntVector3(FaceSize, FaceSize, 1);
        Desc.LayerCount = 6;
        // Matches the HDR scene color it is copied from, which keeps that copy a format-identical blit.
        Desc.Format     = EFormat::RGBA16_FLOAT;
        Desc.Usage      = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::TransferDst;

        NamedImages[(int)ENamedImage::ProbeCaptureCube] = CreateSceneImage(Desc);
        ProbeCaptureCubeSize = FaceSize;

        NameOwnedImages(NamedImages);
    }

    void FDefaultSceneRenderer::SyncIBLResolution(const FIBLBakeResolution& Resolution)
    {
        if (Resolution == AppliedIBLResolution)
        {
            return;
        }

        NamedImages[(int)ENamedImage::SkyCube].Release();
        NamedImages[(int)ENamedImage::SkyIrradiance].Release();
        NamedImages[(int)ENamedImage::SkyPrefilter].Release();

        InitSkyCube(Resolution.SkyCube);
        InitIBLConvolutionTargets(Resolution);

        for (FSceneView& View : SceneViews)
        {
            View.Images[(int)ENamedImage::SkyCube]       = NamedImages[(int)ENamedImage::SkyCube].Borrow();
            View.Images[(int)ENamedImage::SkyIrradiance] = NamedImages[(int)ENamedImage::SkyIrradiance].Borrow();
            View.Images[(int)ENamedImage::SkyPrefilter]  = NamedImages[(int)ENamedImage::SkyPrefilter].Borrow();
        }

        AppliedIBLResolution = Resolution;
    }

    void FDefaultSceneRenderer::InitFrameResources()
    {
        FSceneView& Primary = SceneViews[0];

        // A fresh output slot, since this frame's UI draw data already names the old one and must keep sampling it.
        ReleaseViewImages(Primary);
        InitViewImages(Primary);
    }

    void FDefaultSceneRenderer::EnsureStreamingFeedbackBuffer()
    {
        // One uint per material slot, not per texture, so it grows with the table or slots past it never stream in.
        constexpr uint32 kMinFeedbackSlots = 4096;
        const uint32 WantedSlots = (uint32)Math::NextPowerOfTwo((int)Math::Max(Render().GetMaterialManager().GetCapacity(), kMinFeedbackSlots));
        if (StreamingFeedbackBuffer && StreamingFeedbackSlots >= WantedSlots)
        {
            return;
        }

        StreamingFeedbackSlots = WantedSlots;
        const uint64 Bytes     = (uint64)StreamingFeedbackSlots * sizeof(uint32);

        StreamingFeedbackBuffer = CreateSceneBuffer(Bytes, "Streaming.Feedback");
        const TVector<uint32> Zeros(StreamingFeedbackSlots, 0u);
        RHI::UploadBuffer(StreamingFeedbackBuffer, Zeros.GetData(), Bytes);

        // Zeroed stamps leave any readback of the old size behind the published mark, so it is never read.
        for (uint32 i = 0; i < RHI::kFramesInFlight; ++i)
        {
            StreamingFeedbackReadback[i] = RHI::Malloc(Bytes, RHI::kDefaultAlign, RHI::EMemoryType::CPURead);
            RHI::SetDebugName(StreamingFeedbackReadback[i].Gpu, "Readback.StreamingFeedback");
            StreamingFeedbackStamp[i] = 0;
        }
    }

    void FDefaultSceneRenderer::CollectStreamingFeedback(RHI::FCmdListH CL)
    {
        if (!StreamingFeedbackBuffer || StreamingFeedbackSlots == 0)
        {
            return;
        }

        const uint32 Slot = CurrentFrameSlot;
        if (!StreamingFeedbackReadback[Slot])
        {
            return;
        }

        // The deferred lanes report a rotating share of their groups, so only a whole window is a complete mask.
        if (++StreamingFeedbackTick % STREAMING_FEEDBACK_WINDOW != 0u)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Streaming Feedback");

        // Every material lane that reports into the mask has run by now, so it is complete.
        RHI::CmdBarrier(CL, EStageFlags::PixelShader | EStageFlags::Compute, EStageFlags::Transfer);
        RHI::CmdMemcpy(CL, { StreamingFeedbackReadback[Slot].Gpu, StreamingFeedbackBuffer.Size }, StreamingFeedbackBuffer);

        // Zero AFTER the copy, so the next window holds only what it sampled, not a growing union.
        RHI::CmdBarrier(CL, EStageFlags::Transfer, EStageFlags::Transfer);
        RHI::CmdMemset(CL, StreamingFeedbackBuffer);

        // Host too, since the CPU reads the readback copy once this slot's timeline value lands.
        RHI::CmdBarrier(CL, EStageFlags::Transfer, EStageFlags::PixelShader | EStageFlags::Compute | EStageFlags::Host);

        StreamingFeedbackStamp[Slot] = ++StreamingFeedbackFrame;
    }

    void FDefaultSceneRenderer::PublishStreamingFeedback()
    {
        FTextureStreamingManager* Streaming = FTextureStreamingManager::TryGet();
        if (Streaming == nullptr || StreamingFeedbackSlots == 0)
        {
            return;
        }

        // The slot written kFramesInFlight ago, whose copy the frame ring has already waited on.
        const uint32 Slot = (CurrentFrameSlot + 1u) % RHI::kFramesInFlight;
        // A slot keeps its last window between copies, and resubmitting it would reset what streaming already holds.
        if (StreamingFeedbackStamp[Slot] <= StreamingFeedbackPublished || !StreamingFeedbackReadback[Slot])
        {
            return;
        }
        StreamingFeedbackPublished = StreamingFeedbackStamp[Slot];

        const uint32* Masks = StreamingFeedbackReadback[Slot].CpuAs<const uint32>();
        if (Masks == nullptr)
        {
            return;
        }

        Streaming->SubmitMaterialFeedback(Masks, StreamingFeedbackSlots);
    }

    // Sized for every retained light being visible at once, so the cull never needs the CPU to know how many are.
    void FDefaultSceneRenderer::EnsureLightGridCapacity(FSceneView& View)
    {
        const uint64 Capacity  = RenderFrame != nullptr ? RenderFrame->Lighting.RetainedCapacity : 0u;
        const uint64 Entries   = Capacity + 1u;
        const uint64 MaskWords = (Entries + 31u) / 32u;

        auto Ensure = [](FSceneBuffer& Buffer, uint64 Bytes) -> bool
        {
            if (Buffer.Gpu != 0 && Buffer.Size >= Bytes)
            {
                return false;
            }
            Buffer.Allocate(Buffer.SlackedBytes(Bytes));
            return true;
        };

        bRetainedLightsFresh |= Ensure(RetainedLightBuffer, sizeof(FLight) * Math::Max<uint64>(Capacity, 1u));
        bRetainedLightsFresh |= Ensure(RetainedLightBoundsBuffer, sizeof(FVector4) * Math::Max<uint64>(Capacity, 1u));
        bRetainedLightsFresh |= Ensure(RetainedLightLayerBuffer, sizeof(uint32) * Math::Max<uint64>(Capacity, 1u));
        Ensure(View.ViewLightBuffer, sizeof(FLight) * Entries);
        Ensure(View.LightTileMaskBuffer, sizeof(uint32) * MaskWords * LIGHT_MAX_TILES);
        View.bLightGridFresh |= Ensure(View.LightGridBuffer, sizeof(uint32) * (LIGHT_GRID_VISIBLE + 2u * Capacity));
    }

    uint64 FDefaultSceneRenderer::BuildViewSceneRoot(FSceneView& View)
    {
        RHI::FTransientAlloc Alloc = RHI::AllocTransient(sizeof(FSceneRoot));
        FSceneRoot* Root = static_cast<FSceneRoot*>(Alloc.Cpu);

        EnsureLightGridCapacity(View);

        *Root = SceneRootShared;
        // Exact counts, since the slack past the capacity was never written and a cull thread there would read it as a light.
        const uint32 RetainedCapacity = RenderFrame != nullptr ? RenderFrame->Lighting.RetainedCapacity : 0u;
        Root->RetainedLights      = RHI::TGPUSpan<FLight>(RetainedLightBuffer, RetainedCapacity);
        Root->RetainedLightBounds = RHI::TGPUSpan<FVector4>(RetainedLightBoundsBuffer, RetainedCapacity);
        Root->RetainedLightLayers = RHI::TGPUSpan<uint32>(RetainedLightLayerBuffer, RetainedCapacity);
        Root->ViewLights          = RHI::TGPUSpan<FLight>(View.ViewLightBuffer, RetainedCapacity + 1u);
        Root->LightTileMasks      = { View.LightTileMaskBuffer };
        Root->LightGrid           = { View.LightGridBuffer };
        Root->BRDFLutIndex       = (uint32)View.Images[(int)ENamedImage::BRDFLut].GetResourceID();
        const FSharedRenderResources& SharedTables = Render().GetSharedRenderResources();
        Root->LTCMatrixIndex     = SharedTables.LTCMatrix.SampledSlot;
        Root->LTCAmplitudeIndex  = SharedTables.LTCAmplitude.SampledSlot;
        Root->SkyIrradianceIndex = (uint32)View.Images[(int)ENamedImage::SkyIrradiance].GetResourceID();
        {
            const FSceneImage& Prefilter = View.Images[(int)ENamedImage::SkyPrefilter];
            const uint32 PrefilterID     = (uint32)Prefilter.GetResourceID();
            Root->SkyPrefilterIndex = (PrefilterID & 0x00FFFFFFu) | (Prefilter.GetNumMips() << 24);
        }
        Root->SkyCubeIndex       = (uint32)View.Images[(int)ENamedImage::SkyCube].GetResourceID();
        Root->ShadowAtlasIndex   = (uint32)ShadowAtlas.GetImage().GetResourceID();
        // The view whose visibility buffer passes under this root write and decode, so its IDs resolve against its own draw list region.
        Root->VisCullView        = CurrentCameraEarlyView;

        Root->Splines       = SplineBufferSpan;
        Root->SplinePoints  = SplinePointBufferSpan;
        Root->SplineSamples = SplineSampleBufferSpan;

        // Re-read every frame, since the slab moves when it grows and only the root holds its address.
        Root->MeshletHeaders = RHI::TGPUSpan<FMeshletHeaderGPU>::FromAddress(MeshletHeaderSlab::GetAddress(),
                                                                            MeshletHeaderSlab::GetCapacity());

        // Only the primary view reports, or a probe bake would drive residency for a 64px cube face.
        const bool bWantsFeedback = View.bIsPrimary && !bCapturingProbe;
        Root->StreamingFeedback = bWantsFeedback
            ? RHI::TGPUSpan<uint32>{ StreamingFeedbackBuffer, StreamingFeedbackSlots }
            : RHI::TGPUSpan<uint32>{};

        const FSceneImage& ProbeArray = NamedImages[(int)ENamedImage::ProbePrefiltered];
        if (!bCapturingProbe && NumActiveProbes > 0 && ProbeArray.IsValid())
        {
            Root->ReflectionProbes    = ProbeBufferSpan;
            Root->ProbeCubeArrayIndex = ((uint32)ProbeArray.GetResourceID() & 0x00FFFFFFu) | (ProbeArray.GetNumMips() << 24);
        }
        return Alloc.Gpu;
    }

    namespace
    {
        // By bytecode where it is known, so materials that compile to the same code share one pipeline.
        uint64 PipelineShaderKey(FShaderH Shader)
        {
            const FShaderEntry* Entry = FShaderLibrary::Resolve(Shader);
            return Entry != nullptr && Entry->ContentHash != 0 ? Entry->ContentHash : Shader.Handle;
        }

        uint64 HashComputeKey(FShaderH CS, TSpan<const RHI::FSpecializationConstant> Constants)
        {
            size_t Seed = 0;
            Hash::HashCombine(Seed, PipelineShaderKey(CS));
            Hash::HashCombine(Seed, 0xC0C0C0C0ull);   // disambiguate from graphics keys
            for (const RHI::FSpecializationConstant& Constant : Constants)
            {
                Hash::HashCombine(Seed, Constant.ConstantID);
                Hash::HashCombine(Seed, Constant.AsInt);
                Hash::HashCombine(Seed, (uint32)Constant.Type);
            }
            return Seed;
        }

        // An owned copy of one stage, since the library may free the entry before a background build reads it.
        struct FStageCopy
        {
            TVector<uint32> Spirv;
            FName           Path;

            bool IsSet() const { return !Spirv.IsEmpty(); }

            RHI::FShaderSource Source() const
            {
                if (Spirv.IsEmpty())
                {
                    return {};
                }
                return RHI::FShaderSource
                {
                    .Source     = TSpan<const std::byte>(reinterpret_cast<const std::byte*>(Spirv.GetData()), Spirv.Num() * sizeof(uint32)),
                    .EntryPoint = "main",
                    .DebugName  = *Path
                };
            }
        };

        FStageCopy CopyStage(const FShaderEntry* Entry)
        {
            return Entry != nullptr ? FStageCopy{ Entry->Spirv, Entry->Path } : FStageCopy{};
        }

        #if USING(WITH_EDITOR)
        void PublishEditorPipelineInfo(RHI::FPipelineH Pipeline, FShaderH StatsShader, const FName& Name)
        {
            if (!Pipeline)
            {
                return;
            }
            if (StatsShader != nullptr && !FShaderLibrary::HasPipelineStats(StatsShader))
            {
                TVector<RHI::FPipelineStat> Stats;
                if (RHI::GetPipelineStatistics(Pipeline, Stats))
                {
                    FShaderLibrary::PublishPipelineStats(StatsShader, Move(Stats));
                }
            }
            RHI::DumpPipelineISA(Pipeline, Name);
        }
        #endif
    }

    namespace
    {
        uint64 PackColorTarget(const RHI::FColorTarget& Target)
        {
            const RHI::FBlendDesc& B = Target.Blend;
            uint64 Bits = (uint64)Target.Format;
            Bits = (Bits << 1)  | (uint64)B.bBlendEnable;
            Bits = (Bits << 3)  | (uint64)B.ColorOp;
            Bits = (Bits << 4)  | (uint64)B.SrcColorFactor;
            Bits = (Bits << 4)  | (uint64)B.DstColorFactor;
            Bits = (Bits << 3)  | (uint64)B.AlphaOp;
            Bits = (Bits << 4)  | (uint64)B.SrcAlphaFactor;
            Bits = (Bits << 4)  | (uint64)B.DstAlphaFactor;
            Bits = (Bits << 4)  | (uint64)B.ColorWriteMask;
            return Bits;
        }

        RHI::FColorTarget UnpackColorTarget(uint64 Bits)
        {
            RHI::FColorTarget Target{};
            RHI::FBlendDesc& B = Target.Blend;
            B.ColorWriteMask = (uint8)(Bits & 0xF);           Bits >>= 4;
            B.DstAlphaFactor = (RHI::EFactor)(Bits & 0xF);    Bits >>= 4;
            B.SrcAlphaFactor = (RHI::EFactor)(Bits & 0xF);    Bits >>= 4;
            B.AlphaOp        = (RHI::EBlend)(Bits & 0x7);     Bits >>= 3;
            B.DstColorFactor = (RHI::EFactor)(Bits & 0xF);    Bits >>= 4;
            B.SrcColorFactor = (RHI::EFactor)(Bits & 0xF);    Bits >>= 4;
            B.ColorOp        = (RHI::EBlend)(Bits & 0x7);     Bits >>= 3;
            B.bBlendEnable   = (Bits & 0x1) != 0;             Bits >>= 1;
            Target.Format    = (EFormat)Bits;
            return Target;
        }

        enum EPrewarmKind : uint32
        {
            PrewarmGraphics = 0,
            PrewarmCompute  = 1,
        };

        // A float or bool only fills part of the union, so the rest is left out rather than recorded as noise.
        uint64 SpecializationBits(const RHI::FSpecializationConstant& Constant)
        {
            switch (Constant.Type)
            {
            case RHI::ESpecializationConstantType::Float32: return (uint64)std::bit_cast<uint32>(Constant.AsFloat);
            case RHI::ESpecializationConstantType::Boolean: return Constant.AsBool ? 1ull : 0ull;
            default:                                        return Constant.AsInt;
            }
        }

        RHI::FSpecializationConstant MakeSpecialization(uint32 Id, RHI::ESpecializationConstantType Type, uint64 Bits)
        {
            RHI::FSpecializationConstant Constant{ .ConstantID = Id, .AsInt = 0, .Type = Type };
            switch (Type)
            {
            case RHI::ESpecializationConstantType::Float32: Constant.AsFloat = std::bit_cast<float>((uint32)Bits); break;
            case RHI::ESpecializationConstantType::Boolean: Constant.AsBool = Bits != 0; break;
            default:                                        Constant.AsInt = Bits; break;
            }
            return Constant;
        }

        // Zero for a missing stage, and false when a stage has no content hash to be found by next run.
        bool RecordShaders(const FShaderH* Stages, uint32 Num, FPipelinePrewarmRecord& Out)
        {
            for (uint32 i = 0; i < Num; ++i)
            {
                if (Stages[i] == nullptr)
                {
                    continue;
                }
                const FShaderEntry* Entry = FShaderLibrary::Resolve(Stages[i]);
                if (Entry == nullptr || Entry->ContentHash == 0)
                {
                    return false;
                }
                Out.Shaders[i] = Entry->ContentHash;
            }
            return true;
        }

        bool FindRecordedShaders(const FPipelinePrewarmRecord& Record, FShaderH (&Out)[3])
        {
            for (uint32 i = 0; i < 3; ++i)
            {
                if (Record.Shaders[i] == 0)
                {
                    continue;
                }
                Out[i] = FShaderLibrary::FindByContent(Record.Shaders[i]);
                if (Out[i] == nullptr)
                {
                    return false;
                }
            }
            return true;
        }

        constexpr uint32 kPrewarmTriesPerFrame = 32;

        // A build someone already started is waited on or left alone, so its shader code is not copied twice.
        template<typename TMakeBuild>
        RHI::FPipelineH ResolvePipeline(uint64 CacheKey, const FShaderH (&Shaders)[3], bool bInBackground, TMakeBuild&& MakeBuild)
        {
            FScenePipelineCache& Cache = ScenePipelines();
            if (const RHI::FPipelineH Found = Cache.Find(CacheKey))
            {
                return Found;
            }

            const bool bPending = Cache.IsPending(CacheKey);
            if (bInBackground)
            {
                return bPending ? RHI::FPipelineH{} : Cache.Request(CacheKey, Shaders, MakeBuild());
            }
            return Cache.BuildNow(CacheKey, Shaders, bPending ? FPipelineBuild{} : MakeBuild());
        }
    }

    uint64 FDefaultSceneRenderer::PackRasterState(const FGraphicsPipelineKey& Key)
    {
        return ((uint64)Key.Topology) | ((uint64)Key.bWireframe << 8) |
               ((uint64)Key.bAlphaToCoverage << 9) | ((uint64)Key.SampleCount << 16) |
               ((uint64)Key.DepthFormat << 24) |
               ((uint64)Key.bVisBufferMasked << 56) |
               ((uint64)Key.VertexFormat << 57) | ((uint64)Key.TriCullMode << 59) |
               ((uint64)Key.SkyMode << 61);
    }

    uint64 FDefaultSceneRenderer::HashGraphicsKey(const FGraphicsPipelineKey& Key)
    {
        size_t Seed = 0;
        Hash::HashCombine(Seed, PipelineShaderKey(Key.VS));
        Hash::HashCombine(Seed, PipelineShaderKey(Key.PS));
        Hash::HashCombine(Seed, PipelineShaderKey(Key.MS));
        Hash::HashCombine(Seed, PackRasterState(Key));
        for (const RHI::FColorTarget& Target : Key.ColorTargets)
        {
            Hash::HashCombine(Seed, PackColorTarget(Target));
        }
        return Seed;
    }

    void FDefaultSceneRenderer::RecordPrewarm(const FGraphicsPipelineKey& Key)
    {
        FPipelinePrewarmRecord Record;
        const FShaderH Stages[3] = { Key.VS, Key.PS, Key.MS };
        if (Key.ColorTargets.Num() > (int32)FPipelinePrewarmRecord::kMaxWords || !RecordShaders(Stages, 3, Record))
        {
            return;
        }
        Record.Kind  = PrewarmGraphics;
        Record.State = PackRasterState(Key);
        Record.Count = (uint32)Key.ColorTargets.Num();
        for (uint32 i = 0; i < Record.Count; ++i)
        {
            Record.Words[i] = PackColorTarget(Key.ColorTargets[i]);
        }
        ScenePipelines().RecordPrewarm(Record);
    }

    void FDefaultSceneRenderer::RecordPrewarm(FShaderH CS, TSpan<const RHI::FSpecializationConstant> Constants)
    {
        FPipelinePrewarmRecord Record;
        if ((uint32)Constants.Num() > FPipelinePrewarmRecord::kMaxWords || !RecordShaders(&CS, 1, Record))
        {
            return;
        }
        Record.Kind  = PrewarmCompute;
        Record.Count = (uint32)Constants.Num();
        for (uint32 i = 0; i < Record.Count; ++i)
        {
            Record.Words[i] = SpecializationBits(Constants[i]);
            Record.Ids[i]   = (Constants[i].ConstantID & 0x00FFFFFFu) | ((uint32)Constants[i].Type << 24);
        }
        ScenePipelines().RecordPrewarm(Record);
    }

    void FDefaultSceneRenderer::PrewarmRecordedPipelines()
    {
        FScenePipelineCache& Cache = ScenePipelines();
        Cache.PrewarmRecorded(kPrewarmTriesPerFrame, [&Cache](const FPipelinePrewarmRecord& Record)
        {
            FShaderH Stages[3];
            if (!FindRecordedShaders(Record, Stages))
            {
                return false;
            }

            if (Record.Kind == PrewarmCompute)
            {
                TInlineVector<RHI::FSpecializationConstant, FPipelinePrewarmRecord::kMaxWords> Constants;
                for (uint32 i = 0; i < Math::Min(Record.Count, FPipelinePrewarmRecord::kMaxWords); ++i)
                {
                    Constants.Add(MakeSpecialization(Record.Ids[i] & 0x00FFFFFFu, (RHI::ESpecializationConstantType)(Record.Ids[i] >> 24), Record.Words[i]));
                }
                const TSpan<const RHI::FSpecializationConstant> Span(Constants.GetData(), Constants.Num());
                const uint64 CacheKey = HashComputeKey(Stages[0], Span);
                if (!Cache.Find(CacheKey) && !Cache.IsPending(CacheKey))
                {
                    Cache.Request(CacheKey, Stages, MakeComputeBuild(Stages[0], Span), true);
                }
                return true;
            }

            FGraphicsPipelineKey Key;
            Key.VS               = Stages[0];
            Key.PS               = Stages[1];
            Key.MS               = Stages[2];
            Key.Topology         = (RHI::ETopology)(Record.State & 0xFF);
            Key.bWireframe       = ((Record.State >> 8) & 0x1) != 0;
            Key.bAlphaToCoverage = ((Record.State >> 9) & 0x1) != 0;
            Key.SampleCount      = (uint8)((Record.State >> 16) & 0xFF);
            Key.DepthFormat      = (EFormat)((Record.State >> 24) & 0xFFFFFFFFull);
            Key.bVisBufferMasked = ((Record.State >> 56) & 0x1) != 0;
            Key.VertexFormat     = (uint8)((Record.State >> 57) & 0x3);
            Key.TriCullMode      = (uint8)((Record.State >> 59) & 0x3);
            Key.SkyMode          = (uint8)((Record.State >> 61) & 0x7);
            for (uint32 i = 0; i < Math::Min(Record.Count, FPipelinePrewarmRecord::kMaxWords); ++i)
            {
                Key.ColorTargets.Add(UnpackColorTarget(Record.Words[i]));
            }

            const uint64 CacheKey = HashGraphicsKey(Key);
            if (!Cache.Find(CacheKey) && !Cache.IsPending(CacheKey))
            {
                const FShaderH Shaders[3] = { Key.VS, Key.PS, Key.MS };
                Cache.Request(CacheKey, Shaders, MakeGraphicsBuild(Key), true);
            }
            return true;
        });
    }

    FPipelineBuild FDefaultSceneRenderer::MakeGraphicsBuild(const FGraphicsPipelineKey& Key)
    {
        // A handle that no longer resolves was freed since the key was built, so bail.
        const FShaderEntry* VSEntry = FShaderLibrary::Resolve(Key.VS);
        const FShaderEntry* PSEntry = FShaderLibrary::Resolve(Key.PS);
        const FShaderEntry* MSEntry = FShaderLibrary::Resolve(Key.MS);

        if ((Key.MS != nullptr && MSEntry == nullptr) || (Key.MS == nullptr && VSEntry == nullptr))
        {
            LOG_WARN("Pipeline: shader entry was released before the pipeline was built; the caller is "
                     "holding a superseded handle and must re-resolve.");
            return {};
        }

        auto MakeUInt = [](uint32 Id, uint32 Value) -> RHI::FSpecializationConstant
        {
            return RHI::FSpecializationConstant{ .ConstantID = Id, .AsInt = (uint64)Value, .Type = RHI::ESpecializationConstantType::UInt32 };
        };

        TInlineVector<RHI::FSpecializationConstant, 4> SpecConsts;
        SpecConsts.Add(MakeUInt(4, Key.bVisBufferMasked ? 1u : 0u));
        SpecConsts.Add(MakeUInt(5, (uint32)Key.VertexFormat));  // SPEC_VERTEX_FORMAT
        SpecConsts.Add(MakeUInt(7, (uint32)Key.TriCullMode));   // SPEC_TRI_CULL, per-triangle rejects
        SpecConsts.Add(MakeUInt(8, (uint32)Key.SkyMode));       // SPEC_SKY_MODE, GSkyMode_Runtime = branch at runtime

        const FShaderEntry* GeometryEntry = MSEntry != nullptr ? MSEntry : VSEntry;
        const FShaderEntry* NamedEntry    = PSEntry != nullptr ? PSEntry : GeometryEntry;

        // A meshlet stage resolves to its vertex-path twin on a device without mesh shading, so it is drawn as a vertex stage.
        const bool          bMeshStage  = MSEntry != nullptr && MSEntry->Type == ERHIShaderType::Mesh;
        const FShaderEntry* VertexEntry = bMeshStage ? nullptr : GeometryEntry;

        return [VS = CopyStage(VertexEntry), MS = CopyStage(bMeshStage ? MSEntry : nullptr), PS = CopyStage(PSEntry),
                Key, SpecConsts, StatsShader = Key.PS, Name = NamedEntry->Path]() -> RHI::FPipelineH
        {
            RHI::FRasterDesc Desc;
            Desc.Topology         = Key.Topology;
            Desc.bWireframe       = Key.bWireframe;
            Desc.bAlphaToCoverage = Key.bAlphaToCoverage;
            Desc.SampleCount      = Key.SampleCount;
            Desc.DepthFormat      = Key.DepthFormat;
            Desc.ColorTargets     = TSpan<const RHI::FColorTarget>(Key.ColorTargets.GetData(), Key.ColorTargets.Num());
            if (Key.bVisBufferMasked)
            {
                Desc.DebugName = "VisBuffer Masked";
            }
            else if (VFS::FileName(FStringView(*Name)) == "VisBufferPixel.slang")
            {
                Desc.DebugName = "VisBuffer Opaque";
            }

            const TSpan<const RHI::FSpecializationConstant> Consts(SpecConsts.GetData(), SpecConsts.Num());

            // Task-less by construction, since MeshletCull.slang compacted before any draw was recorded.
            const RHI::FPipelineH Pipeline = MS.IsSet()
                ? RHI::CreateMeshShaderPipeline(RHI::FShaderSource{}, MS.Source(), PS.Source(), Desc, Consts)
                : RHI::CreateGraphicsPipeline(VS.Source(), PS.Source(), Desc, Consts);

            #if USING(WITH_EDITOR)
            PublishEditorPipelineInfo(Pipeline, StatsShader, Name);
            #endif
            return Pipeline;
        };
    }

    FPipelineBuild FDefaultSceneRenderer::MakeComputeBuild(FShaderH CS, TSpan<const RHI::FSpecializationConstant> Constants)
    {
        const FShaderEntry* CSEntry = FShaderLibrary::Resolve(CS);
        if (CSEntry == nullptr)
        {
            LOG_WARN("Pipeline: compute shader entry was released before the pipeline was built.");
            return {};
        }

        TVector<RHI::FSpecializationConstant> OwnedConstants(Constants.begin(), Constants.end());
        return [Stage = CopyStage(CSEntry), OwnedConstants = Move(OwnedConstants), CS]() -> RHI::FPipelineH
        {
            const RHI::FPipelineH Pipeline = RHI::CreateComputePipeline(Stage.Source(),
                TSpan<const RHI::FSpecializationConstant>(OwnedConstants.GetData(), OwnedConstants.Num()));

            #if USING(WITH_EDITOR)
            // Each specialization compiles to its own binary, so its dump is named by its constants rather than overwriting the others.
            FString DumpName = Stage.Path.ToString();
            for (const RHI::FSpecializationConstant& Constant : OwnedConstants)
            {
                DumpName += Lumina::Format("_{}-{}", Constant.ConstantID, Constant.AsInt);
            }
            PublishEditorPipelineInfo(Pipeline, CS, FName(DumpName));
            #endif
            return Pipeline;
        };
    }

    FShaderH FDefaultSceneRenderer::DefaultMaterialStage(EMaterialShaderStage Stage)
    {
        const CMaterial* DefaultMaterial = CMaterial::GetDefaultMaterial();
        return IsValid(DefaultMaterial) ? DefaultMaterial->GetStage(ActiveMeshletStage(Stage)) : FShaderH{};
    }

    RHI::FPipelineH FDefaultSceneRenderer::GetOrCreatePipeline(const FGraphicsPipelineKey& Key, bool bInBackground)
    {
        return ResolvePipeline(HashGraphicsKey(Key), { Key.VS, Key.PS, Key.MS }, bInBackground, [&Key]
        {
            RecordPrewarm(Key);
            return MakeGraphicsBuild(Key);
        });
    }

    RHI::FPipelineH FDefaultSceneRenderer::GetOrCreateComputePipeline(FShaderH CS, TSpan<const RHI::FSpecializationConstant> Constants, bool bInBackground)
    {
        return ResolvePipeline(HashComputeKey(CS, Constants), { CS, FShaderH{}, FShaderH{} }, bInBackground, [&]
        {
            RecordPrewarm(CS, Constants);
            return MakeComputeBuild(CS, Constants);
        });
    }

    void FDefaultSceneRenderer::DrawFullscreen(RHI::FCmdListH CL, FShaderH PixelShader, RHI::GPUPtr Args, const FSceneImage& Target,
                                               RHI::ELoadOp LoadOp, const RHI::FBlendDesc& Blend)
    {
        static const FShaderH VertexShader = FShaderLibrary::Get("FullscreenQuad.slang");

        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        Key.ColorTargets.Emplace(Target.Desc.Format, Blend);

        RHI::FRenderPassDesc Pass;
        Pass.Color[0] = { .Texture = Target.Texture, .LoadOp = LoadOp };
        RHI::CmdBeginRenderPass(CL, Pass);
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));
        RHI::CmdDraw(CL, Args, 3);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::WriteBuffer(RHI::FCmdListH CL, RHI::GPUPtr Dst, const void* Data, uint64 Size)
    {
        RHI::FTransientAlloc Staging = RHI::AllocTransient(Size);
        Memory::Memcpy(Staging.Cpu, Data, Size);
        RHI::CmdMemcpy(CL, { Dst, Size }, { Staging.Gpu, Size });
    }

    void FDefaultSceneRenderer::WriteBufferRuns(RHI::FCmdListH CL, RHI::GPUPtr Dst, const void* Src, uint64 Stride,
                                               const TVector<FUIntVector2>& Runs, bool bFillBeforeSubmit)
    {
        uint64 Total = 0;
        for (const FUIntVector2& Run : Runs)
        {
            Total += (uint64)Run.y * Stride;
        }

        if (Total == 0)
        {
            return;
        }

        const RHI::FTransientAlloc Staging = RHI::AllocTransient(Total);
        uint8* const StagingBytes = (uint8*)Staging.Cpu;
        if (StagingBytes == nullptr)
        {
            return;
        }

        TVector<RHI::FBufferCopy>& Copies = UploadCopyScratch;
        TVector<uint64>& Cursors = UploadCursorScratch;
        Copies.Reset();
        Cursors.Reset();
        Copies.Reserve(Runs.Num());
        Cursors.Reserve(Runs.Num());

        uint64 Cursor = 0;
        for (const FUIntVector2& Run : Runs)
        {
            const uint64 Bytes = (uint64)Run.y * Stride;
            const uint64 SrcOffset = (uint64)Run.x * Stride;
            Cursors.Add(Cursor);
            if (Bytes != 0)
            {
                Copies.Add(RHI::FBufferCopy{ { Dst + SrcOffset, Bytes }, { Staging.Gpu + Cursor, Bytes } });
            }
            Cursor += Bytes;
        }

        // Thousands of scattered runs are one memcpy each, so a large upload fans out across the workers.
        auto CopyRuns = [&Runs, &Cursors, StagingBytes, Src, Stride](uint32 Begin, uint32 End)
        {
            for (uint32 i = Begin; i < End; ++i)
            {
                const FUIntVector2& Run = Runs[i];
                Memory::Memcpy(StagingBytes + Cursors[i], (const uint8*)Src + (uint64)Run.x * Stride, (uint64)Run.y * Stride);
            }
        };

        constexpr uint64 ParallelUploadBytes = 256u * 1024u;
        const uint32 NumRuns = (uint32)Runs.Num();
        if (bFillBeforeSubmit)
        {
            // The fill workers walk this array once launched, so a push after the launch could move it under them.
            ASSERT(!bDeferredStageFillsRunning);
            for (uint32 i = 0; i < NumRuns; ++i)
            {
                const uint64 Bytes = (uint64)Runs[i].y * Stride;
                const uint8* RunSource = (const uint8*)Src + (uint64)Runs[i].x * Stride;
                for (uint64 Offset = 0; Offset < Bytes; Offset += ParallelUploadBytes)
                {
                    DeferredStageFills.Emplace(StagingBytes + Cursors[i] + Offset, RunSource + Offset,
                                               Math::Min(ParallelUploadBytes, Bytes - Offset));
                }
            }
        }
        else if (Total >= ParallelUploadBytes && static_cast<unsigned int>(NumRuns) > 1u)
        {
            const uint32 MinRunsPerTask = Math::Max(1u, (uint32)(NumRuns * (ParallelUploadBytes / 8u) / Total));
            Jobs::ParallelFor(NumRuns, [&CopyRuns](const Jobs::FRange& Range)
            {
                CopyRuns(Range.Start, Range.End);
            }, MinRunsPerTask);
        }
        else
        {
            CopyRuns(0u, NumRuns);
        }

        RHI::CmdMemcpyBatch(CL, TSpan<const RHI::FBufferCopy>(Copies.GetData(), Copies.Num()));
    }

    namespace
    {
        // Elements are a few 16-byte words, so copying them as words inline beats a sized memcpy call per element.
        void GatherWords(FUIntVector4* Out, const FUIntVector4* In, const uint32* Slots, uint32 Count, uint32 Words)
        {
            for (uint32 i = 0; i < Count; ++i)
            {
                const FUIntVector4* Element = In + (uint64)Slots[i] * Words;
                for (uint32 w = 0; w < Words; ++w)
                {
                    *Out++ = Element[w];
                }
            }
        }
    }

    void FDefaultSceneRenderer::WriteBufferScatter(RHI::FCmdListH CL, RHI::GPUPtr Dst, uint64 DstBytes, const void* Src, uint64 Stride,
                                                  RHI::FGPURange Slots, const TVector<uint32>& SlotList, bool bFillBeforeSubmit)
    {
        static const FShaderH ScatterCS = FShaderLibrary::Get("ScatterUpload.slang");
        const uint32 Count = (uint32)SlotList.Num();
        if (!ScatterCS || Count == 0 || Stride == 0 || (Stride % 16u) != 0)
        {
            return;
        }

        const RHI::FTransientAlloc Staging = RHI::AllocTransient((uint64)Count * Stride);
        uint8* const StagingBytes = (uint8*)Staging.Cpu;
        if (StagingBytes == nullptr)
        {
            return;
        }

        const uint32* SlotData = SlotList.GetData();
        const uint32  Words    = (uint32)(Stride / 16u);
        if (bFillBeforeSubmit)
        {
            // The fill workers walk this array once launched, so a push after the launch could move it under them.
            ASSERT(!bDeferredStageFillsRunning);
            constexpr uint32 SlotsPerFill = 2048;
            for (uint32 First = 0; First < Count; First += SlotsPerFill)
            {
                const uint32 Num = Math::Min(SlotsPerFill, Count - First);
                DeferredStageFills.Emplace(StagingBytes + (uint64)First * Stride, (const uint8*)Src, (uint64)Num * Stride, 0,
                                           SlotData + First, Words);
                bDeferredGatherQueued = true;
            }
        }
        else
        {
            Jobs::ParallelFor(Count, [StagingBytes, Src, Words, SlotData](const Jobs::FRange& Range)
            {
                GatherWords((FUIntVector4*)StagingBytes + (uint64)Range.Start * Words, (const FUIntVector4*)Src, SlotData + Range.Start,
                            Range.End - Range.Start, Words);
            }, 1024);
        }

        struct FScatterUploadPC
        {
            RHI::TGPUSpan<uint32>        Slots;
            RHI::TGPUSpan<FUIntVector4>  Source;
            RHI::TGPUSpan<FUIntVector4>  Dest;
            uint32                       Count;
            uint32                       ElementWords;
            uint32                       _Pad0;
            uint32                       _Pad1;
        } PC = {};
        static_assert(sizeof(FScatterUploadPC) == 64, "FScatterUploadPC must match ScatterUpload.slang FScatterUploadArgs.");

        PC.Slots        = Slots;
        PC.Source       = RHI::TGPUSpan<FUIntVector4>::FromAddress(Staging.Gpu, Count * Words);
        PC.Dest         = RHI::TGPUSpan<FUIntVector4>::FromAddress(Dst, (uint32)Math::Min<uint64>(DstBytes / 16u, 0xFFFFFFFFull));
        PC.Count        = Count;
        PC.ElementWords = Words;

        DispatchCompute(CL, ScatterCS, PC, RenderUtils::GetGroupCount(Count, 64u), 1u, 1u);
    }

    void FDefaultSceneRenderer::ZeroRetainedSlotRanges(RHI::FCmdListH CL, const TVector<FUIntVector2>& Ranges, uint32 SlotCount)
    {
        LUMINA_PROFILE_SCOPE();

        // The previous frame read these entries in every stage.
        RHI::CmdBarrier(CL, EStageFlags::AllCommands, EStageFlags::Transfer);

        const auto Zero = [&Ranges, SlotCount](RHI::FCmdListH List, const FSceneBuffer& Buffer, SIZE_T Stride)
        {
            const uint32 Capacity = (uint32)Math::Min<uint64>(Buffer.Size / Stride, SlotCount);
            for (const FUIntVector2& Range : Ranges)
            {
                if (Range.x < Capacity)
                {
                    RHI::CmdMemset(List, { Buffer.Gpu + (uint64)Range.x * Stride, (uint64)Math::Min(Range.y, Capacity - Range.x) * Stride });
                }
            }
        };
        Zero(CL, RetainedCullEntryBuffer, sizeof(FInstanceCullEntry));
        Zero(CL, RetainedTransformBuffer, sizeof(FTransform3x4));
        Zero(CL, RetainedStaticBuffer,    sizeof(FInstanceStatic));
        Zero(CL, RetainedProxyBuffer,     sizeof(FInstanceProxy));

        // The deactivations and copies that follow may land on a single slot carved from a range this frame.
        RHI::CmdBarrier(CL, EStageFlags::Transfer, EStageFlags::Transfer | EStageFlags::Compute);
    }

    void FDefaultSceneRenderer::DeactivateRetainedSlots(RHI::FCmdListH CL, const TVector<uint32>& Slots)
    {
        LUMINA_PROFILE_SCOPE();

        static const FShaderH DeactivateCS = FShaderLibrary::Get("DeactivateInstances.slang");
        const uint32 Count = (uint32)Slots.Num();
        if (!DeactivateCS || Count == 0 || !RetainedCullEntryBuffer)
        {
            return;
        }

        struct FDeactivateInstancesPC
        {
            RHI::TGPUSpan<uint32> Slots;
            RHI::TGPUSpan<uint32> CullWords;
            uint32                Count;
            uint32                WordsPerEntry;
            uint32                FlagsWord;
            uint32                ClearMask;
        } PC = {};
        static_assert(sizeof(FDeactivateInstancesPC) == 48, "FDeactivateInstancesPC must match DeactivateInstances.slang FDeactivateInstancesArgs.");

        PC.Slots         = RHI::CopyTransientArray(Slots.GetData(), Count);
        PC.CullWords     = RHI::TGPUSpan<uint32>::FromAddress(RetainedCullEntryBuffer.Gpu,
                                                              (uint32)Math::Min<uint64>(RetainedCullEntryBuffer.Size / sizeof(uint32), 0xFFFFFFFFull));
        PC.Count         = Count;
        PC.WordsPerEntry = (uint32)(sizeof(FInstanceCullEntry) / sizeof(uint32));
        PC.FlagsWord     = (uint32)(offsetof(FInstanceCullEntry, DrawIDAndFlags) / sizeof(uint32));
        PC.ClearMask     = ~((uint32)EInstanceFlags::Active << 16);

        // The previous frame read these entries in every stage.
        RHI::CmdBarrier(CL, EStageFlags::AllCommands, EStageFlags::Compute);

        DispatchCompute(CL, DeactivateCS, PC, RenderUtils::GetGroupCount(Count, 64u), 1u, 1u);

        // The writes that follow land on the same entries, by copy or by scatter.
        RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::AllCommands);
    }

    void FDefaultSceneRenderer::StageWrite(RHI::GPUPtr Dst, const void* Data, uint64 Size, bool bFillBeforeSubmit)
    {
        if (Size == 0)
        {
            return;
        }

        const uint8* Source = static_cast<const uint8*>(Data);

        // Past this the per-frame ring would grow to fit a one-off burst, so the bounded upload ring takes it instead.
        constexpr uint64 RingStageLimitBytes = 8 * Constants::kMiB;
        if (Size > RingStageLimitBytes)
        {
            // Small enough that a full ring stalls one chunk at a time rather than one whole buffer.
            constexpr uint64 UploadChunkBytes = 4 * Constants::kMiB;

            ASSERT(!bDeferredStageFillsRunning);
            const uint32 FirstChunk = (uint32)DeferredStageFills.Num();
            for (uint64 Offset = 0; Offset < Size; Offset += UploadChunkBytes)
            {
                DeferredStageFills.Emplace(nullptr, Source + Offset, Math::Min(UploadChunkBytes, Size - Offset), Dst + Offset);
            }
            bDeferredUploadsQueued = true;

            if (!bFillBeforeSubmit)
            {
                const uint32 NumChunks = (uint32)DeferredStageFills.Num() - FirstChunk;
                Jobs::ParallelFor(NumChunks, [this, FirstChunk](const Jobs::FRange& Range)
                {
                    for (uint32 i = Range.Start; i < Range.End; ++i)
                    {
                        const FDeferredStageFill& Fill = DeferredStageFills[FirstChunk + i];
                        RHI::UploadBuffer(RHI::FGPUAllocation{ .Gpu = Fill.UploadDest, .Size = Fill.Bytes }, Fill.Source, Fill.Bytes);
                    }
                });
                DeferredStageFills.SetNum(FirstChunk);
                FrameCullGateValue = Math::Max(FrameCullGateValue, RHI::FlushUploads());
            }
            return;
        }

        const RHI::FTransientAlloc Staging = RHI::AllocTransient(Size);
        uint8* Dest = static_cast<uint8*>(Staging.Cpu);

        if (bFillBeforeSubmit)
        {
            ASSERT(!bDeferredStageFillsRunning);
            constexpr uint64 DeferredFillBytes = 256u * 1024u;
            for (uint64 Offset = 0; Offset < Size; Offset += DeferredFillBytes)
            {
                DeferredStageFills.Emplace(Dest + Offset, Source + Offset, Math::Min(DeferredFillBytes, Size - Offset));
            }
        }
        else
        {
            Memory::Memcpy(Dest, Source, Size);
        }
        StagedWrites.Add(RHI::FBufferCopy{ { Dst, Size }, { Staging.Gpu, Size } });
    }

    void FDefaultSceneRenderer::FlushStagedWrites(RHI::FCmdListH CL)
    {
        RHI::CmdMemcpyBatch(CL, TSpan<const RHI::FBufferCopy>(StagedWrites.GetData(), StagedWrites.Num()));
        StagedWrites.Reset();
    }

    void FDefaultSceneRenderer::LaunchDeferredStageFills()
    {
        if (DeferredStageFills.IsEmpty() || bDeferredStageFillsRunning)
        {
            return;
        }
        // Contiguous copies saturate the PCIe write path with two workers, while a gather also waits on scattered reads.
        const uint32 FillWorkers = bDeferredGatherQueued ? 4u : 2u;
        bDeferredGatherQueued = false;
        const uint32 NumFills = (uint32)DeferredStageFills.Num();
        DeferredFillCursor.store(0, std::memory_order_relaxed);

        bDeferredStageFillsRunning = true;
        const auto RunFills = [this, NumFills](uint32)
        {
            RunDeferredStageFills(NumFills);
        };
        DeferredStageFillsDone.Reset();
        Jobs::Spawn(Jobs::EJobPriority::High, DeferredStageFillsDone, [FillWorkers, RunFills]() -> Jobs::TTask<void>
        {
            co_await Jobs::Call(Jobs::ForEach(FillWorkers, RunFills, 1));
        });
    }

    void FDefaultSceneRenderer::RunDeferredStageFills(uint32 NumFills)
    {
        for (uint32 i = DeferredFillCursor.fetch_add(1, std::memory_order_relaxed); i < NumFills;
             i = DeferredFillCursor.fetch_add(1, std::memory_order_relaxed))
        {
            const FDeferredStageFill& Fill = DeferredStageFills[i];
            if (Fill.GatherSlots != nullptr)
            {
                GatherWords((FUIntVector4*)Fill.Dest, (const FUIntVector4*)Fill.Source, Fill.GatherSlots,
                            (uint32)(Fill.Bytes / ((uint64)Fill.GatherWords * 16u)), Fill.GatherWords);
            }
            else if (Fill.UploadDest != 0)
            {
                RHI::UploadBuffer(RHI::FGPUAllocation{ .Gpu = Fill.UploadDest, .Size = Fill.Bytes }, Fill.Source, Fill.Bytes);
            }
            else
            {
                Memory::Memcpy(Fill.Dest, Fill.Source, Fill.Bytes);
            }
        }
    }

    void FDefaultSceneRenderer::WaitDeferredStageFills()
    {
        if (bDeferredStageFillsRunning)
        {
            LUMINA_PROFILE_SECTION("Wait Deferred Stage Fills");
            // Fills no worker has claimed yet run here, since busy workers can leave them queued past the submit.
            RunDeferredStageFills((uint32)DeferredStageFills.Num());
            DeferredStageFillsDone.Wait();
            bDeferredStageFillsRunning = false;
        }
        DeferredStageFills.Reset();

        // Submitted ahead of the scene list, and gated on by a compute-queue cull, so its reads of the retained buffers see the re-sent bytes.
        if (bDeferredUploadsQueued)
        {
            bDeferredUploadsQueued = false;
            FrameCullGateValue = Math::Max(FrameCullGateValue, RHI::FlushUploads());
        }
    }

    void FDefaultSceneRenderer::ReserveBuffer(RHI::FCmdListH CL, FSceneBuffer& Buffer, uint64 NeededBytes, bool bAllowShrink,
                                              bool bPreserveContents, uint64 RewrittenBytes)
    {
        // A reallocation this large shows as a hitch, from the driver allocation and the GPU clear and copy, so it is named in the log.
        constexpr uint64 kLoggedReallocBytes = 64ull * Constants::kMiB;

        NeededBytes = Math::Max<uint64>(NeededBytes, 16ull);

        // Allocates before retiring the old one, so a failed grow leaves the previous usable.
        const auto Reallocate = [&](uint64 Bytes) -> bool
        {
            LUMINA_PROFILE_SECTION_COLORED("Reallocate Scene Buffer", tracy::Color::OrangeRed);
            if (Buffer.DebugName != nullptr)
            {
                LUMINA_PROFILE_TAG(Buffer.DebugName);
            }

            const RHI::FGPUAllocation Grown = CreateSceneBuffer(Bytes, Buffer.DebugName);
            if (!Grown)
            {
                return false;
            }

            const RHI::FGPUAllocation Previous = Buffer;
            Buffer.Adopt(Grown);

            // The preserved prefix is overwritten by the copy, so only what lies past it and past the caller's re-send needs a fill.
            const uint64 Kept = bPreserveContents && Previous.Gpu != 0 ? Math::Min(Previous.Size, Buffer.Size) : 0ull;
            const RHI::FGPURange FillRange = RHI::FGPURange{ Buffer.Gpu, Buffer.Size }.Skip(Math::Min(Math::Max(RewrittenBytes, Kept), Buffer.Size));
            if (Buffer.Size >= kLoggedReallocBytes)
            {
                LOG_INFO("RenderScene: '{}' went from {} to {} MiB, copying {} MiB and filling {} MiB on the GPU.",
                         Buffer.DebugName != nullptr ? Buffer.DebugName : "<unnamed>", Previous.Size >> 20, Buffer.Size >> 20, Kept >> 20, FillRange.Size >> 20);
            }
            bool bFilled = false;
            if (FillRange.Size != 0 && Buffer.Init == EBufferInit::Zeroed)
            {
                RHI::CmdMemset(CL, FillRange);
                bFilled = true;
            }
            #if !defined(LE_SHIPPING)
            else if (FillRange.Size != 0 && CVarPoisonUninitializedBuffers.GetValue())
            {
                RHI::CmdMemset(CL, FillRange, kUninitializedBufferPoison);
                bFilled = true;
            }
            #endif

            if (bFilled)
            {
                // Transfer is a destination too, since the preserve copy and the frame's uploads write this range next.
                RHI::CmdBarrier(CL, EStageFlags::Transfer,
                                EStageFlags::Transfer | EStageFlags::AnyShader | EStageFlags::IndirectArguments);
            }

            // Carried across on the GPU, so growing a large retained buffer costs a copy instead of a full re-upload.
            if (Kept != 0)
            {
                RHI::CmdBarrier(CL, EStageFlags::AllCommands, EStageFlags::Transfer);
                RHI::CmdMemcpy(CL, { Buffer.Gpu, Kept }, { Previous.Gpu, Kept });
                RHI::CmdBarrier(CL, EStageFlags::Transfer, EStageFlags::AllCommands);
            }

            if (Previous.Gpu != 0)
            {
                RHI::Retire(Previous);
            }
            return true;
        };

        Buffer.ReservesSinceGrowth += Buffer.ReservesSinceGrowth != ~0u ? 1u : 0u;
        if (NeededBytes > Buffer.Size)
        {
            const uint64 Bytes = Buffer.GrownBytes(NeededBytes);
            Buffer.ReservesSinceGrowth = 0;
            if (!Reallocate(Bytes))
            {
                LOG_ERROR("RenderScene: scene buffer '{}' could not grow to {} MiB; keeping the {} MiB it "
                          "already has and running degraded.",
                          Buffer.DebugName != nullptr ? Buffer.DebugName : "<unnamed>",
                          NeededBytes / Constants::kMiB, Buffer.Size / Constants::kMiB);
            }
            return;
        }

        // Shrink after sustained low usage (<25% of capacity).
        if (bAllowShrink && Buffer.bAllowShrink && NeededBytes * 4ull < Buffer.Size)
        {
            if (++Buffer.LowUsageFrames >= 120u)
            {
                Reallocate(Buffer.SlackedBytes(NeededBytes));
            }
        }
        else
        {
            Buffer.LowUsageFrames = 0;
        }
    }

    //~ End new-RHI helpers

    uint32 FDefaultSceneRenderer::GetDisplayResourceID() const
    {
        if (SceneViews.IsEmpty())
        {
            return Constants::kIndexNoneU32;
        }
        const int32 ID = SceneViews[0].Output.GetResourceID();
        return ID < 0 ? Constants::kIndexNoneU32 : (uint32)ID;
    }

    FUIntVector2 FDefaultSceneRenderer::GetRenderExtent() const
    {
        return SceneViews.IsEmpty() ? FUIntVector2(0) : SceneViews[0].DisplaySize;
    }
}
