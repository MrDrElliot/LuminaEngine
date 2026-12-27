#include <gtest/gtest.h>

#include "Animation/Pose.h"
#include "Animation/SkeletalMeshUtils.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Core/Object/ObjectCore.h"
#include "Renderer/SkeletonResource.h"
#include "Tools/Import/ImportHelpers.h"
#include "World/World.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/AnimationSubsystem.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace LuminaBoneRaycastTests
{
    constexpr int32 kBody = 0;
    constexpr int32 kArm  = 1;

    void AddBox(FMeshResource& Mesh, const FVector3& Center, const FVector3& Half, uint16 Bone)
    {
        const uint32 First = static_cast<uint32>(Mesh.Positions.Num());
        for (int32 Corner = 0; Corner < 8; ++Corner)
        {
            const FVector3 Side((Corner & 1) != 0 ? 1.0f : -1.0f, (Corner & 2) != 0 ? 1.0f : -1.0f, (Corner & 4) != 0 ? 1.0f : -1.0f);
            FSourceSkinnedVertex Vertex{};
            Vertex.Position        = Center + Side * Half;
            Vertex.JointIndices[0] = Bone;
            Vertex.JointWeights[0] = 255;
            Mesh.AppendVertex(Vertex);
        }
        for (uint32 Index : { 0u, 1u, 3u, 0u, 3u, 2u, 4u, 6u, 7u, 4u, 7u, 5u, 0u, 4u, 5u, 0u, 5u, 1u, 2u, 3u, 7u, 2u, 7u, 6u, 0u, 2u, 6u, 0u, 6u, 4u, 1u, 5u, 7u, 1u, 7u, 3u })
        {
            Mesh.Indices.Add(First + Index);
        }
    }

    // A trunk on the ground and an arm that starts at its right shoulder, 1.4 m up, and points along +x.
    TStrongObjectPtr<CSkeletalMesh> MakeArmedBody(bool bPackedOnly = false)
    {
        TUniquePtr<FSkeletonResource> Bones = MakeUnique<FSkeletonResource>();
        const FVector3 Joints[] = { FVector3(0.0f), FVector3(0.3f, 1.4f, 0.0f) };
        for (int32 Index = 0; Index < 2; ++Index)
        {
            FSkeletonResource::FBoneInfo Bone;
            Bone.Name           = FName(Index == kBody ? "Body" : "Arm");
            Bone.ParentIndex    = Index - 1;
            Bone.LocalTransform = AnimPose::ComposeTRS(Joints[Index], FQuat::Identity(), FVector3(1.0f));
            Bone.InvBindMatrix  = AnimPose::ComposeTRS(-Joints[Index], FQuat::Identity(), FVector3(1.0f));
            Bones->BoneNameToIndex[Bone.Name] = Index;
            Bones->Bones.Add(Bone);
        }
        Bones->BuildBindPoseCache();

        TUniquePtr<FMeshResource> Geometry = MakeUnique<FMeshResource>();
        Geometry->bSkinnedMesh = true;
        AddBox(*Geometry, FVector3(0.0f, 0.9f, 0.0f), FVector3(0.25f, 0.9f, 0.2f), kBody);
        AddBox(*Geometry, FVector3(0.7f, 1.4f, 0.0f), FVector3(0.4f, 0.06f, 0.06f), kArm);
        FGeometrySurface Surface;
        Surface.IndexCount = static_cast<uint32>(Geometry->Indices.Num());
        Geometry->GeometrySurfaces.Add(Surface);
        if (bPackedOnly)
        {
            Import::Mesh::GenerateMeshlets(*Geometry);
            Geometry->ClearVertices();
        }

        TStrongObjectPtr<CSkeleton> Skeleton = NewObject<CSkeleton>();
        Skeleton->SetSkeletonResource(Move(Bones));
        TStrongObjectPtr<CSkeletalMesh> Mesh = NewObject<CSkeletalMesh>();
        Mesh->Skeleton = Skeleton;
        Mesh->SetMeshResource(Move(Geometry));
        return Mesh;
    }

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
