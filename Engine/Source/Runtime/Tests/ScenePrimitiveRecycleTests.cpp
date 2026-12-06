#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "World/World.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Scene/RenderScene/ScenePrimitiveSet.h"

using namespace Lumina;

// An editor drop destroys its preview and spawns the real mesh at the recycled index, which used to leave the preview drawing.
TEST(ScenePrimitiveRecycle, MeshAtARecycledIndexReplacesTheDestroyedOnesPrimitive)
{
    SStaticMeshComponent::StaticStruct();
    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World = NewObject<CWorld>(nullptr, FName("PrimitiveRecycleTestWorld"), FGuid::New(), OF_Transient);
    TStrongObjectPtr<CWorld> WorldOwner = World;
    ECS::FRegistry& Registry = World->GetEntityRegistry();

    const ECS::FEntity Preview = World->ConstructEntity("Preview");
    Registry.Emplace<SStaticMeshComponent>(Preview);

    FScenePrimitiveSet Scene;
    Scene.Reset();
    Scene.Sync(*World);
    ASSERT_EQ(Scene.Num(), 1u);

    ECS::Utils::DestroyEntityHierarchy(Registry, Preview);
    const ECS::FEntity Placed = World->ConstructEntity("Placed");
    Registry.Emplace<SStaticMeshComponent>(Placed);
    ASSERT_EQ(Placed.GetIndex(), Preview.GetIndex());
    ASSERT_NE(Placed, Preview);

    Scene.Sync(*World);
    ASSERT_EQ(Scene.Num(), 1u);
    EXPECT_EQ(Scene.GetPrimitives()[0].Entity, Placed);

    ECS::Utils::DestroyEntityHierarchy(Registry, Placed);
    Scene.Sync(*World);
    EXPECT_EQ(Scene.Num(), 0u);

    Scene.Reset();
}
