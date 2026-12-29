#include <gtest/gtest.h>

#include "Animation/AnimCompression.h"
#include "Animation/Pose.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Core/Object/ObjectCore.h"
#include "Renderer/SkeletonResource.h"
#include "World/World.h"
#include "World/Entity/Components/SimpleAnimationComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    constexpr int32 kRoot = 0;
    constexpr int32 kTip  = 1;
    constexpr float kTick = 0.1f;

    // A root and one bone standing on it, both at rest in the bind pose, so every skinning matrix starts as the identity.
    TStrongObjectPtr<CSkeletalMesh> MakeTwoBoneMesh()
    {
        TUniquePtr<FSkeletonResource> Resource = MakeUnique<FSkeletonResource>();
        for (const char* Name : { "Root", "Tip" })
        {
            FSkeletonResource::FBoneInfo Bone;
            Bone.Name           = FName(Name);
            Bone.ParentIndex    = Resource->Bones.Num() - 1;
            Bone.InvBindMatrix  = FMatrix4::Identity();
            Bone.LocalTransform = AnimPose::ComposeTRS(FVector3(0.0f), FQuat::Identity(), FVector3(1.0f));
            Resource->BoneNameToIndex[Bone.Name] = Resource->Bones.Num();
            Resource->Bones.Add(Bone);
        }
        Resource->BuildBindPoseCache();

        TStrongObjectPtr<CSkeleton> Skeleton = NewObject<CSkeleton>();
        Skeleton->SetSkeletonResource(Move(Resource));
        TStrongObjectPtr<CSkeletalMesh> Mesh = NewObject<CSkeletalMesh>();
        Mesh->Skeleton = Skeleton;
        return Mesh;
    }

    // Carries the root one meter along x over a second.
    CAnimation* MakeWalk()
    {
        CAnimation* Clip = NewObjectUnowned<CAnimation>();
        FAnimationResource& Resource = *Clip->GetAnimationResource();
        Resource.Duration = 1.0f;

        FAnimationChannel Travel;
        Travel.TargetBone   = FName("Root");
        Travel.TargetPath   = FAnimationChannel::ETargetPath::Translation;
        Travel.Timestamps   = { 0.0f, 1.0f };
        Travel.Translations = { FVector3(0.0f), FVector3(1.0f, 0.0f, 0.0f) };
        Resource.Channels.Add(Travel);
        AnimCompression::Build(Resource);
        return Clip;
    }

    struct FOverrideWorld
    {
        TStrongObjectPtr<CWorld> World;
        ECS::FEntity             Entity;

        FOverrideWorld()
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, FName("BoneOverrideTestWorld"), FGuid::New(), OF_Transient);
            World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World.Get());
            FWorldTestAccess::KeepOnlySystems(*World, { "CAnimationSystem" });

            Entity = Registry().Create();
            SSkeletalMeshComponent& Added = Registry().Emplace<SSkeletalMeshComponent>(Entity);
            Added.SkeletalMesh = MakeTwoBoneMesh();
            Added.VisibilityBasedAnimTick = EAnimUpdateMode::AlwaysTickPose;
        }

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
        SSkeletalMeshComponent& Mesh() const { return Registry().Get<SSkeletalMeshComponent>(Entity); }
        SSimpleAnimationComponent& Animate() const { return Registry().Emplace<SSimpleAnimationComponent>(Entity); }

        void Tick(double Seconds = kTick) const { FWorldTestAccess::TickStage(*World, EUpdateStage::PrePhysics, Seconds); }

        FVector3 At(int32 Bone) const { return FVector3(Mesh().BoneTransforms[Bone][3]); }
        float ScaleOf(int32 Bone) const { return Math::Length(FVector3(Mesh().BoneTransforms[Bone][0])); }
    };

    FTransform Moved(float Y)
    {
        FTransform Transform;
        Transform.SetLocation(FVector3(0.0f, Y, 0.0f));
        return Transform;
    }
}

// A clip's clock runs every frame, and telling each peer of that would resend everything that moves.
TEST(AnimationChanges, OnlyAClipComingToItsEndCountsAsAChange)
{
    FOverrideWorld Test;
    TStrongObjectPtr<CAnimation> Walk = MakeWalk();
    Test.Animate().PlayAnimation(Walk.Get(), false);
    ECS::FSparseSet* Pool = Test.Registry().FindStorage(static_cast<uint32>(ECS::GetComponentTypeID<SSimpleAnimationComponent>()));
    ASSERT_NE(Pool, nullptr);
    Pool->TrackChanges();
    const auto Changed = [Pool](uint32 Since)
    {
        int32 Count = 0;
        Pool->ForEachChangedSince(Since, [&Count](ECS::FEntity, uint32) { ++Count; });
        return Count;
    };
    Test.Tick();

    uint32 Since = ECS::FSparseSet::AdvanceChangeTick();
    Test.Tick();
    EXPECT_EQ(Changed(Since), 0);
    EXPECT_GT(Test.Registry().Get<ECS::Read<SSimpleAnimationComponent>>(Test.Entity).CurrentTime, kTick);

    Since = ECS::FSparseSet::AdvanceChangeTick();
    Test.Tick(1.0);
    EXPECT_EQ(Changed(Since), 1);
}

TEST(BoneOverrides, AMeshNothingAnimatesIsPosedFromItsRestPose)
{
    FOverrideWorld Test;
    Test.Tick();
    EXPECT_TRUE(Test.Mesh().BoneTransforms.IsEmpty()) << "a mesh with no animation and no override costs nothing";

    Test.Mesh().SetBoneOverride("Tip", Moved(2.0f));
    Test.Tick();
    ASSERT_EQ(Test.Mesh().BoneTransforms.Num(), 2);
    EXPECT_NEAR(Test.At(kTip).y, 2.0f, 1e-4f);
    EXPECT_NEAR(Test.At(kRoot).y, 0.0f, 1e-4f);

    const uint32 Serial = Test.Mesh().PoseSerial;
    Test.Tick();
    EXPECT_EQ(Test.Mesh().PoseSerial, Serial) << "an override that stays put is not posed again";

    Test.Mesh().ClearBoneOverride("Tip");
    Test.Tick();
    EXPECT_NEAR(Test.At(kTip).y, 0.0f, 1e-4f) << "clearing the last override puts the bone back";
}

TEST(BoneOverrides, AClipAtRestStillTakesThem)
{
    FOverrideWorld Test;
    Test.Animate().PlayAnimation(MakeWalk(), false);
    Test.Tick(2.0);
    Test.Tick();
    ASSERT_FALSE(Test.Registry().Get<SSimpleAnimationComponent>(Test.Entity).bPlaying);
    ASSERT_NEAR(Test.At(kRoot).x, 1.0f, 1e-3f);

    Test.Mesh().SetBoneOverride("Tip", Moved(2.0f));
    Test.Tick();
    EXPECT_NEAR(Test.At(kTip).y, 2.0f, 1e-3f);
    EXPECT_NEAR(Test.At(kTip).x, 1.0f, 1e-3f) << "the clip's last frame stays under the override";

    Test.Mesh().ClearBoneOverride("Tip");
    Test.Tick();
    EXPECT_NEAR(Test.At(kTip).y, 0.0f, 1e-3f);
}

// A root motion clip hands its travel to the entity, so its last frame leaves the root pinned and an override must not let it go.
TEST(BoneOverrides, AFinishedRootMotionClipKeepsItsRootPinnedUnderThem)
{
    FOverrideWorld Test;
    CAnimation* Walk = MakeWalk();
    Walk->bEnableRootMotion = true;
    Test.Animate().PlayAnimation(Walk, false);
    Test.Tick(2.0);
    ASSERT_NEAR(Test.At(kRoot).x, 0.0f, 1e-3f);

    Test.Mesh().SetBoneOverride("Tip", Moved(2.0f));
    Test.Tick();
    EXPECT_NEAR(Test.At(kTip).y, 2.0f, 1e-3f);
    EXPECT_NEAR(Test.At(kRoot).x, 0.0f, 1e-3f);
}

// The pin holds the animation's root alone, so an override on the root still shows.
TEST(BoneOverrides, OneOnALockedRootLandsOnTopOfThePin)
{
    FOverrideWorld Test;
    SSimpleAnimationComponent& Anim = Test.Animate();
    Anim.RootMotionLock = ERootMotionLockMode::ForceLock;
    Anim.PlayAnimation(MakeWalk(), true);

    FTransform Shrunk;
    Shrunk.SetScale(FVector3(0.5f));
    Test.Mesh().SetBoneOverride("Root", Shrunk);
    Test.Tick(0.5);

    ASSERT_EQ(Test.Mesh().BoneTransforms.Num(), 2);
    EXPECT_NEAR(Test.At(kRoot).x, 0.0f, 1e-3f) << "the clip's travel is still pinned out";
    EXPECT_NEAR(Test.ScaleOf(kRoot), 0.5f, 1e-3f);
    EXPECT_NEAR(Test.ScaleOf(kTip), 0.5f, 1e-3f);
}
