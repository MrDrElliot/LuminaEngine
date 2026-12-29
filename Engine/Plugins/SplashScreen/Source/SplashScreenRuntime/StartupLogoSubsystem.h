#pragma once

#include "Core/Object/ObjectMacros.h"
#include "UI/UITypes.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "StartupLogoSubsystem.generated.h"

namespace Lumina
{
    // Shows the engine's logo over the first world a game opens, then fades to whatever that world is showing.
    REFLECT()
    class SPLASHSCREENRUNTIME_API CStartupLogoSubsystem : public CWorldSubsystem
    {
        GENERATED_BODY()

    public:

        bool ShouldCreate() override;
        void OnUpdate(float DeltaTime) override;
        bool UpdatesWhilePaused() const override { return true; }
        void OnTeardown() override;

    private:

        bool WantsSkip() const;
        void Open();
        void Close();

        SUIDocument Document;
        float Elapsed = 0.0f;
        bool bOpened = false;
        // Kept on the class's default object, so the logo shows once however many worlds follow.
        bool bShown = false;
    };
}
