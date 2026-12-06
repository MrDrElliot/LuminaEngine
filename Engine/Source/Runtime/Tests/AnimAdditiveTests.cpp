#include <gtest/gtest.h>

#include "Animation/AnimCompression.h"
#include "Animation/BindPose.h"
#include "Animation/Pose.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Renderer/SkeletonResource.h"

using namespace Lumina;

namespace
{
    // FPose's stream accessors are deducing-this templates that read their constness from Stream.
    static_assert(std::is_same_v<decltype(std::declval<FPose&>().Tx()), float*>);
    static_assert(std::is_same_v<decltype(std::declval<const FPose&>().Tx()), const float*>);
    static_assert(std::is_same_v<decltype(std::declval<FPose&>().Rw()), float*>);
    static_assert(std::is_same_v<decltype(std::declval<const FPose&>().Rw()), const float*>);

    constexpr float AdditivePositionTolerance = 1e-4f;
    constexpr float AdditiveScaleTolerance    = 1e-4f;
    constexpr float AdditiveAngleTolerance    = 0.05f;

    void MakeAdditiveTestChain(FSkeletonResource& Skeleton, std::initializer_list<const char*> BoneNames)
    {
        int32 Parent = Constants::kIndexNone;
        for (const char* Name : BoneNames)
        {
            FSkeletonResource::FBoneInfo Bone;
            Bone.Name           = FName(Name);
            Bone.ParentIndex    = Parent;
            Bone.InvBindMatrix  = FMatrix4::Identity();
            Bone.LocalTransform = AnimPose::ComposeTRS(FVector3(0.0f, 0.25f, 0.0f), FQuat::Identity(), FVector3(1.0f));

            Skeleton.BoneNameToIndex[Bone.Name] = Skeleton.Bones.Num();
            Parent = Skeleton.Bones.Num();
            Skeleton.Bones.Add(Bone);
        }

        Skeleton.BuildBindPoseCache();
    }

    float AdditiveAngleDegrees(const FQuat& A, const FQuat& B)
    {
        const FQuat Delta = A * Math::Conjugate(B);
        return Math::Degrees(2.0f * std::atan2(Math::Length(FVector3(Delta.x, Delta.y, Delta.z)), Math::Abs(Delta.w)));
    }

    FQuat AdditiveComponentRotation(const FPose& Pose, const FSkeletonResource& Skeleton, int32 BoneIndex)
    {
        int32 Chain[16];
        int32 Length = 0;
        for (int32 Cursor = BoneIndex; Cursor >= 0; Cursor = Skeleton.GetBone(Cursor).ParentIndex)
        {
            Chain[Length++] = Cursor;
        }

        FQuat Result = FQuat::Identity();
        for (int32 i = Length - 1; i >= 0; --i)
        {
            Result = Result * Pose.GetRotation(Chain[i]);
        }
        return Result;
    }

    void ExpectAdditivePosesMatch(const FPose& Actual, const FPose& Expected)
    {
        ASSERT_EQ(Actual.GetNumBones(), Expected.GetNumBones());
        for (int32 i = 0; i < Actual.GetNumBones(); ++i)
        {
            EXPECT_NEAR(Math::Length(Actual.GetTranslation(i) - Expected.GetTranslation(i)), 0.0f, AdditivePositionTolerance) << "bone " << i;
            EXPECT_NEAR(Math::Length(Actual.GetScale(i) - Expected.GetScale(i)), 0.0f, AdditiveScaleTolerance) << "bone " << i;
            EXPECT_NEAR(AdditiveAngleDegrees(Actual.GetRotation(i), Expected.GetRotation(i)), 0.0f, AdditiveAngleTolerance) << "bone " << i;
        }
    }

    // Differs from bind on every channel, so a round trip cannot pass by accident.
    FPose MakeAdditiveTestPose(const FSkeletonResource& Skeleton, float Seed)
    {
        FPose Pose;
        Pose.ResetToBindPose(&Skeleton);
        for (int32 i = 0; i < Pose.GetNumBones(); ++i)
        {
            const float Scaled = Seed * (float)(i + 1);
            Pose.SetTranslation(i, Pose.GetTranslation(i) + FVector3(0.11f * Scaled, -0.07f * Scaled, 0.19f * Scaled));
            Pose.SetRotation(i, Math::Normalize(FQuat(FVector3(Math::Radians(17.0f * Scaled),
                                                               Math::Radians(-23.0f * Scaled),
                                                               Math::Radians(9.0f * Scaled))) * Pose.GetRotation(i)));
            Pose.SetScale(i, Pose.GetScale(i) * FVector3(1.0f + 0.05f * Scaled, 1.0f - 0.03f * Scaled, 1.0f + 0.08f * Scaled));
        }
        return Pose;
    }

    FAnimationChannel MakeAdditiveTestChannel(const FName& Bone, FAnimationChannel::ETargetPath Path, float Duration, uint32 NumKeys)
    {
        FAnimationChannel Channel;
        Channel.TargetBone = Bone;
        Channel.TargetPath = Path;
        for (uint32 i = 0; i < NumKeys; ++i)
        {
            Channel.Timestamps.Add(Duration * (float)i / (float)(NumKeys - 1));
        }
        return Channel;
    }

    void AddAdditiveRotationSweep(FAnimationResource& Resource, const FName& Bone, float Duration, uint32 NumKeys, float SweepDegrees)
    {
        FAnimationChannel Channel = MakeAdditiveTestChannel(Bone, FAnimationChannel::ETargetPath::Rotation, Duration, NumKeys);
        for (uint32 i = 0; i < NumKeys; ++i)
        {
            const float Angle = Math::Radians(SweepDegrees) * (float)i / (float)(NumKeys - 1);
            Channel.Rotations.Emplace(FVector3(Angle, Angle * 0.5f, -Angle * 0.25f));
        }
        Resource.Channels.Add(Channel);
    }

    void AddAdditiveTranslationSweep(FAnimationResource& Resource, const FName& Bone, float Duration, uint32 NumKeys, const FVector3& Travel)
    {
        FAnimationChannel Channel = MakeAdditiveTestChannel(Bone, FAnimationChannel::ETargetPath::Translation, Duration, NumKeys);
        for (uint32 i = 0; i < NumKeys; ++i)
        {
            Channel.Translations.Add(Travel * ((float)i / (float)(NumKeys - 1)));
        }
        Resource.Channels.Add(Channel);
    }

    CAnimation* MakeAdditiveTestClip(float Duration, float SweepDegrees, const FVector3& Travel)
    {
        CAnimation* Clip = NewObjectUnowned<CAnimation>();
        FAnimationResource& Resource = *Clip->GetAnimationResource();
        Resource.Duration = Duration;

        AddAdditiveRotationSweep(Resource, FName("Root"), Duration, 31, SweepDegrees);
        AddAdditiveTranslationSweep(Resource, FName("Root"), Duration, 31, Travel);
        AddAdditiveRotationSweep(Resource, FName("Spine"), Duration, 31, -SweepDegrees * 0.6f);
        AddAdditiveRotationSweep(Resource, FName("Hand"), Duration, 31, SweepDegrees * 1.4f);

        AnimCompression::Build(Resource);
        return Clip;
    }
}

TEST(AnimAdditive, LocalSpaceRoundTripsAgainstBindPose)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    const FPose Source = MakeAdditiveTestPose(Skeleton, 1.0f);

    FPose Delta;
    AnimPose::MakeAdditive(Source, &Skeleton, Delta);
    EXPECT_EQ(Delta.AdditiveSpace, EPoseAdditiveSpace::LocalSpace);

    FPose Bind;
    Bind.ResetToBindPose(&Skeleton);

    FPose Result;
    AnimPose::ApplyAdditive(Bind, Delta, 1.0f, Result);
    ExpectAdditivePosesMatch(Result, Source);
    EXPECT_EQ(Result.AdditiveSpace, EPoseAdditiveSpace::None);
}

TEST(AnimAdditive, LocalSpaceRoundTripsAgainstAnArbitraryBase)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    const FPose Base   = MakeAdditiveTestPose(Skeleton, 0.4f);
    const FPose Source = MakeAdditiveTestPose(Skeleton, 1.3f);

    FPose Delta;
    AnimPose::MakeAdditiveFromBase(Source, Base, Delta);
    EXPECT_EQ(Delta.AdditiveSpace, EPoseAdditiveSpace::LocalSpace);

    FPose Result;
    AnimPose::ApplyAdditive(Base, Delta, 1.0f, Result);
    ExpectAdditivePosesMatch(Result, Source);
}

TEST(AnimAdditive, MeshSpaceRoundTripsAgainstItsOwnBase)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    const FPose Base   = MakeAdditiveTestPose(Skeleton, 0.4f);
    const FPose Source = MakeAdditiveTestPose(Skeleton, 1.3f);

    FPose Delta;
    AnimPose::MakeAdditiveMeshSpace(Source, Base, &Skeleton, Delta);
    EXPECT_EQ(Delta.AdditiveSpace, EPoseAdditiveSpace::MeshSpace);

    FPose Result;
    AnimPose::ApplyAdditiveMeshSpace(Base, Delta, 1.0f, &Skeleton, Result);
    ExpectAdditivePosesMatch(Result, Source);
}

// The local-space half proves the two modes really differ, not just that mesh space is self-consistent.
TEST(AnimAdditive, MeshSpaceDeltaIsIndependentOfTheBaseParentChain)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });
    const int32 Hand = Skeleton.FindBoneIndex(FName("Hand"));

    FPose BaseA;
    BaseA.ResetToBindPose(&Skeleton);

    FPose BaseB = BaseA;
    BaseB.SetRotation(0, FQuat(FVector3(0.0f, 0.0f, Math::Radians(50.0f))) * BaseB.GetRotation(0));

    FPose Aimed = BaseA;
    Aimed.SetRotation(Hand, FQuat(FVector3(Math::Radians(30.0f), 0.0f, 0.0f)) * Aimed.GetRotation(Hand));

    FPose MeshDelta;
    AnimPose::MakeAdditiveMeshSpace(Aimed, BaseA, &Skeleton, MeshDelta);

    FPose MeshOnA, MeshOnB;
    AnimPose::ApplyAdditiveMeshSpace(BaseA, MeshDelta, 1.0f, &Skeleton, MeshOnA);
    AnimPose::ApplyAdditiveMeshSpace(BaseB, MeshDelta, 1.0f, &Skeleton, MeshOnB);

    const FQuat MeshTurnOnA = AdditiveComponentRotation(MeshOnA, Skeleton, Hand) * Math::Conjugate(AdditiveComponentRotation(BaseA, Skeleton, Hand));
    const FQuat MeshTurnOnB = AdditiveComponentRotation(MeshOnB, Skeleton, Hand) * Math::Conjugate(AdditiveComponentRotation(BaseB, Skeleton, Hand));
    EXPECT_NEAR(AdditiveAngleDegrees(MeshTurnOnA, MeshTurnOnB), 0.0f, AdditiveAngleTolerance);

    FPose LocalDelta;
    AnimPose::MakeAdditiveFromBase(Aimed, BaseA, LocalDelta);

    FPose LocalOnA, LocalOnB;
    AnimPose::ApplyAdditive(BaseA, LocalDelta, 1.0f, LocalOnA);
    AnimPose::ApplyAdditive(BaseB, LocalDelta, 1.0f, LocalOnB);

    const FQuat LocalTurnOnA = AdditiveComponentRotation(LocalOnA, Skeleton, Hand) * Math::Conjugate(AdditiveComponentRotation(BaseA, Skeleton, Hand));
    const FQuat LocalTurnOnB = AdditiveComponentRotation(LocalOnB, Skeleton, Hand) * Math::Conjugate(AdditiveComponentRotation(BaseB, Skeleton, Hand));
    EXPECT_GT(AdditiveAngleDegrees(LocalTurnOnA, LocalTurnOnB), 1.0f);
}

TEST(AnimAdditive, ZeroAlphaLeavesTheBaseAlone)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    const FPose Base   = MakeAdditiveTestPose(Skeleton, 0.4f);
    const FPose Source = MakeAdditiveTestPose(Skeleton, 1.3f);

    FPose LocalDelta, MeshDelta;
    AnimPose::MakeAdditiveFromBase(Source, Base, LocalDelta);
    AnimPose::MakeAdditiveMeshSpace(Source, Base, &Skeleton, MeshDelta);

    FPose Result;
    AnimPose::ApplyAdditive(Base, LocalDelta, 0.0f, Result);
    ExpectAdditivePosesMatch(Result, Base);

    AnimPose::ApplyAdditiveMeshSpace(Base, MeshDelta, 0.0f, &Skeleton, Result);
    ExpectAdditivePosesMatch(Result, Base);
}

TEST(AnimAdditive, ApplyAdditivePoseDispatchesOnTheDeltaSpace)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    const FPose Base   = MakeAdditiveTestPose(Skeleton, 0.4f);
    const FPose Source = MakeAdditiveTestPose(Skeleton, 1.3f);

    FPose MeshDelta;
    AnimPose::MakeAdditiveMeshSpace(Source, Base, &Skeleton, MeshDelta);

    FPose Dispatched, Explicit;
    AnimPose::ApplyAdditivePose(Base, MeshDelta, 0.6f, &Skeleton, Dispatched);
    AnimPose::ApplyAdditiveMeshSpace(Base, MeshDelta, 0.6f, &Skeleton, Explicit);
    ExpectAdditivePosesMatch(Dispatched, Explicit);

    FPose LocalDelta;
    AnimPose::MakeAdditiveFromBase(Source, Base, LocalDelta);
    AnimPose::ApplyAdditivePose(Base, LocalDelta, 0.6f, &Skeleton, Dispatched);
    AnimPose::ApplyAdditive(Base, LocalDelta, 0.6f, Explicit);
    ExpectAdditivePosesMatch(Dispatched, Explicit);
}

// A non-identity delta past the cut would drag those bones off the base pose.
TEST(AnimAdditive, BonesPastTheLODCutCarryAnIdentityDelta)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    const FPose Base   = MakeAdditiveTestPose(Skeleton, 0.4f);
    const FPose Source = MakeAdditiveTestPose(Skeleton, 1.3f);

    FPose Delta;
    AnimPose::MakeAdditiveFromBase(Source, Base, Delta, 2);

    EXPECT_NEAR(Math::Length(Delta.GetTranslation(2)), 0.0f, AdditivePositionTolerance);
    EXPECT_NEAR(AdditiveAngleDegrees(Delta.GetRotation(2), FQuat::Identity()), 0.0f, AdditiveAngleTolerance);
    EXPECT_NEAR(Math::Length(Delta.GetScale(2) - FVector3(1.0f)), 0.0f, AdditiveScaleTolerance);

    FPose Result;
    AnimPose::ApplyAdditive(Base, Delta, 1.0f, Result);
    EXPECT_NEAR(AdditiveAngleDegrees(Result.GetRotation(2), Base.GetRotation(2)), 0.0f, AdditiveAngleTolerance);
}

TEST(AnimAdditiveSampling, RefPoseBaseSamplesTheDeltaAgainstBind)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    CAnimation* Clip = MakeAdditiveTestClip(1.0f, 40.0f, FVector3(0.0f, 0.0f, 2.0f));

    FPose Raw;
    Clip->SampleLocalPose(0.5f, &Skeleton, Raw);
    EXPECT_EQ(Raw.AdditiveSpace, EPoseAdditiveSpace::None);

    Clip->AdditiveAnimType = EAdditiveAnimType::LocalSpace;

    FPose Delta;
    Clip->SampleLocalPose(0.5f, &Skeleton, Delta);
    EXPECT_EQ(Delta.AdditiveSpace, EPoseAdditiveSpace::LocalSpace);

    FPose Bind;
    Bind.ResetToBindPose(&Skeleton);

    FPose Result;
    AnimPose::ApplyAdditivePose(Bind, Delta, 1.0f, &Skeleton, Result);
    ExpectAdditivePosesMatch(Result, Raw);
}

TEST(AnimAdditiveSampling, AnimFrameBaseSubtractsOneFrameOfTheBaseClip)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    CAnimation* BaseClip = MakeAdditiveTestClip(1.0f, 25.0f, FVector3(0.0f, 0.0f, 1.0f));
    CAnimation* Clip     = MakeAdditiveTestClip(1.0f, 40.0f, FVector3(0.0f, 0.0f, 2.0f));

    Clip->AdditiveAnimType      = EAdditiveAnimType::LocalSpace;
    Clip->AdditiveBasePoseType  = EAdditiveBasePoseType::AnimFrame;
    Clip->AdditiveBaseAnimation = BaseClip;
    Clip->AdditiveBaseFrameTime = 0.25f;

    FPose Raw;
    Clip->SampleRawLocalPose(0.7f, &Skeleton, Raw);

    FPose BaseFrame;
    BaseClip->SampleRawLocalPose(0.25f, &Skeleton, BaseFrame);

    FPose Delta;
    Clip->SampleLocalPose(0.7f, &Skeleton, Delta);

    FPose Result;
    AnimPose::ApplyAdditivePose(BaseFrame, Delta, 1.0f, &Skeleton, Result);
    ExpectAdditivePosesMatch(Result, Raw);
}

TEST(AnimAdditiveSampling, AnimScaledBaseFollowsTheBaseClipOverTime)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    CAnimation* BaseClip = MakeAdditiveTestClip(2.0f, 25.0f, FVector3(0.0f, 0.0f, 1.0f));
    CAnimation* Clip     = MakeAdditiveTestClip(1.0f, 40.0f, FVector3(0.0f, 0.0f, 2.0f));

    Clip->AdditiveAnimType      = EAdditiveAnimType::LocalSpace;
    Clip->AdditiveBasePoseType  = EAdditiveBasePoseType::AnimScaled;
    Clip->AdditiveBaseAnimation = BaseClip;

    // Half way through the 1s clip maps to half way through the 2s base clip.
    FPose Base;
    BaseClip->SampleRawLocalPose(1.0f, &Skeleton, Base);

    FPose Raw;
    Clip->SampleRawLocalPose(0.5f, &Skeleton, Raw);

    FPose Delta;
    Clip->SampleLocalPose(0.5f, &Skeleton, Delta);

    FPose Result;
    AnimPose::ApplyAdditivePose(Base, Delta, 1.0f, &Skeleton, Result);
    ExpectAdditivePosesMatch(Result, Raw);
}

TEST(AnimAdditiveSampling, MeshSpaceClipStampsMeshSpaceOnItsDelta)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    CAnimation* Clip = MakeAdditiveTestClip(1.0f, 40.0f, FVector3(0.0f, 0.0f, 2.0f));
    Clip->AdditiveAnimType = EAdditiveAnimType::MeshSpace;

    FPose Raw;
    Clip->SampleRawLocalPose(0.5f, &Skeleton, Raw);

    FPose Delta;
    Clip->SampleLocalPose(0.5f, &Skeleton, Delta);
    EXPECT_EQ(Delta.AdditiveSpace, EPoseAdditiveSpace::MeshSpace);

    FPose Bind;
    Bind.ResetToBindPose(&Skeleton);

    FPose Result;
    AnimPose::ApplyAdditivePose(Bind, Delta, 1.0f, &Skeleton, Result);
    ExpectAdditivePosesMatch(Result, Raw);
}

// A base clip pointing back at the additive clip would recurse forever.
TEST(AnimAdditiveSampling, SelfReferencingBaseFallsBackToTheRefPose)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestChain(Skeleton, { "Root", "Spine", "Hand" });

    CAnimation* Clip = MakeAdditiveTestClip(1.0f, 40.0f, FVector3(0.0f, 0.0f, 2.0f));
    Clip->AdditiveAnimType      = EAdditiveAnimType::LocalSpace;
    Clip->AdditiveBasePoseType  = EAdditiveBasePoseType::AnimFrame;
    Clip->AdditiveBaseAnimation = Clip;

    EXPECT_EQ(Clip->GetAdditiveBaseAnimation(), nullptr);

    FPose Delta;
    Clip->SampleLocalPose(0.5f, &Skeleton, Delta);

    FPose Bind;
    Bind.ResetToBindPose(&Skeleton);

    FPose Raw;
    Clip->SampleRawLocalPose(0.5f, &Skeleton, Raw);

    FPose Result;
    AnimPose::ApplyAdditivePose(Bind, Delta, 1.0f, &Skeleton, Result);
    ExpectAdditivePosesMatch(Result, Raw);
}

namespace
{
    // A branching skeleton, so parents sit both inside and outside the 8-bone blocks the mesh-space apply runs in.
    void MakeAdditiveTestTree(FSkeletonResource& Skeleton, int32 Count)
    {
        for (int32 i = 0; i < Count; ++i)
        {
            FSkeletonResource::FBoneInfo Bone;
            Bone.Name           = FName(Lumina::Format("Bone{}", i));
            Bone.ParentIndex    = i == 0 ? Constants::kIndexNone : i - 1 - (i * 5) % Math::Min(i, 9);
            Bone.InvBindMatrix  = FMatrix4::Identity();
            Bone.LocalTransform = AnimPose::ComposeTRS(FVector3(0.0f, 0.25f, 0.0f), FQuat::Identity(), FVector3(1.0f));
            Skeleton.BoneNameToIndex[Bone.Name] = Skeleton.Bones.Num();
            Skeleton.Bones.Add(Bone);
        }
        Skeleton.BuildBindPoseCache();
    }

    // The per-bone formula the vectorized apply has to reproduce.
    FPose ApplyMeshSpaceReference(const FPose& Base, const FPose& Delta, float Alpha, const FSkeletonResource& Skeleton, int32 Active)
    {
        FPose Out = Base;
        TVector<FQuat> BaseComponent((size_t)Active);
        TVector<FQuat> NewComponent((size_t)Active);
        for (int32 i = 0; i < Active; ++i)
        {
            const int32 Parent = Skeleton.GetBone(i).ParentIndex;
            BaseComponent[i] = Parent >= 0 ? BaseComponent[Parent] * Base.GetRotation(i) : Base.GetRotation(i);
            FQuat Scaled = Delta.GetRotation(i);
            if (Scaled.w < 0.0f)
            {
                Scaled = -Scaled;
            }
            NewComponent[i] = Math::Slerp(FQuat::Identity(), Scaled, Alpha) * BaseComponent[i];
            const FQuat Local = Parent >= 0 ? Math::Conjugate(NewComponent[Parent]) * NewComponent[i] : NewComponent[i];
            Out.SetTranslation(i, Base.GetTranslation(i) + Alpha * Delta.GetTranslation(i));
            Out.SetRotation(i, Math::Normalize(Local));
            Out.SetScale(i, Base.GetScale(i) * Math::Mix(FVector3(1.0f), Delta.GetScale(i), Alpha));
        }
        return Out;
    }
}

// Full 8-bone blocks, a scalar tail and an aliased output with inactive tail bones must all match the per-bone formula.
TEST(AnimAdditive, MeshSpaceApplyMatchesThePerBoneFormulaOnAWideSkeleton)
{
    FSkeletonResource Skeleton;
    MakeAdditiveTestTree(Skeleton, 37);
    const FPose Base   = MakeAdditiveTestPose(Skeleton, 0.4f);
    const FPose Source = MakeAdditiveTestPose(Skeleton, 1.3f);

    FPose Delta;
    AnimPose::MakeAdditiveMeshSpace(Source, Base, &Skeleton, Delta);

    for (int32 Active : { 37, 21 })
    {
        FPose Result = Base;
        AnimPose::ApplyAdditiveMeshSpace(Result, Delta, 0.6f, &Skeleton, Result, Active);
        ExpectAdditivePosesMatch(Result, ApplyMeshSpaceReference(Base, Delta, 0.6f, Skeleton, Active));
    }
}
