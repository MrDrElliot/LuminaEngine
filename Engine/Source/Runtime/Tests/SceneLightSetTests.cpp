#include <gtest/gtest.h>

#include "World/ECS/Registry.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Scene/RenderScene/SceneLightSet.h"

using namespace Lumina;

namespace SceneLightSetTestsInternal
{
    struct FLightFixture
    {
        ECS::FRegistry Registry;
        FSceneLightSet Lights;

        FLightFixture()
        {
            ECS::FComponentTypeRegistry::Get().RegisterDisablingComponent(ECS::GetComponentTypeID<SInheritedDisabledTag>(), ECS::GetComponentTypeID<SDisabledTag>());
            Lights.Attach(Registry);
        }

        ECS::FEntity SpawnPointLight()
        {
            const ECS::FEntity Entity = Registry.Create();
            Registry.Emplace<STransformComponent>(Entity);
            Registry.Emplace<SPointLightComponent>(Entity);
            return Entity;
        }

        // What a frame does around the sync, with the frame end that ages the removal logs.
        uint32 Frame()
        {
            Lights.Sync();
            Registry.RotateRemovals();
            return Lights.GetNumLights();
        }
    };
}

using namespace SceneLightSetTestsInternal;

TEST(SceneLightSet, LightsFollowTheirEntitiesThroughDisableEnableAndDestroy)
{
    FLightFixture Fixture;
    const ECS::FEntity Light = Fixture.SpawnPointLight();
    EXPECT_EQ(Fixture.Frame(), 1u);

    Fixture.Registry.Emplace<SDisabledTag>(Light);
    EXPECT_EQ(Fixture.Frame(), 0u) << "a disabled light leaves the set";

    Fixture.Registry.Remove<SDisabledTag>(Light);
    EXPECT_EQ(Fixture.Frame(), 1u) << "and returns when enabled";

    Fixture.Registry.Destroy(Light);
    EXPECT_EQ(Fixture.Frame(), 0u) << "a destroyed light is read from the removal log";
}

TEST(SceneLightSet, ASyncThatSkippedFramesStillDropsRemovedLights)
{
    FLightFixture Fixture;
    const ECS::FEntity Light = Fixture.SpawnPointLight();
    EXPECT_EQ(Fixture.Frame(), 1u);

    Fixture.Registry.Remove<SPointLightComponent>(Light);
    Fixture.Registry.RotateRemovals();
    Fixture.Registry.RotateRemovals();
    EXPECT_EQ(Fixture.Frame(), 0u) << "the removal rotated out unread, so the sync rescans";
}
