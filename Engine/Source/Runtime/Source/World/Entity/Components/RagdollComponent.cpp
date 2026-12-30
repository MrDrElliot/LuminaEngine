#include "RuntimePCH.h"
#include "RagdollComponent.h"
#include "Animation/BindPose.h"
#include "Animation/Pose.h"
#include "Renderer/SkeletonResource.h"

// Included here only so TSharedPtr<FPhysicsRagdollHandle> has a complete type for its special members;
#include "Physics/API/Box3D/Box3DRagdollHandle.h"

namespace Lumina
{
    SRagdollComponent::SRagdollComponent() = default;
    SRagdollComponent::~SRagdollComponent() = default;
    SRagdollComponent::SRagdollComponent(const SRagdollComponent&) = default;
    SRagdollComponent& SRagdollComponent::operator=(const SRagdollComponent&) = default;
    SRagdollComponent::SRagdollComponent(SRagdollComponent&&) noexcept = default;
    SRagdollComponent& SRagdollComponent::operator=(SRagdollComponent&&) noexcept = default;

    void SRagdollComponent::EaseOntoAnimation(const FSkeletonResource& Skeleton, TVector<FMatrix4>& SkinningMatrices, const FMatrix4& EntityToWorld, float DeltaTime)
    {
        const int32 NumBones = Skeleton.GetNumBones();
        if (RecoverTime <= 0.0f || LeftPose.Num() != NumBones || SkinningMatrices.Num() != NumBones)
        {
            RecoverLeft = 0.0f;
            return;
        }
        const float Alpha = Math::SmoothStep(0.0f, 1.0f, 1.0f - RecoverLeft / RecoverTime);
        const FMatrix4 WorldToEntity = Math::Inverse(EntityToWorld);
        for (int32 Bone = 0; Bone < NumBones; ++Bone)
        {
            FVector3 From, To, FromScale, ToScale;
            FQuat FromTurn, ToTurn;
            AnimPose::DecomposeTRS(WorldToEntity * LeftPose[Bone], From, FromTurn, FromScale);
            AnimPose::DecomposeTRS(SkinningMatrices[Bone] * AnimPose::GetBindGlobalMatrix(&Skeleton, Bone), To, ToTurn, ToScale);
            SkinningMatrices[Bone] = AnimPose::ComposeTRS(Math::Mix(From, To, Alpha), Math::Slerp(FromTurn, ToTurn, Alpha), Math::Mix(FromScale, ToScale, Alpha)) * Skeleton.GetBone(Bone).InvBindMatrix;
        }
        RecoverLeft -= DeltaTime;
    }
}
