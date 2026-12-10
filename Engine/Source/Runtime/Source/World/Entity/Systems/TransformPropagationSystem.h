#pragma once

#include "EntitySystem.h"
#include "SystemContext.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/TransformComponent.h"
#include "TransformPropagationSystem.generated.h"

namespace Lumina
{
    // Bevy's TransformPropagate set. The scheduler puts every writer of a local transform before it, and a reader that needs this stage's world poses declares RunsAfter on it.
    REFLECT()
    class RUNTIME_API CTransformPropagationSystem : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;
        void OnUpdate(const SSystemContext& Context) override;

    private:

        ECS::TQuery<ECS::Read<STransformComponent>, ECS::Write<SGlobalTransformComponent>, ECS::Allow<SInheritedDisabledTag>> Transforms;
    };
}
