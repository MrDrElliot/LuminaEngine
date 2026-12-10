#include "RuntimePCH.h"
#include "SkeletalMeshComponent.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Animation/SkeletalMeshUtils.h"
#include "Renderer/SkeletonResource.h"


namespace Lumina
{
    CMaterialInstance* SSkeletalMeshComponent::CreateDynamicMaterialInstance(uint32 Slot)
    {
        const TStrongObjectPtr<CMaterialInstance> Dynamic = MeshComponentUtils::MakeDynamicMaterialInstance(GetMaterialForSlot(Slot));
        if (Dynamic != nullptr)
        {
            SetMaterialAtSlot(Dynamic.Get(), Slot);
        }
        return Dynamic.Get();
    }

    CMaterialInterface* SSkeletalMeshComponent::GetMaterialForSlot(uint32 Slot) const
    {
        if (Slot < static_cast<uint32>(MaterialOverrides.Num()))
        {
            if (CMaterialInterface* Interface = MaterialOverrides[Slot].Get())
            {
                return Interface;
            }
        }
        
        if (SkeletalMesh.IsValid())
        {
            return SkeletalMesh->GetMaterialAtSlot(Slot);
        }

        return nullptr;
    }

    void SSkeletalMeshComponent::SetBoneOverride(const FName& Bone, const FTransform& Transform, bool bComponentSpace, bool bAdditive, float Alpha)
    {
        SBoneOverride* Override = BoneOverrides.FindByPredicate([&](const SBoneOverride& Existing) { return Existing.Bone == Bone; });
        if (Override == nullptr)
        {
            Override = &BoneOverrides.EmplaceGetRef();
            Override->Bone = Bone;
        }
        Override->Transform       = Transform;
        Override->bComponentSpace = bComponentSpace;
        Override->bAdditive       = bAdditive;
        Override->Alpha           = Alpha;
    }

    void SSkeletalMeshComponent::ClearBoneOverride(const FName& Bone)
    {
        BoneOverrides.RemoveAll([&](const SBoneOverride& Existing) { return Existing.Bone == Bone; });
    }

    FTransform SSkeletalMeshComponent::GetBoneTransform(const FName& Bone) const
    {
        const FSkeletonResource* Skeleton = SkeletalUtils::GetSkeleton(*this);
        FMatrix4 Matrix(1.0f);
        if (Skeleton != nullptr)
        {
            SkeletalUtils::GetBoneComponentTransform(*this, Skeleton->FindBoneIndex(Bone), Matrix);
        }
        return FTransform(Matrix);
    }

    SAABB SSkeletalMeshComponent::GetAABB() const
    {
        return SkeletalMesh ? SkeletalMesh->GetAABB() : SAABB();
    }
}
