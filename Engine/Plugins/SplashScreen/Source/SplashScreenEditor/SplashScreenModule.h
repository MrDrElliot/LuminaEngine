#pragma once

#include "Core/Delegates/Delegate.h"
#include "Core/Module/ModuleInterface.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    class FSplashWindow;

    // Loads at the Earliest phase so the splash is up before the slow parts of startup.
    class FSplashScreenModule : public IModuleInterface
    {
    public:

        FSplashScreenModule();
        ~FSplashScreenModule() override;

        void StartupModule() override;
        void ShutdownModule() override;

    private:

        void Close();

        TUniquePtr<FSplashWindow> Window;
        FDelegateHandle           StageHandle;
        FDelegateHandle           ShownHandle;
    };
}
