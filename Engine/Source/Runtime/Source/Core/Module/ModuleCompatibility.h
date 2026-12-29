#pragma once

#include "Containers/String.h"

namespace Lumina
{
    // Both read the manifest that the build tool writes beside its binaries, and give a problem worded to follow the binary's name, or nothing.

    // A module without a record was not built by the build tool against this engine, so it counts as stale.
    RUNTIME_API FString FindStaleModule(FStringView LibraryPath);

    // The running program, which shares engine types with a Runtime that any other target may have rebuilt since.
    FString FindStaleProgram();
}
