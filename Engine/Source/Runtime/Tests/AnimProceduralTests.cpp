#include <gtest/gtest.h>

#include "Animation/Pose.h"
#include "Renderer/SkeletonResource.h"

using namespace Lumina;

namespace
{
    constexpr int32 kBones      = 5;
    constexpr float kBoneLength = 0.3f;
    constexpr float kStep       = 1.0f / 60.0f;

    struct FProceduralRig
    {
        FSkeletonResource Skeleton;
        FPose             Pose;

        FProceduralRig()
        {
            for (int32 i = 0; i < kBones; ++i)
            {
                FSkeletonResource::FBoneInfo Bone;
                Bone.Name           = FName(("ProcBone" + std::to_string(i)).c_str());
                Bone.ParentIndex    = i - 1;
                Bone.InvBindMatrix  = FMatrix4::Identity();
                Bone.LocalTransform = AnimPose::ComposeTRS(FVector3(0.0f, kBoneLength, 0.0f), FQuat::Identity(), FVector3(1.0f));
                Skeleton.BoneNameToIndex[Bone.Name] = i;
                Skeleton.Bones.Add(Bone);
            }
            Skeleton.BuildBindPoseCache();
            Pose.ResetToBindPose(&Skeleton);
        }

        TVector<FMatrix4> Globals() const
        {
            TVector<FMatrix4> Out;
            AnimPose::ToSkinningMatrices(Pose, &Skeleton, Out);
            return Out;
        }

        FVector3 Joint(int32 Bone) const { return FVector3(Globals()[Bone][3]); }

        void Simulate(AnimPose::FSpringChain& Spring, const FMatrix4& World, float Seconds)
        {
            for (float Time = 0.0f; Time < Seconds; Time += kStep)
            {
                Pose.ResetToBindPose(&Skeleton);
                AnimPose::SpringChain(Pose, &Skeleton, 0, kBones - 1, Spring, World, kStep, 1.0f);
            }
        }
    };

    FMatrix4 At(float X)
    {
        return AnimPose::ComposeTRS(FVector3(X, 0.0f, 0.0f), FQuat::Identity(), FVector3(1.0f));
    }
}

TEST(AnimProcedural, ASpringChainAtRestKeepsTheAnimatedPose)
{
    FProceduralRig Rig;
    AnimPose::FSpringChain Spring;
    Rig.Simulate(Spring, At(0.0f), 1.0f);

    const FVector3 Tip = Rig.Joint(kBones - 1);
    EXPECT_NEAR(Tip.x, 0.0f, 1e-3f);
    EXPECT_NEAR(Tip.y, kBoneLength * kBones, 1e-3f);
}

TEST(AnimProcedural, ASpringChainLagsBehindAMoveThenSettles)
{
    FProceduralRig Rig;
    AnimPose::FSpringChain Spring;
    Rig.Simulate(Spring, At(0.0f), 0.2f);

    Rig.Simulate(Spring, At(0.5f), kStep);
    EXPECT_LT(Rig.Joint(kBones - 1).x, -0.2f);
    EXPECT_NEAR(Rig.Joint(0).x, 0.0f, 1e-4f);

    for (int32 Bone = 1; Bone < kBones; ++Bone)
    {
        EXPECT_NEAR(Math::Distance(Rig.Joint(Bone), Rig.Joint(Bone - 1)), kBoneLength, 1e-3f);
    }

    Rig.Simulate(Spring, At(0.5f), 4.0f);
    EXPECT_NEAR(Rig.Joint(kBones - 1).x, 0.0f, 5e-3f);
}

TEST(AnimProcedural, ASpringChainWithoutStiffnessHangsUnderGravity)
{
    FProceduralRig Rig;
    AnimPose::FSpringChain Spring;
    Spring.Stiffness = 0.0f;
    Spring.Damping   = 4.0f;
    Spring.Gravity   = 1.0f;

    // Laid on its side, since a joint only swings off its parent and one balanced straight up has nowhere to fall.
    const FMatrix4 OnItsSide = AnimPose::ComposeTRS(FVector3(0.0f), Math::AngleAxis(Math::Radians(90.0f), FVector3(0.0f, 0.0f, 1.0f)), FVector3(1.0f));
    Rig.Simulate(Spring, OnItsSide, 6.0f);

    EXPECT_NEAR(Spring.Position[kBones - 1].y, Spring.Position[0].y - kBoneLength * (kBones - 1), 0.02f);
}

TEST(AnimProcedural, ATeleportReseedsTheSpringChain)
{
    FProceduralRig Rig;
    AnimPose::FSpringChain Spring;
    Rig.Simulate(Spring, At(0.0f), 0.2f);
    Rig.Simulate(Spring, At(100.0f), kStep);

    EXPECT_NEAR(Rig.Joint(kBones - 1).x, 0.0f, 1e-3f);
}

TEST(AnimProcedural, CopyBoneTakesItsShareOfTheSourceRotation)
{
    FProceduralRig Rig;
    const FQuat Twist = Math::AngleAxis(Math::Radians(80.0f), FVector3(0.0f, 1.0f, 0.0f));
    Rig.Pose.SetRotation(4, Twist);

    AnimPose::CopyBone(Rig.Pose, &Rig.Skeleton, 4, 2, 0.5f, 0.0f, 1.0f);

    const FQuat Half = Math::AngleAxis(Math::Radians(40.0f), FVector3(0.0f, 1.0f, 0.0f));
    EXPECT_NEAR(Math::Abs(Math::Dot(Rig.Pose.GetRotation(2), Half)), 1.0f, 1e-4f);
}
