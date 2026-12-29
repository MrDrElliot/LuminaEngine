#pragma once

#include "Core/Module/ModuleInterface.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    class FDLSSUpscaler;

    // Loads before the Vulkan device exists so the extensions NGX needs are enabled on it, then offers DLSS as an upscaler.
    class DLSSRUNTIME_API FDLSSRuntimeModule : public IModuleInterface
    {
    public:

        void StartupModule() override;

        // NGX has to go before the device does.
        void OnEngineShutdown() override;

    private:

        TUniquePtr<FDLSSUpscaler> Upscaler;
    };
}
