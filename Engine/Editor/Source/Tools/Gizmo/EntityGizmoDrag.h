#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/Transform.h"
#include "World/ECS/Registry.h"

namespace Lumina
{
    struct FGizmoDelta;

    // The entities one gizmo drag moves, posed each frame from where they started.
    class EDITOR_API FEntityGizmoDrag
    {
    public:

        // An entity below another selected one is left out, since it is already carried along.
        void Begin(ECS::FRegistry& Registry, TSpan<const ECS::FEntity> Selected);

        // Writes only what the operation changes, and an identity delta puts back exactly what the drag started from.
        void Apply(ECS::FRegistry& Registry, const FGizmoDelta& Delta);

        void Reset() { *this = FEntityGizmoDrag(); }

        NODISCARD bool IsOpen() const { return bOpen; }

        // False while everything stands exactly where it started, so there is no edit to keep.
        NODISCARD bool HasMoved() const { return bMoved; }

    private:

        TVector<ECS::FEntity> Entities;

        // Index aligned with Entities. A dragged entity's parent holds still, so its world transform is read once.
        TVector<FTransform>   StartLocals;
        TVector<FTransform>   StartWorlds;
        TVector<FTransform>   ParentWorlds;

        bool bOpen = false;
        bool bMoved = false;
    };
}
