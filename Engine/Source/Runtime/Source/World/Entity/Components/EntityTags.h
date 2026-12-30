#pragma once

#include "Core/Object/ObjectMacros.h"
#include "EntityTags.generated.h"

namespace Lumina
{
    // Exported so the editor can reach StaticStruct when recording it as a prefab override.
    REFLECT(Component, Replicated, HideInComponentList)
    struct RUNTIME_API SDisabledTag
    {
        GENERATED_BODY()

        // Readers pick up disabling and enabling from its added ticks and removal log.
        static constexpr bool AlwaysTrackChanges = true;
    };

    // On every entity that holds SDisabledTag or has an ancestor that does, kept by the registry. System queries skip its holders, so name this one to reach them.
    REFLECT(Component, HideInComponentList, HideInDetails)
    struct RUNTIME_API SInheritedDisabledTag
    {
        GENERATED_BODY()

        static constexpr bool AlwaysTrackChanges = true;
        static constexpr bool Derived = true;
    };

    // Present suppresses this entity's scripts while the entity itself stays active.
    REFLECT(Component, Replicated, HideInComponentList)
    struct RUNTIME_API SScriptDisabledTag
    {
        GENERATED_BODY()
    };

    // Another peer is authoritative over this entity and this one only mirrors it, so local systems make no gameplay decisions for it.
    REFLECT(Component, HideInComponentList)
    struct RUNTIME_API SNetProxyTag
    {
        GENERATED_BODY()
    };

    // Keeps this entity and what hangs under it to the peer that made them, even under a networked parent, such as a muzzle flash or first person arms.
    REFLECT(Component, Category = "Networking")
    struct RUNTIME_API SNetLocalTag
    {
        GENERATED_BODY()
    };

    // A proxy whose transform that peer also streams, so local movement leaves it alone.
    REFLECT(Component, HideInComponentList)
    struct RUNTIME_API SNetDrivenTransformTag
    {
        GENERATED_BODY()
    };

}
