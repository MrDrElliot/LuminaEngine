#include "RuntimePCH.h"
#include "BoneSpringComponent.h"
#include "Assets/AssetTypes/Animation/BoneSprings/BoneSpringProfile.h"

namespace Lumina
{
    namespace
    {
        // Faster than this between two poses is a teleport, which restarts the springs instead of flinging every limb.
        constexpr float kTeleportSpeed = 50.0f;

        // A longer gap, such as a mesh that went unseen for a while, also restarts the springs.
        constexpr float kMaxStep = 0.25f;
    }

    void SBoneSpringComponent::AddImpulse(const FName& Bone, const FVector3& Velocity)
    {
        PendingImpulses.Add(FBoneSpringImpulse{ Bone, Velocity });
    }

    bool SBoneSpringComponent::IsActive() const
    {
        return (bEnabled && Profile.IsValid()) || BlendAlpha > 0.0f;
    }

    void SBoneSpringComponent::ApplyToPose(const FSkeletonResource& Skeleton, TSpan<FMatrix4> SkinningMatrices, const FTransform* World,
                                           const FBoneSpringFrame& Frame, TVector<Anim::FBoneSpringDelta>& Scratch)
    {
        const float Elapsed = LastTime < 0.0 || Frame.bFrozen ? 0.0f : (float)(Frame.Now - LastTime);
        LastTime = Frame.Now;

        const bool bWanted = bEnabled && Profile.IsValid();
        CBoneSpringProfile* Source = Profile.Get();
        if (Source == nullptr || (!bWanted && BlendAlpha <= 0.0f))
        {
            BlendAlpha  = 0.0f;
            bNeedsReset = true;
            PendingImpulses.Reset();
            return;
        }

        if (!Rig || Rig->Skeleton != &Skeleton || Rig->BindPoseGeneration != Skeleton.BindPoseGeneration
            || Rig->ProfileGeneration != Source->GetGeneration())
        {
            Rig = Source->ResolveRig(Skeleton);
            BoneStates.SetNum(Rig->SimBones.Num());
            bNeedsReset = true;
        }
        if (Rig->IsEmpty() || (int32)SkinningMatrices.Num() != Rig->NumBones)
        {
            return;
        }

        const float BlendRate = BlendTime > 0.0f ? Math::Min(Elapsed, kMaxStep) / BlendTime : 1.0f;
        BlendAlpha = Math::Clamp(BlendAlpha + (bWanted ? BlendRate : -BlendRate), 0.0f, 1.0f);

        const FTransform EntityWorld = World != nullptr ? *World : FTransform();
        const FVector3 Location = EntityWorld.GetLocation();
        const FVector3 Motion = Location - LastLocation;
        const float MaxTravel = kTeleportSpeed * Math::Max(Elapsed, 1.0f / 60.0f);
        LastLocation = Location;

        Anim::FBoneSpringStep Step;
        Step.DeltaTime      = Math::Min(Elapsed, kMaxStep);
        Step.Weight         = Weight * Math::SmoothStep(0.0f, 1.0f, BlendAlpha);
        Step.StiffnessScale = StiffnessScale;
        Step.EntityRotation = EntityWorld.GetRotation();
        Step.EntityScale    = EntityWorld.GetScale().x;
        Step.EntityMotion   = Motion;
        Step.Gravity        = Frame.Gravity;
        Step.bReset         = bNeedsReset || Math::LengthSquared(Motion) > MaxTravel * MaxTravel || Elapsed > kMaxStep;
        bNeedsReset = false;

        if (!Step.bReset && Step.DeltaTime > 0.0f)
        {
            for (const FBoneSpringImpulse& Impulse : PendingImpulses)
            {
                if (Impulse.Bone.IsNone())
                {
                    for (Anim::FBoneSpringState& State : BoneStates)
                    {
                        State.Velocity += Impulse.Velocity;
                    }
                    continue;
                }
                const int32 Bone = Skeleton.FindBoneIndex(Impulse.Bone);
                if (Bone != Constants::kIndexNone)
                {
                    Rig->ForEachImpulseTarget(Skeleton, Bone, [&](int32 Sim) { BoneStates[Sim].Velocity += Impulse.Velocity; });
                }
            }
            PendingImpulses.Reset();
        }

        if (Scratch.Num() < Rig->SimBones.Num())
        {
            Scratch.SetNum(Rig->SimBones.Num());
        }
        Anim::SolveBoneSprings(*Rig, BoneStates, Scratch, SkinningMatrices, Step);
    }
}
