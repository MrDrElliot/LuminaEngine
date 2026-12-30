#include <gtest/gtest.h>

#include "Animation/AnimCompression.h"
#include "Animation/BoneSprings.h"
#include "Animation/Pose.h"
#include "Assets/AssetTypes/Animation/BoneSprings/BoneSpringProfile.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Core/Object/ObjectCore.h"
#include "Renderer/SkeletonResource.h"
#include "World/World.h"
#include "World/Entity/Components/BoneSpringComponent.h"
#include "World/Entity/Components/SimpleAnimationComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    constexpr int32 kBones      = 5;
    constexpr float kBoneLength = 0.3f;
    constexpr float kStep       = 1.0f / 60.0f;

    // A root with a chain of bones hanging along Direction, so every skinning matrix of the bind pose is the identity.
    struct FChain
    {
        FSkeletonResource Skeleton;
        TVector<FMatrix4> Matrices;

        explicit FChain(const FVector3& Direction = FVector3(0.0f, 1.0f, 0.0f))
        {
            for (int32 i = 0; i < kBones; ++i)
            {
                FSkeletonResource::FBoneInfo Bone;
                Bone.Name           = FName(("SpringBone" + std::to_string(i)).c_str());
                Bone.ParentIndex    = i - 1;
                Bone.InvBindMatrix  = Math::Translate(FMatrix4(1.0f), -Direction * (kBoneLength * (float)i));
                Bone.LocalTransform = AnimPose::ComposeTRS(i == 0 ? FVector3(0.0f) : Direction * kBoneLength, FQuat::Identity(), FVector3(1.0f));
                Skeleton.BoneNameToIndex[Bone.Name] = i;
                Skeleton.Bones.Add(Bone);
            }
            Skeleton.BuildBindPoseCache();
            ResetPose();
        }

        void ResetPose() { Matrices.Init(FMatrix4(1.0f), kBones); }

        FVector3 Joint(int32 Bone) const
        {
            const FVector4 Bind = Skeleton.BindGlobalMatrices[Bone][3];
            const FVector4 Posed = Matrices[Bone] * FVector4(Bind.x, Bind.y, Bind.z, 1.0f);
            return FVector3(Posed.x, Posed.y, Posed.z);
        }
    };

    Anim::FBoneSpringRig BuildRig(const FSkeletonResource& Skeleton, int32 Bone, bool bIncludeChildren, const Anim::FBoneSpring& Spring = {})
    {
        Anim::FBoneSpringRig::FBoneRequest Request;
        Request.Bone = Bone;
        Request.bIncludeChildren = bIncludeChildren;
        Request.Spring = Spring;

        Anim::FBoneSpringRig Rig;
        Rig.Build(Skeleton, TSpan<const Anim::FBoneSpringRig::FBoneRequest>(&Request, 1));
        return Rig;
    }

    struct FSim
    {
        FChain& Chain;
        const Anim::FBoneSpringRig& Rig;
        TVector<Anim::FBoneSpringState> States;
        TVector<Anim::FBoneSpringDelta> Scratch;

        FSim(FChain& InChain, const Anim::FBoneSpringRig& InRig) : Chain(InChain), Rig(InRig)
        {
            States.SetNum(Rig.SimBones.Num());
            Scratch.SetNum(Rig.SimBones.Num());
        }

        bool Step(Anim::FBoneSpringStep Params)
        {
            Chain.ResetPose();
            return Anim::SolveBoneSprings(Rig, States, Scratch, Chain.Matrices, Params);
        }

        void Seed(const FVector3& Gravity = FVector3(0.0f))
        {
            Anim::FBoneSpringStep Params;
            Params.DeltaTime = kStep;
            Params.Gravity = Gravity;
            Params.bReset = true;
            Step(Params);
        }
    };

    float AngleFromRest(const FChain& Chain, int32 Head, int32 Tip, const FVector3& RestDirection)
    {
        const FVector3 Dir = Math::Normalize(Chain.Joint(Tip) - Chain.Joint(Head));
        return Math::Acos(Math::Clamp(Math::Dot(Dir, RestDirection), -1.0f, 1.0f));
    }
}

TEST(BoneSprings, RigSimulatesTheChainBelowARequestedBone)
{
    FChain Chain;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 2, true);

    ASSERT_EQ(Rig.SimBones.Num(), 3);
    EXPECT_EQ(Rig.SimBones[0].Bone, 2);
    EXPECT_EQ(Rig.SimBones[0].ParentSim, -1);
    EXPECT_EQ(Rig.SimBones[1].ParentSim, 0);
    EXPECT_EQ(Rig.SimBones[2].ParentSim, 1);

    // The leaf has no child, so its tip carries on along its parent for half a bone.
    EXPECT_NEAR(Rig.SimBones[2].BindTip.y, kBoneLength * 4.5f, 1e-5f);
    EXPECT_EQ(Rig.Affected.Num(), 3);
}

TEST(BoneSprings, AStillCharacterWithoutGravityKeepsItsAnimation)
{
    FChain Chain;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 1, true);
    FSim Sim(Chain, Rig);
    Sim.Seed();

    Anim::FBoneSpringStep Params;
    Params.DeltaTime = kStep;
    Params.Gravity = FVector3(0.0f);
    for (int32 Frame = 0; Frame < 30; ++Frame)
    {
        EXPECT_FALSE(Sim.Step(Params));
    }
}

TEST(BoneSprings, MovingTheCharacterSwingsTheChainBehindIt)
{
    FChain Chain;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 1, true);
    FSim Sim(Chain, Rig);
    Sim.Seed();

    Anim::FBoneSpringStep Params;
    Params.DeltaTime = kStep;
    Params.Gravity = FVector3(0.0f);
    Params.EntityMotion = FVector3(0.05f, 0.0f, 0.0f);
    ASSERT_TRUE(Sim.Step(Params));

    // The tip trails against the motion, so it ends up on the side the character came from.
    EXPECT_LT(Chain.Joint(4).x, -1e-3f);
    EXPECT_NEAR(Math::Length(Chain.Joint(4) - Chain.Joint(3)), kBoneLength, 1e-4f);
}

TEST(BoneSprings, SwingStaysInsideTheAngleLimit)
{
    FChain Chain;
    Anim::FBoneSpring Spring;
    Spring.MaxAngle = Math::Radians(10.0f);
    Spring.Frequency = 1.0f;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 3, false, Spring);
    FSim Sim(Chain, Rig);
    Sim.Seed();

    Anim::FBoneSpringStep Params;
    Params.DeltaTime = kStep;
    Params.Gravity = FVector3(0.0f);
    Params.EntityMotion = FVector3(2.0f, 0.0f, 0.0f);
    ASSERT_TRUE(Sim.Step(Params));

    EXPECT_LE(AngleFromRest(Chain, 3, 4, FVector3(0.0f, 1.0f, 0.0f)), Math::Radians(10.0f) + 1e-3f);
}

TEST(BoneSprings, SettlesBackOntoTheAnimation)
{
    FChain Chain;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 1, true);
    FSim Sim(Chain, Rig);
    Sim.Seed();

    Anim::FBoneSpringStep Params;
    Params.DeltaTime = kStep;
    Params.Gravity = FVector3(0.0f);
    Params.EntityMotion = FVector3(0.1f, 0.0f, 0.0f);
    Sim.Step(Params);

    Params.EntityMotion = FVector3(0.0f);
    for (int32 Frame = 0; Frame < 600; ++Frame)
    {
        Sim.Step(Params);
    }
    EXPECT_NEAR(Chain.Joint(4).x, 0.0f, 1e-3f);
    EXPECT_NEAR(Chain.Joint(4).y, kBoneLength * 4.0f, 1e-3f);
}

TEST(BoneSprings, GravitySagsAHorizontalBone)
{
    FChain Chain(FVector3(1.0f, 0.0f, 0.0f));
    Anim::FBoneSpring Spring;
    Spring.Frequency = 1.0f;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 3, false, Spring);
    FSim Sim(Chain, Rig);
    Sim.Seed(FVector3(0.0f, -9.81f, 0.0f));

    Anim::FBoneSpringStep Params;
    Params.DeltaTime = kStep;
    for (int32 Frame = 0; Frame < 300; ++Frame)
    {
        Sim.Step(Params);
    }
    EXPECT_LT(Chain.Joint(4).y, -1e-2f);
}

TEST(BoneSprings, LongStepsOnStiffSpringsStayFinite)
{
    FChain Chain;
    Anim::FBoneSpring Spring;
    Spring.Frequency = 30.0f;
    Spring.DampingRatio = 0.0f;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 1, true, Spring);
    FSim Sim(Chain, Rig);
    Sim.Seed();

    Anim::FBoneSpringStep Params;
    Params.DeltaTime = 0.25f;
    for (int32 Frame = 0; Frame < 200; ++Frame)
    {
        Params.EntityMotion = FVector3(Frame % 2 == 0 ? 0.5f : -0.5f, 0.0f, 0.0f);
        Sim.Step(Params);
        for (int32 Bone = 0; Bone < kBones; ++Bone)
        {
            const FVector3 Joint = Chain.Joint(Bone);
            ASSERT_TRUE(std::isfinite(Joint.x) && std::isfinite(Joint.y) && std::isfinite(Joint.z)) << "frame " << Frame;
        }
    }
    EXPECT_LE(AngleFromRest(Chain, 1, 2, FVector3(0.0f, 1.0f, 0.0f)), Spring.MaxAngle + 1e-3f);
}

TEST(BoneSprings, ZeroWeightLeavesThePoseAlone)
{
    FChain Chain;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 1, true);
    FSim Sim(Chain, Rig);
    Sim.Seed();

    Anim::FBoneSpringStep Params;
    Params.DeltaTime = kStep;
    Params.Weight = 0.0f;
    Params.EntityMotion = FVector3(0.2f, 0.0f, 0.0f);
    EXPECT_FALSE(Sim.Step(Params));
}

TEST(BoneSprings, AnImpulseOnABonePushesItAndWhatHangsBelow)
{
    FChain Chain;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 1, true);

    TVector<int32> Hit;
    Rig.ForEachImpulseTarget(Chain.Skeleton, 3, [&](int32 Sim) { Hit.Add(Rig.SimBones[Sim].Bone); });
    EXPECT_EQ(Hit, TVector<int32>({ 3, 4 }));

    // The root is not simulated, so a hit there reaches every simulated bone under it.
    Hit.Reset();
    Rig.ForEachImpulseTarget(Chain.Skeleton, 0, [&](int32 Sim) { Hit.Add(Rig.SimBones[Sim].Bone); });
    EXPECT_EQ(Hit.Num(), 4);
}

TEST(BoneSprings, ARotatedCharacterSwingsInItsOwnSpace)
{
    FChain Chain;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 1, true);
    FSim Sim(Chain, Rig);

    // Turned a quarter about up, so world +Z is the mesh's +X.
    const FQuat Turned = Math::AngleAxis(Math::HalfPi<float>(), FVector3(0.0f, 1.0f, 0.0f));
    Anim::FBoneSpringStep Params;
    Params.DeltaTime = kStep;
    Params.Gravity = FVector3(0.0f);
    Params.EntityRotation = Turned;
    Params.bReset = true;
    Sim.Step(Params);

    Params.bReset = false;
    Params.EntityMotion = Turned * FVector3(0.05f, 0.0f, 0.0f);
    ASSERT_TRUE(Sim.Step(Params));
    EXPECT_LT(Chain.Joint(4).x, -1e-3f);
    EXPECT_NEAR(Chain.Joint(4).z, 0.0f, 1e-4f);
}

namespace
{
    // Holds every bone of the chain at its bind pose for the whole clip.
    CAnimation* MakeHeldClip()
    {
        CAnimation* Clip = NewObjectUnowned<CAnimation>();
        FAnimationResource& Resource = *Clip->GetAnimationResource();
        Resource.Duration = 1.0f;
        for (int32 i = 0; i < kBones; ++i)
        {
            FAnimationChannel Rotation;
            Rotation.TargetBone = FName(("SpringBone" + std::to_string(i)).c_str());
            Rotation.TargetPath = FAnimationChannel::ETargetPath::Rotation;
            Rotation.Timestamps = { 0.0f, 1.0f };
            Rotation.Rotations  = { FQuat::Identity(), FQuat::Identity() };
            Resource.Channels.Add(Rotation);
        }
        AnimCompression::Build(Resource);
        return Clip;
    }

    // One animated character in a world running only animation, which lays the springs over each pose it produces.
    struct FSpringWorld
    {
        TStrongObjectPtr<CWorld>             World;
        TStrongObjectPtr<CSkeletalMesh>      Mesh;
        TStrongObjectPtr<CBoneSpringProfile> Profile;
        ECS::FEntity                         Entity;

        FSpringWorld()
        {
            FChain Chain;
            TUniquePtr<FSkeletonResource> Resource = MakeUnique<FSkeletonResource>();
            Resource->Bones = Chain.Skeleton.Bones;
            Resource->BoneNameToIndex = Chain.Skeleton.BoneNameToIndex;
            Resource->BuildBindPoseCache();

            TStrongObjectPtr<CSkeleton> Skeleton = NewObject<CSkeleton>();
            Skeleton->SetSkeletonResource(Move(Resource));
            Mesh = NewObject<CSkeletalMesh>();
            Mesh->Skeleton = Skeleton;

            Profile = NewObject<CBoneSpringProfile>();
            SBoneSpringSettings& Settings = Profile->Bones.AddDefaultedGetRef();
            Settings.Bone = FName("SpringBone1");
            Settings.bIncludeChildren = true;
            Settings.GravityScale = 0.0f;

            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, FName("BoneSpringTestWorld"), FGuid::New(), OF_Transient);
            World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World.Get());
            FWorldTestAccess::KeepOnlySystems(*World, { "CKinematicsSystem", "CAnimationSystem" });

            ECS::FRegistry& Registry = World->GetEntityRegistry();
            Entity = Registry.Create();
            Registry.Emplace<STransformComponent>(Entity);
            SSkeletalMeshComponent& Skinned = Registry.Emplace<SSkeletalMeshComponent>(Entity);
            Skinned.SkeletalMesh = Mesh;
            Skinned.VisibilityBasedAnimTick = EAnimUpdateMode::AlwaysTickPose;
            Registry.Emplace<SSimpleAnimationComponent>(Entity).PlayAnimation(MakeHeldClip(), true, 1.0f);
            SBoneSpringComponent& Springs = Registry.Emplace<SBoneSpringComponent>(Entity);
            Springs.Profile = Profile;
            Springs.BlendTime = 0.0f;
        }

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
        SSkeletalMeshComponent& Skinned() const { return Registry().Get<SSkeletalMeshComponent>(Entity); }
        SBoneSpringComponent& Springs() const { return Registry().Get<SBoneSpringComponent>(Entity); }

        void MoveTo(const FVector3& Location) const { Registry().Get<STransformComponent>(Entity).SetLocation(Location); }

        void Tick() const { FWorldTestAccess::TickStage(*World, EUpdateStage::PrePhysics, kStep); }

        FVector3 Tip() const
        {
            const FVector4 Tip = Skinned().BoneTransforms[kBones - 1] * FVector4(0.0f, kBoneLength * (kBones - 1), 0.0f, 1.0f);
            return FVector3(Tip.x, Tip.y - kBoneLength * (kBones - 1), Tip.z);
        }

        float TipOffset() const { return Math::Length(Tip()); }
    };
}

TEST(BoneSprings, AnimationLaysSpringsOverItsPose)
{
    FSpringWorld Test;
    Test.Tick();
    ASSERT_EQ(Test.Skinned().BoneTransforms.Num(), kBones);
    EXPECT_LT(Test.TipOffset(), 1e-5f) << "a character that has not moved shows its animation";

    Test.MoveTo(FVector3(0.1f, 0.0f, 0.0f));
    Test.Tick();
    EXPECT_GT(Test.TipOffset(), 1e-3f) << "a moving character swings its chain";

    // The recipe repeats every frame, yet a swinging chain is laid over again rather than held.
    const FMatrix4 Swung = Test.Skinned().BoneTransforms[kBones - 1];
    const uint32 Serial = Test.Skinned().PoseSerial;
    Test.Tick();
    EXPECT_NE(Test.Skinned().PoseSerial, Serial);
    EXPECT_NE(Test.Skinned().BoneTransforms[kBones - 1], Swung);
}

TEST(BoneSprings, DisablingBlendsBackToTheAnimation)
{
    FSpringWorld Test;
    Test.Springs().BlendTime = 0.1f;
    Test.Tick();
    Test.MoveTo(FVector3(0.1f, 0.0f, 0.0f));
    Test.Tick();
    ASSERT_GT(Test.TipOffset(), 1e-4f);

    Test.Springs().bEnabled = false;
    for (int32 Frame = 0; Frame < 30; ++Frame)
    {
        Test.Tick();
    }
    EXPECT_LT(Test.TipOffset(), 1e-5f);
    EXPECT_FALSE(Test.Springs().IsActive());
}

TEST(BoneSprings, AnImpulseSwingsAStandingCharacter)
{
    FSpringWorld Test;
    Test.Tick();

    Test.Springs().AddImpulse(FName("SpringBone3"), FVector3(0.0f, 0.0f, 3.0f));
    Test.Tick();
    Test.Tick();

    EXPECT_GT(Test.Tip().z, 1e-3f);
    EXPECT_TRUE(Test.Springs().PendingImpulses.IsEmpty());
}

TEST(BoneSprings, PausingHoldsTheSwing)
{
    FSpringWorld Test;
    Test.Tick();
    Test.MoveTo(FVector3(0.1f, 0.0f, 0.0f));
    Test.Tick();
    const float Swing = Test.TipOffset();
    ASSERT_GT(Swing, 1e-3f);

    FWorldTestAccess::TickStage(*Test.World, EUpdateStage::Paused, kStep);
    EXPECT_NEAR(Test.TipOffset(), Swing, 1e-5f) << "a paused world neither steps the springs nor snaps them back";
}

TEST(BoneSprings, SpringsThatIgnoreMotionSleepUntilPushedAndSettleAgain)
{
    FSpringWorld Test;
    Test.Springs().bReactToMotion = false;
    Test.Tick();
    Test.MoveTo(FVector3(0.1f, 0.0f, 0.0f));
    Test.Tick();
    EXPECT_LT(Test.TipOffset(), 1e-5f) << "walking swings nothing";
    EXPECT_FALSE(Test.Springs().IsActive());

    Test.Springs().AddImpulseAt(FName("SpringBone3"), FVector3(0.0f, 0.0f, 3.0f), FVector3(0.1f, kBoneLength * 3.5f, 0.0f));
    EXPECT_TRUE(Test.Springs().IsActive());
    for (int32 Frame = 0; Frame < 3; ++Frame)
    {
        Test.Tick();
    }
    EXPECT_GT(Test.Tip().z, 1e-3f);

    const float Pushed = Test.TipOffset();
    Test.MoveTo(FVector3(5.0f, 0.0f, 0.0f));
    Test.Tick();
    EXPECT_NEAR(Test.Tip().x, 0.0f, Pushed) << "running on does not fling a body that is swaying";

    for (int32 Frame = 0; Frame < 600 && Test.Springs().IsActive(); ++Frame)
    {
        Test.Tick();
    }
    EXPECT_FALSE(Test.Springs().IsActive());
    EXPECT_LT(Test.TipOffset(), 0.01f);
}

TEST(BoneSprings, APushIsPassedUpTheBodyAndFadesAsItGoes)
{
    FChain Chain;
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 1, true);
    FSim Sim(Chain, Rig);
    Sim.Seed();

    Anim::PushBoneSprings(Rig, Chain.Skeleton, Sim.States, Chain.Matrices, FQuat::Identity(), 1.0f, 3, FVector3(0.0f, 0.0f, 4.0f), FVector3(0.0f, kBoneLength * 3.5f, 0.0f), 0.5f);
    ASSERT_EQ(Rig.SimBones[2].Bone, 3);
    EXPECT_NEAR(Sim.States[2].Velocity.z, 4.0f, 1e-4f);
    EXPECT_NEAR(Sim.States[1].Velocity.z, 2.0f, 1e-4f);
    EXPECT_NEAR(Sim.States[0].Velocity.z, 1.0f, 1e-4f);
    EXPECT_NEAR(Sim.States[3].Velocity.z, 0.0f, 1e-4f) << "what hangs below lags behind instead of being pushed";
}

TEST(BoneSprings, AHitOffCenterTurnsTheBoneAndADeadCenterOneDoesNot)
{
    FChain Chain;
    Anim::FBoneSpring Spring;
    Spring.MaxTwist = Math::Radians(30.0f);
    const Anim::FBoneSpringRig Rig = BuildRig(Chain.Skeleton, 2, false, Spring);

    const auto TurnOf = [&](float OffCenter)
    {
        FSim Sim(Chain, Rig);
        Sim.Seed();
        Anim::PushBoneSprings(Rig, Chain.Skeleton, Sim.States, Chain.Matrices, FQuat::Identity(), 1.0f, 2, FVector3(0.0f, 0.0f, 3.0f), FVector3(OffCenter, kBoneLength * 2.5f, 0.0f), 0.5f);
        Anim::FBoneSpringStep Params;
        Params.DeltaTime = kStep;
        Params.Gravity = FVector3(0.0f);
        float Most = 0.0f;
        for (int32 Frame = 0; Frame < 60; ++Frame)
        {
            Sim.Step(Params);
            Most = Math::Abs(Sim.States[0].Twist) > Math::Abs(Most) ? Sim.States[0].Twist : Most;
        }
        return Most;
    };
    EXPECT_NEAR(TurnOf(0.0f), 0.0f, 1e-5f);
    EXPECT_LT(TurnOf(0.2f), -0.1f);
    EXPECT_GT(TurnOf(-0.2f), 0.1f);
    EXPECT_LE(Math::Abs(TurnOf(0.2f)), Spring.MaxTwist + 1e-5f);
}
