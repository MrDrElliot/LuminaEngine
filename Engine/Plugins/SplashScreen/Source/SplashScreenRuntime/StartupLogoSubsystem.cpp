#include "StartupLogoSubsystem.h"

#include "Core/Application/Application.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Engine/Engine.h"
#include "Core/Math/Math.h"
#include "Input/InputQuery.h"
#include "UI/UILibrary.h"
#include "World/Subsystems/UISubsystem.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        constexpr const char* kLogoDocument = "/SplashScreen/Content/StartupLogo.rml";
        // Seconds of black, of the logo coming up, of it staying, and of the screen clearing.
        constexpr float kDark = 0.35f;
        constexpr float kRise = 0.8f;
        constexpr float kStay = 1.7f;
        constexpr float kClear = 0.7f;
        constexpr float kLeaves = kDark + kRise + kStay;
        // A long frame while the first world loads must not eat the logo.
        constexpr float kLongestStep = 1.0f / 20.0f;

        void SetOpacity(SUIDocument Document, const char* Id, float Opacity)
        {
            UI::SetProperty(UI::GetElementById(Document, Id), "opacity", Format("{:.3f}", Opacity));
        }
    }

    bool CStartupLogoSubsystem::ShouldCreate()
    {
#if WITH_EDITOR
        return false;
#else
        return !bShown && !Global::GIsHeadless && Global::GApp != nullptr && !Global::GCommandLine->Has("nosplash");
#endif
    }

    // Waits for the first update, since the first world is ready before the UI library is.
    void CStartupLogoSubsystem::Open()
    {
        CStartupLogoSubsystem* Shared = GetMutableDefault<CStartupLogoSubsystem>();
        CUISubsystem* Screen = GetWorld()->GetSubsystem<CUISubsystem>();
        if (Shared->bShown || !GetWorld()->IsGameWorld() || Screen == nullptr)
        {
            return;
        }
        Shared->bShown = true;
        Document = Screen->LoadDocument(kLogoDocument);
        if (Document.Handle != 0)
        {
            UI::ShowDocument(Document, false, false);
        }
    }

    void CStartupLogoSubsystem::OnUpdate(float DeltaTime)
    {
        if (!bOpened)
        {
            bOpened = true;
            Open();
        }
        if (Document.Handle == 0)
        {
            return;
        }
        Elapsed += Math::Min(DeltaTime, kLongestStep);
        if (Elapsed < kLeaves && WantsSkip())
        {
            Elapsed = kLeaves;
        }
        if (Elapsed >= kLeaves + kClear)
        {
            Close();
            return;
        }
        const float Cover = 1.0f - Math::SmoothStep(kLeaves, kLeaves + kClear, Elapsed);
        SetOpacity(Document, "logo", Cover * Math::SmoothStep(kDark, kDark + kRise, Elapsed));
        SetOpacity(Document, "screen", Cover);
    }

    bool CStartupLogoSubsystem::WantsSkip() const
    {
        const CWorld* World = GetWorld();
        return Input::IsKeyPressed(World, EKey::Escape) || Input::IsKeyPressed(World, EKey::Space) || Input::IsKeyPressed(World, EKey::Enter)
            || Input::IsMouseButtonPressed(World, EMouseKey::Button0);
    }

    void CStartupLogoSubsystem::Close()
    {
        if (CUISubsystem* Screen = GetWorld()->GetSubsystem<CUISubsystem>(); Screen != nullptr && Document.Handle != 0)
        {
            Screen->UnloadDocument(Document);
        }
        Document = SUIDocument();
    }

    void CStartupLogoSubsystem::OnTeardown()
    {
        Close();
    }
}
