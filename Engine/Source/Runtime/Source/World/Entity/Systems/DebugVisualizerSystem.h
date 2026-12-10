#pragma once

#include "EntitySystem.h"
#include "SystemResources.h"
#include "Core/Object/ObjectMacros.h"
#include "DebugDrawSystem.h"
#include "World/Entity/Components/DebugVisualizerComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "DebugVisualizerSystem.generated.h"

namespace Lumina
{
    // Draws every SDebugVisualizerComponent, measuring velocity from movement so it works for anything that moves.
    REFLECT()
    class RUNTIME_API CDebugVisualizerSystem : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;

        void OnUpdate(const SSystemContext& Context) override;

    private:

        ECS::TQuery<ECS::Write<SDebugVisualizerComponent>,
            ECS::Read<SGlobalTransformComponent>,
            ECS::Optional<ECS::Read<SNameComponent>>,
            ECS::Optional<ECS::Read<SStaticMeshComponent>>,
            ECS::Optional<ECS::Read<SSkeletalMeshComponent>>> Visualizers;

        // A lookup only, for the children a hierarchy view links to.
        ECS::TQuery<ECS::Read<SGlobalTransformComponent>, ECS::Allow<SInheritedDisabledTag>> Transforms;

        TRes<FDebugDrawState> DrawState;
    };
}
