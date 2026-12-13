#pragma once

#include "Core/Object/ObjectMacros.h"
#include "Platform/GenericPlatform.h"
#include "CoreDelegateLibrary.generated.h"

namespace Lumina
{
    /** Reaches the engine's process-wide events, so a script binds one like a component event. */
    namespace CoreDelegates
    {
        /** The address of the SCoreDelegates singleton, which the managed wrapper views its slots over. */
        FUNCTION()
        RUNTIME_API int64 GetCoreDelegates();
    }
}
