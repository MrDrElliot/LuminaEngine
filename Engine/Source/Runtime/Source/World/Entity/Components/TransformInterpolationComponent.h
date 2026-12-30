#pragma once

#include "Core/Math/Transform.h"
#include "Core/Object/ObjectMacros.h"
#include "TransformInterpolationComponent.generated.h"

namespace Lumina
{
    // Bevy's TransformInterpolation. An entity a FixedUpdate system moves is eased between its last two fixed poses every frame, so it moves smoothly at any frame rate.
    REFLECT(Component, Replicated)
    struct RUNTIME_API STransformInterpolationComponent
    {
        GENERATED_BODY()

        FTransform Previous;
        FTransform Current;

        // The tick of the last eased write, so a later write by anything else reads as a teleport.
        uint32 EasedTick = 0;
        bool bPrimed = false;
    };
}
