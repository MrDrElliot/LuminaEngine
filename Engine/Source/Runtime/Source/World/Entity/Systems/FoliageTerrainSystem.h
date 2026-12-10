#pragma once

#include "World/Entity/Components/EntityTags.h"

#include "EntitySystem.h"
#include "Core/Object/ObjectMacros.h"
#include "World/Entity/Components/FoliageComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "FoliageTerrainSystem.generated.h"

namespace Lumina
{

    // Re-projects follow-terrain foliage over a terrain's edited region, in the editor and at runtime, so sculpting moves foliage live.
    REFLECT()
    class RUNTIME_API CFoliageTerrainSystem : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;

        void OnUpdate(const SSystemContext& Context) override;

    private:

        ECS::TQuery<ECS::Read<STerrainComponent>, ECS::Read<SGlobalTransformComponent>, ECS::Allow<SInheritedDisabledTag>> Terrains;
        ECS::TQuery<ECS::Write<STerrainComponent>, ECS::Allow<SInheritedDisabledTag>> TerrainResets;
        ECS::TQuery<ECS::Write<SFoliageComponent>, ECS::Allow<SInheritedDisabledTag>> FoliageSets;
    };
}
