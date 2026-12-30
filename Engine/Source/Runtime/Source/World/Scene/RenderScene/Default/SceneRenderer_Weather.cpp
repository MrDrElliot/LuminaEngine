#include "RuntimePCH.h"
#include "SceneRendererInternal.h"

namespace Lumina
{
    namespace
    {
        TConsoleVar<float> CVarWeatherStreakExposure(
            "r.Weather.StreakExposure",
            0.022f,
            "Seconds of fall each rain streak smears across, before the preset's streak length scale.");

        TConsoleVar<int32> CVarWeatherDebug(
            "r.Weather.Debug",
            0,
            "Paints a weather surface term over the scene. 1 rain exposure, 2 flatness, 3 puddle mask, 4 wetness, 5 ripple field, 6 foam and prints, 7 snow cover.");

        TConsoleVar<float> CVarWeatherFieldRippleGain(
            "r.Weather.Interaction.RippleGain",
            1.0f,
            "How strongly the field's ripples bend the normals of water and puddles.");

        TConsoleVar<float> CVarWeatherFieldFoamGain(
            "r.Weather.Interaction.FoamGain",
            1.0f,
            "How much foam wakes and splashes leave on open water.");

        TConsoleVar<float> CVarWeatherFieldTrailGain(
            "r.Weather.Interaction.TrailGain",
            1.0f,
            "How deep prints read where interactors pressed into wet ground.");

        // A wave crosses a texel in about three steps, slow enough to read as water rather than a shock front.
        constexpr float  kFieldCourant             = 0.12f;
        constexpr float  kFieldWaterDamping        = 0.996f;
        constexpr float  kFieldShallowDamping      = 0.975f;
        constexpr float  kFieldFoamDecay           = 0.985f;
        constexpr float  kFieldTrailDecay          = 0.9995f;
        // Prints in snow outlast a wet footprint by minutes.
        constexpr float  kSnowTrailDecay           = 0.99997f;
        // Quads one splash draws at most, as laid out in Includes/RainCommon.slang.
        constexpr uint32 kRainSplashQuads          = 9u;
        constexpr uint32 kImpactSplashQuads        = 1u + 10u + 24u;
        // Longer than any splash lasts.
        constexpr float  kSplashDrawSeconds        = 1.0f;

        // Seconds of fall a flake smears across, short since a slow tumbling flake barely blurs.
        constexpr float  kSnowExposure             = 0.012f;

        constexpr uint32 kWeatherIdleReleaseFrames = 600u;
        constexpr double kWeatherTimeWrap          = 3600.0;
        // The drop field repeats every tile, so wrapping its offsets on a whole number of tiles never moves a drop.
        constexpr double kFieldWrapTiles           = 1024.0;

        struct FRainSplashGPU
        {
            FVector3 Position;
            float    SpawnTime;
            uint32   PackedNormal;
            uint32   PackedLightRG;
            uint32   PackedLightB;
            uint32   Seed;
        };
        static_assert(sizeof(FRainSplashGPU) == 32, "FRainSplashGPU must match FRainSplash in RainCommon.slang.");

        struct FRainDripGPU
        {
            FVector3 Origin;
            float    SpawnTime;
            float    FallHeight;
            uint32   PackedLightRG;
            uint32   PackedLightB;
            uint32   Seed;
        };
        static_assert(sizeof(FRainDripGPU) == 32, "FRainDripGPU must match FRainDrip in RainCommon.slang.");

        struct FRainDripSpawnPC
        {
            RHI::TGPUSpan<FRainDripGPU> Drips;
            uint32                      Cursor;
            uint32                      Count;
            uint32                      FrameSeed;
            float                       SearchExtent;
        };
        static_assert(sizeof(FRainDripSpawnPC) == 32, "FRainDripSpawnPC must match RainDripSpawn.slang.");

        struct FRainDropsPC
        {
            RHI::TGPUSpan<FUIntVector4> Visible;
            RHI::TGPUSpan<uint32>       Args;
            uint32                      NumDrops;
            float                       Exposure;
            uint32                      bSnow;
            uint32                      _Pad0;
        };
        static_assert(sizeof(FRainDropsPC) == 48, "FRainDropsPC must match RainDrops.slang.");

        struct FRainSplashSpawnPC
        {
            RHI::TGPUSpan<FRainSplashGPU> Splashes;
            uint32                        Cursor;
            uint32                        Count;
            uint32                        FrameSeed;
            float                         SpawnWindow;
            uint32                        GBufferB;
            uint32                        VisBuffer;
            uint32                        SlotImage;
            uint32                        _Pad0;
        };
        static_assert(sizeof(FRainSplashSpawnPC) == 48, "FRainSplashSpawnPC must match RainSplashSpawn.slang.");

        struct FRainDrawPC
        {
            RHI::TGPUSpan<FUIntVector4>   Visible;
            RHI::TGPUSpan<FRainSplashGPU> Splashes;
            RHI::TGPUSpan<FRainDripGPU>   Drips;
            float                         Exposure;
            float                         SoftFadeDistance;
            uint32                        SceneColor = Constants::kIndexNoneU32;
            uint32                        _Pad0;
            RHI::TGPUSpan<uint32>         SplashQuads;
        };
        static_assert(sizeof(FRainDrawPC) == 80, "FRainDrawPC must match FRainDrawArgs in RainCommon.slang.");

        struct FRainSplashCullPC
        {
            RHI::TGPUSpan<FRainSplashGPU> Splashes;
            RHI::TGPUSpan<uint32>         Visible;
            RHI::TGPUSpan<uint32>         Args;
            uint32                        bImpact;
            uint32                        _Pad0;
            uint32                        _Pad1;
            uint32                        _Pad2;
        };
        static_assert(sizeof(FRainSplashCullPC) == 64, "FRainSplashCullPC must match RainSplashCull.slang.");

        struct FRainHazePC
        {
            uint32 HDRUAV;
            uint32 Width;
            uint32 Height;
            uint32 _Pad0;
        };
        static_assert(sizeof(FRainHazePC) == 16, "FRainHazePC must match RainHaze.slang.");

        struct FWeatherFieldSimPC
        {
            RHI::TGPUSpan<FWeatherContactGPU>   Contacts;
            RHI::TGPUSpan<FWeatherWaterBodyGPU> Waters;
            uint32      Previous;
            uint32      Current;
            FIntVector2 Shift;
            FVector2    Origin;
            float       TexelWorld;
            uint32      Resolution;
            float       Courant;
            float       WaterDamping;
            float       ShallowDamping;
            float       FoamDecay;
            float       TrailDecay;
            uint32      bStep;
        };
        static_assert(sizeof(FWeatherFieldSimPC) == 88, "FWeatherFieldSimPC must match WeatherFieldSim.slang.");

        struct FWeatherImpactSpawnPC
        {
            RHI::TGPUSpan<FWeatherImpactGPU> Impacts;
            RHI::TGPUSpan<FRainSplashGPU>    Splashes;
            uint32                           Cursor;
            float                            Time;
            uint32                           _Pad0;
            uint32                           _Pad1;
        };
        static_assert(sizeof(FWeatherImpactSpawnPC) == 48, "FWeatherImpactSpawnPC must match WeatherImpactSpawn.slang.");

        // Matches kDripVertices in Includes/RainCommon.slang.
        constexpr uint32 kDripVertices       = 36u;
        // Seconds a drip site may still be dripping after the last one was found.
        constexpr float  kDripDrawSeconds    = 10.0f;
    }

    void FDefaultSceneRenderer::PublishWeatherGlobals(FSceneGlobalData& Globals)
    {
        const FFrameData::FWeather& Weather = RenderFrame->Weather;
        const FFrameData::FWeatherInteraction& Interaction = RenderFrame->WeatherInteraction;
        Globals.Weather = {};

        Globals.WindDirection = FVector4(1.0f, 0.0f, 0.0f, 0.0f);
        Globals.WindGust      = FVector4(0.0f);
        Globals.WindBlockers  = {};
        if (Weather.bActive)
        {
            // Wrapped well past any gust period, so the phase keeps its precision in float.
            constexpr double kGustPhaseWrap = 4096.0;
            const FWindParams& Wind = Weather.State.Params.Wind;
            Globals.WindDirection = FVector4(Wind.Direction.x, Wind.Direction.y, Math::Max(Wind.Speed, 0.0f), Math::Max(Wind.Gustiness, 0.0f));
            Globals.WindGust      = FVector4((float)std::fmod(Weather.State.GustTime, kGustPhaseWrap), Math::Max(Wind.GustFrequency, 0.0f), 0.0f, 0.0f);
            Globals.WindBlockers = RenderFrame->WindBlockers.IsEmpty()
                ? WindBlockerRecords.Table
                : RHI::TGPUSpan<FWindBlockerGPU>(RHI::CopyTransientArray(RenderFrame->WindBlockers.GetData(), RenderFrame->WindBlockers.Num()));
        }

        const bool bInteraction = Interaction.bField || !Interaction.InteractorRecords.IsEmpty();
        if (!Weather.bActive && !bInteraction)
        {
            return;
        }

        WeatherIdleFrames = 0u;

        FWeatherGPU GPU = {};
        if (Weather.bActive)
        {
            const bool bOcclusion = Weather.OcclusionCullView != Constants::kIndexNoneU32;
            if (bOcclusion && (!RainOcclusionImage.IsValid() || RainOcclusionImage.GetSizeX() != Weather.OcclusionResolution))
            {
                RainOcclusionImage.Release();

                RHI::FTextureDesc Desc;
                Desc.Type      = RHI::ETextureType::Tex2D;
                Desc.Dimension = FUIntVector3(Weather.OcclusionResolution, Weather.OcclusionResolution, 1);
                Desc.Format    = EFormat::D32;
                Desc.Usage     = RHI::EImageUsageFlags::DepthAttachment | RHI::EImageUsageFlags::Sampled;
                RainOcclusionImage = CreateSceneImage(Desc);
                RHI::SetDebugName(RainOcclusionImage.Texture, "Weather.RainOcclusion");
            }

            const SWeatherState& State = Weather.State;
            const FRainParams&   Rain  = State.Params.Rain;
            const double Tile = Math::Max((double)Rain.Radius * 2.0, 1.0);
            const double Wrap = Tile * kFieldWrapTiles;

            GPU.RainViewProjection        = Weather.OcclusionViewProjection;
            GPU.RainInverseViewProjection = Math::Inverse(Weather.OcclusionViewProjection);
            GPU.RainFall            = FVector4(Weather.FallDirection, Rain.FallSpeed);
            GPU.RainWind            = FVector4((float)std::fmod(State.RainWindX, Wrap), (float)std::fmod(State.RainWindZ, Wrap),
                                               Rain.WindInfluence, Rain.Turbulence);
            GPU.RainDrops           = FVector4(Rain.Intensity, Rain.DropDensity, Rain.DropSize, Rain.SizeVariation);
            GPU.RainLook            = FVector4(Rain.StreakLength, Rain.Brightness, Rain.Opacity, Rain.HazeDensity);
            GPU.RainTint            = FVector4(Rain.Tint, Rain.Radius);
            GPU.Surface             = FVector4(State.Wetness, State.PuddleLevel, Rain.PuddleCoverage, Rain.PuddleScale);
            GPU.Surface2            = FVector4(Rain.RippleIntensity, Rain.DripIntensity, (float)std::fmod(State.Time, kWeatherTimeWrap), Rain.SplashSize);
            GPU.Motion              = FVector4(State.Wind.x, State.Wind.y, (float)std::fmod(State.FallDistance, Wrap), (float)Tile);
            GPU.RainOcclusionIndex  = bOcclusion && RainOcclusionImage.IsValid() ? (uint32)RainOcclusionImage.GetResourceID() : Constants::kIndexNoneU32;
            GPU.OcclusionDepthRange = Weather.OcclusionDepthRange;
            GPU.OcclusionTexelWorld = Weather.OcclusionTexelWorld;
            GPU.NumDrops            = Weather.NumDrops;

            const FSnowParams& Snow = State.Params.Snow;
            const double SnowTile = Math::Max((double)Snow.Radius * 2.0, 1.0);
            GPU.Snow        = FVector4(Snow.Intensity, Snow.FlakeDensity, Snow.FlakeSize, Snow.SizeVariation);
            GPU.SnowMotion  = FVector4(Snow.FallSpeed, Snow.Flutter, Snow.WindInfluence, (float)std::fmod(State.SnowFallDistance, SnowTile * kFieldWrapTiles));
            GPU.SnowLook    = FVector4(Snow.Brightness, Snow.Opacity, Snow.Radius, (float)SnowTile);
            GPU.SnowSurface = FVector4(State.SnowCover, Snow.CoverScale, Snow.PrintDepth, 0.0f);

            GPU.RainTint2    = FVector4(Rain.SecondaryTint, Math::Clamp(Rain.ColorVariation, 0.0f, 1.0f));
            GPU.RainEmissive = FVector4(Rain.EmissiveColor * Math::Max(Rain.EmissiveIntensity, 0.0f), Math::Max(Rain.Refraction, 0.0f));
            GPU.RainOptics   = FVector4(Math::Max(Rain.Reflection, 0.0f), Math::Max(Rain.Glint, 0.0f),
                                        Math::Max(Rain.CurtainDensity, 0.0f), Math::Max(Rain.SplashMist, 0.0f));
        }
        GPU.DebugMode = (uint32)Math::Clamp(CVarWeatherDebug.GetValue(), 0, 7);

        if (Interaction.bField)
        {
            for (FSceneImage& Image : WeatherFieldImages)
            {
                if (Image.IsValid() && Image.GetSizeX() == Interaction.Resolution)
                {
                    continue;
                }
                Image.Release();

                RHI::FTextureDesc Desc;
                Desc.Type      = RHI::ETextureType::Tex2D;
                Desc.Dimension = FUIntVector3(Interaction.Resolution, Interaction.Resolution, 1);
                Desc.Format    = EFormat::RGBA16_FLOAT;
                Desc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage | RHI::EImageUsageFlags::TransferDst;
                Image = CreateSceneImage(Desc, true, true);
                RHI::SetDebugName(Image.Texture, "Weather.InteractionField");
            }

            const FSceneImage& Output = WeatherFieldImages[Interaction.OutputImage];
            const float Width = Interaction.TexelWorld * (float)Interaction.Resolution;
            GPU.InteractionField = Output.IsValid() ? (uint32)Output.GetResourceID() : Constants::kIndexNoneU32;
            GPU.FieldParams      = FVector4(Interaction.Origin, 1.0f / Width, Interaction.TexelWorld);
            GPU.FieldShading     = FVector4(Math::Max(CVarWeatherFieldRippleGain.GetValue(), 0.0f), Math::Max(CVarWeatherFieldFoamGain.GetValue(), 0.0f),
                                            Math::Max(CVarWeatherFieldTrailGain.GetValue(), 0.0f), 0.0f);
        }

        if (!Interaction.InteractorRecords.IsEmpty())
        {
            GPU.InteractorTable     = RHI::CopyTransientArray(Interaction.InteractorTable.GetData(), Interaction.InteractorTable.Num());
            GPU.Interactors         = RHI::CopyTransientArray(Interaction.InteractorRecords.GetData(), Interaction.InteractorRecords.Num());
            GPU.InteractorTableMask = (uint32)Interaction.InteractorTable.Num() - 1u;
        }
        Globals.Weather = RHI::CopyTransientArray(&GPU, 1);
    }

    void FDefaultSceneRenderer::WeatherOcclusionPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame = *RenderFrame;
        const FFrameData::FWeather& Weather = Frame.Weather;
        if (!Weather.bActive || Weather.OcclusionCullView == Constants::kIndexNoneU32 || !RainOcclusionImage.IsValid())
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Rain Occlusion");

        const FUIntVector2 Extent = RainOcclusionImage.GetExtent();

        RHI::FRenderPassDesc Pass;
        Pass.Depth = { .Texture = RainOcclusionImage.Texture, .LoadOp = RHI::ELoadOp::Clear, .Clear = { 1.0f } };
        RHI::CmdBeginRenderPass(CL, Pass);

        RHI::CmdSetDepthStencil(CL, { .DepthMode = RHI::EDepthFlags::ReadWrite, .DepthTest = RHI::EOp::Less, .DepthBias = 1.0f, .DepthBiasSlopeFactor = 1.5f });

        for (uint32 OpaqueIdx : Frame.Geometry.OpaqueDrawList)
        {
            const FMeshDrawCommand& Batch = Frame.Geometry.DrawCommands[OpaqueIdx];
            const bool bUseMesh = BindShadowBatchPipeline(CL, Batch, FShaderH{});
            DrawShadowBatch(CL, Batch, bUseMesh, Weather.OcclusionCullView, Weather.OcclusionShadowDataIndex, 0, Extent);
        }

        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::WeatherInteractionPass(RHI::FCmdListH CL)
    {
        const FFrameData::FWeatherInteraction& Interaction = RenderFrame->WeatherInteraction;
        const bool bSimulate = Interaction.bField && Interaction.Serial != WeatherFieldSimulatedSerial
                            && WeatherFieldImages[0].IsValid() && WeatherFieldImages[1].IsValid();
        const bool bSpawn    = !Interaction.Impacts.IsEmpty();
        if (!bSimulate && !bSpawn)
        {
            return;
        }

        static const FShaderH SimShader   = FShaderLibrary::Get("WeatherFieldSim.slang");
        static const FShaderH SpawnShader = FShaderLibrary::Get("WeatherImpactSpawn.slang");

        SCENE_GPU_SCOPE(CL, "Weather Interaction");

        const RHI::TGPUSpan<FWeatherWaterBodyGPU> Waters = Interaction.WaterBodies.IsEmpty()
            ? RHI::TGPUSpan<FWeatherWaterBodyGPU>()
            : RHI::TGPUSpan<FWeatherWaterBodyGPU>(RHI::CopyTransientArray(Interaction.WaterBodies.GetData(), Interaction.WaterBodies.Num()));

        if (bSimulate && SimShader)
        {
            WeatherFieldSimulatedSerial = Interaction.Serial;

            if (Interaction.bReset)
            {
                constexpr float Zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                RHI::CmdClearTexture(CL, WeatherFieldImages[0].Texture, Zero);
                RHI::CmdClearTexture(CL, WeatherFieldImages[1].Texture, Zero);
                Barriers::TransferToCompute(CL);
            }

            const RHI::TGPUSpan<FWeatherContactGPU> Contacts = Interaction.Contacts.IsEmpty()
                ? RHI::TGPUSpan<FWeatherContactGPU>()
                : RHI::TGPUSpan<FWeatherContactGPU>(RHI::CopyTransientArray(Interaction.Contacts.GetData(), Interaction.Contacts.Num()));
            const uint32 Groups = Interaction.Resolution / 8u;

            for (uint32 Step = 0; Step < Interaction.Passes; ++Step)
            {
                const uint32 Input = Interaction.InputImage ^ (Step & 1u);

                FWeatherFieldSimPC PC = {};
                PC.Contacts       = Step == 0u ? Contacts : RHI::TGPUSpan<FWeatherContactGPU>();
                PC.Waters         = Waters;
                PC.Previous       = (uint32)WeatherFieldImages[Input].GetResourceID();
                PC.Current        = (uint32)WeatherFieldImages[Input ^ 1u].GetMipUAVIndex(0);
                PC.Shift          = Step == 0u ? Interaction.Shift : FIntVector2(0);
                PC.Origin         = Interaction.Origin;
                PC.TexelWorld     = Interaction.TexelWorld;
                PC.Resolution     = Interaction.Resolution;
                PC.Courant        = kFieldCourant;
                PC.WaterDamping   = kFieldWaterDamping;
                PC.ShallowDamping = kFieldShallowDamping;
                PC.FoamDecay      = kFieldFoamDecay;
                PC.TrailDecay     = Interaction.bSnow ? kSnowTrailDecay : kFieldTrailDecay;
                PC.bStep          = Step > 0u || Interaction.bFirstPassSteps ? 1u : 0u;
                DispatchCompute(CL, SimShader, PC, Groups, Groups);

                RHI::Barriers::ComputeToCompute(CL);
            }
        }

        if (bSpawn && SpawnShader)
        {
            ReserveBuffer(CL, WeatherSplashBuffer, (uint64)kWeatherImpactSplashCapacity * sizeof(FRainSplashGPU));
            if (WeatherSplashBuffer)
            {
                const uint32 Count = (uint32)Interaction.Impacts.Num();

                FWeatherImpactSpawnPC PC = {};
                PC.Impacts  = RHI::CopyTransientArray(Interaction.Impacts.GetData(), Count);
                PC.Splashes = RHI::TGPUSpan<FRainSplashGPU>::FromAddress(WeatherSplashBuffer.Gpu, kWeatherImpactSplashCapacity);
                PC.Cursor   = WeatherSplashCursor;
                PC.Time     = RenderFrame->SceneGlobalData.Time;
                DispatchCompute(CL, SpawnShader, PC, RenderUtils::GetGroupCount(Count, 64u));

                WeatherSplashCursor      = (WeatherSplashCursor + Count) % kWeatherImpactSplashCapacity;
                WeatherSplashQuietSeconds = 0.0f;
            }
        }

        RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::AnyShader);
    }

    uint32 FDefaultSceneRenderer::CopySceneColorForRain(RHI::FCmdListH CL, RHI::ELoadOp HDRLoadOp)
    {
        const FSceneImage& HDR        = GetNamedImage(ENamedImage::HDR);
        const FSceneImage& SceneColor = GetNamedImage(ENamedImage::WaterRefraction);
        if (RenderFrame->Weather.State.Params.Rain.Refraction <= 0.0f || HDRLoadOp != RHI::ELoadOp::Load || !SceneColor)
        {
            return Constants::kIndexNoneU32;
        }

        // The refraction copy is free again once the water has drawn, and the drops cannot sample the image they blend into.
        SCENE_GPU_SCOPE(CL, "Rain Refraction Copy");
        Barriers::SceneToTransfer(CL);
        RHI::CmdCopyTexture(CL, HDR.Texture, RHI::FTextureSlice{}, SceneColor.Texture, RHI::FTextureSlice{});
        Barriers::TransferToShaders(CL);
        RHI::CmdBarrier(CL, EStageFlags::Transfer, EStageFlags::RasterColorOut);
        return (uint32)SceneColor.GetResourceID();
    }

    void FDefaultSceneRenderer::WeatherDrawPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame = *RenderFrame;
        const FFrameData::FWeather& Weather = Frame.Weather;
        uint32 NumDrops  = Weather.bActive && Weather.bDrops ? Weather.NumDrops : 0u;
        uint32 NumFlakes = Weather.bActive ? Weather.NumFlakes : 0u;
        const bool bImpactSplashes = WeatherSplashBuffer && WeatherSplashQuietSeconds <= kSplashDrawSeconds;
        const bool bRainMap        = Weather.bActive && Weather.OcclusionShadowDataIndex != Constants::kIndexNone && RainOcclusionImage.IsValid();
        uint32 NumDripSpawns = bRainMap ? Weather.NumDripSpawns : 0u;
        if (NumDrops == 0u && NumFlakes == 0u && !bImpactSplashes && NumDripSpawns == 0u && RainDripQuietSeconds > kDripDrawSeconds)
        {
            return;
        }

        static const FShaderH CullShader         = FShaderLibrary::Get("RainDrops.slang");
        static const FShaderH SpawnShader        = FShaderLibrary::Get("RainSplashSpawn.slang");
        static const FShaderH StreakShader       = FShaderLibrary::Get("RainStreakVertex.slang");
        static const FShaderH RainSplashShader   = FShaderLibrary::Get("RainSplashVertex.slang");
        static const FShaderH FlakeShader        = FShaderLibrary::Get("SnowFlakeVertex.slang");
        static const FShaderH ImpactSplashShader = FShaderLibrary::Get("WeatherSplashVertex.slang");
        static const FShaderH PixelShader        = FShaderLibrary::Get("RainPixel.slang");
        static const FShaderH HazeShader         = FShaderLibrary::Get("RainHaze.slang");
        static const FShaderH SplashCullShader   = FShaderLibrary::Get("RainSplashCull.slang");
        static const FShaderH DripSpawnShader    = FShaderLibrary::Get("RainDripSpawn.slang");
        static const FShaderH DripShader         = FShaderLibrary::Get("RainDripVertex.slang");
        if (!CullShader || !SpawnShader || !StreakShader || !RainSplashShader || !FlakeShader || !ImpactSplashShader || !PixelShader || !HazeShader
            || !DripSpawnShader || !DripShader || !SplashCullShader)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Weather");

        if (NumDrops > 0u)
        {
            ReserveBuffer(CL, RainVisibleBuffer, (uint64)NumDrops * sizeof(FUIntVector4));
            ReserveBuffer(CL, RainArgsBuffer, sizeof(RHI::FDrawIndirectArguments));
            ReserveBuffer(CL, RainSplashBuffer, (uint64)kWeatherRainSplashCapacity * sizeof(FRainSplashGPU));
            NumDrops = RainVisibleBuffer && RainArgsBuffer && RainSplashBuffer ? NumDrops : 0u;
        }
        if (NumFlakes > 0u)
        {
            ReserveBuffer(CL, SnowVisibleBuffer, (uint64)NumFlakes * sizeof(FUIntVector4));
            ReserveBuffer(CL, SnowArgsBuffer, sizeof(RHI::FDrawIndirectArguments));
            NumFlakes = SnowVisibleBuffer && SnowArgsBuffer ? NumFlakes : 0u;
        }
        if (bImpactSplashes)
        {
            WeatherSplashQuietSeconds += Frame.SceneGlobalData.DeltaTime;
        }
        if (NumDripSpawns > 0u)
        {
            ReserveBuffer(CL, RainDripBuffer, (uint64)kWeatherRainDripCapacity * sizeof(FRainDripGPU));
            NumDripSpawns = RainDripBuffer ? NumDripSpawns : 0u;
        }
        RainDripQuietSeconds = NumDripSpawns > 0u ? 0.0f : RainDripQuietSeconds + Frame.SceneGlobalData.DeltaTime;
        const bool bDrips = RainDripBuffer && RainDripQuietSeconds <= kDripDrawSeconds;
        const bool bSplashes = NumDrops > 0u || bImpactSplashes;
        if (bSplashes)
        {
            ReserveBuffer(CL, SplashQuadBuffer, (uint64)((kWeatherRainSplashCapacity * kRainSplashQuads) + (kWeatherImpactSplashCapacity * kImpactSplashQuads)) * sizeof(uint32));
            ReserveBuffer(CL, SplashArgsBuffer, 2u * sizeof(RHI::FDrawIndirectArguments));
        }

        const FSceneImage& HDR   = GetNamedImage(ENamedImage::HDR);
        const FSceneImage& Depth = GetNamedImage(ENamedImage::DepthAttachment);

        const RHI::ELoadOp HDRLoadOp = TakeHDRLoadOp(/*bAfterParticles*/ true);

        const FRainParams& Rain = Weather.State.Params.Rain;
        const bool bHaze = Rain.Intensity * (Rain.HazeDensity + Rain.CurtainDensity) > 0.0f;
        if (NumDrops > 0u && bHaze && HDR.GetMipUAVIndex(0) >= 0)
        {
            SCENE_GPU_SCOPE(CL, "Rain Haze");
            FRainHazePC PC = {};
            PC.HDRUAV = (uint32)HDR.GetMipUAVIndex(0);
            PC.Width  = HDR.GetSizeX();
            PC.Height = HDR.GetSizeY();
            DispatchCompute(CL, HazeShader, PC, RenderUtils::GetGroupCount(PC.Width, 8u), RenderUtils::GetGroupCount(PC.Height, 8u));
            RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::RasterColorOut | EStageFlags::PixelShader);
        }

        const uint32 SceneColorIndex = NumDrops > 0u || bDrips ? CopySceneColorForRain(CL, HDRLoadOp) : Constants::kIndexNoneU32;

        const RHI::FGPURange RainArgs{ RainArgsBuffer.Gpu, sizeof(RHI::FDrawIndirectArguments) };
        const RHI::FGPURange SnowArgs{ SnowArgsBuffer.Gpu, sizeof(RHI::FDrawIndirectArguments) };
        const auto SplashArgs = [&](uint32 bImpact)
        {
            return RHI::FGPURange{ SplashArgsBuffer.Gpu + bImpact * sizeof(RHI::FDrawIndirectArguments), sizeof(RHI::FDrawIndirectArguments) };
        };
        const float RainExposure = CVarWeatherStreakExposure.GetValue() * Math::Max(Rain.StreakLength, 0.0f);

        FRainDrawPC RainPC = {};
        FRainDrawPC SnowPC = {};
        FRainDrawPC ImpactPC = {};
        if (bSplashes || NumFlakes > 0u || NumDripSpawns > 0u)
        {
            SCENE_GPU_SCOPE(CL, "Weather Cull");
            if (NumDrops > 0u)
            {
                RHI::CmdMemset(CL, RainArgs, 0u);
            }
            if (NumFlakes > 0u)
            {
                RHI::CmdMemset(CL, SnowArgs, 0u);
            }
            if (bSplashes)
            {
                RHI::CmdMemset(CL, RHI::FGPURange{ SplashArgsBuffer.Gpu, 2u * sizeof(RHI::FDrawIndirectArguments) }, 0u);
            }
            Barriers::TransferToCompute(CL);

            // Rain and snow share one stateless field cull, told apart by how each drop moves.
            const auto CullField = [&](const FSceneBuffer& VisibleBuffer, const FSceneBuffer& ArgsBuffer, uint32 Count, float Exposure, uint32 bSnow)
            {
                FRainDropsPC PC = {};
                PC.Visible  = RHI::TGPUSpan<FUIntVector4>::FromAddress(VisibleBuffer.Gpu, Count);
                PC.Args     = RHI::TGPUSpan<uint32>::FromAddress(ArgsBuffer.Gpu, 4u);
                PC.NumDrops = Count;
                PC.Exposure = Exposure;
                PC.bSnow    = bSnow;
                DispatchCompute(CL, CullShader, PC, RenderUtils::GetGroupCount(Count, 64u));
                return PC.Visible;
            };

            if (NumDrops > 0u)
            {
                RainPC.Visible          = CullField(RainVisibleBuffer, RainArgsBuffer, NumDrops, RainExposure, 0u);
                RainPC.Splashes         = RHI::TGPUSpan<FRainSplashGPU>::FromAddress(RainSplashBuffer.Gpu, kWeatherRainSplashCapacity);
                RainPC.Exposure         = RainExposure;
                RainPC.SoftFadeDistance = 0.1f;
                RainPC.SceneColor       = SceneColorIndex;

                if (Weather.NumSplashes > 0u)
                {
                    FRainSplashSpawnPC PC = {};
                    PC.Splashes    = RainPC.Splashes;
                    PC.Cursor      = RainSplashCursor;
                    PC.Count       = Weather.NumSplashes;
                    PC.FrameSeed   = (uint32)(Frame.SceneGlobalData.Time * 1000.0f) * 2654435761u;
                    PC.SpawnWindow = Math::Clamp(Frame.SceneGlobalData.DeltaTime, 0.0f, 0.1f);
                    PC.GBufferB    = (uint32)GetNamedImage(ENamedImage::GBufferB).GetResourceID();
                    PC.VisBuffer   = (uint32)GetNamedImage(ENamedImage::VisBuffer).GetResourceID();
                    PC.SlotImage   = (uint32)GetNamedImage(ENamedImage::MaterialSlot).GetResourceID();
                    DispatchCompute(CL, SpawnShader, PC, RenderUtils::GetGroupCount(Weather.NumSplashes, 64u));
                    RainSplashCursor = (RainSplashCursor + Weather.NumSplashes) % kWeatherRainSplashCapacity;
                }
            }
            if (NumDripSpawns > 0u)
            {
                FRainDripSpawnPC PC = {};
                PC.Drips        = RHI::TGPUSpan<FRainDripGPU>::FromAddress(RainDripBuffer.Gpu, kWeatherRainDripCapacity);
                PC.Cursor       = RainDripCursor;
                PC.Count        = NumDripSpawns;
                PC.FrameSeed    = (uint32)(Frame.SceneGlobalData.Time * 1000.0f) * 2246822519u;
                PC.SearchExtent = Math::Clamp(2.0f * Rain.Radius / Math::Max(Weather.OcclusionTexelWorld * (float)Weather.OcclusionResolution, 1.0f), 0.05f, 1.0f);
                DispatchCompute(CL, DripSpawnShader, PC, RenderUtils::GetGroupCount(NumDripSpawns, 64u));
                RainDripCursor = (RainDripCursor + NumDripSpawns) % kWeatherRainDripCapacity;
            }
            // Splashes spawned just now are drawn this frame, so the lists are made once those are in.
            const auto CullSplashes = [&](FRainDrawPC& Draw, uint32 bImpact)
            {
                FRainSplashCullPC PC = {};
                PC.Splashes = Draw.Splashes;
                PC.Visible  = bImpact != 0u
                    ? RHI::TGPUSpan<uint32>::FromAddress(SplashQuadBuffer.Gpu + (kWeatherRainSplashCapacity * kRainSplashQuads) * sizeof(uint32), (kWeatherImpactSplashCapacity * kImpactSplashQuads))
                    : RHI::TGPUSpan<uint32>::FromAddress(SplashQuadBuffer.Gpu, (kWeatherRainSplashCapacity * kRainSplashQuads));
                PC.Args     = RHI::TGPUSpan<uint32>::FromAddress(SplashArgs(bImpact).Address, 4u);
                PC.bImpact  = bImpact;
                DispatchCompute(CL, SplashCullShader, PC, RenderUtils::GetGroupCount(bImpact != 0u ? kWeatherImpactSplashCapacity : kWeatherRainSplashCapacity, 64u));
                Draw.SplashQuads = PC.Visible;
            };
            if (bSplashes)
            {
                Barriers::ComputeToCompute(CL);
            }
            if (NumDrops > 0u)
            {
                CullSplashes(RainPC, 0u);
            }
            if (bImpactSplashes)
            {
                ImpactPC.Splashes         = RHI::TGPUSpan<FRainSplashGPU>::FromAddress(WeatherSplashBuffer.Gpu, kWeatherImpactSplashCapacity);
                ImpactPC.SoftFadeDistance = 0.15f;
                CullSplashes(ImpactPC, 1u);
            }
            if (NumFlakes > 0u)
            {
                SnowPC.Visible          = CullField(SnowVisibleBuffer, SnowArgsBuffer, NumFlakes, kSnowExposure, 1u);
                SnowPC.Exposure         = kSnowExposure;
                SnowPC.SoftFadeDistance = 0.1f;
            }

            RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::VertexShader | EStageFlags::IndirectArguments);
        }

        RHI::FRenderPassDesc Pass;
        Pass.Color[0] = { .Texture = HDR.Texture, .LoadOp = HDRLoadOp };
        Pass.Depth    = { .Texture = Depth.Texture, .LoadOp = RHI::ELoadOp::Load };
        RHI::CmdBeginRenderPass(CL, Pass);

        RHI::CmdSetDepthStencil(CL, { .DepthMode = RHI::EDepthFlags::Read, .DepthTest = RHI::EOp::GreaterEqual });

        const auto DrawWith = [&](FShaderH Vertex) -> bool
        {
            FGraphicsPipelineKey Key;
            Key.VS          = Vertex;
            Key.PS          = PixelShader;
            Key.DepthFormat = EFormat::D32;
            Key.ColorTargets.Emplace(HDR.Desc.Format, RHI::Blends::Premultiplied);
            const RHI::FPipelineH Pipeline = GetOrCreatePipeline(Key);
            if (!Pipeline)
            {
                return false;
            }
            RHI::CmdSetPipeline(CL, Pipeline);
            return true;
        };

        if (NumDrops > 0u && DrawWith(StreakShader))
        {
            SCENE_GPU_SCOPE(CL, "Rain Streaks");
            RHI::CmdDrawIndirect(CL, MakeArgs(RainPC), RainArgs, 1u, sizeof(RHI::FDrawIndirectArguments));
        }
        if (NumDrops > 0u && DrawWith(RainSplashShader))
        {
            SCENE_GPU_SCOPE(CL, "Rain Splashes");
            RHI::CmdDrawIndirect(CL, MakeArgs(RainPC), SplashArgs(0u), 1u, sizeof(RHI::FDrawIndirectArguments));
        }
        if (bDrips && DrawWith(DripShader))
        {
            SCENE_GPU_SCOPE(CL, "Rain Drips");
            FRainDrawPC DripPC = {};
            DripPC.Drips            = RHI::TGPUSpan<FRainDripGPU>::FromAddress(RainDripBuffer.Gpu, kWeatherRainDripCapacity);
            DripPC.Exposure         = RainExposure;
            DripPC.SoftFadeDistance = 0.1f;
            DripPC.SceneColor       = SceneColorIndex;
            RHI::CmdDraw(CL, MakeArgs(DripPC), kDripVertices, kWeatherRainDripCapacity);
        }
        if (NumFlakes > 0u && DrawWith(FlakeShader))
        {
            SCENE_GPU_SCOPE(CL, "Snowflakes");
            RHI::CmdDrawIndirect(CL, MakeArgs(SnowPC), SnowArgs, 1u, sizeof(RHI::FDrawIndirectArguments));
        }
        if (bImpactSplashes && DrawWith(ImpactSplashShader))
        {
            SCENE_GPU_SCOPE(CL, "Impact Splashes");
            RHI::CmdDrawIndirect(CL, MakeArgs(ImpactPC), SplashArgs(1u), 1u, sizeof(RHI::FDrawIndirectArguments));
        }

        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::ReleaseIdleWeatherResources()
    {
        const bool bInteraction = RenderFrame != nullptr && (RenderFrame->WeatherInteraction.bField || !RenderFrame->WeatherInteraction.InteractorRecords.IsEmpty());
        if ((RenderFrame != nullptr && RenderFrame->Weather.bActive) || bInteraction || WeatherSplashQuietSeconds <= kSplashDrawSeconds
            || RainDripQuietSeconds <= kDripDrawSeconds)
        {
            return;
        }
        if (!RainOcclusionImage.IsValid() && !RainVisibleBuffer && !RainSplashBuffer && !RainDripBuffer && !WeatherSplashBuffer && !SnowVisibleBuffer
            && !WeatherFieldImages[0].IsValid() && !WeatherFieldImages[1].IsValid())
        {
            return;
        }
        if (++WeatherIdleFrames < kWeatherIdleReleaseFrames)
        {
            return;
        }

        RainOcclusionImage.Release();
        WeatherFieldImages[0].Release();
        WeatherFieldImages[1].Release();
        RainVisibleBuffer.Release();
        RainArgsBuffer.Release();
        RainSplashBuffer.Release();
        SplashQuadBuffer.Release();
        SplashArgsBuffer.Release();
        RainDripBuffer.Release();
        WeatherSplashBuffer.Release();
        SnowVisibleBuffer.Release();
        SnowArgsBuffer.Release();
        RainSplashCursor    = 0u;
        RainDripCursor      = 0u;
        WeatherSplashCursor = 0u;
        WeatherIdleFrames   = 0u;
    }
}
