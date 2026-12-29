#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/AABB.h"
#include "Core/Math/Math.h"
#include "ModuleAPI.h"

namespace Lumina
{
    struct FMeshResource;

    // The finest level of a skinned mesh by source vertex, which is what blend shapes are sculpted and cloth is painted on.
    struct RUNTIME_API FSkinnedSurface
    {
        static constexpr uint32 kNoPoint = ~0u;

        // Leaves the surface empty for a mesh that kept no vertices to edit.
        explicit FSkinnedSurface(const FMeshResource& Resource);
        FSkinnedSurface() = default;

        NODISCARD bool IsEmpty() const { return Indices.IsEmpty(); }
        NODISCARD uint32 NumVertices() const { return static_cast<uint32>(Positions.Num()); }
        NODISCARD uint32 NumPoints() const { return static_cast<uint32>(PointPositions.Num()); }

        void FindMirrorPoints();

        NODISCARD static FVector3 Reflect(const FVector3& V) { return FVector3(-V.x, V.y, V.z); }

        // Where the bones put every vertex once the shapes have moved it by Offsets, which may be empty.
        void Pose(TSpan<const FMatrix4> BoneTransforms, TSpan<const FVector3> Offsets, TVector<FVector3>& OutPositions) const;

        // The turn and scale the bones give one vertex, which takes a move seen on screen back to the shape.
        NODISCARD FMatrix3 SkinLinear(TSpan<const FMatrix4> BoneTransforms, uint32 Vertex) const;

        TVector<FVector3>    Positions;
        // Packed, as the mesh holds them.
        TVector<uint32>      Normals;
        TVector<FU16Vector4> Joints;
        TVector<FU8Vector4>  Weights;
        TVector<uint32>      Indices;
        // The material slot of each triangle.
        TVector<int32>       TriangleSlots;

        // Vertices in one place are one point, so a brush never opens the mesh along a seam of its UVs.
        TVector<uint32>      VertexPoint;
        TVector<FVector3>    PointPositions;
        TVector<uint32>      PointStart;
        TVector<uint32>      PointVertices;
        // The points each shares an edge with.
        TVector<uint32>      NeighborStart;
        TVector<uint32>      Neighbors;
        // The point on the other side of X = 0, or kNoPoint. Empty until FindMirrorPoints.
        TVector<uint32>      MirrorPoint;

        SAABB                Bounds;
        float                Size = 0.0f;
    };
}
