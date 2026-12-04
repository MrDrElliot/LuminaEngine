#include "RuntimePCH.h"
#include "SplashScreen.h"
#include "Window.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Engine/Engine.h"
#include "Paths/Paths.h"

namespace Lumina::Splash
{
    namespace
    {
        bool bOpen = false;
    }

    void Show()
    {
        if (bOpen || Global::GIsHeadless)
        {
            return;
        }

        // A packaged game reads its art from the pak, which mounts during engine init.
        if (Paths::IsPackagedGame() || (Global::GCommandLine != nullptr && Global::GCommandLine->Has("nosplash")))
        {
            return;
        }

        Windowing::FWindowIcon Logo;
        Windowing::LoadWindowIcon(Paths::GetEngineResourceDirectory() + "/Textures/Lumina.png", Logo);

        Platform::Open(Logo.Pixels.IsEmpty() ? nullptr : Logo.Pixels.GetData(), Logo.Width, Logo.Height);
        bOpen = true;
    }

    void SetStatus(FStringView Status)
    {
        if (bOpen)
        {
            Platform::SetStatus(Status);
        }
    }

    void Hide()
    {
        if (bOpen)
        {
            Platform::Close();
            bOpen = false;
        }
    }
}
