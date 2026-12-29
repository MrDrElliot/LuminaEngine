#include <gtest/gtest.h>

#include "Animation/SkeletalMeshUtils.h"
#include "ArmedTestBody.h"
#include "World/World.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/AnimationSubsystem.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace LuminaBoneRaycastTests
{
    using namespace LuminaTestBodies;

    struct FRange
    {
        TStrongObjectPtr<CWorld>        World;
        TStrongObjectPtr<CSkeletalMesh> Mesh = MakeArmedBody();
        ECS::FEntity                    Body;

        FRange()
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, FName("BoneRaycastTestWorld"), FGuid::New(), OF_Transient);
            World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World.Get());
            FWorldTestAccess::KeepOnlySystems(*World, { "CAnimationSystem" });
            Body = Stand(FVector3(0.0f));
        }

        ECS::FEntity Stand(const FVector3& At) const
        {
            const ECS::FEntity Entity = World->ConstructEntity(FName("Body"), FTransform(At));
            SSkeletalMeshComponent& Added = Registry().Emplace<SSkeletalMeshComponent>(Entity);
            Added.SkeletalMesh = Mesh;
            Added.VisibilityBasedAnimTick = EAnimUpdateMode::AlwaysTickPose;
            return Entity;
        }

        void PoseArm(const FQuat& Rotation, float Scale) const
        {
            FTransform Pose(FVector3(0.3f, 1.4f, 0.0f));
            Pose.SetRotation(Rotation);
            Pose.SetScale(FVector3(Scale));
            Registry().Get<SSkeletalMeshComponent>(Body).SetBoneOverride("Arm", Pose, false, false);
            FWorldTestAccess::TickStage(*World, EUpdateStage::PrePhysics, 0.1);
        }

        // A shot along -z from five meters out, at that x and height.
        TOptional<SRayResult> Shoot(float X, float Y, float Radius = 0.0f) const
        {
            return SkeletalUtils::RaycastBones(Registry(), Body, FVector3(X, Y, 5.0f), FVector3(X, Y, -5.0f), Radius);
        }

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
    };

    TEST(BoneRaycast, StrikesTheBoneWhoseSkinTheLineMeets)
    {
        FRange Range;
        const TOptional<SRayResult> Trunk = Range.Shoot(0.0f, 0.5f);
        ASSERT_TRUE(Trunk.IsSet());
        EXPECT_TRUE(Trunk->bHit);
        EXPECT_EQ(Trunk->BoneIndex, kBody);
        EXPECT_EQ(Trunk->Entity, Range.Body.Value);
        EXPECT_NEAR(Trunk->Location.z, 0.2f, 0.01f);
        EXPECT_NEAR(Trunk->Distance, 4.8f, 0.01f);
        EXPECT_NEAR(Trunk->Normal.z, 1.0f, 1e-3f);

        const TOptional<SRayResult> Arm = Range.Shoot(0.9f, 1.4f);
        ASSERT_TRUE(Arm.IsSet());
        EXPECT_EQ(Arm->BoneIndex, kArm);
        EXPECT_NEAR(Arm->Location.z, 0.06f, 0.01f);

        EXPECT_FALSE(Range.Shoot(0.9f, 0.9f).IsSet()) << "the air under the arm is no part of the body";
        EXPECT_FALSE(Range.Shoot(0.0f, 1.9f).IsSet());
    }

    TEST(BoneRaycast, ReadsTheSkinOfAMeshThatOnlyHasItsPackedForm)
    {
        FRange Range;
        const TStrongObjectPtr<CSkeletalMesh> Loaded = MakeArmedBody(true);
        ASSERT_TRUE(Loaded->GetMeshResource().JointIndices.IsEmpty());
        ASSERT_FALSE(Loaded->GetMeshResource().MeshletData.IsEmpty());

        Range.Registry().Get<SSkeletalMeshComponent>(Range.Body).SkeletalMesh = Loaded;
        const TOptional<SRayResult> Arm = Range.Shoot(0.9f, 1.4f);
        ASSERT_TRUE(Arm.IsSet());
        EXPECT_EQ(Arm->BoneIndex, kArm);
        EXPECT_NEAR(Arm->Location.z, 0.06f, 0.01f);
        EXPECT_FALSE(Range.Shoot(0.9f, 0.9f).IsSet());
    }

    TEST(BoneRaycast, CanAskAfterOneBoneAlone)
    {
        FRange Range;
        const FVector3 From(0.15f, 1.4f, 5.0f);
        const FVector3 To(0.15f, 1.4f, -5.0f);
        EXPECT_EQ(SkeletalUtils::RaycastBones(Range.Registry(), Range.Body, From, To, 0.2f)->BoneIndex, kBody) << "the trunk is met first";
        const TOptional<SRayResult> Arm = SkeletalUtils::RaycastBones(Range.Registry(), Range.Body, From, To, 0.2f, kArm);
        ASSERT_TRUE(Arm.IsSet());
        EXPECT_EQ(Arm->BoneIndex, kArm);
        EXPECT_FALSE(SkeletalUtils::RaycastBones(Range.Registry(), Range.Body, From, To, 0.0f, kArm).IsSet()) << "the line itself passes beside the arm";
    }

    TEST(BoneRaycast, FollowsThePoseAndTheEntity)
    {
        FRange Range;
        // Turned a quarter about z the arm points straight up instead of out.
        Range.PoseArm(FQuat(FVector3(0.0f, 0.0f, Math::Radians(90.0f))), 1.0f);
        EXPECT_FALSE(Range.Shoot(0.9f, 1.4f).IsSet());
        const TOptional<SRayResult> Raised = Range.Shoot(0.3f, 2.1f);
        ASSERT_TRUE(Raised.IsSet());
        EXPECT_EQ(Raised->BoneIndex, kArm);

        Range.World->SetEntityTransform(Range.Body, FTransform(FVector3(3.0f, 0.0f, 1.0f)));
        EXPECT_FALSE(Range.Shoot(0.3f, 2.1f).IsSet());
        const TOptional<SRayResult> Moved = Range.Shoot(3.3f, 2.1f);
        ASSERT_TRUE(Moved.IsSet());
        EXPECT_NEAR(Moved->Location.z, 1.06f, 0.01f);
    }

    TEST(BoneRaycast, AWideLineStrikesWhatItsEdgeBrushes)
    {
        FRange Range;
        EXPECT_FALSE(Range.Shoot(0.9f, 1.6f).IsSet());
        const TOptional<SRayResult> Brushed = Range.Shoot(0.9f, 1.6f, 0.2f);
        ASSERT_TRUE(Brushed.IsSet());
        EXPECT_EQ(Brushed->BoneIndex, kArm);
        EXPECT_FALSE(Range.Shoot(0.9f, 1.8f, 0.2f).IsSet());
    }

    TEST(BoneRaycast, ALimbScaledAwayIsNotThereToHit)
    {
        FRange Range;
        Range.PoseArm(FQuat::Identity(), 0.001f);
        EXPECT_FALSE(Range.Shoot(0.9f, 1.4f).IsSet());
        const TOptional<SRayResult> Stump = Range.Shoot(0.4f, 1.4f, 0.2f);
        ASSERT_TRUE(Stump.IsSet());
        EXPECT_EQ(Stump->BoneIndex, kBody) << "the shoulder is struck, not the arm folded into it";
    }

    TEST(BoneRaycast, TheNearestOfSeveralBodiesTakesIt)
    {
        FRange Range;
        const ECS::FEntity Front = Range.Stand(FVector3(0.0f, 0.0f, 2.0f));
        CAnimationSubsystem* Animation = Range.World->GetAnimation();
        ASSERT_NE(Animation, nullptr);

        const FVector3 From(0.0f, 1.0f, 5.0f);
        const FVector3 To(0.0f, 1.0f, -5.0f);
        EXPECT_EQ(Animation->RaycastNearestBones(From, To, 0.0f, ECS::NullEntity).Entity, Front.Value);
        EXPECT_EQ(Animation->RaycastNearestBones(From, To, 0.0f, Front).Entity, Range.Body.Value);
        EXPECT_FALSE(Animation->RaycastNearestBones(From, FVector3(0.0f, 1.0f, 3.0f), 0.0f, ECS::NullEntity).bHit) << "a line that a wall ended first reaches nobody";
    }
}
