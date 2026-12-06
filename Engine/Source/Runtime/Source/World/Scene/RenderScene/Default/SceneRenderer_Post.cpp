#include "RuntimePCH.h"
#include "SceneRendererInternal.h"

namespace Lumina
{
    namespace
    {
        struct FColorGradingConstants
        {
            float    Exposure;
            float    Contrast;
            float    Saturation;
            float    Gamma;

            float    WhiteTemp;
            float    WhiteTint;
            float    VignetteIntensity;
            float    VignetteSmoothness;

            float    VignetteRoundness;
            uint32   TonemapMode;
            float    Time;
            float    BloomIntensity;     // 0 disables the bloom composite path in the shader.

            FVector4 ColorFilter;

            FVector4 Shadows;
            FVector4 Midtones;
            FVector4 Highlights;
            FVector4 VignetteColor;

            // .rgb = bloom tint, .a = chromatic aberration intensity.
            FVector4 BloomTint;

            float    AutoExposureKey;    // middle-gray key; <= 0 disables auto-exposure.
            float    AutoExposureMinMul; // 2^MinEV clamp on the adapted multiplier.
            float    AutoExposureMaxMul; // 2^MaxEV clamp on the adapted multiplier.
            uint32   Features;           // EGradingFeature bits, so the shader skips stages left at identity.

            // .rgb = fade color, .a = fade amount.
            FVector4 Fade;
            // .x = letterbox aspect (0 = none), .y = output aspect.
            FVector4 Letterbox;
            // .x = display headroom in stops above paper white, 0 for an SDR display.
            FVector4 HDROutput;
        };
        static_assert(sizeof(FColorGradingConstants) == 208, "FColorGradingConstants layout must match ColorGrading.slang::FColorGradingConstants.");
        
        FColorGradingConstants MakeDefaultColorGrading(float Time)
        {
            FColorGradingConstants PC{};
            PC.Exposure           = 1.0f;
            PC.Contrast           = 1.0f;
            PC.Saturation         = 1.0f;
            PC.Gamma              = 1.0f;
            PC.WhiteTemp          = 0.0f;
            PC.WhiteTint          = 0.0f;
            PC.VignetteIntensity  = 0.0f;
            PC.VignetteSmoothness = 0.5f;
            PC.VignetteRoundness  = 1.0f;
            // Matches SPostProcessSettings::ToneMapper's default, so a settings-less view grades the same.
            PC.TonemapMode        = (uint32)EToneMapper::AGX;
            PC.Time               = Time;
            PC.BloomIntensity     = 0.0f;
            PC.ColorFilter        = FVector4(1.0f, 1.0f, 1.0f, 1.0f);
            PC.Shadows            = FVector4(1.0f, 1.0f, 1.0f, 0.0f);
            PC.Midtones           = FVector4(1.0f, 1.0f, 1.0f, 0.0f);
            PC.Highlights         = FVector4(1.0f, 1.0f, 1.0f, 0.0f);
            PC.VignetteColor      = FVector4(0.0f, 0.0f, 0.0f, 0.0f);
            PC.BloomTint          = FVector4(1.0f, 1.0f, 1.0f, 0.0f);
            PC.AutoExposureKey    = 0.0f;
            PC.AutoExposureMinMul = 0.0f;
            PC.AutoExposureMaxMul = 1.0f;
            return PC;
        }

        // Mirrors GRADING_* in ColorGrading.slang.
        enum EGradingFeature : uint32
        {
            GF_ChromaticAberration = 1u << 0,
            GF_Bloom               = 1u << 1,
            GF_AutoExposure        = 1u << 2,
            GF_WhiteBalance        = 1u << 3,
            GF_ColorFilter         = 1u << 4,
            GF_LiftGammaGain       = 1u << 5,
            GF_Contrast            = 1u << 6,
            GF_Saturation          = 1u << 7,
            GF_Vignette            = 1u << 8,
            GF_Gamma               = 1u << 9,
            GF_FilmGrain           = 1u << 10,
            GF_Fade                = 1u << 11,
            GF_Letterbox           = 1u << 12,
        };

        uint32 ComputeGradingFeatures(const FColorGradingConstants& PC)
        {
            auto IsWhite = [](const FVector4& V) { return V.x == 1.0f && V.y == 1.0f && V.z == 1.0f; };

            uint32 Features = 0u;
            if (PC.BloomTint.w > 0.0f)                                      { Features |= GF_ChromaticAberration; }
            if (PC.BloomIntensity > 0.0f)                                   { Features |= GF_Bloom; }
            if (PC.AutoExposureKey > 0.0f)                                  { Features |= GF_AutoExposure; }
            if (PC.WhiteTemp != 0.0f || PC.WhiteTint != 0.0f)               { Features |= GF_WhiteBalance; }
            if (PC.ColorFilter.w > 0.0f && !IsWhite(PC.ColorFilter))        { Features |= GF_ColorFilter; }
            if (!IsWhite(PC.Shadows) || !IsWhite(PC.Midtones) || !IsWhite(PC.Highlights)) { Features |= GF_LiftGammaGain; }
            if (PC.Contrast != 1.0f)                                        { Features |= GF_Contrast; }
            if (PC.Saturation != 1.0f)                                      { Features |= GF_Saturation; }
            if (PC.VignetteIntensity > 0.0f)                                { Features |= GF_Vignette; }
            if (PC.Gamma != 1.0f)                                           { Features |= GF_Gamma; }
            if (PC.Shadows.w > 0.0f)                                        { Features |= GF_FilmGrain; }
            if (PC.Fade.w > 0.0f)                                           { Features |= GF_Fade; }
            if (PC.Letterbox.x > 0.0f && PC.Letterbox.y > 0.0f)             { Features |= GF_Letterbox; }
            return Features;
        }

        FColorGradingConstants BuildColorGradingConstants(const SPostProcessSettings* Settings, float Time)
        {
            if (Settings == nullptr || !Settings->bEnabled)
            {
                return MakeDefaultColorGrading(Time);
            }

            FColorGradingConstants PC{};
            PC.Exposure           = std::exp2(Settings->ExposureCompensation);
            PC.Contrast           = Settings->Contrast;
            PC.Saturation         = Settings->Saturation;
            PC.Gamma              = Settings->Gamma;
            PC.WhiteTemp          = Settings->Temperature;
            PC.WhiteTint          = Settings->Tint;
            PC.VignetteIntensity  = Settings->VignetteIntensity;
            PC.VignetteSmoothness = Settings->VignetteSmoothness;
            PC.VignetteRoundness  = Settings->VignetteRoundness;
            PC.TonemapMode        = (uint32)Settings->ToneMapper;
            PC.Time               = Time;
            PC.BloomIntensity     = Settings->BloomIntensity;
            PC.ColorFilter        = FVector4(Settings->ColorFilter, Settings->ColorFilterIntensity);
            PC.Shadows            = FVector4(Settings->Shadows,    Settings->FilmGrainIntensity);
            PC.Midtones           = FVector4(Settings->Midtones,   Math::Max(Settings->FilmGrainSize, 0.0001f));
            PC.Highlights         = FVector4(Settings->Highlights, Settings->FilmGrainResponse);
            PC.VignetteColor      = FVector4(Settings->VignetteColor, 0.0f);
            PC.BloomTint          = FVector4(Settings->BloomTint, Settings->ChromaticAberration);
            PC.AutoExposureKey    = Settings->bAutoExposure ? 0.18f : 0.0f;
            PC.AutoExposureMinMul = std::exp2(Settings->AutoExposureMinEV);
            PC.AutoExposureMaxMul = std::exp2(Math::Max(Settings->AutoExposureMaxEV, Settings->AutoExposureMinEV));
            PC.Fade               = FVector4(Settings->FadeColor, Settings->FadeAmount);
            PC.Letterbox          = FVector4(Settings->LetterboxAspect, 0.0f, 0.0f, 0.0f);
            return PC;
        }

        const SPostProcessSettings* GetActivePostProcess(const FDefaultSceneRenderer::FFrameData& Frame)
        {
            if (Frame.PostProcess.ViewOverride != nullptr)
            {
                return Frame.PostProcess.ViewOverride;
            }
            return Frame.PostProcess.bHasActivePostProcess ? &Frame.PostProcess.ActivePostProcessStorage : nullptr;
        }

        // Push constants for BloomDownsample.slang; one dispatch per mip.
        struct FBloomDownPushConstants
        {
            FVector2     SrcTexelSize;
            uint32       SrcIndex;
            float        SrcMip;

            FUIntVector2 DstSize;
            uint32       DstUAV;
            uint32       bFirstPass;

            float        Threshold;
            float        SoftKnee;
            uint32       AdaptedLumIndex;
            float        Exposure;

            float        AutoExposureKey;
            float        AutoExposureMinMul;
            float        AutoExposureMaxMul;
            float        _Pad;
        };
        static_assert(sizeof(FBloomDownPushConstants) == 64, "FBloomDownPushConstants must match BloomDownsample.slang::FPushConstants.");

        struct FBloomUpCSPushConstants
        {
            FVector2  SrcTexelSize;
            float      Radius;
            uint32     SrcIndex;

            FUIntVector2 DstSize;
            uint32     DstUAV;
            float      SrcMip;

            float      Scatter;
            uint32     bBlend;
            uint32     _Pad1;
            uint32     _Pad2;
        };
        static_assert(sizeof(FBloomUpCSPushConstants) == 48,
            "FBloomUpCSPushConstants must match BloomUpsampleCS.slang::FPushConstants.");

        constexpr uint32 BloomTileSize = 8;
    }

    void FDefaultSceneRenderer::BloomPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame = *RenderFrame;
        const SPostProcessSettings* ActivePostProcess = GetActivePostProcess(Frame);

        if (ActivePostProcess == nullptr || !ActivePostProcess->bEnabled || ActivePostProcess->BloomIntensity <= 0.0f)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Bloom");

        static const FShaderH DownCS = FShaderLibrary::Get("BloomDownsample.slang");
        if (!DownCS)
        {
            return;
        }

        const FSceneImage& HDR   = GetNamedImage(ENamedImage::HDR);
        const FSceneImage& Bloom = CurrentView->BloomChainImage;

        const FSceneImage& AdaptedLum = GetNamedImage(ENamedImage::AdaptedLuminance);

        // Mip 0 prefilters from HDR, with a threshold that is post-exposure and so divided by the scale ColorGrading applies.
        FBloomDownPushConstants PC = {};
        PC.SrcTexelSize       = FVector2(1.0f / (float)HDR.GetSizeX(), 1.0f / (float)HDR.GetSizeY());
        PC.SrcIndex           = (uint32)HDR.GetResourceID();
        PC.DstSize            = FUIntVector2(Bloom.GetSizeX(), Bloom.GetSizeY());
        PC.DstUAV             = (uint32)Bloom.GetMipUAVIndex(0);
        PC.bFirstPass         = 1u;
        PC.Threshold          = ActivePostProcess->BloomThreshold;
        PC.SoftKnee           = ActivePostProcess->BloomSoftKnee;
        PC.AdaptedLumIndex    = (uint32)AdaptedLum.GetResourceID();
        PC.Exposure           = std::exp2(ActivePostProcess->ExposureCompensation);
        PC.AutoExposureKey    = ActivePostProcess->bAutoExposure ? 0.18f : 0.0f;
        PC.AutoExposureMinMul = std::exp2(ActivePostProcess->AutoExposureMinEV);
        PC.AutoExposureMaxMul = std::exp2(Math::Max(ActivePostProcess->AutoExposureMaxEV, ActivePostProcess->AutoExposureMinEV));

        DispatchCompute(CL, DownCS, PC,
                        RenderUtils::GetGroupCount(PC.DstSize.x, BloomTileSize),
                        RenderUtils::GetGroupCount(PC.DstSize.y, BloomTileSize), 1);

        BlurMipChain(CL, Bloom, GetBlurChainMipCount(Bloom), Math::Clamp(ActivePostProcess->BloomScatter, 0.0f, 1.0f), /*bBlend*/ false);

        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderWrite,
            RHI::EStageFlags::PixelShader,
            RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::ShaderWrite);
    }

    uint32 FDefaultSceneRenderer::GetBlurChainMipCount(const FSceneImage& Chain)
    {
        const uint32 MinDim  = Math::Min(Chain.GetSizeX(), Chain.GetSizeY());
        const uint32 Octaves = MinDim >= 8u ? (uint32)Math::Log2((float)MinDim) - 2u : 1u;
        return Math::Clamp(Octaves, 1u, Math::Max(Chain.GetNumMips(), 1u));
    }

    void FDefaultSceneRenderer::BlurMipChain(RHI::FCmdListH CL, const FSceneImage& Chain, uint32 NumMips, float Scatter, bool bBlend, uint32 TopMip)
    {
        static const FShaderH DownCS = FShaderLibrary::Get("BloomDownsample.slang");
        static const FShaderH UpCS   = FShaderLibrary::Get("BloomUpsampleCS.slang");
        if (!DownCS || !UpCS)
        {
            return;
        }

        const uint32 Mip0W = Chain.GetSizeX();
        const uint32 Mip0H = Chain.GetSizeY();
        const auto OrderAgainstLastMip = [CL]()
        {
            RHI::CmdBarrier(CL,
                RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderWrite,
                RHI::EStageFlags::Compute,
                RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::ShaderWrite);
        };

        // Down chain does a 13-tap filtered reduction per mip.
        RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(DownCS));
        for (uint32 Mip = 1; Mip < NumMips; ++Mip)
        {
            const uint32 DstW = Math::Max<uint32>(Mip0W >> Mip, 1u);
            const uint32 DstH = Math::Max<uint32>(Mip0H >> Mip, 1u);
            const uint32 SrcW = Math::Max<uint32>(Mip0W >> (Mip - 1u), 1u);
            const uint32 SrcH = Math::Max<uint32>(Mip0H >> (Mip - 1u), 1u);

            OrderAgainstLastMip();

            FBloomDownPushConstants PC = {};
            PC.SrcTexelSize = FVector2(1.0f / (float)SrcW, 1.0f / (float)SrcH);
            PC.SrcIndex     = (uint32)Chain.GetResourceID();
            PC.SrcMip       = (float)(Mip - 1u);
            PC.DstSize      = FUIntVector2(DstW, DstH);
            PC.DstUAV       = (uint32)Chain.GetMipUAVIndex(Mip);

            RHI::CmdDispatch(CL, MakeArgs(PC),
                             RenderUtils::GetGroupCount(DstW, BloomTileSize),
                             RenderUtils::GetGroupCount(DstH, BloomTileSize), 1);
        }

        // Up chain does tent-filtered progressive accumulation, scatter-weighted.
        RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(UpCS));
        for (uint32 i = NumMips - 1; i > TopMip; --i)
        {
            const uint32 SrcMip = i;
            const uint32 DstMip = i - 1;
            const uint32 SrcW   = Math::Max<uint32>(Mip0W >> SrcMip, 1u);
            const uint32 SrcH   = Math::Max<uint32>(Mip0H >> SrcMip, 1u);
            const uint32 DstW   = Math::Max<uint32>(Mip0W >> DstMip, 1u);
            const uint32 DstH   = Math::Max<uint32>(Mip0H >> DstMip, 1u);

            OrderAgainstLastMip();

            FBloomUpCSPushConstants PC = {};
            PC.SrcTexelSize = FVector2(1.0f / (float)SrcW, 1.0f / (float)SrcH);
            PC.Radius       = 1.0f;
            PC.SrcIndex     = (uint32)Chain.GetResourceID();
            PC.DstSize      = FUIntVector2(DstW, DstH);
            PC.DstUAV       = (uint32)Chain.GetMipUAVIndex(DstMip);
            PC.SrcMip       = (float)SrcMip;
            PC.Scatter      = Scatter;
            PC.bBlend       = bBlend ? 1u : 0u;

            RHI::CmdDispatch(CL, MakeArgs(PC),
                             RenderUtils::GetGroupCount(DstW, BloomTileSize),
                             RenderUtils::GetGroupCount(DstH, BloomTileSize), 1);
        }
    }

    namespace
    {
        struct FHistogramBuildPushConstants
        {
            RHI::TGPUSpan<uint32> Histogram;
            uint32       HDRIndex;
            uint32       _Pad0;

            FUIntVector2 HDRSize;
            float        MinLogLum;
            float        InvLogLumRange;
        };
        static_assert(sizeof(FHistogramBuildPushConstants) == 40,
            "FHistogramBuildPushConstants must match LuminanceHistogram.slang::FPushConstants.");

        struct FHistogramAvgPushConstants
        {
            RHI::TGPUSpan<uint32> Histogram;
            uint32 AdaptUAV;
            float  MinLogLum;

            float  LogLumRange;
            float  LowPercent;
            float  HighPercent;
            float  DeltaTime;

            float  AdaptationSpeed;
            float  _Pad;
        };
        static_assert(sizeof(FHistogramAvgPushConstants) == 48,
            "FHistogramAvgPushConstants must match LuminanceHistogramAverage.slang::FPushConstants.");

        // TILE_DIM in LuminanceHistogram.slang; its square must equal kLuminanceHistogramBins.
        constexpr uint32 HistogramTileSize = 16;
    }

    void FDefaultSceneRenderer::AutoExposurePass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame = *RenderFrame;
        const SPostProcessSettings* ActivePostProcess = GetActivePostProcess(Frame);

        if (ActivePostProcess == nullptr || !ActivePostProcess->bEnabled || !ActivePostProcess->bAutoExposure)
        {
            return;
        }

        static const FShaderH BuildCS = FShaderLibrary::Get("LuminanceHistogram.slang");
        static const FShaderH AvgCS   = FShaderLibrary::Get("LuminanceHistogramAverage.slang");
        if (!BuildCS || !AvgCS)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Auto Exposure");

        const FSceneImage& HDR     = GetNamedImage(ENamedImage::HDR);
        const FSceneImage& Adapted = GetNamedImage(ENamedImage::AdaptedLuminance);
        const RHI::FGPURange Histogram = GetLuminanceHistogram();

        // Scene-luminance span the bins cover, in stops. Wide enough for starlight to a clipped sun.
        constexpr float MinLogLum = -10.0f;
        constexpr float MaxLogLum =  12.0f;
        constexpr float LogLumRange = MaxLogLum - MinLogLum;

        const uint32 HDRWidth = HDR.GetSizeX();
        const uint32 HDRHght  = HDR.GetSizeY();

        // Per pass, since the frame-scratch clear runs once and a capture view would bin on top of the primary's counts.
        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::None,
            RHI::EStageFlags::Transfer, RHI::EAccessFlags::None);
        RHI::CmdMemzero(CL, Histogram);
        RHI::Barriers::TransferToCompute(CL);

        RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(BuildCS));

        FHistogramBuildPushConstants BuildPC = {};
        BuildPC.Histogram      = { Histogram };
        BuildPC.HDRIndex       = (uint32)HDR.GetResourceID();
        BuildPC.HDRSize        = FUIntVector2(HDRWidth, HDRHght);
        BuildPC.MinLogLum      = MinLogLum;
        BuildPC.InvLogLumRange = 1.0f / LogLumRange;

        RHI::CmdDispatch(CL, MakeArgs(BuildPC),
                         RenderUtils::GetGroupCount(HDRWidth, HistogramTileSize),
                         RenderUtils::GetGroupCount(HDRHght,  HistogramTileSize), 1);

        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderWrite,
            RHI::EStageFlags::Compute,
            RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::ShaderWrite);

        RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(AvgCS));

        // Ordered so a mis-set pair narrows the window instead of inverting it and metering nothing.
        const float LowPercent  = Math::Clamp(ActivePostProcess->AutoExposureLowPercent, 0.0f, 1.0f);
        const float HighPercent = Math::Clamp(ActivePostProcess->AutoExposureHighPercent, LowPercent, 1.0f);

        FHistogramAvgPushConstants AvgPC = {};
        AvgPC.Histogram       = { Histogram };
        AvgPC.AdaptUAV        = (uint32)Adapted.GetMipUAVIndex(0);
        AvgPC.MinLogLum       = MinLogLum;
        AvgPC.LogLumRange     = LogLumRange;
        AvgPC.LowPercent      = LowPercent;
        AvgPC.HighPercent     = HighPercent;
        AvgPC.DeltaTime       = Frame.SceneGlobalData.DeltaTime;
        AvgPC.AdaptationSpeed = ActivePostProcess->AutoExposureSpeed;

        RHI::CmdDispatch(CL, MakeArgs(AvgPC), 1, 1, 1);

        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderWrite,
            RHI::EStageFlags::PixelShader | RHI::EStageFlags::Compute,
            RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::ShaderWrite);
    }

    void FDefaultSceneRenderer::ToneMappingPass(RHI::FCmdListH CL)
    {
        LUMINA_PROFILE_SECTION_COLORED("Color Grading + Tone Map Pass", tracy::Color::Red2);

        const FFrameData& Frame = *RenderFrame;
        const auto& ActivePostProcessMaterials = Frame.PostProcess.ActivePostProcessMaterials;
        const SPostProcessSettings* ActivePostProcess = GetActivePostProcess(Frame);
        const auto& SceneGlobalData            = Frame.SceneGlobalData;

        static const FShaderH VertexShader = FShaderLibrary::Get("FullscreenQuad.slang");
        static const FShaderH PixelShader = FShaderLibrary::Get("ColorGrading.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        const bool bSMAAEnabled = IsSMAAEnabledFor(*CurrentView);
        const bool bPPMaterials = !ActivePostProcessMaterials.IsEmpty();
        const FSceneImage& Output = (bSMAAEnabled || bPPMaterials) ? GetNamedImage(ENamedImage::LDR) : CurrentView->Output;

        const FSceneImage& HDRTex     = GetPostInputImage();
        const FSceneImage& BloomTex   = CurrentView->BloomChainImage;
        const FSceneImage& AdaptedTex = GetNamedImage(ENamedImage::AdaptedLuminance);

        RHI::FRenderAttachment Color;
        Color.Texture = Output.Texture;
        Color.LoadOp  = RHI::ELoadOp::Undefined;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.RenderArea       = Output.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Output.GetExtent());
        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        Key.ColorTargets.Add({ Output.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        FColorGradingConstants Constants = BuildColorGradingConstants(ActivePostProcess, SceneGlobalData.Time);
        Constants.Letterbox.y = (float)Output.GetExtent().x / (float)Math::Max(Output.GetExtent().y, 1u);
        Constants.Features    = ComputeGradingFeatures(Constants);
        // Captures feed materials and thumbnails, so only the presented view carries the HDR gain.
        Constants.HDROutput.x = CurrentView == &SceneViews[0] ? Frame.PostProcess.DisplayHeadroomStops : 0.0f;

        struct FComposePushConstants
        {
            uint64 ConstantsAddr;
            uint32 HDRIndex;
            uint32 BloomIndex;
            uint32 AdaptedLumIndex;
            uint32 _Pad;
        };
        static_assert(sizeof(FComposePushConstants) == 24, "FComposePushConstants must match the slang pass block.");

        FComposePushConstants PC = {};
        PC.ConstantsAddr   = RHI::CopyTransient(Constants);
        PC.HDRIndex        = (uint32)HDRTex.GetResourceID();
        PC.BloomIndex      = (uint32)BloomTex.GetResourceID();
        PC.AdaptedLumIndex = (uint32)AdaptedTex.GetResourceID();

        RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::DepthOfFieldPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame = *RenderFrame;
        const SPostProcessSettings* Settings = GetActivePostProcess(Frame);
        if (Settings == nullptr || !Settings->bEnabled || Settings->DepthOfFieldFStop <= 0.0f)
        {
            return;
        }

        static const FShaderH VS = FShaderLibrary::Get("FullscreenQuad.slang");
        static const FShaderH PS = FShaderLibrary::Get("DepthOfField.slang");
        if (!VS || !PS)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Depth Of Field");

        // The water refraction copy is free again by now, and a gather cannot read the image it writes.
        const FSceneImage& HDR        = GetNamedImage(ENamedImage::HDR);
        const FSceneImage& SceneColor = GetNamedImage(ENamedImage::WaterRefraction);
        const FSceneImage& SceneDepth = GetNamedImage(ENamedImage::DepthAttachment);
        if (!SceneColor)
        {
            return;
        }

        Barriers::SceneToTransfer(CL);
        RHI::CmdCopyTexture(CL, HDR.Texture, RHI::FTextureSlice{}, SceneColor.Texture, RHI::FTextureSlice{});
        Barriers::TransferToShaders(CL);

        RHI::FRenderAttachment Color;
        Color.Texture = HDR.Texture;
        Color.LoadOp  = RHI::ELoadOp::Load;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.RenderArea       = HDR.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, HDR.GetExtent());
        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS = VS;
        Key.PS = PS;
        Key.ColorTargets.Add({ HDR.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        struct FDepthOfFieldPushConstants
        {
            uint32 SceneColorIndex;
            uint32 SceneDepthIndex;
            float  FStop;
            float  FocusDistance;
            float  SensorHeight;
            float  MaxRadius;
            float  RadiusStep;
            float  BandRadius;
            float  BandCenter;
            float  BandHalfHeight;
            float  BandFalloff;
            float  BladeSector;
            float  LensRadius;
            float  BokehScale;
            float  _Pad[2];
            FVector4 FocalPlane;
        };
        static_assert(sizeof(FDepthOfFieldPushConstants) == 80, "FDepthOfFieldPushConstants must match DepthOfField.slang.");

        // Bounds the spiral to roughly this many taps however large the blur is allowed to grow.
        constexpr float MaxTaps = 160.0f;
        const FUIntVector2 Extent = HDR.GetExtent();
        const float MaxRadius = Math::Max(Settings->DepthOfFieldMaxBlur * (float)Extent.y, 1.0f);
        const float MinFStop = Settings->DepthOfFieldMinFStop;
        const float FStop = Math::Clamp(Settings->DepthOfFieldFStop, MinFStop, Math::Max(MinFStop, Settings->DepthOfFieldMaxFStop));

        // A set film back width fits the viewport frame inside the sensor, as a real camera crops its gate.
        float SensorHeight = Settings->DepthOfFieldSensorHeight;
        if (Settings->DepthOfFieldSensorWidth > 0.0f)
        {
            SensorHeight = Math::Min(SensorHeight, Settings->DepthOfFieldSensorWidth * (float)Extent.y / (float)Extent.x);
        }

        FDepthOfFieldPushConstants PC = {};
        PC.SceneColorIndex = (uint32)SceneColor.GetResourceID();
        PC.SceneDepthIndex = (uint32)SceneDepth.GetResourceID();
        PC.FStop           = FStop;
        PC.FocusDistance   = Math::Max(Settings->DepthOfFieldFocusDistance, 0.1f);
        PC.SensorHeight    = Math::Max(SensorHeight, 1.0f);
        PC.MaxRadius       = MaxRadius;
        PC.RadiusStep      = Math::Max(0.5f, MaxRadius * MaxRadius / (2.0f * MaxTaps));
        PC.BandRadius      = Settings->DepthOfFieldBandBlur * MaxRadius;
        PC.BandCenter      = Settings->DepthOfFieldBandCenter;
        PC.BandHalfHeight  = Settings->DepthOfFieldBandHalfHeight;
        PC.BandFalloff     = Math::Max(Settings->DepthOfFieldBandFalloff, 0.01f);

        // The focal plane passes through the focus point on the view axis, and zero tilt leaves its normal on that axis.
        const float Pitch = Math::Radians(Settings->DepthOfFieldTiltPitch);
        const float Yaw   = Math::Radians(Settings->DepthOfFieldTiltYaw);
        const FVector3 PlaneNormal(Math::Cos(Pitch) * Math::Sin(Yaw), Math::Sin(Pitch), Math::Cos(Pitch) * Math::Cos(Yaw));
        PC.FocalPlane      = FVector4(PlaneNormal, PlaneNormal.z * PC.FocusDistance);

        // Fewer than three blades leave the unit circle, the same shape as a polygon fully rounded by the lens.
        PC.BladeSector = Math::TwoPi<float>() / 3.0f;
        PC.LensRadius  = 1.0f;
        PC.BokehScale  = 1.0f;
        if (const int32 Blades = Settings->DepthOfFieldBladeCount; Blades >= 3)
        {
            const float HalfSector = Math::Pi<float>() / (float)Blades;
            // The lens circle, in units of the blade polygon's apothem, rounds the corners until the aperture stops down past MinFStop.
            PC.BladeSector = 2.0f * HalfSector;
            PC.LensRadius  = Math::Min(FStop / MinFStop, 1.0f / Math::Cos(HalfSector));
            const float Straight = Math::Acos(1.0f / PC.LensRadius);
            const float Area = (float)Blades * (Math::Tan(Straight) + PC.LensRadius * PC.LensRadius * (HalfSector - Straight));
            PC.BokehScale = Math::Sqrt(Math::Pi<float>() / Area);
        }

        RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    namespace
    {
        struct FPostProcessMaterialPushConstants
        {
            uint32 MaterialIndex;
            uint32 SceneColorIndex;   // bindless SRV of the ping-pong source
            uint32 SceneDepthIndex;   // bindless SRV of opaque depth
            uint32 HDRIndex;          // bindless SRV of pre-tone-map HDR
            // Invalid while no mesh draws custom depth, which the template reads as nothing drawn.
            uint32 CustomDepthIndex;
            uint32 CustomStencilIndex;
        };
        static_assert(sizeof(FPostProcessMaterialPushConstants) == 24,
            "FPostProcessMaterialPushConstants must match the slang push block.");
    }

    void FDefaultSceneRenderer::PostProcessMaterialPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame = *RenderFrame;
        const auto& ActivePostProcessMaterials = Frame.PostProcess.ActivePostProcessMaterials;

        if (ActivePostProcessMaterials.IsEmpty())
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Post Process Materials");

        const FSceneImage& DepthTex         = GetNamedImage(ENamedImage::DepthAttachment);
        const FSceneImage& HDRTex           = GetPostInputImage();
        const FSceneImage& CustomDepthTex   = GetNamedImage(ENamedImage::CustomDepth);
        const FSceneImage& CustomStencilTex = GetNamedImage(ENamedImage::CustomStencil);
        const bool         bCustomDepth     = Frame.Views.CustomDepthCullView != Constants::kIndexNoneU32
                                           && CustomDepthTex.IsValid() && CustomStencilTex.IsValid();

        const bool bSMAAEnabled = IsSMAAEnabledFor(*CurrentView);

        const FSceneImage* Source = &GetNamedImage(ENamedImage::LDR);
        const FSceneImage* Dest   = &GetNamedImage(ENamedImage::PostProcessScratch);

        for (const FFrameData::FPostProcessMaterial& PPMaterial : ActivePostProcessMaterials)
        {
            // Resolved + ref-held at extract; the render phase never touches the CMaterial.
            FShaderH VS = PPMaterial.Shaders.VertexShader;
            FShaderH PS = PPMaterial.Shaders.PixelShader;
            if (VS == nullptr || PS == nullptr)
            {
                continue;
            }

            FGraphicsPipelineKey Key;
            Key.VS = VS;
            Key.PS = PS;
            Key.ColorTargets.Add({ Dest->Desc.Format, {} });
            // Skipped before the pass opens, so Source still holds the previous result.
            const RHI::FPipelineH Pipeline = FindPipeline(Key);
            if (!Pipeline)
            {
                continue;
            }

            RHI::FRenderAttachment Color;
            Color.Texture = Dest->Texture;
            Color.LoadOp  = RHI::ELoadOp::Undefined;
            Color.StoreOp = RHI::EStoreOp::Store;

            RHI::FRenderPassDesc Pass;
            Pass.ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1);
            Pass.RenderArea       = Dest->GetExtent();

            RHI::CmdBeginRenderPass(CL, Pass);
            SetViewportScissor(CL, Dest->GetExtent());
            RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
            RHI::CmdSetCullMode(CL, RHI::ECullMode::None);
            RHI::CmdSetPipeline(CL, Pipeline);

            FPostProcessMaterialPushConstants PC = {};
            PC.MaterialIndex    = PPMaterial.MaterialIndex;
            PC.SceneColorIndex  = (uint32)Source->GetResourceID();
            PC.SceneDepthIndex  = (uint32)DepthTex.GetResourceID();
            PC.HDRIndex         = (uint32)HDRTex.GetResourceID();
            PC.CustomDepthIndex   = bCustomDepth ? (uint32)CustomDepthTex.GetResourceID()   : RHI::kInvalidHeapSlot;
            PC.CustomStencilIndex = bCustomDepth ? (uint32)CustomStencilTex.GetResourceID() : RHI::kInvalidHeapSlot;

            RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
            RHI::CmdEndRenderPass(CL);
            Barriers::RasterToRead(CL);

            Memory::Swap(Source, Dest);
        }

        const FSceneImage& LDR = GetNamedImage(ENamedImage::LDR);
        if (bSMAAEnabled)
        {
            if (Source->Texture.Handle != LDR.Texture.Handle)
            {
                RHI::CmdBarrier(CL,
                    RHI::EStageFlags::RasterColorOut | RHI::EStageFlags::PixelShader, RHI::EAccessFlags::ShaderWrite | RHI::EAccessFlags::ColorWrite,
                    RHI::EStageFlags::Transfer,
                    RHI::EAccessFlags::TransferRead | RHI::EAccessFlags::TransferWrite);
                RHI::CmdCopyTexture(CL, Source->Texture, RHI::FTextureSlice{}, LDR.Texture, RHI::FTextureSlice{});
                RHI::CmdBarrier(CL,
                    RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferWrite,
                    RHI::EStageFlags::PixelShader,
                    RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::ShaderWrite);
            }
        }
        else
        {
            RHI::CmdBarrier(CL,
                RHI::EStageFlags::RasterColorOut | RHI::EStageFlags::PixelShader, RHI::EAccessFlags::ShaderWrite | RHI::EAccessFlags::ColorWrite,
                RHI::EStageFlags::Transfer,
                RHI::EAccessFlags::TransferRead | RHI::EAccessFlags::TransferWrite);
            RHI::CmdCopyTexture(CL, Source->Texture, RHI::FTextureSlice{}, CurrentView->Output.Texture, RHI::FTextureSlice{});

            // The outline, widgets and UI then load and blend Output as a color attachment.
            RHI::CmdBarrier(CL,
                RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferWrite,
                RHI::EStageFlags::PixelShader | RHI::EStageFlags::RasterColorOut,
                RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::ShaderWrite | RHI::EAccessFlags::ColorRead | RHI::EAccessFlags::ColorWrite);
        }
    }

    namespace
    {
        // TrackCameraCut has already counted the cut frame down by one when post runs.
        constexpr bool IsCameraCutFrame(uint32 CameraCutFramesLeft)
        {
            return CameraCutFramesLeft == RHI::kFramesInFlight + 1u;
        }

        struct FSMAAPushConstants
        {
            FVector4 RTMetrics;  // x = 1/w, y = 1/h, z = w, w = h
            float     EdgeThreshold;
            float     DebugMode;
            uint32    TexIndex0;  // bindless SRV index of the pass's primary input
            uint32    TexIndex1;  // pass-specific extra input (0 if unused)
            uint32    TexIndex2;  // pass-specific extra input (0 if unused)
            float     MaxSearchSteps;      // blend-weight pass only; the other two ignore these
            float     MaxSearchStepsDiag;
            uint32    _Pad2;
            // AreaTex slice per axis; 0 is the SMAA 1x pattern and 1 and 2 are the T2x subsample pair.
            FVector4  SubsampleIndices;
        };
        static_assert(sizeof(FSMAAPushConstants) == 64, "FSMAAPushConstants must match the slang push block.");

        float GetSMAAEdgeThreshold(ESMAAQuality Quality)
        {
            switch (Quality)
            {
            case ESMAAQuality::Low:    return 0.15f;
            case ESMAAQuality::Medium: return 0.12f;
            case ESMAAQuality::High:   return 0.10f;
            case ESMAAQuality::Ultra:  return 0.05f;
            default:                   return 0.10f;
            }
        }

        // Reference SMAA preset step counts. High matches the old hardcoded 16/8, so it is unchanged.
        FVector2 GetSMAASearchSteps(ESMAAQuality Quality)
        {
            switch (Quality)
            {
            case ESMAAQuality::Low:    return FVector2(4.0f,  2.0f);
            case ESMAAQuality::Medium: return FVector2(8.0f,  4.0f);
            case ESMAAQuality::High:   return FVector2(16.0f, 8.0f);
            case ESMAAQuality::Ultra:  return FVector2(32.0f, 16.0f);
            default:                   return FVector2(16.0f, 8.0f);
            }
        }

        FSMAAPushConstants BuildSMAAPushConstants(const FSceneImage& Image, ESMAAQuality Quality)
        {
            FSMAAPushConstants PC;
            const float W = (float)Image.GetSizeX();
            const float H = (float)Image.GetSizeY();
            PC.RTMetrics      = FVector4(1.0f / W, 1.0f / H, W, H);
            PC.EdgeThreshold  = GetSMAAEdgeThreshold(Quality);
            PC.DebugMode      = 0.0f;
            PC.TexIndex0 = 0; PC.TexIndex1 = 0; PC.TexIndex2 = 0;

            const FVector2 Steps = GetSMAASearchSteps(Quality);
            PC.MaxSearchSteps     = Steps.x;
            PC.MaxSearchStepsDiag = Steps.y;
            PC._Pad2 = 0;
            PC.SubsampleIndices = FVector4(0.0f);
            return PC;
        }
    }

    void FDefaultSceneRenderer::SMAAEdgeDetectionPass(RHI::FCmdListH CL)
    {
        LUMINA_PROFILE_SECTION_COLORED("SMAA Edge Detection", tracy::Color::Red2);

        static const FShaderH VertexShader = FShaderLibrary::Get("FullscreenQuad.slang");
        static const FShaderH PixelShader = FShaderLibrary::Get("SMAAEdgeDetection.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        const FSceneImage& Output     = GetNamedImage(ENamedImage::SMAAEdges);
        const FSceneImage& InputColor = GetNamedImage(ENamedImage::LDR);
        const FSceneImage& EdgeMask   = GetNamedImage(ENamedImage::SMAAEdgeMask);

        RHI::FRenderAttachment Color;
        Color.Texture = Output.Texture;
        Color.LoadOp  = RHI::ELoadOp::Clear;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments         = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.DepthAttachment.Texture  = EdgeMask.Texture;
        Pass.DepthAttachment.LoadOp   = RHI::ELoadOp::Clear;
        Pass.DepthAttachment.StoreOp  = RHI::EStoreOp::Store;
        Pass.DepthAttachment.Color[0] = 0.0f;
        Pass.RenderArea               = Output.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Output.GetExtent());

        // The edge shader discards edgeless pixels, so only edges stamp the fullscreen triangle's depth of 1.
        RHI::FDepthStencilDesc DepthDesc;
        DepthDesc.DepthMode = RHI::EDepthFlags::Read | RHI::EDepthFlags::Write;
        DepthDesc.DepthTest = RHI::EOp::Always;
        RHI::CmdSetDepthStencil(CL, DepthDesc);
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS          = VertexShader;
        Key.PS          = PixelShader;
        Key.DepthFormat = EdgeMask.Desc.Format;
        Key.ColorTargets.Add({ Output.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        FSMAAPushConstants PC = BuildSMAAPushConstants(Output, GetSMAAQuality());
        PC.TexIndex0 = (uint32)InputColor.GetResourceID();
        PC.TexIndex1 = IsSMAADepthEdgesEnabled() ? (uint32)GetNamedImage(ENamedImage::DepthAttachment).GetResourceID() : RHI::kInvalidHeapSlot;

        RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::SMAABlendWeightPass(RHI::FCmdListH CL)
    {
        LUMINA_PROFILE_SECTION_COLORED("SMAA Blend Weight", tracy::Color::Red2);

        static const FShaderH VertexShader = FShaderLibrary::Get("FullscreenQuad.slang");
        static const FShaderH PixelShader = FShaderLibrary::Get("SMAABlendWeight.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        const FSceneImage& Output    = GetNamedImage(ENamedImage::SMAABlend);
        const FSceneImage& EdgesTex  = GetNamedImage(ENamedImage::SMAAEdges);
        const FSceneImage& AreaTex   = GetNamedImage(ENamedImage::SMAAArea);
        const FSceneImage& SearchTex = GetNamedImage(ENamedImage::SMAASearch);
        const FSceneImage& EdgeMask  = GetNamedImage(ENamedImage::SMAAEdgeMask);

        RHI::FRenderAttachment Color;
        Color.Texture = Output.Texture;
        Color.LoadOp  = RHI::ELoadOp::Clear;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments        = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.DepthAttachment.Texture = EdgeMask.Texture;
        Pass.DepthAttachment.LoadOp  = RHI::ELoadOp::Load;
        Pass.DepthAttachment.StoreOp = RHI::EStoreOp::Discard;
        Pass.RenderArea              = Output.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Output.GetExtent());

        // Edgeless pixels keep the cleared zero weights, which is what the shader would have written for them.
        RHI::FDepthStencilDesc DepthDesc;
        DepthDesc.DepthMode = RHI::EDepthFlags::Read;
        DepthDesc.DepthTest = RHI::EOp::Equal;
        RHI::CmdSetDepthStencil(CL, DepthDesc);
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS          = VertexShader;
        Key.PS          = PixelShader;
        Key.DepthFormat = EdgeMask.Desc.Format;
        Key.ColorTargets.Add({ Output.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        FSMAAPushConstants PC = BuildSMAAPushConstants(Output, GetSMAAQuality());
        PC.TexIndex0 = (uint32)EdgesTex.GetResourceID();
        PC.TexIndex1 = (uint32)AreaTex.GetResourceID();
        PC.TexIndex2 = (uint32)SearchTex.GetResourceID();
        PC.SubsampleIndices = GetSMAASubsampleIndices();

        RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::SMAANeighborhoodBlendPass(RHI::FCmdListH CL)
    {
        LUMINA_PROFILE_SECTION_COLORED("SMAA Neighborhood Blend", tracy::Color::Red2);

        static const FShaderH VertexShader = FShaderLibrary::Get("FullscreenQuad.slang");
        static const FShaderH PixelShader = FShaderLibrary::Get("SMAANeighborhoodBlend.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        // Under T2x this lands in the history slot instead, and the resolve is what writes the view output.
        const bool bTemporal          = IsTemporalResolveReady();
        const FSceneImage& Output     = bTemporal ? GetNamedImage(GetTemporalCurrentImage()) : CurrentView->Output;
        const FSceneImage& InputColor = GetNamedImage(ENamedImage::LDR);
        const FSceneImage& BlendTex   = GetNamedImage(ENamedImage::SMAABlend);

        RHI::FRenderAttachment Color;
        Color.Texture = Output.Texture;
        Color.LoadOp  = RHI::ELoadOp::Undefined;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.RenderArea       = Output.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Output.GetExtent());
        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        Key.ColorTargets.Add({ Output.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        FSMAAPushConstants PC = BuildSMAAPushConstants(Output, GetSMAAQuality());
        PC.TexIndex0 = (uint32)InputColor.GetResourceID();
        PC.TexIndex1 = (uint32)BlendTex.GetResourceID();

        RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

#if !defined(LE_SHIPPING)
    // Its own pass, because SceneDebugView only owns the deferred lane's pixels and velocity covers the sky as well.
    void FDefaultSceneRenderer::VelocityDebugPass(RHI::FCmdListH CL)
    {
        if (RenderFrame == nullptr ||
            RenderFrame->SceneGlobalData.CullData.DebugMode != (uint32)ERenderSceneDebugFlags::Velocity)
        {
            return;
        }

        const FSceneImage& Velocity = GetNamedImage(ENamedImage::Velocity);
        if (!Velocity.IsValid())
        {
            return;
        }

        static const FShaderH VertexShader = FShaderLibrary::Get("FullscreenQuad.slang");
        static const FShaderH PixelShader  = FShaderLibrary::Get("VelocityDebugPixel.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Velocity Debug");

        const FSceneImage& Output = GetNamedImage(ENamedImage::HDR);

        RHI::FRenderAttachment Color;
        Color.Texture = Output.Texture;
        Color.LoadOp  = RHI::ELoadOp::Undefined;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.RenderArea       = Output.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Output.GetExtent());
        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        Key.ColorTargets.Add({ Output.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        struct FData
        {
            uint32 VelocityIndex;
        } PC;

        PC.VelocityIndex = (uint32)Velocity.GetResourceID();

        RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }
#endif

    void FDefaultSceneRenderer::SnapshotMotionState(RHI::FCmdListH CL)
    {
        // A temporal upscaler reprojects moving objects too, so it needs their past as much as temporal AA does.
        const bool bWantsObjectMotion = IsSMAAT2xEnabledFor(SceneViews[0]) || IsTemporalUpscalerFor(SceneViews[0]);
        if (!bWantsObjectMotion || !RetainedTransformBuffer || RetainedTransformBuffer.Size == 0)
        {
            PrevRetainedTransformBuffer.Release();
            bPrevMotionStateValid = false;
            return;
        }

        SCENE_GPU_SCOPE(CL, "Snapshot Motion State");
        const uint64 Bytes = RetainedTransformBuffer.Size;
        const FFrameData::FGeometry::FRetainedUpload& Upload = RenderFrame->Geometry.RetainedUpload;

        // The past already matches the present in every slot this frame did not write.
        const bool bFullCopy = !bPrevMotionStateValid || !PrevRetainedTransformBuffer || PrevRetainedTransformBuffer.Size != Bytes
                            || Upload.bFull;
        if (!PrevRetainedTransformBuffer || PrevRetainedTransformBuffer.Size != Bytes)
        {
            PrevRetainedTransformBuffer = CreateSceneBuffer(Bytes, "Motion.PrevRetainedTransforms");
            if (!PrevRetainedTransformBuffer)
            {
                bPrevMotionStateValid = false;
                return;
            }
        }

        static const FShaderH CopyShader = FShaderLibrary::Get("CopyBufferSlots.slang");
        if (bFullCopy || !CopyShader)
        {
            RHI::CmdMemcpy(CL, { PrevRetainedTransformBuffer.Gpu, Bytes }, { RetainedTransformBuffer.Gpu, Bytes });
            bPrevMotionStateValid = true;
            return;
        }

        static_assert(sizeof(FTransform3x4) % 16 == 0, "CopyBufferSlots moves whole 16-byte words.");
        constexpr uint32 kWordsPerTransform = sizeof(FTransform3x4) / 16;

        struct FCopySlotsPC
        {
            RHI::TGPUSpan<FVector4> Source;
            RHI::TGPUSpan<FVector4> Dest;
            RHI::TGPUSpan<uint32>   Slots;
            uint32 WordsPerElement;
            uint32 _Pad0;
            uint32 _Pad1;
            uint32 _Pad2;
        };
        static_assert(sizeof(FCopySlotsPC) == 64, "FCopySlotsPC must match CopyBufferSlots.slang.");

        // The shader drops kNoStreamSlot entries, since their word index lands past the end of the buffer.
        const auto CopySlots = [&](const RHI::TGPUSpan<uint32>& Slots)
        {
            if (Slots.IsEmpty())
            {
                return;
            }
            FCopySlotsPC PC = {};
            PC.Source          = RHI::TGPUSpan<FVector4>::FromAddress(RetainedTransformBuffer.Gpu, (uint32)(Bytes / 16));
            PC.Dest            = RHI::TGPUSpan<FVector4>::FromAddress(PrevRetainedTransformBuffer.Gpu, (uint32)(Bytes / 16));
            PC.Slots           = Slots;
            PC.WordsPerElement = kWordsPerTransform;

            const uint32 Groups = RenderUtils::GetGroupCount(Slots.Count * kWordsPerTransform, 64u);
            DispatchCompute(CL, CopyShader, PC, Math::Min(Groups, (uint32)MAX_DISPATCH_AXIS), RenderUtils::GetGroupCount(Groups, (uint32)MAX_DISPATCH_AXIS), 1u);
        };

        if (!Upload.DirtySlots.IsEmpty())
        {
            CopySlots(RHI::CopyTransientArray(Upload.DirtySlots.GetData(), (uint32)Upload.DirtySlots.Num()));
        }

        if (Upload.StreamCount > 0u && Upload.StreamSlots)
        {
            CopySlots(RHI::TGPUSpan<uint32>(Upload.StreamSlots));
        }

        bPrevMotionStateValid = true;
    }

    void FDefaultSceneRenderer::SnapshotGrassMotionState(RHI::FCmdListH CL)
    {
        if (!bPrevMotionStateValid || !PrevRetainedTransformBuffer || !RetainedTransformBuffer)
        {
            return;
        }

        const uint64 Bytes = Math::Min(PrevRetainedTransformBuffer.Size, RetainedTransformBuffer.Size);
        ScenePrimitives.GetGPUWrittenSlotRanges(MotionGrassRangeScratch);
        if (MotionGrassRangeScratch.IsEmpty())
        {
            return;
        }

        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderWrite,
            RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferRead | RHI::EAccessFlags::TransferWrite);
        for (const FUIntVector2& Range : MotionGrassRangeScratch)
        {
            const uint64 First = Math::Min<uint64>((uint64)Range.x * sizeof(FTransform3x4), Bytes);
            const uint64 Size  = Math::Min<uint64>((uint64)Range.y * sizeof(FTransform3x4), Bytes - First);
            if (Size != 0)
            {
                RHI::CmdMemcpy(CL, { PrevRetainedTransformBuffer.Gpu + First, Size }, { RetainedTransformBuffer.Gpu + First, Size });
            }
        }
        Barriers::TransferToCompute(CL);
    }

    EAntiAliasingMethod FBuiltInTemporalAA::GetMethod() const
    {
        return EAntiAliasingMethod::TAA;
    }

    void FBuiltInTemporalAA::Evaluate(RHI::FCmdListH CL, const FUpscaleInputs& Inputs)
    {
        Renderer->TemporalAAPass(CL, Inputs);
    }

    void FDefaultSceneRenderer::TemporalAAPass(RHI::FCmdListH CL, const FUpscaleInputs& Inputs)
    {
        SCENE_GPU_SCOPE(CL, "Temporal AA");

        static const FShaderH Shader = FShaderLibrary::Get("TemporalAA.slang");
        const uint32 Parity = CurrentView->TemporalFrameIndex & 1u;
        const FSceneImage& Written = GetNamedImage(Parity == 0u ? ENamedImage::TemporalAAHistoryA : ENamedImage::TemporalAAHistoryB);
        const FSceneImage& Read    = GetNamedImage(Parity == 0u ? ENamedImage::TemporalAAHistoryB : ENamedImage::TemporalAAHistoryA);
        const FSceneImage& Output  = GetNamedImage(ENamedImage::UpscaledHDR);

        const int32 OutputSlot  = Output.GetMipUAVIndex(0);
        const int32 WrittenSlot = Written.GetMipUAVIndex(0);
        if (!Shader || OutputSlot < 0 || WrittenSlot < 0 || Read.GetResourceID() < 0
            || Inputs.Color.Index == Constants::kIndexNoneU32 || Inputs.Depth.Index == Constants::kIndexNoneU32
            || Inputs.Velocity.Index == Constants::kIndexNoneU32)
        {
            LOG_ERROR_ONCE("Temporal AA is missing an input or a heap slot; skipping the pass.");
            return;
        }

        struct FTemporalAAPC
        {
            uint32       Color;
            uint32       Depth;
            uint32       Velocity;
            uint32       History;
            uint32       Output;
            uint32       HistoryOut;
            FUIntVector2 RenderSize;
            FUIntVector2 DisplaySize;
            FVector2     JitterUV;
            uint32       bReset;
            float        ClipGamma;
            float        MinCurrentWeight;
            uint32       _Pad0;
        } PC = {};
        static_assert(sizeof(FTemporalAAPC) == 64, "FTemporalAAPC must match TemporalAA.slang.");

        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        PC.Color            = Inputs.Color.Index;
        PC.Depth            = Inputs.Depth.Index;
        PC.Velocity         = Inputs.Velocity.Index;
        PC.History          = (uint32)Read.GetResourceID();
        PC.Output           = (uint32)OutputSlot;
        PC.HistoryOut       = (uint32)WrittenSlot;
        PC.RenderSize       = Inputs.RenderSize;
        PC.DisplaySize      = Inputs.DisplaySize;
        PC.JitterUV         = Inputs.JitterPixels / FVector2(Math::Max(Inputs.RenderSize, FUIntVector2(1)));
        PC.bReset           = Inputs.bReset ? 1u : 0u;
        PC.ClipGamma        = Settings != nullptr ? Settings->TAAClipGamma : 1.25f;
        PC.MinCurrentWeight = Settings != nullptr ? Settings->TAACurrentWeight : 0.04f;

        DispatchCompute(CL, Shader, PC,
            RenderUtils::GetGroupCount(Inputs.DisplaySize.x, 8u),
            RenderUtils::GetGroupCount(Inputs.DisplaySize.y, 8u), 1u);
    }

    EAntiAliasingMethod FDefaultSceneRenderer::GetViewAntiAliasing(const FSceneView& View)
    {
        if (IsTemporalUpscalerFor(View))
        {
            return View.Upscaler->GetMethod();
        }
        const EAntiAliasingMethod Method = Upscaling::GetMethod();
        if (Upscaling::IsTemporal(Method))
        {
            return EAntiAliasingMethod::SMAA;
        }
        // The T2x subsample pair is a native-resolution pattern, and a capture has no jitter sequence to resolve.
        if (Method == EAntiAliasingMethod::SMAAT2x && (!View.bIsPrimary || View.Size != View.DisplaySize))
        {
            return EAntiAliasingMethod::SMAA;
        }
        return Method;
    }

    bool FDefaultSceneRenderer::IsSMAAEnabledFor(const FSceneView& View)
    {
        const EAntiAliasingMethod Method = GetViewAntiAliasing(View);
        return Method == EAntiAliasingMethod::SMAA || Method == EAntiAliasingMethod::SMAAT2x;
    }

    bool FDefaultSceneRenderer::IsSMAAT2xEnabledFor(const FSceneView& View)
    {
        return GetViewAntiAliasing(View) == EAntiAliasingMethod::SMAAT2x;
    }

    bool FDefaultSceneRenderer::IsTemporalUpscalerFor(const FSceneView& View)
    {
        return View.bIsPrimary && View.Upscaler != nullptr;
    }

    bool FDefaultSceneRenderer::IsUpscalingView(const FSceneView& View)
    {
        return View.Size != View.DisplaySize || (View.bIsPrimary && View.Upscaler != nullptr);
    }

    uint32 FDefaultSceneRenderer::GetScreenSpaceNoiseIndex(const FSceneView& View)
    {
        return IsTemporalUpscalerFor(View) ? (View.TemporalFrameIndex % 64u) : 0u;
    }

    const FSceneImage& FDefaultSceneRenderer::GetPostInputImage() const
    {
        const FSceneImage& Upscaled = GetNamedImage(ENamedImage::UpscaledHDR);
        const bool bUpscaled = CurrentView != nullptr && IsUpscalingView(*CurrentView) && Upscaled.IsValid();
        return bUpscaled ? Upscaled : GetNamedImage(ENamedImage::HDR);
    }

    void FDefaultSceneRenderer::UpscalePass(RHI::FCmdListH CL)
    {
        const FSceneImage& Output = GetNamedImage(ENamedImage::UpscaledHDR);
        if (!Output)
        {
            return;
        }

        IUpscaler* const Upscaler = CurrentView->bIsPrimary ? CurrentView->Upscaler : nullptr;
        if (Upscaler == nullptr)
        {
            SpatialUpscalePass(CL);
            return;
        }

        LUMINA_PROFILE_SECTION_COLORED("Upscale", tracy::Color::Orange2);

        auto ToInput = [](const FSceneImage& Image)
        {
            FRenderTexture Out;
            if (Image.IsValid())
            {
                Out.Texture = Image.Texture;
                Out.Index   = Image.GetResourceID() < 0 ? Constants::kIndexNoneU32 : (uint32)Image.GetResourceID();
                Out.Format  = Image.Desc.Format;
                Out.Extent  = Image.GetExtent();
            }
            return Out;
        };

        const FSceneGlobalData& Global = RenderFrame->SceneGlobalData;
        const FMatrix4& Projection     = Global.CameraData.Projection;

        FUpscaleInputs Inputs;
        Inputs.Color              = ToInput(GetNamedImage(ENamedImage::HDR));
        Inputs.Depth              = ToInput(GetNamedImage(ENamedImage::DepthAttachment));
        Inputs.Velocity           = ToInput(GetNamedImage(ENamedImage::Velocity));
        Inputs.AdaptedLuminance   = ToInput(GetNamedImage(ENamedImage::AdaptedLuminance));
        Inputs.Output             = ToInput(Output);
        Inputs.ViewKey            = this;
        Inputs.RenderSize         = CurrentView->Size;
        Inputs.DisplaySize        = CurrentView->DisplaySize;
        Inputs.Resolution         = Upscaling::GetRequest().Resolution;
        Inputs.JitterPixels       = FVector2(Global.TemporalJitterU * (float)CurrentView->Size.x,
                                             Global.TemporalJitterV * (float)CurrentView->Size.y);
        Inputs.NearPlane          = Global.NearPlane;
        Inputs.FarPlane           = Global.FarPlane;
        Inputs.VerticalFovRadians = Projection[1][1] != 0.0f ? 2.0f * Math::Atan(1.0f / Math::Abs(Projection[1][1])) : 0.0f;
        Inputs.DeltaSeconds       = Global.DeltaTime;
        Inputs.bReset             = !CurrentView->bTemporalHistoryValid || IsCameraCutFrame(CameraCutFramesLeft);

        // The SDK records its own barriers and bindings, so everything before and after it is fenced completely.
        RHI::CmdBarrier(CL, RHI::EStageFlags::AllCommands, RHI::EStageFlags::AllCommands);
        Upscaler->Evaluate(CL, Inputs);
        RHI::CmdBarrier(CL, RHI::EStageFlags::AllCommands, RHI::EStageFlags::AllCommands);

        RHI::CmdSetTextureHeap(CL, RHI::GetGlobalHeap());
        RHI::CmdSetFrontFace(CL, RHI::EFrontFace::CW);
        RHI::CmdSetSceneRoot(CL, SceneBindings);

        CurrentView->bTemporalHistoryValid = true;
    }

    void FDefaultSceneRenderer::SpatialUpscalePass(RHI::FCmdListH CL)
    {
        LUMINA_PROFILE_SECTION_COLORED("Spatial Upscale", tracy::Color::Orange2);

        static const FShaderH VertexShader = FShaderLibrary::Get("FullscreenQuad.slang");
        static const FShaderH PixelShader  = FShaderLibrary::Get("SpatialUpscale.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        const FSceneImage& Source = GetNamedImage(ENamedImage::HDR);
        const FSceneImage& Output = GetNamedImage(ENamedImage::UpscaledHDR);

        RHI::FRenderAttachment Color;
        Color.Texture = Output.Texture;
        Color.LoadOp  = RHI::ELoadOp::Undefined;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.RenderArea       = Output.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Output.GetExtent());
        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        Key.ColorTargets.Add({ Output.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        struct FData
        {
            uint32 SourceIndex;
            uint32 SourceWidth;
            uint32 SourceHeight;
            float  Sharpness;
        } PC;
        static_assert(sizeof(FData) == 16, "FData must match SpatialUpscale.slang FData.");

        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        PC.SourceIndex  = (uint32)Source.GetResourceID();
        PC.SourceWidth  = Source.GetSizeX();
        PC.SourceHeight = Source.GetSizeY();
        PC.Sharpness    = Settings != nullptr ? Math::Clamp(Settings->SpatialUpscaleSharpness, 0.0f, 1.0f) : 0.0f;

        RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    bool FDefaultSceneRenderer::IsSMAAT2xEnabled() const
    {
        return CurrentView != nullptr && IsSMAAT2xEnabledFor(*CurrentView);
    }

    // One predicate for both the blend redirect and the resolve, or a half-allocated set strands the output.
    bool FDefaultSceneRenderer::IsTemporalResolveReady() const
    {
        return IsSMAAT2xEnabled()
            && GetNamedImage(ENamedImage::Velocity).IsValid()
            && GetNamedImage(ENamedImage::TemporalHistoryA).IsValid()
            && GetNamedImage(ENamedImage::TemporalHistoryB).IsValid();
    }

    bool FDefaultSceneRenderer::IsVelocityDebugActive() const
    {
        #if !defined(LE_SHIPPING)
        return RenderFrame != nullptr
            && RenderFrame->SceneGlobalData.CullData.DebugMode == (uint32)ERenderSceneDebugFlags::Velocity;
        #else
        return false;
        #endif
    }

    // The debug view is the only way to see whether motion vectors are sane, so it must not need T2x on.
    bool FDefaultSceneRenderer::IsVelocityWanted() const
    {
        return IsSMAAT2xEnabled() || (CurrentView != nullptr && IsTemporalUpscalerFor(*CurrentView))
            || (CurrentView != nullptr && CurrentView->bIsPrimary && IsVelocityDebugActive());
    }

    FVector4 FDefaultSceneRenderer::GetSMAASubsampleIndices() const
    {
        // A lone frame with no resolve behind it wants the unbiased 1x pattern, which is slice zero.
        if (!IsTemporalResolveReady())
        {
            return FVector4(0.0f);
        }

        // Parity 1 is the +0.25 px subsample, which is the slice the reference calls pass zero.
        const float Slice = (CurrentView->TemporalFrameIndex & 1u) == 1u ? 1.0f : 2.0f;
        return FVector4(Slice, Slice, Slice, 0.0f);
    }

    void FDefaultSceneRenderer::VelocityPass(RHI::FCmdListH CL)
    {
        LUMINA_PROFILE_SECTION_COLORED("Velocity", tracy::Color::Orange2);

        static const FShaderH VertexShader = FShaderLibrary::Get("FullscreenQuad.slang");
        static const FShaderH PixelShader  = FShaderLibrary::Get("Velocity.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        const FSceneImage& Output = GetNamedImage(ENamedImage::Velocity);
        const FSceneImage& Depth  = GetNamedImage(ENamedImage::DepthAttachment);
        if (!Output.IsValid() || !Depth.IsValid())
        {
            return;
        }

        RHI::FRenderAttachment Color;
        Color.Texture = Output.Texture;
        Color.LoadOp  = RHI::ELoadOp::Undefined;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.RenderArea       = Output.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Output.GetExtent());
        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        Key.ColorTargets.Add({ Output.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        // Composed here once rather than three matrices deep on every pixel, in the same column-vector order the shader multiplies.
        const FCameraData& Camera = GetCurrentViewGlobals().CameraData;
        struct FData
        {
            FMatrix4 ClipToPrevClip;
            FMatrix4 ViewToPrevClip;
            uint32   DepthIndex;
            uint32   _Pad[3];
        } PC = {};
        static_assert(sizeof(FData) == 144, "FData must match Velocity.slang.");

        PC.ViewToPrevClip = Camera.PrevViewProjection * Camera.InverseView;
        PC.ClipToPrevClip = PC.ViewToPrevClip * Camera.InverseProjection;
        PC.DepthIndex     = (uint32)Depth.GetResourceID();

        RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::TemporalResolvePass(RHI::FCmdListH CL)
    {
        LUMINA_PROFILE_SECTION_COLORED("Temporal Resolve", tracy::Color::Orange3);

        static const FShaderH VertexShader = FShaderLibrary::Get("FullscreenQuad.slang");
        static const FShaderH PixelShader  = FShaderLibrary::Get("TemporalResolve.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        if (!IsTemporalResolveReady())
        {
            return;
        }

        const FSceneImage& Output   = CurrentView->Output;
        const FSceneImage& Current  = GetNamedImage(GetTemporalCurrentImage());
        const FSceneImage& History  = GetNamedImage(GetTemporalHistoryImage());
        const FSceneImage& Velocity = GetNamedImage(ENamedImage::Velocity);

        RHI::FRenderAttachment Color;
        Color.Texture = Output.Texture;
        Color.LoadOp  = RHI::ELoadOp::Undefined;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.RenderArea       = Output.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Output.GetExtent());
        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        Key.ColorTargets.Add({ Output.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        struct FData
        {
            uint32 CurrentIndex;
            uint32 HistoryIndex;
            uint32 VelocityIndex;
            float  HistoryWeight;
            float  ClampGamma;
            float  MaxReprojection;
            uint32 bNeighborhoodClamp;
            uint32 _Pad0;
        } PC;
        static_assert(sizeof(FData) == 32, "FData must match TemporalResolve.slang FData.");

        const CRendererSettings* Settings = GetDefault<CRendererSettings>();

        PC.CurrentIndex  = (uint32)Current.GetResourceID();
        PC.HistoryIndex  = (uint32)History.GetResourceID();
        PC.VelocityIndex = (uint32)Velocity.GetResourceID();

        // The first frame after a resize, a toggle or a camera cut has nothing behind it, so it resolves to itself.
        const float Weight = Settings != nullptr ? Math::Clamp(Settings->SMAAT2xHistoryWeight, 0.0f, 0.5f) : 0.5f;
        const bool bHasHistory = CurrentView->bTemporalHistoryValid && !IsCameraCutFrame(CameraCutFramesLeft);
        PC.HistoryWeight  = bHasHistory ? Weight : 0.0f;

        PC.ClampGamma         = Settings != nullptr ? Math::Max(Settings->SMAAT2xClampGamma, 0.25f) : 1.0f;
        PC.MaxReprojection    = Settings != nullptr ? Math::Max(Settings->SMAAT2xMaxReprojection, 0.01f) : 0.25f;
        PC.bNeighborhoodClamp = (Settings == nullptr || Settings->bSMAAT2xNeighborhoodClamp) ? 1u : 0u;
        PC._Pad0              = 0u;

        RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);

        CurrentView->bTemporalHistoryValid = true;
    }
}
