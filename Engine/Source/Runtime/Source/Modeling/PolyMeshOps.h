#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "PolyMesh.h"

namespace Lumina
{
    enum class EPolyElement : uint8
    {
        Vertex,
        Edge,
        Face,
    };

    // Sorted, unique element sets, so every op can binary search them.
    struct RUNTIME_API FPolySelection
    {
        TVector<uint32> Vertices;
        TVector<uint64> Edges;
        TVector<int32>  Faces;

        void Reset();
        void Normalize();
        NODISCARD bool IsEmpty() const { return Vertices.IsEmpty() && Edges.IsEmpty() && Faces.IsEmpty(); }
        NODISCARD bool HasVertex(uint32 Vertex) const;
        NODISCARD bool HasEdge(uint32 A, uint32 B) const;
        NODISCARD bool HasFace(int32 Face) const;
        NODISCARD int32 Count(EPolyElement Mode) const;

        // Drops indices a mesh edit left out of range or no longer meaningful.
        void Validate(const SPolyMesh& Mesh);
    };

    enum class EPolyMergeTarget : uint8
    {
        Center,
        First,
        Last,
    };

    enum class EPolyUVProjection : uint8
    {
        Box,
        Planar,
        Cylindrical,
    };

    namespace PolyOps
    {
        // Selection conversion and queries.
        RUNTIME_API TVector<uint32> VerticesOf(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode);
        RUNTIME_API TVector<uint64> EdgesOf(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode);
        RUNTIME_API TVector<int32> FacesOf(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode);
        RUNTIME_API FPolySelection ConvertSelection(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement From, EPolyElement To);
        RUNTIME_API FPolySelection SelectAll(const SPolyMesh& Mesh, EPolyElement Mode);
        RUNTIME_API FPolySelection InvertSelection(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode);
        RUNTIME_API FPolySelection GrowSelection(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode);
        RUNTIME_API FPolySelection ShrinkSelection(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode);
        RUNTIME_API FPolySelection SelectConnected(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode);
        RUNTIME_API FPolySelection SelectEdgeLoop(const SPolyMesh& Mesh, uint32 A, uint32 B);
        RUNTIME_API FPolySelection SelectEdgeRing(const SPolyMesh& Mesh, uint32 A, uint32 B);
        RUNTIME_API FPolySelection SelectByMaterial(const SPolyMesh& Mesh, uint32 Material);
        RUNTIME_API FPolySelection SelectByNormal(const SPolyMesh& Mesh, const FVector3& Direction, float MaxAngleDegrees);
        RUNTIME_API FVector3 SelectionCenter(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode);
        RUNTIME_API FVector3 SelectionNormal(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode);

        // Moves the vertices by Transform, blending the move out to nothing over Falloff meters past the selection.
        RUNTIME_API void TransformVertices(SPolyMesh& Mesh, TSpan<const uint32> Vertices, const FMatrix4& Transform, float Falloff = 0.0f);

        // Extruded faces stay selected. A zero Direction extrudes along the region's own normals.
        RUNTIME_API FPolySelection ExtrudeFaces(SPolyMesh& Mesh, TSpan<const int32> Faces, float Distance, bool bIndividual = false, const FVector3& Direction = FVector3(0.0f));
        RUNTIME_API FPolySelection ExtrudeEdges(SPolyMesh& Mesh, TSpan<const uint64> Edges, const FVector3& Offset);
        RUNTIME_API FPolySelection InsetFaces(SPolyMesh& Mesh, TSpan<const int32> Faces, float Thickness, float Depth = 0.0f, bool bIndividual = false);
        RUNTIME_API FPolySelection BevelEdges(SPolyMesh& Mesh, TSpan<const uint64> Edges, float Width, int32 Segments = 1, float Profile = 0.5f);
        RUNTIME_API FPolySelection BevelVertices(SPolyMesh& Mesh, TSpan<const uint32> Vertices, float Width);

        // Cuts loops across the quad ring through the edge, Offset sliding them toward either end between -1 and 1.
        RUNTIME_API FPolySelection LoopCut(SPolyMesh& Mesh, uint32 A, uint32 B, int32 Cuts = 1, float Offset = 0.0f);
        RUNTIME_API FPolySelection ConnectVertices(SPolyMesh& Mesh, uint32 A, uint32 B);

        // Slices the faces, or every face when none are given, by a local-space plane.
        RUNTIME_API FPolySelection Bisect(SPolyMesh& Mesh, TSpan<const int32> Faces, const FVector3& PlanePoint, const FVector3& PlaneNormal);

        RUNTIME_API FPolySelection BridgeFaces(SPolyMesh& Mesh, int32 FaceA, int32 FaceB);
        RUNTIME_API FPolySelection BridgeEdgeLoops(SPolyMesh& Mesh, TSpan<const uint64> Edges);
        RUNTIME_API FPolySelection FillHoles(SPolyMesh& Mesh, TSpan<const uint64> Edges);
        RUNTIME_API FPolySelection MergeVertices(SPolyMesh& Mesh, TSpan<const uint32> Vertices, EPolyMergeTarget Target = EPolyMergeTarget::Center);
        RUNTIME_API int32 WeldByDistance(SPolyMesh& Mesh, TSpan<const uint32> Vertices, float Distance);
        RUNTIME_API FPolySelection CollapseEdges(SPolyMesh& Mesh, TSpan<const uint64> Edges);

        RUNTIME_API void DeleteFaces(SPolyMesh& Mesh, TSpan<const int32> Faces);
        RUNTIME_API void DeleteEdges(SPolyMesh& Mesh, TSpan<const uint64> Edges);
        RUNTIME_API void DeleteVertices(SPolyMesh& Mesh, TSpan<const uint32> Vertices);
        RUNTIME_API FPolySelection DissolveEdges(SPolyMesh& Mesh, TSpan<const uint64> Edges);
        RUNTIME_API FPolySelection DissolveVertices(SPolyMesh& Mesh, TSpan<const uint32> Vertices);

        RUNTIME_API FPolySelection Subdivide(SPolyMesh& Mesh, TSpan<const int32> Faces, int32 Levels = 1, bool bSmooth = false);
        RUNTIME_API FPolySelection Triangulate(SPolyMesh& Mesh, TSpan<const int32> Faces);
        RUNTIME_API FPolySelection Quadrangulate(SPolyMesh& Mesh, TSpan<const int32> Faces, float MaxAngleDegrees = 2.0f);

        // Joins neighboring faces that lie in one plane and share a material into single n-gons, as an imported mesh needs.
        RUNTIME_API FPolySelection MergeCoplanarFaces(SPolyMesh& Mesh, TSpan<const int32> Faces, float MaxAngleDegrees = 0.5f);
        RUNTIME_API void FlipFaces(SPolyMesh& Mesh, TSpan<const int32> Faces);

        // Mirrors the whole mesh across the local plane through PlanePoint and welds the seam.
        RUNTIME_API void Mirror(SPolyMesh& Mesh, const FVector3& PlanePoint, const FVector3& PlaneNormal, float WeldDistance = 0.001f);

        // Moves the faces into OutDetached, sharing nothing with what stays behind.
        RUNTIME_API void Detach(SPolyMesh& Mesh, TSpan<const int32> Faces, SPolyMesh& OutDetached);
        RUNTIME_API void Append(SPolyMesh& Mesh, const SPolyMesh& Other, const FMatrix4& OtherToMesh);

        RUNTIME_API void SetFaceMaterial(SPolyMesh& Mesh, TSpan<const int32> Faces, uint32 Material);
        RUNTIME_API void SetEdgesHard(SPolyMesh& Mesh, TSpan<const uint64> Edges, bool bHard);

        // Marks every edge bending more than the angle hard, and every other edge smooth.
        RUNTIME_API void SetHardEdgesByAngle(SPolyMesh& Mesh, float AngleDegrees);

        // Projected UVs at UVScale meters per tile, in the mesh's local space.
        RUNTIME_API void ProjectUVs(SPolyMesh& Mesh, TSpan<const int32> Faces, EPolyUVProjection Projection, float UVScale, const FVector3& Axis = FVector3(0.0f, 1.0f, 0.0f));
        RUNTIME_API void TransformUVs(SPolyMesh& Mesh, TSpan<const int32> Faces, const FVector2& Offset, const FVector2& Scale, float RotationDegrees);
        RUNTIME_API void FitUVs(SPolyMesh& Mesh, TSpan<const int32> Faces);
        RUNTIME_API void ResetUVs(SPolyMesh& Mesh, TSpan<const int32> Faces);

        // Sorted unique edge keys of every face edge.
        RUNTIME_API TVector<uint64> AllEdges(const SPolyMesh& Mesh);

        // True when every edge borders exactly two faces, the precondition booleans need.
        RUNTIME_API bool IsClosed(const SPolyMesh& Mesh);
        RUNTIME_API double Volume(const SPolyMesh& Mesh);
    }
}
