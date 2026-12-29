#pragma once

#include "World/ECS/Hierarchy.h"
#include "Containers/FunctionRef.h"
#include "Containers/Name.h"
#include "Containers/Optional.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Physics/Ray/RayCast.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    class CSkeleton;
    struct FPackedBoneTransform;
    struct FSkeletonResource;
    struct SFollowerPoseComponent;
    struct SSkeletalMeshComponent;
    struct SStaticMeshComponent;
    namespace ECS { class FRegistry; }
}

namespace Lumina::SkeletalUtils
{
    // Skeleton behind a skeletal mesh component; null while the mesh or its skeleton isn't loaded.
    RUNTIME_API FSkeletonResource* GetSkeleton(const SSkeletalMeshComponent& Mesh);
    RUNTIME_API CSkeleton* GetSkeletonAsset(const SSkeletalMeshComponent& Mesh);

    // Falls back to the bind pose when no pose has been evaluated yet, and is false when the bone index is out of range.
    RUNTIME_API bool GetBoneComponentTransform(const SSkeletalMeshComponent& Mesh, int32 BoneIndex, FMatrix4& OutTransform);

    // A socket on the skeleton wins over a raw bone name, which gets an identity offset.
    RUNTIME_API bool ResolveSocket(const SSkeletalMeshComponent& Mesh, const FName& SocketOrBone, int32& OutBoneIndex, FMatrix4& OutSocketOffset);

    RUNTIME_API bool GetSocketComponentTransform(const SSkeletalMeshComponent& Mesh, const FName& SocketOrBone, FMatrix4& OutTransform);

    // Static mesh socket transform (fixed, relative to the mesh origin). False when the socket doesn't exist.
    RUNTIME_API bool GetStaticSocketTransform(const SStaticMeshComponent& Mesh, const FName& SocketName, FMatrix4& OutTransform);

    // Works on an entity with either mesh component type.
    RUNTIME_API bool GetEntitySocketTransform(ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& SocketOrBone, FMatrix4& OutTransform);

    RUNTIME_API bool EntityHasSocket(ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& SocketOrBone);

    // The sockets the mesh and its skeleton author, without the bones that also resolve as sockets.
    RUNTIME_API void GetEntitySocketNames(ECS::FRegistry& Registry, ECS::FEntity Entity, TVector<FName>& Out);

    // The entity whose pose Follower copies, at the end of its leader chain, or null when it follows nothing or the chain loops.
    RUNTIME_API ECS::FEntity ResolvePoseLeader(const ECS::FRegistry& Registry, ECS::FEntity Follower);

    // The same walk through a system's lookups: Links reaches SFollowerPoseComponent and Meshes SSkeletalMeshComponent.
    template<typename TLinks, typename TMeshes, typename TIsValid>
    ECS::FEntity ResolvePoseLeader(const TLinks& Links, const TMeshes& Meshes, const ECS::FHierarchy& Hierarchy, TIsValid&& IsValid, ECS::FEntity Follower)
    {
        // Deeper than any real outfit, and what stops a cycle.
        constexpr int32 kMaxHops = 8;

        ECS::FEntity Cursor = Follower;
        for (int32 Hop = 0; Hop < kMaxHops; ++Hop)
        {
            const auto* Link = Links.template TryGet<SFollowerPoseComponent>(Cursor);
            if (Link == nullptr)
            {
                return Cursor == Follower ? ECS::NullEntity : Cursor;
            }

            ECS::FEntity Next = Link->Leader;
            if (Next == ECS::NullEntity)
            {
                // An unset leader is the nearest ancestor with a skeletal mesh, which is how a modular piece is usually attached.
                for (ECS::FEntity Parent = Hierarchy.GetParent(Cursor); Parent != ECS::NullEntity; Parent = Hierarchy.GetParent(Parent))
                {
                    if (Meshes.template TryGet<SSkeletalMeshComponent>(Parent) != nullptr)
                    {
                        Next = Parent;
                        break;
                    }
                }
            }

            // A chain that stops on another follower has no leader, since that follower's pose is written in the same pass.
            if (Next == ECS::NullEntity || !IsValid(Next))
            {
                return ECS::NullEntity;
            }
            if (Next == Follower || Next == Cursor)
            {
                return ECS::NullEntity;
            }
            Cursor = Next;
        }
        return ECS::NullEntity;
    }

    // World-space socket-or-bone transform on Entity (folds in the entity's world matrix).
    RUNTIME_API bool GetSocketWorldTransform(ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& SocketOrBone, FMatrix4& OutTransform);

    // Every bone's transform in the mesh's space, as GetBoneComponentTransform gives one.
    RUNTIME_API bool GetPoseComponentTransforms(const SSkeletalMeshComponent& Mesh, TVector<FMatrix4>& Out);

    // The bone whose joint is nearest, which for a point on the skin can be a neighbor of the one that carries it.
    RUNTIME_API int32 FindClosestBone(ECS::FRegistry& Registry, ECS::FEntity Entity, const FVector3& WorldPoint);

    // A sphere around all the skin a pose can draw, found from the root joint alone since posing every bone costs far more.
    struct RUNTIME_API FPosedBound
    {
        FVector3 Center = FVector3(0.0f);
        float    Reach  = 0.0f;

        // Whether a line that wide comes near enough to meet any of it.
        NODISCARD bool Touches(const FVector3& Start, const FVector3& End, float Radius) const;
    };

    // Unset for a mesh with nothing to hit. World is where the mesh stands.
    RUNTIME_API TOptional<FPosedBound> GetPosedBound(const SSkeletalMeshComponent& Mesh, const FMatrix4& World);

    // Where a line first meets the posed skin of Entity's skeletal mesh and the bone it struck, going by a convex shape around what each bone carries.
    RUNTIME_API TOptional<SRayResult> RaycastBones(ECS::FRegistry& Registry, ECS::FEntity Entity, const FVector3& Start, const FVector3& End, float Radius = 0.0f, int32 OnlyBone = Constants::kIndexNone);

    // The nearest of every skeletal mesh Accept lets through, which is asked only about those near the line. Nothing else stops the line, so cast it against the world first and end it there.
    RUNTIME_API TOptional<SRayResult> RaycastNearestBones(ECS::FRegistry& Registry, const FVector3& Start, const FVector3& End, float Radius, TFunctionRef<bool(ECS::FEntity)> Accept);

    // OutBones is written straight through, so the render gather aims this at its own arena slice and stages nothing.
    RUNTIME_API void PackRenderBones(const FMatrix4* BoneTransforms, uint32 NumBones, FPackedBoneTransform* OutBones);
}
