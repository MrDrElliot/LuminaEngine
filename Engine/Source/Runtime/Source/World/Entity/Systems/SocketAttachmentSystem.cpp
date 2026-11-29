#include "RuntimePCH.h"
#include "World/ECS/Registry.h"
#include "SocketAttachmentSystem.h"
#include "AnimationSystem.h"
#include "EntityScriptSystem.h"
#include "MovementComponentSystem.h"
#include "ProjectileSystem.h"
#include "PathFollowSystem.h"
#include "BuoyancySystem.h"
#include "RagdollSystem.h"

#include "Animation/AnimGpuClip.h"
#include "Animation/BindPose.h"
#include "Animation/SkeletalMeshUtils.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/SocketAttachmentComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"

namespace Lumina
{
    namespace SocketAttachmentSystemInternal
    {
        constexpr uint32 kSocketParallelGrain = 128;

        bool SameTransform(const FTransform& A, const FTransform& B)
        {
            return !(A != B);
        }

        // The bone's bind global with the socket and component offsets folded in, so a posed frame is one multiply.
        bool ResolveSkeletal(const SSkeletalMeshComponent& Mesh, const FSkeletonResource& Skeleton, const SSocketAttachmentComponent& Attachment, FSocketAttachmentCache& Entry)
        {
            int32 Bone = Constants::kIndexNone;
            FMatrix4 SocketOffset;
            if (!SkeletalUtils::ResolveSocket(Mesh, Attachment.SocketName, Bone, SocketOffset) || !Skeleton.IsBoneIndexValid(Bone))
            {
                return false;
            }
            const FMatrix4 BindGlobal = AnimPose::GetBindGlobalMatrix(&Skeleton, Bone);
            Entry.Bone = Bone;
            Entry.Post = BindGlobal * SocketOffset * Attachment.RelativeTransform.GetMatrix();
            return true;
        }

        bool ResolveStatic(const SStaticMeshComponent& Mesh, const SSocketAttachmentComponent& Attachment, FSocketAttachmentCache& Entry)
        {
            FMatrix4 SocketTransform;
            if (!SkeletalUtils::GetStaticSocketTransform(Mesh, Attachment.SocketName, SocketTransform))
            {
                return false;
            }
            Entry.Bone = Constants::kIndexNone;
            Entry.Post = SocketTransform * Attachment.RelativeTransform.GetMatrix();
            return true;
        }
    }

    void CSocketAttachmentSystem::Configure()
    {
        QueuesNoCommands();

        RequireUpdate(EUpdateStage::PrePhysics);
        // Again after physics, since a ragdoll writes its parent's bones there and the cache skips every other parent.
        RequireUpdate(EUpdateStage::PostPhysics);
        RequireUpdate(EUpdateStage::Paused);
        // Last of the transform writers before physics, so an attachment follows its parent's final pose for the frame.
        RunsAfter<CAnimationSystem, CEntityScriptSystem, CMovementComponentSystem, CProjectileSystem, CPathFollowSystem, CBuoyancySystem, CRagdollSystem>();

        // Only the attachments, since the parent lookups match almost every mesh.
        ExcludeFromHasWork(SkeletalParents, StaticParents);
    }

    void CSocketAttachmentSystem::OnUpdate(const SSystemContext& Context)
    {
        using namespace SocketAttachmentSystemInternal;

        const auto View = Attachments.View();

        // Sized before the fan-out so every worker writes only its own entities' slots; any included pool bounds the view.
        const uint32 MaxIndex = View.MaxLiveIndex();
        if (static_cast<uint32>(Cache.Num()) <= MaxIndex)
        {
            Cache.SetNum(MaxIndex + 1);
        }

        // Editing a socket in the editor changes nothing the cache keys on, so a paused world resolves every update.
        const bool bAlwaysResolve = Context.GetUpdateStage() == EUpdateStage::Paused;

        const auto Attach = [&](ECS::FEntity Entity, const SSocketAttachmentComponent& Attachment, ECS::TMut<STransformComponent> TransformMut)
        {
            const STransformComponent& Transform = TransformMut.Get();
            const ECS::FEntity Parent = Context.GetHierarchy().GetParent(Entity);
            if (Parent == ECS::NullEntity)
            {
                return;
            }

            FSocketAttachmentCache& Entry = Cache[Entity.GetIndex()];
            if (Entry.Entity != Entity)
            {
                Entry = FSocketAttachmentCache{};
                Entry.Entity = Entity;
            }

            FMatrix4 SocketTransform;
            if (const SSkeletalMeshComponent* SkeletalMesh = SkeletalParents.TryGet<SSkeletalMeshComponent>(Parent))
            {
                const FSkeletonResource* Skeleton = SkeletalUtils::GetSkeleton(*SkeletalMesh);
                if (Skeleton == nullptr)
                {
                    return;
                }
                const bool bStale = bAlwaysResolve || !Entry.bResolved || Entry.Parent != Parent || Entry.Source != Skeleton
                    || Entry.SocketName != Attachment.SocketName || !SameTransform(Entry.Relative, Attachment.RelativeTransform);
                if (bStale)
                {
                    Entry.Parent     = Parent;
                    Entry.Source     = Skeleton;
                    Entry.SocketName = Attachment.SocketName;
                    Entry.Relative   = Attachment.RelativeTransform;
                    Entry.bResolved  = ResolveSkeletal(*SkeletalMesh, *Skeleton, Attachment, Entry);
                    Entry.bWritten   = false;
                }
                if (!Entry.bResolved)
                {
                    return;
                }

                // An unchanged pose, with nobody else having moved the child, leaves nothing to do.
                const bool bPosed = SkeletalMesh->BoneTransforms.Num() == Skeleton->GetNumBones();
                const bool bPoseUnchanged = Entry.PoseSerial == SkeletalMesh->PoseSerial && !SkeletalMesh->bRenderBonesDirty;
                if (Entry.bWritten && bPoseUnchanged && SameTransform(Transform.Transform, Entry.LastLocal))
                {
                    return;
                }
                Entry.PoseSerial = SkeletalMesh->PoseSerial;
                if (SkeletalMesh->bGpuPose && SkeletalMesh->GpuSkeleton == Skeleton)
                {
                    const FMatrix4 BoneGlobal = Anim::EvaluateWeightedBoneGlobal(*SkeletalMesh->GpuSkeleton, SkeletalMesh->GpuSamples, SkeletalMesh->GpuRootLockBone, Entry.Bone);
                    SocketTransform = BoneGlobal * Skeleton->GetBone(Entry.Bone).InvBindMatrix * Entry.Post;
                }
                else
                {
                    SocketTransform = bPosed ? SkeletalMesh->BoneTransforms[Entry.Bone] * Entry.Post : Entry.Post;
                }
            }
            else if (const SStaticMeshComponent* StaticMesh = StaticParents.TryGet<SStaticMeshComponent>(Parent))
            {
                const void* Source = StaticMesh->StaticMesh.Get();
                const bool bStale = bAlwaysResolve || !Entry.bResolved || Entry.Parent != Parent || Entry.Source != Source
                    || Entry.SocketName != Attachment.SocketName || !SameTransform(Entry.Relative, Attachment.RelativeTransform);
                if (bStale)
                {
                    Entry.Parent     = Parent;
                    Entry.Source     = Source;
                    Entry.SocketName = Attachment.SocketName;
                    Entry.Relative   = Attachment.RelativeTransform;
                    Entry.bResolved  = ResolveStatic(*StaticMesh, Attachment, Entry);
                    Entry.bWritten   = false;
                }
                if (!Entry.bResolved || (Entry.bWritten && SameTransform(Transform.Transform, Entry.LastLocal)))
                {
                    return;
                }
                SocketTransform = Entry.Post;
            }
            else
            {
                return;
            }

            // The equality check keeps static sockets and frozen poses from re-dirtying every frame.
            const FTransform NewLocal(SocketTransform);
            if (NewLocal != Transform.Transform)
            {
                TransformMut->SetTransform(NewLocal);
            }
            Entry.LastLocal = Transform.Transform;
            Entry.bWritten  = true;
        };

        // Each attachment writes only its own transform and cache slot, and SetTransform is safe from any thread for disjoint entities.
        Attachments.ParallelForEach(Attach, kSocketParallelGrain);
    }
}
