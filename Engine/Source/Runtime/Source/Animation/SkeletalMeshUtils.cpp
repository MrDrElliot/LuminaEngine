#include "RuntimePCH.h"
#include "SkeletalMeshUtils.h"

#include "Animation/AnimGpuClip.h"
#include "Animation/BindPose.h"

#include <cfloat>

#include "World/ECS/Registry.h"

#include "Core/Math/SIMD/PackHalf.h"
#include "Core/Math/SIMD/SIMD.h"

#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Renderer/MeshData.h"
#include "World/Entity/Components/FollowerPoseComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Scene/RenderScene/SceneRenderTypes.h"
#include "Renderer/SkeletonResource.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina::SkeletalUtils
{
    CSkeleton* GetSkeletonAsset(const SSkeletalMeshComponent& Mesh)
    {
        if (!Mesh.SkeletalMesh.IsValid())
        {
            return nullptr;
        }
        return Mesh.SkeletalMesh->Skeleton.Get();
    }

    FSkeletonResource* GetSkeleton(const SSkeletalMeshComponent& Mesh)
    {
        CSkeleton* Skeleton = GetSkeletonAsset(Mesh);
        return Skeleton ? Skeleton->GetSkeletonResource() : nullptr;
    }

    bool GetBoneComponentTransform(const SSkeletalMeshComponent& Mesh, int32 BoneIndex, FMatrix4& OutTransform)
    {
        const FSkeletonResource* Skeleton = GetSkeleton(Mesh);
        if (Skeleton == nullptr || !Skeleton->IsBoneIndexValid(BoneIndex))
        {
            return false;
        }

        if (Mesh.bGpuPose && Mesh.GpuSkeleton == Skeleton)
        {
            OutTransform = Anim::EvaluateWeightedBoneGlobal(*Mesh.GpuSkeleton, Mesh.GpuSamples, Mesh.GpuRootLockBone, BoneIndex);
            return true;
        }

        const FMatrix4 BindGlobal = AnimPose::GetBindGlobalMatrix(Skeleton, BoneIndex);
        if (Mesh.BoneTransforms.Num() == Skeleton->GetNumBones())
        {
            OutTransform = Mesh.BoneTransforms[BoneIndex] * BindGlobal;
        }
        else
        {
            OutTransform = BindGlobal;
        }
        return true;
    }

    bool ResolveSocket(const SSkeletalMeshComponent& Mesh, const FName& SocketOrBone, int32& OutBoneIndex, FMatrix4& OutSocketOffset)
    {
        OutBoneIndex = Constants::kIndexNone;
        OutSocketOffset = FMatrix4(1.0f);

        const FSkeletonResource* Skeleton = GetSkeleton(Mesh);
        if (Skeleton == nullptr)
        {
            return false;
        }

        if (Mesh.SkeletalMesh.IsValid())
        {
            if (const SMeshSocket* Socket = Mesh.SkeletalMesh->FindSocket(SocketOrBone))
            {
                OutBoneIndex = Skeleton->FindBoneIndex(Socket->BoneName);
                OutSocketOffset = Socket->RelativeTransform.GetMatrix();
                return OutBoneIndex != Constants::kIndexNone;
            }
        }

        OutBoneIndex = Skeleton->FindBoneIndex(SocketOrBone);
        return OutBoneIndex != Constants::kIndexNone;
    }

    bool GetSocketComponentTransform(const SSkeletalMeshComponent& Mesh, const FName& SocketOrBone, FMatrix4& OutTransform)
    {
        int32 BoneIndex = Constants::kIndexNone;
        FMatrix4 SocketOffset;
        if (!ResolveSocket(Mesh, SocketOrBone, BoneIndex, SocketOffset))
        {
            return false;
        }

        FMatrix4 BoneTransform;
        if (!GetBoneComponentTransform(Mesh, BoneIndex, BoneTransform))
        {
            return false;
        }

        OutTransform = BoneTransform * SocketOffset;
        return true;
    }

    bool GetStaticSocketTransform(const SStaticMeshComponent& Mesh, const FName& SocketName, FMatrix4& OutTransform)
    {
        if (!Mesh.StaticMesh.IsValid())
        {
            return false;
        }

        const SMeshSocket* Socket = Mesh.StaticMesh->FindSocket(SocketName);
        if (Socket == nullptr)
        {
            return false;
        }

        OutTransform = Socket->RelativeTransform.GetMatrix();
        return true;
    }

    bool GetEntitySocketTransform(ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& SocketOrBone, FMatrix4& OutTransform)
    {
        if (!Registry.IsValid(Entity))
        {
            return false;
        }

        if (const SSkeletalMeshComponent* SkeletalMesh = Registry.TryGet<ECS::Read<SSkeletalMeshComponent>>(Entity))
        {
            return GetSocketComponentTransform(*SkeletalMesh, SocketOrBone, OutTransform);
        }
        if (const SStaticMeshComponent* StaticMesh = Registry.TryGet<ECS::Read<SStaticMeshComponent>>(Entity))
        {
            return GetStaticSocketTransform(*StaticMesh, SocketOrBone, OutTransform);
        }
        return false;
    }

    bool EntityHasSocket(ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& SocketOrBone)
    {
        if (!Registry.IsValid(Entity))
        {
            return false;
        }

        if (const SSkeletalMeshComponent* SkeletalMesh = Registry.TryGet<ECS::Read<SSkeletalMeshComponent>>(Entity))
        {
            int32 BoneIndex = Constants::kIndexNone;
            FMatrix4 SocketOffset;
            return ResolveSocket(*SkeletalMesh, SocketOrBone, BoneIndex, SocketOffset);
        }
        if (const SStaticMeshComponent* StaticMesh = Registry.TryGet<ECS::Read<SStaticMeshComponent>>(Entity))
        {
            return StaticMesh->StaticMesh.IsValid() && StaticMesh->StaticMesh->FindSocket(SocketOrBone) != nullptr;
        }
        return false;
    }

    void GetEntitySocketNames(ECS::FRegistry& Registry, ECS::FEntity Entity, TVector<FName>& Out)
    {
        Out.Reset();
        if (!Registry.IsValid(Entity))
        {
            return;
        }

        if (const SSkeletalMeshComponent* SkeletalMesh = Registry.TryGet<ECS::Read<SSkeletalMeshComponent>>(Entity))
        {
            if (SkeletalMesh->SkeletalMesh.IsValid())
            {
                TVector<const SMeshSocket*> Active;
                SkeletalMesh->SkeletalMesh->CollectActiveSockets(Active);
                for (const SMeshSocket* Socket : Active)
                {
                    Out.Add(Socket->SocketName);
                }
            }
            return;
        }

        const SStaticMeshComponent* StaticMesh = Registry.TryGet<ECS::Read<SStaticMeshComponent>>(Entity);
        if (StaticMesh != nullptr && StaticMesh->StaticMesh.IsValid())
        {
            for (const SMeshSocket& Socket : StaticMesh->StaticMesh->Sockets)
            {
                Out.Add(Socket.SocketName);
            }
        }
    }

    bool GetSocketWorldTransform(ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& SocketOrBone, FMatrix4& OutTransform)
    {
        FMatrix4 ComponentTransform;
        if (!GetEntitySocketTransform(Registry, Entity, SocketOrBone, ComponentTransform))
        {
            return false;
        }

        const SGlobalTransformComponent* Transform = Registry.TryGet<ECS::Read<SGlobalTransformComponent>>(Entity);
        if (Transform == nullptr)
        {
            return false;
        }

        OutTransform = ECS::Utils::ComputeWorldTransform(Registry, Entity).GetMatrix() * ComponentTransform;
        return true;
    }

    int32 FindClosestBone(ECS::FRegistry& Registry, ECS::FEntity Entity, const FVector3& WorldPoint)
    {
        if (!Registry.IsValid(Entity))
        {
            return Constants::kIndexNone;
        }

        const SSkeletalMeshComponent* Mesh = Registry.TryGet<ECS::Read<SSkeletalMeshComponent>>(Entity);
        const SGlobalTransformComponent* Transform = Registry.TryGet<ECS::Read<SGlobalTransformComponent>>(Entity);
        if (Mesh == nullptr || Transform == nullptr)
        {
            return Constants::kIndexNone;
        }

        const FSkeletonResource* Skeleton = GetSkeleton(*Mesh);
        if (Skeleton == nullptr || Skeleton->GetNumBones() == 0)
        {
            return Constants::kIndexNone;
        }

        TVector<FMatrix4> Globals;
        GetPoseComponentTransforms(*Mesh, Globals);

        // Compared in component space, one inverse instead of a matrix multiply per bone.
        const FMatrix4 WorldToComponent = Math::Inverse(ECS::Utils::ComputeWorldTransform(Registry, Entity).GetMatrix());
        const FVector3 LocalPoint = FVector3(WorldToComponent * FVector4(WorldPoint, 1.0f));

        int32 Closest = Constants::kIndexNone;
        float BestDistSq = FLT_MAX;
        for (int32 i = 0; i < Globals.Num(); ++i)
        {
            const float DistSq = Math::LengthSquared(FVector3(Globals[i][3]) - LocalPoint);
            if (DistSq < BestDistSq)
            {
                BestDistSq = DistSq;
                Closest = i;
            }
        }
        return Closest;
    }

    bool FPosedBound::Touches(const FVector3& Start, const FVector3& End, float Radius) const
    {
        const FVector3 Along = End - Start;
        const float Share = Math::Clamp(Math::Dot(Center - Start, Along) / Math::Max(Math::Dot(Along, Along), 1e-8f), 0.0f, 1.0f);
        const FVector3 Aside = Start + Along * Share - Center;
        return Math::Dot(Aside, Aside) <= (Reach + Radius) * (Reach + Radius);
    }

    TOptional<FPosedBound> GetPosedBound(const SSkeletalMeshComponent& Mesh, const FMatrix4& World)
    {
        const FBoneHitShapes* Shapes = Mesh.SkeletalMesh.IsValid() ? Mesh.SkeletalMesh->GetBoneHitShapes() : nullptr;
        FMatrix4 Root;
        if (Shapes == nullptr || !GetBoneComponentTransform(Mesh, 0, Root))
        {
            return NullOpt;
        }
        const float Scale = Math::Max(Math::Length(FVector3(World[0])), Math::Max(Math::Length(FVector3(World[1])), Math::Length(FVector3(World[2]))));
        return FPosedBound{ FVector3(World * Root[3]), Shapes->GetReach() * Scale };
    }

    namespace
    {
        // Keeps Best unless the line meets Entity sooner. Accept is asked only about a body near the line.
        bool RaycastPosedMesh(ECS::FRegistry& Registry, ECS::FEntity Entity, const FVector3& Start, const FVector3& End, float Radius, TVector<FMatrix4>& Globals, FBoneRayHit& Best, int32 OnlyBone, TFunctionRef<bool(ECS::FEntity)> Accept)
        {
            const SSkeletalMeshComponent* Mesh = Registry.TryGet<ECS::Read<SSkeletalMeshComponent>>(Entity);
            if (Mesh == nullptr || !Registry.HasAll<SGlobalTransformComponent>(Entity))
            {
                return false;
            }

            const FMatrix4 World = ECS::Utils::ComputeWorldTransform(Registry, Entity).GetMatrix();
            const TOptional<FPosedBound> Bound = GetPosedBound(*Mesh, World);
            if (!Bound || !Bound->Touches(Start, End, Radius) || !Accept(Entity))
            {
                return false;
            }
            return GetPoseComponentTransforms(*Mesh, Globals) && Mesh->SkeletalMesh->GetBoneHitShapes()->Raycast(Globals, World, Start, End, Radius, Best, OnlyBone);
        }

        SRayResult ToRayResult(ECS::FEntity Entity, const FBoneRayHit& Hit, const FVector3& Start, const FVector3& End, float Radius)
        {
            SRayResult Result = SRayResult::Miss(Start, End);
            Result.Entity    = Entity.Value;
            Result.bHit      = true;
            Result.BoneIndex = Hit.Bone;
            Result.Normal    = Hit.Normal;
            Result.Fraction  = Hit.Fraction;
            Result.Distance  = Math::Distance(Start, End) * Hit.Fraction;
            // A wide line touches the skin this far to the side of its middle.
            Result.Location  = Start + (End - Start) * Hit.Fraction - Hit.Normal * Radius;
            return Result;
        }
    }

    bool GetPoseComponentTransforms(const SSkeletalMeshComponent& Mesh, TVector<FMatrix4>& Out)
    {
        const FSkeletonResource* Skeleton = GetSkeleton(Mesh);
        if (Skeleton == nullptr)
        {
            Out.Reset();
            return false;
        }

        if (Mesh.bGpuPose && Mesh.GpuSkeleton == Skeleton)
        {
            Anim::EvaluateWeightedPoseGlobals(*Mesh.GpuSkeleton, Mesh.GpuSamples, Mesh.GpuRootLockBone, Out);
            return true;
        }

        const bool bLivePose = Mesh.BoneTransforms.Num() == Skeleton->GetNumBones();
        Out.SetNum(Skeleton->GetNumBones());
        for (int32 Bone = 0; Bone < Out.Num(); ++Bone)
        {
            const FMatrix4 BindGlobal = AnimPose::GetBindGlobalMatrix(Skeleton, Bone);
            Out[Bone] = bLivePose ? Mesh.BoneTransforms[Bone] * BindGlobal : BindGlobal;
        }
        return true;
    }

    TOptional<SRayResult> RaycastBones(ECS::FRegistry& Registry, ECS::FEntity Entity, const FVector3& Start, const FVector3& End, float Radius, int32 OnlyBone)
    {
        TVector<FMatrix4> Globals;
        FBoneRayHit Hit;
        if (!Registry.IsValid(Entity) || !RaycastPosedMesh(Registry, Entity, Start, End, Radius, Globals, Hit, OnlyBone, [](ECS::FEntity) { return true; }))
        {
            return NullOpt;
        }
        return ToRayResult(Entity, Hit, Start, End, Radius);
    }

    TOptional<SRayResult> RaycastNearestBones(ECS::FRegistry& Registry, const FVector3& Start, const FVector3& End, float Radius, TFunctionRef<bool(ECS::FEntity)> Accept)
    {
        TVector<FMatrix4> Globals;
        FBoneRayHit Hit;
        ECS::FEntity Struck = ECS::NullEntity;
        for (const ECS::FEntity Entity : Registry.View<ECS::Read<SSkeletalMeshComponent>>())
        {
            if (RaycastPosedMesh(Registry, Entity, Start, End, Radius, Globals, Hit, Constants::kIndexNone, Accept))
            {
                Struck = Entity;
            }
        }
        return Struck != ECS::NullEntity ? TOptional<SRayResult>(ToRayResult(Struck, Hit, Start, End, Radius)) : NullOpt;
    }

    void PackRenderBones(const FMatrix4* Src, uint32 NumBones, FBoneTransform* Out)
    {
        // Chunked to keep the staging on the stack, and long enough for the wide half-conversion path.
        constexpr uint32 kChunk = 64;
        alignas(16) float  RowScratch[kChunk * 10];
        uint32             PackScratch[kChunk * 5];

        for (uint32 Base = 0; Base < NumBones; Base += kChunk)
        {
            const uint32 Count = Math::Min(kChunk, NumBones - Base);

            for (uint32 n = 0; n < Count; ++n)
            {
                // Columns in, mathematical rows out; the packed layout is row-major.
                __m128 R0 = SIMD::VFloat4::Load(&Src[Base + n][0].x);
                __m128 R1 = SIMD::VFloat4::Load(&Src[Base + n][1].x);
                __m128 R2 = SIMD::VFloat4::Load(&Src[Base + n][2].x);
                __m128 R3 = SIMD::VFloat4::Load(&Src[Base + n][3].x);
                _MM_TRANSPOSE4_PS(R0, R1, R2, R3);

                alignas(16) float Rows[12];
                SIMD::VFloat4(R0).StoreAligned(Rows + 0);
                SIMD::VFloat4(R1).StoreAligned(Rows + 4);
                SIMD::VFloat4(R2).StoreAligned(Rows + 8);

                float* Dst = RowScratch + n * 10;
                Dst[0] = Rows[0]; Dst[1] = Rows[1]; Dst[2] = Rows[2];
                Dst[3] = Rows[4]; Dst[4] = Rows[5]; Dst[5] = Rows[6];
                Dst[6] = Rows[8]; Dst[7] = Rows[9]; Dst[8] = Rows[10];
                Dst[9] = 0.0f;

                // The w lane of each row is the translation, which stays at full precision.
                Out[Base + n].Tx = Rows[3];
                Out[Base + n].Ty = Rows[7];
                Out[Base + n].Tz = Rows[11];
            }

            SIMD::PackHalf2x16Array(RowScratch, PackScratch, Count * 5);

            for (uint32 n = 0; n < Count; ++n)
            {
                const uint32* Packed = PackScratch + n * 5;
                uint32*       Rot    = Out[Base + n].Rot;
                Rot[0] = Packed[0];
                Rot[1] = Packed[1];
                Rot[2] = Packed[2];
                Rot[3] = Packed[3];
                Rot[4] = Packed[4];
            }
        }
    }

    ECS::FEntity ResolvePoseLeader(const ECS::FRegistry& Registry, ECS::FEntity Follower)
    {
        return ResolvePoseLeader(Registry, Registry, Registry.GetHierarchy(), [&Registry](ECS::FEntity Entity) { return Registry.IsValid(Entity); }, Follower);
    }
}
