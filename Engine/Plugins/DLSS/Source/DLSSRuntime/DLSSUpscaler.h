#pragma once

#include "Containers/StaticArray.h"
#include "Core/Threading/Thread.h"
#include "Config/EngineSettings.h"
#include "World/Scene/RenderScene/SceneUpscaler.h"

struct NVSDK_NGX_Parameter;
struct NVSDK_NGX_Handle;

namespace Lumina
{
    // DLSS Super Resolution through NGX on Vulkan, with each engine upscaler mode on its DLSS counterpart.
    class FDLSSUpscaler final : public IUpscaler
    {
    public:

        ~FDLSSUpscaler() override;

        EAntiAliasingMethod GetMethod() const override { return EAntiAliasingMethod::DLSS; }
        bool  IsSupported() const override;
        FRenderScaleRange GetRenderScales(const FUIntVector2& DisplaySize, ERenderResolution Resolution, float RequestedScale, bool bDynamicResolution) const override;
        void  Evaluate(RHI::FCmdListH CL, const FUpscaleInputs& Inputs) override;
        void  ReleaseViewResources(const void* ViewKey) override;

        // Waits for the GPU and releases every feature and NGX, which must happen while the device still exists.
        void Shutdown();

    private:

        struct FFeature
        {
            NVSDK_NGX_Handle* Handle  = nullptr;
            FUIntVector2      Display = FUIntVector2(0);
            int32             Quality = -1;
        };

        // NGX can only start once the renderer has a device, so the first caller after that starts it.
        bool EnsureInitialized() const;

        static void ReleaseFeature(FFeature& Feature);

        // The sizes one DLSS mode renders at for a display. A feature is created for Optimal and takes anything from Min to Max.
        struct FModeSizes
        {
            FUIntVector2 Display = FUIntVector2(0);
            int32        Quality = -1;
            FUIntVector2 Optimal = FUIntVector2(0);
            FUIntVector2 Min     = FUIntVector2(0);
            FUIntVector2 Max     = FUIntVector2(0);
        };

        // Optimal stays zero when NGX has no answer.
        FModeSizes GetModeSizes(const FUIntVector2& Display, int32 Quality) const;

        // Several views can call with their own display size at once, so one cache slot would thrash between them.
        static constexpr int32 MaxCachedModes = 8;

        mutable FMutex               Mutex;
        mutable bool                 bInitAttempted = false;
        mutable bool                 bAvailable     = false;
        mutable void*                InitializedDevice = nullptr;
        mutable NVSDK_NGX_Parameter* Parameters     = nullptr;
        mutable TArray<FModeSizes, MaxCachedModes> CachedModes;
        mutable int32                NextCachedMode = 0;

        THashMap<const void*, FFeature> Features;
    };
}
