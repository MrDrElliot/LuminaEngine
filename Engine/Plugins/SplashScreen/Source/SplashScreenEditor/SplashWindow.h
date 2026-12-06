#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/LuminaMacros.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    // A native window on a thread of its own, so it keeps painting while the main thread is busy starting the engine.
    class FSplashWindow
    {
    public:

        // LogoRGBA is straight RGBA8, and may be empty for a splash with no logo.
        FSplashWindow(FStringView Title, TVector<uint8>&& LogoRGBA, int32 LogoWidth, int32 LogoHeight);
        ~FSplashWindow();
        LE_NO_COPYMOVE(FSplashWindow);

        // The line under the title. Safe from any thread.
        void SetStatus(FStringView Status);

    private:

        struct FImpl;
        TUniquePtr<FImpl> Impl;
    };
}
