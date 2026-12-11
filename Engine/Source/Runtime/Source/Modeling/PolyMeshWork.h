#pragma once

#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "PolyMesh.h"
#include "PolyMeshOps.h"

// Private to the Modeling ops, an unpacked mesh that edits can grow and kill faces in before packing it back.
namespace Lumina::PolyWork
{
    struct FFace
    {
        TVector<uint32>   Verts;
        TVector<FVector2> UVs;
        uint32 Material = 0;
        uint8  Flags    = 0;
        bool   bDead    = false;

        NODISCARD bool IsAutoUV() const { return (Flags & PolyFaceFlags::AutoUV) != 0; }
        NODISCARD int32 Num() const { return Verts.Num(); }
        NODISCARD int32 IndexOf(uint32 Vertex) const;
        void Reverse();
    };

    // Maps a point in a face's plane to the face's authored UVs, from the face's largest corner triangle.
    struct FUVFrame
    {
        FVector3 Origin   = FVector3(0.0f);
        FVector2 OriginUV = FVector2(0.0f);
        FVector3 GradU    = FVector3(0.0f);
        FVector3 GradV    = FVector3(0.0f);

        NODISCARD FVector2 At(const FVector3& P) const;
    };

    struct FMesh
    {
        TVector<FVector3> Positions;
        TVector<FFace>    Faces;
        TVector<uint64>   HardEdges;

        FMesh() = default;
        explicit FMesh(const SPolyMesh& Mesh);

        uint32 AddVertex(const FVector3& P) { return (uint32)Positions.Add(P); }

        // Empty UVs mark the face for automatic UVs.
        int32 AddFace(TVector<uint32> Verts, TVector<FVector2> UVs, uint32 Material, uint8 Flags);
        int32 AddAutoFace(TVector<uint32> Verts, uint32 Material);

        NODISCARD FVector3 FaceNormal(int32 Face) const;
        NODISCARD FVector3 FaceCenter(int32 Face) const;
        NODISCARD FUVFrame UVFrame(int32 Face) const;

        // UV a new corner at P on the face gets, zero for automatic faces since the build replaces it.
        NODISCARD FVector2 UVAt(int32 Face, const FVector3& P) const;

        NODISCARD bool IsHard(uint32 A, uint32 B) const;
        void SetHard(uint32 A, uint32 B);

        // Points every corner through Remap, then drops repeated corners and faces left under three.
        void RemapVertices(TSpan<const uint32> Remap);
    };

    struct FPackResult
    {
        TVector<int32> FaceRemap;
        TVector<int32> VertexRemap;
    };

    // Packs back into Mesh, dropping dead and degenerate faces and unused vertices.
    FPackResult Pack(const FMesh& Work, SPolyMesh& Out);

    // Packs and maps the work-space result elements to their final indices.
    FPolySelection Finish(const FMesh& Work, SPolyMesh& Out, TSpan<const int32> Faces, TSpan<const uint32> Vertices, TSpan<const uint64> Edges);

    // Directed face edges with no opposite, each as a key from start vertex to end vertex.
    struct FDirectedEdge
    {
        uint32 From;
        uint32 To;
        int32  Face;
    };

    // Adjacency for a work mesh, rebuilt by each op that needs it.
    struct FAdjacency
    {
        // Faces using each undirected edge.
        THashMap<uint64, TVector<int32>> EdgeFaces;
        TVector<TVector<int32>> VertexFaces;

        explicit FAdjacency(const FMesh& Mesh);

        NODISCARD const TVector<int32>* FacesOfEdge(uint32 A, uint32 B) const { return EdgeFaces.Find(SPolyMesh::EdgeKey(A, B)); }
        NODISCARD int32 EdgeFaceCount(uint32 A, uint32 B) const;
        NODISCARD int32 OtherFace(uint32 A, uint32 B, int32 Face) const;
    };

    // Closed hole loops through the boundary edges of the mesh, each wound as the face that would fill it.
    TVector<TVector<uint32>> BoundaryLoops(const FMesh& Mesh, TSpan<const uint64> OnlyEdges = {});

    // Fills every hole whose vertices all pass Accept, returning the new faces.
    template<typename TAccept>
    TVector<int32> FillHolesWhere(FMesh& Mesh, uint32 Material, TAccept&& Accept)
    {
        TVector<int32> Added;
        for (TVector<uint32>& Loop : BoundaryLoops(Mesh))
        {
            bool bAccepted = Loop.Num() >= 3;
            for (uint32 Vertex : Loop)
            {
                bAccepted = bAccepted && Accept(Vertex);
            }
            if (bAccepted)
            {
                Added.Add(Mesh.AddAutoFace(Move(Loop), Material));
            }
        }
        return Added;
    }

    // Joins faces sharing a Group key and an edge into one n-gon wherever they form a single loop without holes.
    void MergeFragments(FMesh& Work, const TVector<int32>& Group);

    // Drops vertices that only continue a straight edge.
    void RemoveCollinear(FMesh& Work, float Distance);

    NODISCARD inline FVector3 Transform(const FMatrix4& M, const FVector3& P)
    {
        const FVector4 R = M * FVector4(P, 1.0f);
        return FVector3(R.x, R.y, R.z);
    }

    NODISCARD inline FVector3 SafeNormalize(const FVector3& V, const FVector3& Fallback = FVector3(0.0f, 1.0f, 0.0f))
    {
        const float Length = Math::Length(V);
        return Length > 1e-12f ? V / Length : Fallback;
    }
}
