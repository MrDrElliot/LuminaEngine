#pragma once

#include "Core/Object/ObjectMacros.h"
#include "VisibilityComponent.generated.h"

namespace Lumina
{
    namespace ECS
    {
        class FRegistry;
    }

    REFLECT()
    enum class EVisibility : uint8
    {
        Inherited,
        Hidden,
        Visible,
    };

    // Bevy's Visibility. Hidden hides this entity and every descendant that inherits, Visible shows it whatever its parent does.
    REFLECT(Component, Replicated)
    struct RUNTIME_API SVisibilityComponent
    {
        GENERATED_BODY()

        static constexpr bool AlwaysTrackChanges = true;

        PROPERTY(Editable)
        EVisibility Visibility = EVisibility::Inherited;
    };

    // Bevy's InheritedVisibility as a tag on every entity its own or an ancestor's SVisibilityComponent or FHiddenInEditorTag hides, so renderers and queries skip it.
    REFLECT(Component, HideInComponentList, HideInDetails)
    struct RUNTIME_API SInheritedHiddenTag
    {
        GENERATED_BODY()

        static constexpr bool AlwaysTrackChanges = true;
        static constexpr bool Derived = true;
    };

    namespace ECS::Utils
    {
        // Bevy's visibility propagation. Recomputes the hidden tags once a visibility setting or the hierarchy changed, and stamps only the entities whose state moved.
        RUNTIME_API void PropagateVisibility(FRegistry& Registry);
    }
}
