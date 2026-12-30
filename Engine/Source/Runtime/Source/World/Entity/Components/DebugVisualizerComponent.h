#pragma once

#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "World/DebugDrawTypes.h"
#include "DebugVisualizerComponent.generated.h"

namespace Lumina
{
    // Draws the chosen parts of this entity every frame, in play and in the editor, for watching it without writing debug code.
    REFLECT(Component, Replicated, Category = "Debug")
    struct RUNTIME_API SDebugVisualizerComponent
    {
        GENERATED_BODY()

        PROPERTY(Editable, Category = "Debug")
        EDebugEntityParts Parts = EDebugEntityParts::Axes | EDebugEntityParts::Name | EDebugEntityParts::Velocity;

        PROPERTY(Editable, Color, Category = "Debug")
        FVector4 Color = FVector4(1.0f, 1.0f, 1.0f, 1.0f);

        // How long a stretch of movement the trail keeps.
        PROPERTY(Editable, Category = "Debug", ClampMin = 0.1f, ClampMax = 60.0f, Units = "s")
        float TrailSeconds = 3.0f;

        // Off hides it in edit worlds so it only shows while playing.
        PROPERTY(Editable, Category = "Debug")
        bool bShowInEditor = true;

        // Oldest first, a sample every kTrailInterval seconds.
        TVector<FVector3> Trail;
        FVector3          LastPosition = FVector3(0.0f);
        FVector3          Velocity     = FVector3(0.0f);
        float             TrailClock   = 0.0f;
        bool              bHasLastPosition = false;

        static constexpr float kTrailInterval = 0.05f;
    };
}
