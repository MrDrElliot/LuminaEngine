#include "SplashScreenModule.h"

#include "Core/Application/Application.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Engine/Engine.h"
#include "Core/Module/ModuleManager.h"
#include "Core/Windows/Window.h"
#include "Paths/Paths.h"
#include "SplashWindow.h"

using namespace Lumina;

IMPLEMENT_MODULE(FSplashScreenModule, "SplashScreenEditor");

FSplashScreenModule::FSplashScreenModule() = default;
FSplashScreenModule::~FSplashScreenModule() = default;

void FSplashScreenModule::StartupModule()
{
    // With no application there is no main window to hand over to, so nothing would ever close the splash.
    if (Global::GIsHeadless || Global::GApp == nullptr || Global::GCommandLine->Has("nosplash"))
    {
        return;
    }

    Windowing::FWindowIcon Logo;
    Windowing::LoadWindowIcon(Paths::GetEngineResourceDirectory() + "/Textures/Lumina.png", Logo);
    Window = MakeUnique<FSplashWindow>("Lumina Engine", Move(Logo.Pixels), Logo.Width, Logo.Height);

    StageHandle = Global::GEngine->OnStartupStage.AddLambda([this](FStringView Stage) { Window->SetStatus(Stage); });
    ShownHandle = Global::GApp->OnMainWindowShown.AddMember(this, &FSplashScreenModule::Close);
}

void FSplashScreenModule::ShutdownModule()
{
    Close();
}

void FSplashScreenModule::Close()
{
    if (Window == nullptr)
    {
        return;
    }
    Global::GEngine->OnStartupStage.Remove(StageHandle);
    Global::GApp->OnMainWindowShown.Remove(ShownHandle);
    Window.reset();
}
