#pragma once

#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Core/Math/Packing.h"
#include "Core/Object/ObjectCore.h"
#include "Renderer/MeshData.h"
#include "Renderer/MorphTargets.h"
#include "Renderer/SkeletonResource.h"
#include "Renderer/Vertex.h"
#include "Tools/Import/ImportHelpers.h"
#include "Tools/Import/SourceScene.h"

namespace Lumina::TestUtil
{
    constexpr int32 kSheetSide = 24;

    inline FMorphTarget MakeTarget(FName Name, TVector<FMorphOffset> Offsets, float Weight = 1.0f)
    {
        FMorphTarget Target;
        Target.Name = Name;
        FMorphFrame& Frame = Target.Frames.AddDefaultedGetRef();
        Frame.Weight = Weight;
        Frame.Pack(Move(Offsets));
        return Target;
    }

    // A flat square of kSheetSide cells on one bone. Raise lifts its middle, and Lean pushes the half with positive X aside.
    inline TUniquePtr<FMeshResource> MakeSheet(bool bWithMorphs = true)
    {
        TUniquePtr<FMeshResource> Mesh = MakeUnique<FMeshResource>();
        Mesh->Name         = FName("Sheet");
        Mesh->bSkinnedMesh = true;
        Mesh->ResizeVertices((kSheetSide + 1) * (kSheetSide + 1));

        TVector<FMorphOffset> Raise;
        TVector<FMorphOffset> Lean;
        for (int32 z = 0; z <= kSheetSide; ++z)
        {
            for (int32 x = 0; x <= kSheetSide; ++x)
            {
                const int32    v = z * (kSheetSide + 1) + x;
                const FVector3 At(static_cast<float>(x) / kSheetSide - 0.5f, 0.0f, static_cast<float>(z) / kSheetSide - 0.5f);
                Mesh->Positions[v]    = At;
                Mesh->Normals[v]      = PackNormal(FVector3(0.0f, 1.0f, 0.0f));
                Mesh->UVs[v]          = Math::PackHalf2x16(FVector2(At.x + 0.5f, At.z + 0.5f));
                Mesh->JointIndices[v] = FU16Vector4(0, 0, 0, 0);
                Mesh->JointWeights[v] = FU8Vector4(255, 0, 0, 0);

                const float Height = 0.3f - Math::Length(At);
                if (Height > 0.0f)
                {
                    Raise.Add({ static_cast<uint32>(v), FVector3(0.0f, Height, 0.0f), FVector3(0.0f) });
                }
                if (At.x > 0.0f)
                {
                    Lean.Add({ static_cast<uint32>(v), FVector3(0.1f, 0.0f, 0.05f), FVector3(0.0f) });
                }
            }
        }
        for (int32 z = 0; z < kSheetSide; ++z)
        {
            for (int32 x = 0; x < kSheetSide; ++x)
            {
                const uint32 A = static_cast<uint32>(z * (kSheetSide + 1) + x);
                const uint32 B = A + kSheetSide + 1;
                Mesh->Indices.Append({ A, B, A + 1u, A + 1u, B, B + 1u });
            }
        }

        FGeometrySurface& Surface = Mesh->GeometrySurfaces.AddDefaultedGetRef();
        Surface.ID         = FName("Sheet");
        Surface.IndexCount = static_cast<uint32>(Mesh->Indices.Num());

        Mesh->Morphs.NumVertices = static_cast<uint32>(Mesh->GetNumVertices());
        if (bWithMorphs)
        {
            Mesh->Morphs.Targets.Add(MakeTarget("Raise", Move(Raise)));
            Mesh->Morphs.Targets.Add(MakeTarget("Lean", Move(Lean)));
        }
        return Mesh;
    }

    // Takes a source mesh through what an import ends with, which gives it meshlets.
    inline TUniquePtr<FMeshResource> BuildMesh(TUniquePtr<FMeshResource> Source)
    {
        Import::Mesh::FMeshImportData Data;
        Data.Resources.Add(Move(Source));
        Import::Mesh::FMeshImportOptions Options;
        Options.DistanceField.bEnabled = false;
        Import::Mesh::FinalizeMeshImportData(Data, Options);
        return Move(Data.Resources[0]);
    }

    inline TUniquePtr<FMeshResource> BuildSheet(bool bWithMorphs = true) { return BuildMesh(MakeSheet(bWithMorphs)); }

    inline CSkeletalMesh* MakeSheetAsset(bool bWithMorphs = true)
    {
        TUniquePtr<FSkeletonResource> Rig = MakeUnique<FSkeletonResource>();
        FSkeletonResource::FBoneInfo& Bone = Rig->Bones.AddDefaultedGetRef();
        Bone.Name           = FName("Root");
        Bone.ParentIndex    = Constants::kIndexNone;
        Bone.InvBindMatrix  = FMatrix4::Identity();
        Bone.LocalTransform = FMatrix4::Identity();
        Rig->BoneNameToIndex[Bone.Name] = 0;
        Rig->BuildBindPoseCache();

        CSkeleton* Skeleton = NewObjectUnowned<CSkeleton>();
        Skeleton->SetSkeletonResource(Move(Rig));
        CSkeletalMesh* Mesh = NewObjectUnowned<CSkeletalMesh>();
        Mesh->Skeleton = Skeleton;
        Mesh->SetMeshResource(BuildSheet(bWithMorphs));
        return Mesh;
    }
}
