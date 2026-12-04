#pragma once

#include "Platform/GenericPlatform.h"
#include "Platform/Platform.h"
#include "Containers/String.h"

namespace Lumina::Splash
{
    // Opens the startup splash on its own thread, so it keeps painting while the main thread is busy in engine init.
    // Does nothing when headless, in a packaged game whose pak is not mounted yet, with -nosplash, or on a platform without one.
    RUNTIME_API void Show();

    // Replaces the status line under the logo. Safe from any thread and a no-op when no splash is open.
    RUNTIME_API void SetStatus(FStringView Status);

    // Closes the splash and joins its thread. Safe to call more than once.
    RUNTIME_API void Hide();

    // The platform half, which Show calls with the decoded logo as RGBA8.
    namespace Platform
    {
        void Open(const uint8* LogoRGBA, int32 LogoWidth, int32 LogoHeight);
        void SetStatus(FStringView Status);
        void Close();
    }
}
