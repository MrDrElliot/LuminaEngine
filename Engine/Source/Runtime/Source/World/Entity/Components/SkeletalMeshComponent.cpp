#include "RuntimePCH.h"
#include "SkeletalMeshComponent.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Animation/SkeletalMeshUtils.h"
#include "Renderer/SkeletonResource.h"


namespace Lumina
{
    uint32 SSkeletalMeshComponent::GetNumMaterialSlots() const
    {
        return Math::Max((uint32)MaterialOverrides.Num(), SkeletalMesh.IsValid() ? SkeletalMesh->GetNumMaterials() : 0u);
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

    TVector<FName> SSkeletalMeshComponent::GetMorphTargetNames() const
    {
        return SkeletalMesh.IsValid() ? SkeletalMesh->GetMorphTargetNames() : TVector<FName>();
    }

    void SSkeletalMeshComponent::SetMorphWeight(const FName& Target, float Weight)
    {
        MorphWeights.Set(Target, Weight);
    }

    float SSkeletalMeshComponent::GetMorphWeight(const FName& Target) const
    {
        const FMeshResource* Resource = SkeletalMesh.IsValid() ? SkeletalMesh->TryGetMeshResource() : nullptr;
        const int32 Index = Resource != nullptr ? Resource->Morphs.Find(Target) : Constants::kIndexNone;
        if (Index == Constants::kIndexNone)
        {
            return 0.0f;
        }
        TInlineVector<float, 128> Weights;
        Weights.SetNum(Resource->Morphs.Targets.Num());
        ResolveMorphWeights(Resource->Morphs, Weights);
        return Weights[Index];
    }

    void SSkeletalMeshComponent::ClearMorphWeight(const FName& Target)
    {
        MorphWeights.Remove(Target);
    }

    void SSkeletalMeshComponent::ClearMorphWeights()
    {
        MorphWeights.Entries.Reset();
    }

    bool SSkeletalMeshComponent::ApplyMorphPose(const FName& Pose, float Amount)
    {
        const SMorphPose* Found = SkeletalMesh.IsValid() ? SkeletalMesh->FindMorphPose(Pose) : nullptr;
        if (Found == nullptr)
        {
            return false;
        }
        for (const SMorphTargetWeight& Part : Found->Weights.Entries)
        {
            SetMorphWeight(Part.Target, Part.Weight * Amount);
        }
        return true;
    }

    void SSkeletalMeshComponent::ResolveMorphWeights(const FMorphTargetSet& Morphs, TSpan<float> OutWeights) const
    {
        for (int32 i = 0; i < OutWeights.Num(); ++i)
        {
            OutWeights[i] = AnimatedMorphs.IsValidIndex(i) ? AnimatedMorphs[i] : 0.0f;
        }
        int32 Next = 0;
        for (const SMorphTargetWeight& Held : MorphWeights.Entries)
        {
            const int32 Index = Morphs.Find(Held.Target, Next);
            if (Index != Constants::kIndexNone)
            {
                OutWeights[Index] = Held.Weight;
                Next = Index + 1;
            }
        }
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
