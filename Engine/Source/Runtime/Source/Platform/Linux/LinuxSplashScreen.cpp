#include "RuntimePCH.h"
#ifdef LE_PLATFORM_LINUX

#include "Core/Windows/SplashScreen.h"

namespace Lumina::Splash::Platform
{
    // No native splash on Linux yet, so startup there shows nothing until the main window appears.
    void Open(const uint8*, int32, int32) {}
    void SetStatus(FStringView) {}
    void Close() {}
}

#endif
