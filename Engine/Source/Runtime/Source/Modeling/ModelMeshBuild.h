#pragma once

#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "PolyMesh.h"

namespace Lumina
{
    struct FDynamicMeshBuildData;

    namespace ModelMeshBuild
    {
        // Triangles of every face as corner indices, with the face each triangle came from when OutTriangleFaces is given.
        RUNTIME_API void TriangulateFaces(const SPolyMesh& Mesh, TVector<uint32>& OutCornerTriangles, TVector<int32>* OutTriangleFaces = nullptr);

        // Planar UV of a local position on a face with normal N, at UVScale meters per tile.
        RUNTIME_API FVector2 PlanarUV(const FVector3& Position, const FVector3& N, float UVScale);

        // Corner normals, shared across an edge unless it is hard or bends more than SmoothAngleDegrees.
        RUNTIME_API void ComputeCornerNormals(const SPolyMesh& Mesh, float SmoothAngleDegrees, TVector<FVector3>& OutNormals);

        // Render streams with one section per material slot in use, vertices welded where position, normal and UV agree.
        RUNTIME_API void BuildRender(const SPolyMesh& Mesh, float SmoothAngleDegrees, float UVScale, FDynamicMeshBuildData& Out);

        // Collision triangles over the mesh's own shared vertices.
        RUNTIME_API void BuildCollision(const SPolyMesh& Mesh, TVector<FVector3>& OutPositions, TVector<uint32>& OutIndices);
    }
}
