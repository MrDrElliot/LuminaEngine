#pragma once

#include "Core/Engine/Engine.h"
#include "UI/UIManager.h"

namespace Lumina::TestUtil
{
    // The running engine for as long as it lives, for code that reaches one through Global::GEngine.
    class FEngineStandIn : public FEngine
    {
    public:

        FEngineStandIn()
            : Previous(Global::GEngine)
        {
            Global::GEngine = this;
        }

        ~FEngineStandIn() override { Global::GEngine = Previous; }

        // Pages behave as they do in a game and are never drawn.
        void StartUserInterface() { UserInterface = MakeUnique<FUIManager>(false); }
        void StopUserInterface() { UserInterface.Reset(); }

    private:

        FEngine* Previous;
    };
}
