#pragma once

#include "Containers/String.h"
#include "Platform/Platform.h"
#include "Renderer/MeshDistanceField.h"

namespace Lumina
{
    struct FMeshResource;
    class FScopedSlowTask;
}

// The passes that take parsed geometry to what the renderer draws.
namespace Lumina::Import::Mesh
{
    struct FMeshImportData;

    struct FMeshImportOptions
    {
        bool bOptimize    = true;
        bool bFlipNormals = false;
        bool bFlipUVs     = false;   // flips V (1 - V)
        bool bFlipU       = false;   // flips U (1 - U); for sources whose UVs are horizontally mirrored
        float Scale       = 1.0f;

        // Seeds CMesh::DistanceFieldSettings on every mesh the import creates and drives the voxelization in FinalizeMeshImportData.
        SDistanceFieldBuildSettings DistanceField;
    };

    RUNTIME_API void OptimizeNewlyImportedMesh(FMeshResource& MeshResource, FScopedSlowTask* Progress = nullptr);

    /** When Progress is set, advances StepPerSurface of progress for each surface meshletized. */
    RUNTIME_API void GenerateMeshlets(FMeshResource& MeshResource, FScopedSlowTask* Progress = nullptr, float StepPerSurface = 0.0f);

    // Moves a mesh that has no meshlets yet, with its normals and blend shapes, and keeps its triangles facing out.
    RUNTIME_API void BakeTransform(FMeshResource& Mesh, const FMatrix4& World);

    // Flattens every placement into one static and one skinned mesh, baking where the scene put each piece.
    RUNTIME_API bool MergeMeshes(FMeshImportData& Data, FString& OutError);

    /** Apply user transforms and run the heavy finalize passes on a parsed FMeshImportData.
     *  When Progress is set, advances a total of ProgressBudget across the finalize pass. */
    RUNTIME_API void FinalizeMeshImportData(FMeshImportData& Data, const FMeshImportOptions& Options, FScopedSlowTask* Progress = nullptr, float ProgressBudget = 1.0f);
}
