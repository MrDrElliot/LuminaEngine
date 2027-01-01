#include "DLSSUpscaler.h"

#include "Config/EngineSettings.h"
#include "Core/Console/ConsoleVariable.h"
#include "Log/Log.h"
#include "Lumina.h"
#include "Paths/Paths.h"
#include "Renderer/RHI.h"
#include "Renderer/RHINative.h"

// Vulkan lives only in this plugin, and RHINative hands out opaque handles reinterpreted here.
#include <vulkan/vulkan.h>
#include <nvsdk_ngx_vk.h>
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_helpers_vk.h>

#include <filesystem>
#include <system_error>

#include <Windows.h>

namespace Lumina
{
    namespace
    {
        TConsoleVar<int32> CVarDLSSLog("r.DLSS.Log", 0,
            "NGX's own logging routed to the engine log when NGX starts, 0 off, 1 on, 2 verbose.");

        // Identifies this engine to NGX in place of an NVIDIA application id.
        constexpr const char* kNGXProjectId = "3f2a8c71-6d4e-4b9a-a1c5-7e0d92b4f6a8";

        // NGX looks for nvngx_dlss.dll on this list, and the build stages it beside the executable.
        std::wstring GetExecutableDirectory()
        {
            wchar_t Buffer[MAX_PATH] = {};
            const DWORD Length = GetModuleFileNameW(nullptr, Buffer, MAX_PATH);
            return std::filesystem::path(std::wstring(Buffer, Length)).parent_path().wstring();
        }

        void NVSDK_CONV OnNGXLog(const char* Message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature)
        {
            LOG_INFO("[DLSS] NGX {}", Message);
        }

        // The DLSS modes by the fraction of the display they render, so a screen percentage lands on the nearest one.
        NVSDK_NGX_PerfQuality_Value QualityForScale(float Scale)
        {
            if (Scale >= 0.99f)
            {
                return NVSDK_NGX_PerfQuality_Value_DLAA;
            }
            if (Scale >= 0.62f)
            {
                return NVSDK_NGX_PerfQuality_Value_MaxQuality;
            }
            if (Scale >= 0.54f)
            {
                return NVSDK_NGX_PerfQuality_Value_Balanced;
            }
            if (Scale >= 0.42f)
            {
                return NVSDK_NGX_PerfQuality_Value_MaxPerf;
            }
            return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
        }

        NVSDK_NGX_PerfQuality_Value QualityFor(ERenderResolution Resolution, float Scale, bool bDynamicResolution)
        {
            NVSDK_NGX_PerfQuality_Value Quality = QualityForScale(Scale);
            switch (Resolution)
            {
            case ERenderResolution::Native:           Quality = NVSDK_NGX_PerfQuality_Value_DLAA;             break;
            case ERenderResolution::Quality:          Quality = NVSDK_NGX_PerfQuality_Value_MaxQuality;       break;
            case ERenderResolution::Balanced:         Quality = NVSDK_NGX_PerfQuality_Value_Balanced;         break;
            case ERenderResolution::Performance:      Quality = NVSDK_NGX_PerfQuality_Value_MaxPerf;          break;
            case ERenderResolution::UltraPerformance: Quality = NVSDK_NGX_PerfQuality_Value_UltraPerformance; break;
            case ERenderResolution::Custom:           break;
            }

            // DLAA only takes the display's own size, while the quality mode goes up to it and down to half.
            return bDynamicResolution && Quality == NVSDK_NGX_PerfQuality_Value_DLAA ? NVSDK_NGX_PerfQuality_Value_MaxQuality : Quality;
        }

        NVSDK_NGX_Resource_VK MakeResource(const FRenderTexture& Texture, bool bDepth, bool bWritable)
        {
            const RHI::Native::FNativeTexture Native = RHI::Native::GetNativeTexture(Texture.Texture);

            VkImageSubresourceRange Range = {};
            Range.aspectMask     = bDepth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
            Range.baseMipLevel   = 0;
            Range.levelCount     = 1;
            Range.baseArrayLayer = 0;
            Range.layerCount     = 1;

            return NVSDK_NGX_Create_ImageView_Resource_VK(
                reinterpret_cast<VkImageView>(Native.View), reinterpret_cast<VkImage>(Native.Image), Range,
                static_cast<VkFormat>(Native.Format), Texture.Extent.x, Texture.Extent.y, bWritable);
        }
    }

    FDLSSUpscaler::~FDLSSUpscaler()
    {
        Shutdown();
    }

    bool FDLSSUpscaler::EnsureInitialized() const
    {
        if (bInitAttempted)
        {
            return bAvailable;
        }

        const RHI::Native::FNativeDeviceHandles Handles = RHI::Native::GetNativeDeviceHandles();
        if (Handles.Device == nullptr)
        {
            return false;
        }
        bInitAttempted = true;

        std::error_code Error;
        const std::filesystem::path DataPath = std::filesystem::path(*Paths::GetUserDataDirectory()) / "Lumina" / "NGX";
        std::filesystem::create_directories(DataPath, Error);

        const std::wstring ExecutableDirectory = GetExecutableDirectory();
        const wchar_t* SearchPaths[] = { ExecutableDirectory.c_str() };

        NVSDK_NGX_FeatureCommonInfo CommonInfo = {};
        CommonInfo.PathListInfo.Path   = SearchPaths;
        CommonInfo.PathListInfo.Length = 1;
        CommonInfo.LoggingInfo.LoggingCallback          = OnNGXLog;
        CommonInfo.LoggingInfo.MinimumLoggingLevel      = (NVSDK_NGX_Logging_Level)Math::Clamp(CVarDLSSLog.GetValue(), 0, 2);
        CommonInfo.LoggingInfo.DisableOtherLoggingSinks = true;

        NVSDK_NGX_Result Result = NVSDK_NGX_VULKAN_Init_with_ProjectID(
            kNGXProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, LUMINA_VERSION, DataPath.c_str(),
            static_cast<VkInstance>(Handles.Instance), static_cast<VkPhysicalDevice>(Handles.PhysicalDevice),
            static_cast<VkDevice>(Handles.Device),
            reinterpret_cast<PFN_vkGetInstanceProcAddr>(Handles.GetInstanceProcAddr),
            reinterpret_cast<PFN_vkGetDeviceProcAddr>(Handles.GetDeviceProcAddr), &CommonInfo);
        if (NVSDK_NGX_FAILED(Result))
        {
            LOG_WARN("[DLSS] NGX did not start ({:#x}), so the built-in upscale stays in use. DLSS needs an NVIDIA RTX GPU.", (uint32)Result);
            return false;
        }
        InitializedDevice = Handles.Device;

        Result = NVSDK_NGX_VULKAN_GetCapabilityParameters(&Parameters);
        if (NVSDK_NGX_FAILED(Result) || Parameters == nullptr)
        {
            LOG_WARN("[DLSS] NGX capability query failed ({:#x}).", (uint32)Result);
            return false;
        }

        int32 bSuperSampling = 0;
        Result = NVSDK_NGX_Parameter_GetI(Parameters, NVSDK_NGX_Parameter_SuperSampling_Available, &bSuperSampling);
        if (NVSDK_NGX_FAILED(Result) || bSuperSampling == 0)
        {
            int32 InitResult = 0;
            NVSDK_NGX_Parameter_GetI(Parameters, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &InitResult);
            LOG_WARN("[DLSS] DLSS Super Resolution is unavailable on this GPU or driver ({:#x}).", (uint32)InitResult);
            return false;
        }

        bAvailable = true;
        LOG_INFO("[DLSS] NGX started and DLSS Super Resolution is available.");
        return true;
    }

    bool FDLSSUpscaler::IsSupported() const
    {
        FScopeLock Lock(Mutex);
        return EnsureInitialized();
    }

    FDLSSUpscaler::FModeSizes FDLSSUpscaler::GetModeSizes(const FUIntVector2& Display, int32 Quality) const
    {
        for (const FModeSizes& Cached : CachedModes)
        {
            if (Cached.Display == Display && Cached.Quality == Quality)
            {
                return Cached;
            }
        }

        FModeSizes Sizes;
        Sizes.Display = Display;
        Sizes.Quality = Quality;
        float Sharpness = 0.0f;
        const NVSDK_NGX_Result Result = NGX_DLSS_GET_OPTIMAL_SETTINGS(Parameters, Display.x, Display.y, (NVSDK_NGX_PerfQuality_Value)Quality,
            &Sizes.Optimal.x, &Sizes.Optimal.y, &Sizes.Max.x, &Sizes.Max.y, &Sizes.Min.x, &Sizes.Min.y, &Sharpness);
        if (NVSDK_NGX_FAILED(Result))
        {
            Sizes.Optimal = FUIntVector2(0);
        }
        if (Sizes.Min.x == 0 || Sizes.Max.x < Sizes.Min.x)
        {
            Sizes.Min = Sizes.Max = Sizes.Optimal;
        }

        CachedModes[NextCachedMode] = Sizes;
        NextCachedMode = (NextCachedMode + 1) % MaxCachedModes;
        return Sizes;
    }

    FRenderScaleRange FDLSSUpscaler::GetRenderScales(const FUIntVector2& DisplaySize, ERenderResolution Resolution, float RequestedScale, bool bDynamicResolution) const
    {
        FScopeLock Lock(Mutex);
        if (!EnsureInitialized() || DisplaySize.x == 0 || DisplaySize.y == 0)
        {
            return { .Largest = RequestedScale };
        }

        const FModeSizes Sizes = GetModeSizes(DisplaySize, (int32)QualityFor(Resolution, RequestedScale, bDynamicResolution));
        if (Sizes.Optimal.x == 0)
        {
            return { .Largest = RequestedScale };
        }

        // A named resolution takes the size NGX tuned its mode for. A custom one keeps its own, and dynamic resolution starts from the native one.
        const float Width    = (float)DisplaySize.x;
        const float Smallest = (float)Sizes.Min.x / Width;
        const bool  bNamed   = Resolution != ERenderResolution::Custom && !(bDynamicResolution && Resolution == ERenderResolution::Native);
        const float Largest  = bNamed ? (float)Sizes.Optimal.x / Width : Math::Clamp(RequestedScale, Smallest, (float)Sizes.Max.x / Width);
        return { .Largest = Largest, .Smallest = Smallest };
    }

    void FDLSSUpscaler::Evaluate(RHI::FCmdListH CL, const FUpscaleInputs& Inputs)
    {
        FScopeLock Lock(Mutex);
        if (!EnsureInitialized())
        {
            return;
        }

        VkCommandBuffer CommandBuffer = static_cast<VkCommandBuffer>(RHI::Native::GetNativeCommandBuffer(CL));
        if (CommandBuffer == VK_NULL_HANDLE)
        {
            return;
        }

        const float Scale   = (float)Inputs.MaxRenderSize.x / (float)Math::Max(Inputs.DisplaySize.x, 1u);
        const int32 Quality = (int32)QualityFor(Inputs.Resolution, Scale, Inputs.bDynamicResolution);

        FFeature& Feature = Features.FindOrAdd(Inputs.ViewKey);
        if (Feature.Display != Inputs.DisplaySize || Feature.Quality != Quality)
        {
            ReleaseFeature(Feature);
            // Recorded before creating so a failed configuration is not retried until its inputs change.
            Feature.Display = Inputs.DisplaySize;
            Feature.Quality = Quality;

            const FModeSizes   Sizes  = GetModeSizes(Inputs.DisplaySize, Quality);
            const FUIntVector2 Render = Sizes.Optimal.x != 0 ? Sizes.Optimal : Inputs.RenderSize;

            NVSDK_NGX_DLSS_Create_Params Create = {};
            Create.Feature.InWidth            = Render.x;
            Create.Feature.InHeight           = Render.y;
            Create.Feature.InTargetWidth      = Inputs.DisplaySize.x;
            Create.Feature.InTargetHeight     = Inputs.DisplaySize.y;
            Create.Feature.InPerfQualityValue = (NVSDK_NGX_PerfQuality_Value)Quality;
            // Motion vectors carry no jitter, depth is reverse-Z, and the color is pre-exposure linear HDR.
            Create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes
                                        | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;

            const NVSDK_NGX_Result Result = NGX_VULKAN_CREATE_DLSS_EXT(CommandBuffer, 1, 1, &Feature.Handle, Parameters, &Create);
            if (NVSDK_NGX_FAILED(Result) || Feature.Handle == nullptr)
            {
                LOG_WARN("[DLSS] Creating the {}x{} to {}x{} feature failed ({:#x}).",
                    Render.x, Render.y, Inputs.DisplaySize.x, Inputs.DisplaySize.y, (uint32)Result);
                Feature.Handle = nullptr;
                return;
            }

            LOG_INFO("[DLSS] Feature created for {}x{} to {}x{}, quality mode {}, which takes {}x{} to {}x{}.",
                Render.x, Render.y, Inputs.DisplaySize.x, Inputs.DisplaySize.y, Quality, Sizes.Min.x, Sizes.Min.y, Sizes.Max.x, Sizes.Max.y);
        }
        else if (Feature.Handle == nullptr)
        {
            return;
        }

        NVSDK_NGX_Resource_VK Color  = MakeResource(Inputs.Color,    false, false);
        NVSDK_NGX_Resource_VK Output = MakeResource(Inputs.Output,   false, true);
        NVSDK_NGX_Resource_VK Depth  = MakeResource(Inputs.Depth,    true,  false);
        NVSDK_NGX_Resource_VK Motion = MakeResource(Inputs.Velocity, false, false);

        NVSDK_NGX_VK_DLSS_Eval_Params Eval = {};
        Eval.Feature.pInColor               = &Color;
        Eval.Feature.pInOutput              = &Output;
        Eval.pInDepth                       = &Depth;
        Eval.pInMotionVectors               = &Motion;
        Eval.InJitterOffsetX                = Inputs.JitterPixels.x;
        Eval.InJitterOffsetY                = Inputs.JitterPixels.y;
        Eval.InRenderSubrectDimensions      = { Inputs.RenderSize.x, Inputs.RenderSize.y };
        Eval.InReset                        = Inputs.bReset ? 1 : 0;
        // The velocity image is in UV units, which the render size turns into the pixels DLSS reads.
        Eval.InMVScaleX                     = (float)Inputs.RenderSize.x;
        Eval.InMVScaleY                     = (float)Inputs.RenderSize.y;
        Eval.InPreExposure                  = 1.0f;
        Eval.InExposureScale                = 1.0f;
        Eval.InFrameTimeDeltaInMsec         = Inputs.DeltaSeconds * 1000.0f;

        const NVSDK_NGX_Result Result = NGX_VULKAN_EVALUATE_DLSS_EXT(CommandBuffer, Feature.Handle, Parameters, &Eval);
        if (NVSDK_NGX_FAILED(Result))
        {
            LOG_WARN("[DLSS] Evaluate failed ({:#x}).", (uint32)Result);
        }
    }

    void FDLSSUpscaler::ReleaseFeature(FFeature& Feature)
    {
        if (Feature.Handle == nullptr)
        {
            return;
        }

        // A frame in flight may still be running the old feature.
        RHI::WaitDeviceIdle();
        NVSDK_NGX_VULKAN_ReleaseFeature(Feature.Handle);
        Feature = FFeature();
    }

    void FDLSSUpscaler::ReleaseViewResources(const void* ViewKey)
    {
        FScopeLock Lock(Mutex);
        if (FFeature* Feature = Features.Find(ViewKey))
        {
            ReleaseFeature(*Feature);
            Features.Remove(ViewKey);
        }
    }

    void FDLSSUpscaler::Shutdown()
    {
        FScopeLock Lock(Mutex);
        if (InitializedDevice == nullptr)
        {
            return;
        }

        for (auto& Pair : Features)
        {
            ReleaseFeature(Pair.Value);
        }
        Features.Reset();
        if (Parameters != nullptr)
        {
            NVSDK_NGX_VULKAN_DestroyParameters(Parameters);
            Parameters = nullptr;
        }
        NVSDK_NGX_VULKAN_Shutdown1(static_cast<VkDevice>(InitializedDevice));
        InitializedDevice = nullptr;
        bAvailable = false;
    }
}
