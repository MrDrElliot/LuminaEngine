#pragma once

#include "Animation/Pose.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Core/Object/ObjectCore.h"
#include "Renderer/SkeletonResource.h"
#include "Tools/Import/ImportHelpers.h"

namespace LuminaTestBodies
{
    using namespace Lumina;

    constexpr int32 kBody = 0;
    constexpr int32 kArm  = 1;

    inline void AddBox(FMeshResource& Mesh, const FVector3& Center, const FVector3& Half, uint16 Bone)
    {
        const uint32 First = static_cast<uint32>(Mesh.Positions.Num());
        for (int32 Corner = 0; Corner < 8; ++Corner)
        {
            const FVector3 Side((Corner & 1) != 0 ? 1.0f : -1.0f, (Corner & 2) != 0 ? 1.0f : -1.0f, (Corner & 4) != 0 ? 1.0f : -1.0f);
            FSourceSkinnedVertex Vertex{};
            Vertex.Position        = Center + Side * Half;
            Vertex.JointIndices[0] = Bone;
            Vertex.JointWeights[0] = 255;
            Mesh.AppendVertex(Vertex);
        }
        for (uint32 Index : { 0u, 1u, 3u, 0u, 3u, 2u, 4u, 6u, 7u, 4u, 7u, 5u, 0u, 4u, 5u, 0u, 5u, 1u, 2u, 3u, 7u, 2u, 7u, 6u, 0u, 2u, 6u, 0u, 6u, 4u, 1u, 5u, 7u, 1u, 7u, 3u })
        {
            Mesh.Indices.Add(First + Index);
        }
    }

    // A trunk on the ground and an arm that starts at its right shoulder, 1.4 m up, and points along +x.
    inline TStrongObjectPtr<CSkeletalMesh> MakeArmedBody(bool bPackedOnly = false)
    {
        TUniquePtr<FSkeletonResource> Bones = MakeUnique<FSkeletonResource>();
        const FVector3 Joints[] = { FVector3(0.0f), FVector3(0.3f, 1.4f, 0.0f) };
        for (int32 Index = 0; Index < 2; ++Index)
        {
            FSkeletonResource::FBoneInfo Bone;
            Bone.Name           = FName(Index == kBody ? "Body" : "Arm");
            Bone.ParentIndex    = Index - 1;
            Bone.LocalTransform = AnimPose::ComposeTRS(Joints[Index], FQuat::Identity(), FVector3(1.0f));
            Bone.InvBindMatrix  = AnimPose::ComposeTRS(-Joints[Index], FQuat::Identity(), FVector3(1.0f));
            Bones->BoneNameToIndex[Bone.Name] = Index;
            Bones->Bones.Add(Bone);
        }
        Bones->BuildBindPoseCache();

        TUniquePtr<FMeshResource> Geometry = MakeUnique<FMeshResource>();
        Geometry->bSkinnedMesh = true;
        AddBox(*Geometry, FVector3(0.0f, 0.9f, 0.0f), FVector3(0.25f, 0.9f, 0.2f), kBody);
        AddBox(*Geometry, FVector3(0.7f, 1.4f, 0.0f), FVector3(0.4f, 0.06f, 0.06f), kArm);
        FGeometrySurface Surface;
        Surface.IndexCount = static_cast<uint32>(Geometry->Indices.Num());
        Geometry->GeometrySurfaces.Add(Surface);
        if (bPackedOnly)
        {
            Import::Mesh::GenerateMeshlets(*Geometry);
            Geometry->ClearVertices();
        }

        TStrongObjectPtr<CSkeleton> Skeleton = NewObject<CSkeleton>();
        Skeleton->SetSkeletonResource(Move(Bones));
        TStrongObjectPtr<CSkeletalMesh> Mesh = NewObject<CSkeletalMesh>();
        Mesh->Skeleton = Skeleton;
        Mesh->SetMeshResource(Move(Geometry));
        return Mesh;
    }
}
