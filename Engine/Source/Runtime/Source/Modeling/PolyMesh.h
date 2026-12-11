#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "PolyMesh.generated.h"

namespace Lumina
{
    namespace PolyFaceFlags
    {
        // The face takes planar UVs from its own plane at build time instead of the stored corner UVs.
        inline constexpr uint8 AutoUV = 1 << 0;
    }

    /** An editable local-space polygon mesh with shared vertices, faces of any size, UVs per face corner and hard edges. */
    REFLECT()
    struct RUNTIME_API SPolyMesh
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        TVector<FVector3> Positions;

        // A face runs from its start to the next face's start, or to the end of Corners for the last face.
        PROPERTY(Hidden)
        TVector<uint32> FaceStarts;

        // Vertex index of every face corner, counterclockwise seen from outside.
        PROPERTY(Hidden)
        TVector<uint32> Corners;

        PROPERTY(Hidden)
        TVector<FVector2> CornerUVs;

        PROPERTY(Hidden)
        TVector<uint32> FaceMaterials;

        PROPERTY(Hidden)
        TVector<uint8> FaceFlags;

        // Vertex pairs packed lower index high, kept sorted for binary search.
        PROPERTY(Hidden)
        TVector<uint64> HardEdges;

        NODISCARD int32 NumVertices() const { return Positions.Num(); }
        NODISCARD int32 NumFaces() const { return FaceStarts.Num(); }
        NODISCARD int32 NumCorners() const { return Corners.Num(); }
        NODISCARD bool IsEmpty() const { return FaceStarts.IsEmpty(); }

        NODISCARD uint32 FaceStart(int32 Face) const { return FaceStarts[Face]; }
        NODISCARD int32 FaceSize(int32 Face) const
        {
            const uint32 End = Face + 1 < FaceStarts.Num() ? FaceStarts[Face + 1] : (uint32)Corners.Num();
            return (int32)(End - FaceStarts[Face]);
        }

        NODISCARD TSpan<const uint32> FaceVertices(int32 Face) const { return TSpan<const uint32>(Corners.GetData() + FaceStarts[Face], FaceSize(Face)); }
        NODISCARD TSpan<const FVector2> FaceUVs(int32 Face) const { return TSpan<const FVector2>(CornerUVs.GetData() + FaceStarts[Face], FaceSize(Face)); }
        NODISCARD TSpan<uint32> FaceVertices(int32 Face) { return TSpan<uint32>(Corners.GetData() + FaceStarts[Face], FaceSize(Face)); }
        NODISCARD TSpan<FVector2> FaceUVs(int32 Face) { return TSpan<FVector2>(CornerUVs.GetData() + FaceStarts[Face], FaceSize(Face)); }

        NODISCARD bool HasAutoUV(int32 Face) const { return (FaceFlags[Face] & PolyFaceFlags::AutoUV) != 0; }

        void Reset();

        uint32 AddVertex(const FVector3& Position);

        // UVs may be empty, which marks the face for automatic planar UVs.
        int32 AddFace(TSpan<const uint32> Vertices, TSpan<const FVector2> UVs = {}, uint32 Material = 0, uint8 Flags = 0);

        // Copies one face of another mesh whose vertex indices already match this one's.
        int32 CopyFace(const SPolyMesh& Source, int32 Face);

        NODISCARD FVector3 FaceNormal(int32 Face) const;
        NODISCARD FVector3 FaceCenter(int32 Face) const;
        NODISCARD float FaceArea(int32 Face) const;

        void GatherFacePositions(int32 Face, TVector<FVector3>& Out) const;

        NODISCARD static uint64 EdgeKey(uint32 A, uint32 B) { return A < B ? ((uint64)A << 32) | B : ((uint64)B << 32) | A; }
        NODISCARD static uint32 EdgeLow(uint64 Key) { return (uint32)(Key >> 32); }
        NODISCARD static uint32 EdgeHigh(uint64 Key) { return (uint32)(Key & 0xffffffffu); }

        NODISCARD bool IsHardEdge(uint32 A, uint32 B) const;
        void SetHardEdge(uint32 A, uint32 B, bool bHard);

        // Drops hard edges no face uses any more, and keeps the list sorted.
        void PruneHardEdges();

        // Removes vertices no face references, renumbering corners and hard edges. Fills OutRemap old to new when given.
        void RemoveUnusedVertices(TVector<int32>* OutRemap = nullptr);

        NODISCARD bool ComputeBounds(FVector3& OutMin, FVector3& OutMax) const;

        // Covers every stored stream, so it is the rebuild gate.
        NODISCARD uint32 Hash() const;

        // Every stream sized for its face and corner counts, and every corner pointing at a real vertex.
        NODISCARD bool IsValid() const;
    };

    // Adjacency built on demand from an SPolyMesh and never stored.
    struct RUNTIME_API FPolyTopology
    {
        struct FEdge
        {
            uint32 A = 0;
            uint32 B = 0;
            int32  Faces[2] = { -1, -1 };
            int32  FaceCount = 0;
        };

        TVector<FEdge> Edges;

        // Edge index of each face corner, the edge from that corner to the next one.
        TVector<int32> CornerEdges;

        TVector<uint32> VertexFaceStarts;
        TVector<int32>  VertexFaces;

        void Build(const SPolyMesh& Mesh);

        NODISCARD int32 FindEdge(uint32 A, uint32 B) const;
        NODISCARD bool IsBoundary(int32 Edge) const { return Edges[Edge].FaceCount == 1; }
        NODISCARD TSpan<const int32> FacesOfVertex(uint32 Vertex) const;

        // The face across the edge from Face, or -1 on a boundary or a non-manifold edge.
        NODISCARD int32 OtherFace(int32 Edge, int32 Face) const;

    private:
        TVector<uint64> SortedKeys;
        TVector<int32>  SortedEdges;
    };
}
