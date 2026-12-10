#pragma once
#include "EntitySystem.h"
#include "World/Entity/Components/CameraFollowComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/SpringArmComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "CameraRigSystem.generated.h"

namespace Lumina
{

    // Places rig cameras (follow, spring arm) on settled transforms before CCameraSystem; with both, the spring arm wins.
    REFLECT()
    class RUNTIME_API CCameraRigSystem : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;

        void OnUpdate(const SSystemContext& Context) override;

    private:

        ECS::TQuery<ECS::Write<SCameraFollowComponent>, ECS::Write<STransformComponent>, ECS::Without<SSpringArmComponent>> Followers;
        ECS::TQuery<ECS::Write<SSpringArmComponent>, ECS::Write<STransformComponent>> SpringArms;
        ECS::TQuery<ECS::Read<STransformComponent>, ECS::Read<SGlobalTransformComponent>, ECS::Allow<SInheritedDisabledTag>> Targets;
    };
}
