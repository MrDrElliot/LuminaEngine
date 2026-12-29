#include "Core/Module/ModuleInterface.h"
#include "Core/Module/ModuleManager.h"

using namespace Lumina;

namespace
{
    class FSplashScreenRuntimeModule : public IModuleInterface
    {
    };
}

IMPLEMENT_MODULE(FSplashScreenRuntimeModule, "SplashScreenRuntime");
