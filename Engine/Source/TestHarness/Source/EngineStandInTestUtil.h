#pragma once

#include "Core/Engine/Engine.h"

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

    private:

        FEngine* Previous;
    };
}
