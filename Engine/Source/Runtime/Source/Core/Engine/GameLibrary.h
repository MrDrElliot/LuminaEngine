#pragma once

#include "Containers/Name.h"
#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"
#include "GameLibrary.generated.h"

namespace Lumina
{
    // Process level session operations, where a level change lives on CWorld since editor PIE runs one world per player.
    namespace Game
    {
        /** Ends the play session in the editor and exits the process in a packaged game, both deferred. */
        FUNCTION()
        RUNTIME_API void QuitGame();

        // True for a dedicated server or load-test process, which never opens a window or an audio device.
        FUNCTION()
        RUNTIME_API bool IsHeadless();

        // Named without its dashes and in any case, so -SkipTitle on the command line answers to "skiptitle".
        FUNCTION()
        RUNTIME_API bool HasCommandLineSwitch(const FString& Name);

        // What followed the switch, as in -map=Docks or -map Docks, and empty when the switch is absent or bare.
        FUNCTION()
        RUNTIME_API FString GetCommandLineValue(const FString& Name);
    }
}
