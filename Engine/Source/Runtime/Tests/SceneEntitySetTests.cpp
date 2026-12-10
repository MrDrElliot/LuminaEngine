#include <gtest/gtest.h>

#include "World/ECS/Registry.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Scene/RenderScene/SceneEntitySet.h"

using namespace Lumina;

namespace SceneEntitySetTestsInternal
{
    struct FTestContext
    {
        // Stands in for an outside reason a source cannot report through a tick, such as a material still loading.
        bool   bReady = true;
        uint32 Builds = 0;
    };

    struct FTestSource
    {
        struct FRecord
        {
            float Intensity;
            float X;
        };

        using FComponent = SPointLightComponent;
        static constexpr bool bHonorsHidden = true;

        static ESceneRecord Build(FTestContext& Context, const ECS::FRegistry&, ECS::FEntity, const FComponent& Light, const SGlobalTransformComponent& Transform, FRecord& Out)
        {
            ++Context.Builds;
            if (Light.Intensity <= 0.0f)
            {
                return ESceneRecord::Drop;
            }
            if (!Context.bReady)
            {
                return ESceneRecord::Retry;
            }
            Out.Intensity = Light.Intensity;
            Out.X         = Transform.GetLocation().x;
            return ESceneRecord::Keep;
        }
    };

    struct FSetFixture
    {
        ECS::FRegistry                  Registry;
        TSceneEntitySet<FTestSource>    Set;
        FTestContext                    Context;
        TSceneRecordUpload<float>       Upload;

        FSetFixture()
        {
            ECS::FComponentTypeRegistry::Get().RegisterDisablingComponent(ECS::GetComponentTypeID<SInheritedDisabledTag>(), ECS::GetComponentTypeID<SDisabledTag>());
            Set.Attach(Registry);
        }

        ECS::FEntity Spawn(float Intensity)
        {
            const ECS::FEntity Entity = Registry.Create();
            Registry.Emplace<STransformComponent>(Entity);
            Registry.Emplace<SPointLightComponent>(Entity).Intensity = Intensity;
            return Entity;
        }

        // What a frame does around the sync, returning how many records it sent.
        uint32 Frame()
        {
            Set.Sync(Context);
            Upload.Reset();
            Set.TakeUploads(Upload, [](const FTestSource::FRecord& Record) { return Record.Intensity; });
            Registry.RotateRemovals();
            return (uint32)Upload.Indices.Num();
        }
    };
}

using namespace SceneEntitySetTestsInternal;

TEST(SceneEntitySet, AQuietFrameBuildsAndSendsNothing)
{
    FSetFixture Fixture;
    Fixture.Spawn(1.0f);
    Fixture.Spawn(2.0f);
    EXPECT_EQ(Fixture.Frame(), 2u);
    EXPECT_EQ(Fixture.Set.Num(), 2u);

    const uint32 BuildsBefore = Fixture.Context.Builds;
    EXPECT_EQ(Fixture.Frame(), 0u);
    EXPECT_EQ(Fixture.Context.Builds, BuildsBefore) << "nothing changed, so no entity is visited";
}

TEST(SceneEntitySet, AnEditSendsOnlyItsOwnRecord)
{
    FSetFixture Fixture;
    Fixture.Spawn(1.0f);
    const ECS::FEntity Edited = Fixture.Spawn(2.0f);
    Fixture.Frame();

    Fixture.Registry.Patch<SPointLightComponent>(Edited, [](SPointLightComponent& Light) { Light.Intensity = 5.0f; });
    ASSERT_EQ(Fixture.Frame(), 1u);
    EXPECT_EQ(Fixture.Upload.Indices[0], 1u);
    EXPECT_FLOAT_EQ(Fixture.Upload.Records[0], 5.0f);

    Fixture.Registry.Patch<SPointLightComponent>(Edited, [](SPointLightComponent&) {});
    EXPECT_EQ(Fixture.Frame(), 0u) << "a write that left the record the same is not sent again";
}

TEST(SceneEntitySet, AMoveRebuildsTheMovedRecord)
{
    FSetFixture Fixture;
    const ECS::FEntity Mover = Fixture.Spawn(1.0f);
    Fixture.Frame();

    Fixture.Registry.Patch<SGlobalTransformComponent>(Mover, [](SGlobalTransformComponent& Transform) { Transform.Transform.SetLocation(FVector3(4.0f, 0.0f, 0.0f)); });
    Fixture.Frame();
    EXPECT_FLOAT_EQ(Fixture.Set.GetRecords()[0].X, 4.0f);
}

TEST(SceneEntitySet, RemovingARecordMovesTheLastIntoItsPlace)
{
    FSetFixture Fixture;
    const ECS::FEntity First = Fixture.Spawn(1.0f);
    Fixture.Spawn(2.0f);
    const ECS::FEntity Last = Fixture.Spawn(3.0f);
    Fixture.Frame();
    const uint64 Serial = Fixture.Set.GetMembershipSerial();

    Fixture.Registry.Destroy(First);
    ASSERT_EQ(Fixture.Frame(), 1u) << "only the slot the last record moved into is sent";
    EXPECT_EQ(Fixture.Upload.Indices[0], 0u);
    EXPECT_FLOAT_EQ(Fixture.Upload.Records[0], 3.0f);
    EXPECT_EQ(Fixture.Upload.Count, 2u);
    EXPECT_EQ(Fixture.Set.GetEntities()[0], Last);
    EXPECT_NE(Fixture.Set.GetMembershipSerial(), Serial);
}

TEST(SceneEntitySet, RecordsFollowDisableEnableAndADroppingEdit)
{
    FSetFixture Fixture;
    const ECS::FEntity Entity = Fixture.Spawn(1.0f);
    Fixture.Frame();

    Fixture.Registry.Emplace<SDisabledTag>(Entity);
    Fixture.Frame();
    EXPECT_EQ(Fixture.Set.Num(), 0u);

    Fixture.Registry.Remove<SDisabledTag>(Entity);
    Fixture.Frame();
    EXPECT_EQ(Fixture.Set.Num(), 1u);

    Fixture.Registry.Patch<SPointLightComponent>(Entity, [](SPointLightComponent& Light) { Light.Intensity = 0.0f; });
    Fixture.Frame();
    EXPECT_EQ(Fixture.Set.Num(), 0u) << "the source dropped it";
}

TEST(SceneEntitySet, ARetriedEntityIsAskedAgainUntilItIsKept)
{
    FSetFixture Fixture;
    Fixture.Context.bReady = false;
    Fixture.Spawn(1.0f);
    Fixture.Frame();
    Fixture.Frame();
    EXPECT_EQ(Fixture.Set.Num(), 0u);

    Fixture.Context.bReady = true;
    EXPECT_EQ(Fixture.Frame(), 1u);
    EXPECT_EQ(Fixture.Set.Num(), 1u);
}

TEST(SceneEntitySet, MarkAllDirtySendsEveryRecordAgain)
{
    FSetFixture Fixture;
    Fixture.Spawn(1.0f);
    Fixture.Spawn(2.0f);
    Fixture.Frame();

    Fixture.Set.MarkAllDirty();
    EXPECT_EQ(Fixture.Frame(), 2u);
}
