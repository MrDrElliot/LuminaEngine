#pragma once

#include "Components/InteractionComponents.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/ExclusiveSystem.h"
#include "InteractionFocusSystem.generated.h"

namespace Lumina
{
    // Finds what each local player could use once movement has settled, and uses it when the player asks.
    REFLECT()
    class CInteractionFocusSystem : public CExclusiveSystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;

        void OnExclusiveUpdate(const SExclusiveContext& Context) override;

    private:

        void UpdateFocus(CWorld& World, ECS::FEntity Viewer);
        ECS::FEntity FindTarget(CWorld& World, ECS::FEntity Viewer, const SInteractionFocusComponent& Focus) const;

        // The target Hit belongs to, itself or the nearest parent that is one.
        ECS::FEntity TargetOwning(CWorld& World, ECS::FEntity Hit) const;

        ECS::TQuery<ECS::Write<SInteractionFocusComponent>, ECS::With<STransformComponent>> Players;
        ECS::TQuery<ECS::Read<SInteractionTargetComponent>, ECS::Read<SGlobalTransformComponent>> Targets;
        ECS::TEventWriter<SInteractionEvent> Interactions;
    };
}
