#include "RuntimePCH.h"
#include "BoneSpringProfile.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Core/Threading/Thread.h"

namespace Lumina
{
    void CBoneSpringProfile::PostLoad()
    {
        Super::PostLoad();
        InvalidateRigs();
    }

    void CBoneSpringProfile::PostPropertyChange(FProperty* ChangedProperty)
    {
        Super::PostPropertyChange(ChangedProperty);
        InvalidateRigs();
    }

    // Characters holding an old rig keep it alive until they see the new generation and resolve again.
    void CBoneSpringProfile::InvalidateRigs()
    {
        FScopeLock Lock(RigLock);
        Rigs.Reset();
        Generation.fetch_add(1, std::memory_order_relaxed);
    }

    TSharedPtr<const Anim::FBoneSpringRig> CBoneSpringProfile::ResolveRig(const FSkeletonResource& InSkeleton)
    {
        FScopeLock Lock(RigLock);
        const uint32 Current = GetGeneration();
        for (const TSharedPtr<const Anim::FBoneSpringRig>& Rig : Rigs)
        {
            if (Rig->Skeleton == &InSkeleton && Rig->BindPoseGeneration == InSkeleton.BindPoseGeneration && Rig->ProfileGeneration == Current)
            {
                return Rig;
            }
        }

        TVector<Anim::FBoneSpringRig::FBoneRequest> Requests;
        Requests.Reserve(Bones.Num());
        for (const SBoneSpringSettings& Settings : Bones)
        {
            const int32 BoneIndex = InSkeleton.FindBoneIndex(Settings.Bone);
            if (BoneIndex == Constants::kIndexNone)
            {
                continue;
            }

            Anim::FBoneSpringRig::FBoneRequest& Request = Requests.AddDefaultedGetRef();
            Request.Bone                = BoneIndex;
            Request.bIncludeChildren    = Settings.bIncludeChildren;
            Request.Spring.Frequency    = Settings.Stiffness;
            Request.Spring.DampingRatio = Settings.Damping;
            Request.Spring.GravityScale = Settings.GravityScale;
            Request.Spring.MaxAngle     = Math::Radians(Settings.MaxAngle);
            Request.Spring.MaxTwist     = Math::Radians(Settings.MaxTwist);
            Request.Spring.Weight       = Settings.Weight;
        }

        TSharedPtr<Anim::FBoneSpringRig> Rig = MakeShared<Anim::FBoneSpringRig>();
        Rig->Build(InSkeleton, Requests);
        Rig->ProfileGeneration = Current;

        // Rigs of a replaced skeleton are dropped here, since nothing resolves against them again.
        Rigs.RemoveAll([&InSkeleton](const TSharedPtr<const Anim::FBoneSpringRig>& Old) { return Old->Skeleton == &InSkeleton; });
        Rigs.Add(Rig);
        return Rig;
    }
}
