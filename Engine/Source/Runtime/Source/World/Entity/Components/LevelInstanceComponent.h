#pragma once

#include "Core/Object/ObjectMacros.h"
#include "Core/Object/SoftObjectPtr.h"
#include "World/ECS/ComponentType.h"
#include "World/ECS/Entity.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "LevelInstanceComponent.generated.h"

namespace Lumina
{
    class CWorld;

    // Places another world's entities in this one, under this entity and moving with it, loaded and unloaded through CLevelStreamingSubsystem.
    REFLECT(Component, Replicated, Category = "World")
    struct RUNTIME_API SLevelInstanceComponent
    {
        GENERATED_BODY()

        using Requires = ECS::TRequires<STransformComponent, SSelectionRoot>;

        PROPERTY(Editable, Required, Category = "Level")
        TSoftObjectPtr<CWorld> Level;

        // Streams the level in as soon as the instance exists, otherwise it waits for LoadLevel.
        PROPERTY(Editable, Category = "Level")
        bool bLoadOnStart = true;
    };

    // On every entity a level instance brought in, which the instance owns and destroys on unload.
    REFLECT(Component, HideInComponentList, HideInDetails)
    struct RUNTIME_API SStreamedEntityComponent
    {
        GENERATED_BODY()

        // The level instance entity this one belongs to.
        PROPERTY()
        ECS::FEntity Instance;

        // Its place in the level, the same on every peer and every load, which keys its net id.
        PROPERTY()
        uint32 LevelIndex = 0;
    };
}
