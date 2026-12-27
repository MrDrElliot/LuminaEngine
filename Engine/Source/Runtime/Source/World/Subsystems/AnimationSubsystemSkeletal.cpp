#include "RuntimePCH.h"

#include "World/Subsystems/AnimationSubsystem.h"

#include "Animation/Pose.h"
#include "Animation/SkeletalMeshUtils.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/FollowerPoseComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/SocketAttachmentComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/World.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina
{
    namespace
    {
        ECS::FRegistry* RegistryOf(CWorld* World)
        {
            return World != nullptr ? &World->GetEntityRegistry() : nullptr;
        }

        const FSkeletonResource* SkeletonOf(CWorld* World, ECS::FEntity Entity)
        {
            ECS::FRegistry* Registry = RegistryOf(World);
            const SSkeletalMeshComponent* Mesh = Registry != nullptr && Registry->IsValid(Entity)
                ? Registry->TryGet<ECS::Read<SSkeletalMeshComponent>>(Entity) : nullptr;
            return Mesh != nullptr ? SkeletalUtils::GetSkeleton(*Mesh) : nullptr;
        }
    }

    void CAnimationSubsystem::AttachEntityToSocket(ECS::FEntity Child, ECS::FEntity Parent,
        const FName& SocketOrBone)
    {
        CWorld* World = GetWorld();
        if (World == nullptr || Child == Parent)
        {
            return;
        }

        World->EditStructure([Child, Parent, SocketOrBone](ECS::FRegistry& Registry)
        {
            if (!Registry.IsValid(Child) || !Registry.IsValid(Parent))
            {
                return;
            }

            // The socket system overwrites the local transform anyway, and the snap avoids a stale frame.
            ECS::Utils::ReparentEntity(Registry, Child, Parent, /*bPreserveWorld*/ false);

            SSocketAttachmentComponent& Attachment = Registry.EmplaceOrReplace<SSocketAttachmentComponent>(Child);
            Attachment.SocketName = SocketOrBone;

            FMatrix4 SocketTransform;
            STransformComponent* Transform = Registry.TryGet<ECS::Write<STransformComponent>>(Child);
            if (Transform && SkeletalUtils::GetEntitySocketTransform(Registry, Parent, SocketOrBone, SocketTransform))
            {
                Transform->SetTransform(FTransform(SocketTransform * Attachment.RelativeTransform.GetMatrix()));
            }
        });
    }

    void CAnimationSubsystem::DetachEntityFromSocket(ECS::FEntity Entity)
    {
        CWorld* World = GetWorld();
        if (World == nullptr)
        {
            return;
        }

        World->EditStructure([Entity](ECS::FRegistry& Registry)
        {
            if (Registry.IsValid(Entity))
            {
                Registry.Remove<SSocketAttachmentComponent>(Entity);
                ECS::Utils::ReparentEntity(Registry, Entity, ECS::NullEntity, /*bPreserveWorld*/ true);
            }
        });
    }

    bool CAnimationSubsystem::HasSocket(ECS::FEntity Entity, const FName& SocketOrBone)
    {
        ECS::FRegistry* Registry = RegistryOf(GetWorld());
        return Registry != nullptr && SkeletalUtils::EntityHasSocket(*Registry, Entity, SocketOrBone);
    }

    void CAnimationSubsystem::GetSocketNames(ECS::FEntity Entity, TVector<FName>& Out)
    {
        Out.Reset();
        if (ECS::FRegistry* Registry = RegistryOf(GetWorld()))
        {
            SkeletalUtils::GetEntitySocketNames(*Registry, Entity, Out);
        }
    }

    FTransform CAnimationSubsystem::GetSocketTransform(ECS::FEntity Entity, const FName& SocketOrBone)
    {
        ECS::FRegistry* Registry = RegistryOf(GetWorld());
        FMatrix4 SocketTransform;
        const bool bFound = Registry != nullptr
            && SkeletalUtils::GetSocketWorldTransform(*Registry, Entity, SocketOrBone, SocketTransform);
        return bFound ? FTransform(SocketTransform) : FTransform();
    }

    FVector3 CAnimationSubsystem::GetSocketLocation(ECS::FEntity Entity, const FName& SocketOrBone)
    {
        ECS::FRegistry* Registry = RegistryOf(GetWorld());
        FMatrix4 SocketTransform;
        if (Registry == nullptr
            || !SkeletalUtils::GetSocketWorldTransform(*Registry, Entity, SocketOrBone, SocketTransform))
        {
            return FVector3(0.0f);
        }
        return FVector3(SocketTransform[3]);
    }

    FQuat CAnimationSubsystem::GetSocketRotation(ECS::FEntity Entity, const FName& SocketOrBone)
    {
        ECS::FRegistry* Registry = RegistryOf(GetWorld());
        FMatrix4 SocketTransform;
        if (Registry == nullptr
            || !SkeletalUtils::GetSocketWorldTransform(*Registry, Entity, SocketOrBone, SocketTransform))
        {
            return FQuat::Identity();
        }

        FVector3 Translation; FQuat Rotation; FVector3 Scale;
        AnimPose::DecomposeTRS(SocketTransform, Translation, Rotation, Scale);
        return Rotation;
    }

    FName CAnimationSubsystem::GetBoneName(ECS::FEntity Entity, int32 BoneIndex)
    {
        const FSkeletonResource* Skeleton = SkeletonOf(GetWorld(), Entity);
        return Skeleton != nullptr && Skeleton->IsBoneIndexValid(BoneIndex) ? Skeleton->GetBone(BoneIndex).Name : FName();
    }

    int32 CAnimationSubsystem::GetBoneIndex(ECS::FEntity Entity, const FName& BoneName)
    {
        const FSkeletonResource* Skeleton = SkeletonOf(GetWorld(), Entity);
        return Skeleton != nullptr ? Skeleton->FindBoneIndex(BoneName) : Constants::kIndexNone;
    }

    void CAnimationSubsystem::GetBoneNames(ECS::FEntity Entity, TVector<FName>& Out)
    {
        Out.Reset();
        if (const FSkeletonResource* Skeleton = SkeletonOf(GetWorld(), Entity))
        {
            for (const FSkeletonResource::FBoneInfo& Bone : Skeleton->Bones)
            {
                Out.Add(Bone.Name);
            }
        }
    }

    FName CAnimationSubsystem::GetParentBone(ECS::FEntity Entity, const FName& BoneName)
    {
        const FSkeletonResource* Skeleton = SkeletonOf(GetWorld(), Entity);
        const FSkeletonResource::FBoneInfo* Parent = Skeleton != nullptr ? Skeleton->GetParentBone(Skeleton->FindBoneIndex(BoneName)) : nullptr;
        return Parent != nullptr ? Parent->Name : FName();
    }

    FName CAnimationSubsystem::FindClosestBone(ECS::FEntity Entity, FVector3 WorldLocation)
    {
        ECS::FRegistry* Registry = RegistryOf(GetWorld());
        if (Registry == nullptr)
        {
            return FName();
        }

        const int32 BoneIndex = SkeletalUtils::FindClosestBone(*Registry, Entity, WorldLocation);
        return GetBoneName(Entity, BoneIndex);
    }

    SRayResult CAnimationSubsystem::RaycastBones(ECS::FEntity Entity, FVector3 Start, FVector3 End, float Radius)
    {
        ECS::FRegistry* Registry = RegistryOf(GetWorld());
        const TOptional<SRayResult> Hit = Registry != nullptr ? SkeletalUtils::RaycastBones(*Registry, Entity, Start, End, Radius) : NullOpt;
        return Hit ? *Hit : SRayResult::Miss(Start, End);
    }

    SRayResult CAnimationSubsystem::RaycastNearestBones(FVector3 Start, FVector3 End, float Radius, ECS::FEntity Ignored)
    {
        const TOptional<SRayResult> Hit = RaycastBonesWhere(Start, End, Radius, [Ignored](ECS::FEntity Entity) { return Entity != Ignored; });
        return Hit ? *Hit : SRayResult::Miss(Start, End);
    }

    TOptional<SRayResult> CAnimationSubsystem::RaycastBonesWhere(const FVector3& Start, const FVector3& End, float Radius, TFunctionRef<bool(ECS::FEntity)> Accept)
    {
        ECS::FRegistry* Registry = RegistryOf(GetWorld());
        return Registry != nullptr ? SkeletalUtils::RaycastNearestBones(*Registry, Start, End, Radius, Accept) : NullOpt;
    }

    void CAnimationSubsystem::SetLeaderPose(ECS::FEntity Follower, ECS::FEntity Leader)
    {
        ECS::FRegistry* Registry = RegistryOf(GetWorld());
        if (Registry == nullptr || !Registry->IsValid(Follower) || Follower == Leader)
        {
            return;
        }

        if (!Registry->HasAll<SSkeletalMeshComponent>(Follower))
        {
            LOG_WARN("SetLeaderPose: entity {} has no skeletal mesh to drive.", Follower.Value);
            return;
        }

        SFollowerPoseComponent& Link = Registry->EmplaceOrReplace<SFollowerPoseComponent>(Follower);
        Link.Leader = Leader;
    }

    void CAnimationSubsystem::ClearLeaderPose(ECS::FEntity Follower)
    {
        ECS::FRegistry* Registry = RegistryOf(GetWorld());
        if (Registry != nullptr && Registry->IsValid(Follower))
        {
            Registry->Remove<SFollowerPoseComponent>(Follower);
        }
    }

    ECS::FEntity CAnimationSubsystem::GetLeaderPose(ECS::FEntity Follower)
    {
        ECS::FRegistry* Registry = RegistryOf(GetWorld());
        if (Registry == nullptr || !Registry->IsValid(Follower))
        {
            return ECS::NullEntity;
        }
        return SkeletalUtils::ResolvePoseLeader(*Registry, Follower);
    }
}
