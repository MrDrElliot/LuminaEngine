#pragma once

#include "AI/Navigation/NavTypes.h"
#include "Core/Object/ObjectMacros.h"
#include "NavigationLibrary.generated.h"

// Navigation helpers that need no world, while the queries themselves live on CWorld.
namespace Lumina::Navigation
{
    // Reason text for a path result, ready to drop into a log line.
    FUNCTION()
    RUNTIME_API FString DescribePathResult(ENavPathResult Result);
}
