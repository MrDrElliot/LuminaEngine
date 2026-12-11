#include "RuntimePCH.h"
#include "PolyMesh.h"

#include <cfloat>

#include "Containers/Algorithm.h"
#include "Core/Math/Hash/Hash.h"
#include "PolyGeometry.h"

namespace Lumina
{
    void SPolyMesh::Reset()
    {
        Positions.Reset();
        FaceStarts.Reset();
        Corners.Reset();
        CornerUVs.Reset();
        FaceMaterials.Reset();
        FaceFlags.Reset();
        HardEdges.Reset();
    }

    uint32 SPolyMesh::AddVertex(const FVector3& Position)
    {
        return (uint32)Positions.Add(Position);
    }

    int32 SPolyMesh::AddFace(TSpan<const uint32> Vertices, TSpan<const FVector2> UVs, uint32 Material, uint8 Flags)
    {
        const int32 Face = FaceStarts.Add((uint32)Corners.Num());
        const bool bHasUVs = UVs.Num() == Vertices.Num();
        for (int32 k = 0; k < Vertices.Num(); ++k)
        {
            Corners.Add(Vertices[k]);
            CornerUVs.Add(bHasUVs ? UVs[k] : FVector2(0.0f));
        }
        FaceMaterials.Add(Material);
        FaceFlags.Add(bHasUVs ? Flags : (uint8)(Flags | PolyFaceFlags::AutoUV));
        return Face;
    }

    int32 SPolyMesh::CopyFace(const SPolyMesh& Source, int32 Face)
    {
        return AddFace(Source.FaceVertices(Face), Source.FaceUVs(Face), Source.FaceMaterials[Face], Source.FaceFlags[Face]);
    }

    void SPolyMesh::GatherFacePositions(int32 Face, TVector<FVector3>& Out) const
    {
        Out.Reset();
        for (uint32 Vertex : FaceVertices(Face))
        {
            Out.Add(Positions[Vertex]);
        }
    }

    FVector3 SPolyMesh::FaceNormal(int32 Face) const
    {
        FVector3 N(0.0f);
        const TSpan<const uint32> Loop = FaceVertices(Face);
        const int32 Count = Loop.Num();
        for (int32 k = 0; k < Count; ++k)
        {
            const FVector3& A = Positions[Loop[k]];
            const FVector3& B = Positions[Loop[(k + 1) % Count]];
            N.x += (A.y - B.y) * (A.z + B.z);
            N.y += (A.z - B.z) * (A.x + B.x);
            N.z += (A.x - B.x) * (A.y + B.y);
        }
        const float Length = Math::Length(N);
        return Length > 1e-20f ? N / Length : FVector3(0.0f, 1.0f, 0.0f);
    }

    FVector3 SPolyMesh::FaceCenter(int32 Face) const
    {
        FVector3 Sum(0.0f);
        const TSpan<const uint32> Loop = FaceVertices(Face);
        for (uint32 Vertex : Loop)
        {
            Sum += Positions[Vertex];
        }
        return Loop.IsEmpty() ? Sum : Sum / (float)Loop.Num();
    }

    float SPolyMesh::FaceArea(int32 Face) const
    {
        TVector<FVector3> Loop;
        GatherFacePositions(Face, Loop);
        return Math::Length(PolyGeometry::NewellNormal(Loop)) * 0.5f;
    }

    bool SPolyMesh::IsHardEdge(uint32 A, uint32 B) const
    {
        return Algo::BinarySearch(HardEdges, EdgeKey(A, B));
    }

    void SPolyMesh::SetHardEdge(uint32 A, uint32 B, bool bHard)
    {
        const uint64 Key = EdgeKey(A, B);
        auto It = Algo::LowerBound(HardEdges, Key);
        const int32 Index = (int32)(It - HardEdges.begin());
        const bool bPresent = Index < HardEdges.Num() && HardEdges[Index] == Key;
        if (bHard && !bPresent)
        {
            HardEdges.Insert(Key, Index);
        }
        else if (!bHard && bPresent)
        {
            HardEdges.RemoveAt(Index);
        }
    }

    void SPolyMesh::PruneHardEdges()
    {
        if (HardEdges.IsEmpty())
        {
            return;
        }

        TVector<uint64> Used;
        Used.Reserve(Corners.Num());
        for (int32 Face = 0; Face < NumFaces(); ++Face)
        {
            const TSpan<const uint32> Loop = FaceVertices(Face);
            for (int32 k = 0; k < Loop.Num(); ++k)
            {
                Used.Add(EdgeKey(Loop[k], Loop[(k + 1) % Loop.Num()]));
            }
        }
        Algo::Sort(Used);

        TVector<uint64> Kept;
        for (uint64 Key : HardEdges)
        {
            if (Algo::BinarySearch(Used, Key))
            {
                Kept.Add(Key);
            }
        }
        Algo::Sort(Kept);
        Kept.SetNum((int32)(Algo::Unique(Kept) - Kept.begin()));
        HardEdges = Move(Kept);
    }

    void SPolyMesh::RemoveUnusedVertices(TVector<int32>* OutRemap)
    {
        TVector<int32> Remap;
        Remap.SetNum(Positions.Num(), -1);
        for (uint32 Vertex : Corners)
        {
            Remap[Vertex] = 0;
        }

        TVector<FVector3> Kept;
        Kept.Reserve(Positions.Num());
        for (int32 Vertex = 0; Vertex < Positions.Num(); ++Vertex)
        {
            if (Remap[Vertex] == 0)
            {
                Remap[Vertex] = Kept.Add(Positions[Vertex]);
            }
        }

        for (uint32& Vertex : Corners)
        {
            Vertex = (uint32)Remap[Vertex];
        }

        TVector<uint64> Hard;
        for (uint64 Key : HardEdges)
        {
            const int32 A = Remap[EdgeLow(Key)];
            const int32 B = Remap[EdgeHigh(Key)];
            if (A >= 0 && B >= 0)
            {
                Hard.Add(EdgeKey((uint32)A, (uint32)B));
            }
        }
        Algo::Sort(Hard);
        HardEdges = Move(Hard);
        Positions = Move(Kept);

        if (OutRemap != nullptr)
        {
            *OutRemap = Move(Remap);
        }
    }

    bool SPolyMesh::ComputeBounds(FVector3& OutMin, FVector3& OutMax) const
    {
        OutMin = FVector3(FLT_MAX);
        OutMax = FVector3(-FLT_MAX);
        for (uint32 Vertex : Corners)
        {
            OutMin = Math::Min(OutMin, Positions[Vertex]);
            OutMax = Math::Max(OutMax, Positions[Vertex]);
        }
        if (Corners.IsEmpty())
        {
            OutMin = OutMax = FVector3(0.0f);
            return false;
        }
        return true;
    }

    uint32 SPolyMesh::Hash() const
    {
        uint32 Seed = 0x5bd1e995u;
        Seed = Lumina::Hash::XXHash::GetHash32(Positions.GetData(), Positions.Num() * sizeof(FVector3), Seed);
        Seed = Lumina::Hash::XXHash::GetHash32(FaceStarts.GetData(), FaceStarts.Num() * sizeof(uint32), Seed);
        Seed = Lumina::Hash::XXHash::GetHash32(Corners.GetData(), Corners.Num() * sizeof(uint32), Seed);
        Seed = Lumina::Hash::XXHash::GetHash32(CornerUVs.GetData(), CornerUVs.Num() * sizeof(FVector2), Seed);
        Seed = Lumina::Hash::XXHash::GetHash32(FaceMaterials.GetData(), FaceMaterials.Num() * sizeof(uint32), Seed);
        Seed = Lumina::Hash::XXHash::GetHash32(FaceFlags.GetData(), FaceFlags.Num() * sizeof(uint8), Seed);
        Seed = Lumina::Hash::XXHash::GetHash32(HardEdges.GetData(), HardEdges.Num() * sizeof(uint64), Seed);
        return Seed;
    }

    bool SPolyMesh::IsValid() const
    {
        if (CornerUVs.Num() != Corners.Num() || FaceMaterials.Num() != FaceStarts.Num() || FaceFlags.Num() != FaceStarts.Num())
        {
            return false;
        }

        for (int32 Face = 0; Face < NumFaces(); ++Face)
        {
            if (FaceStarts[Face] > (uint32)Corners.Num() || FaceSize(Face) < 3)
            {
                return false;
            }
        }

        for (uint32 Vertex : Corners)
        {
            if (Vertex >= (uint32)Positions.Num())
            {
                return false;
            }
        }
        return true;
    }

    void FPolyTopology::Build(const SPolyMesh& Mesh)
    {
        Edges.Reset();
        CornerEdges.Reset();
        SortedKeys.Reset();
        SortedEdges.Reset();

        const int32 CornerCount = Mesh.NumCorners();
        TVector<uint64> CornerKeys;
        CornerKeys.SetNum(CornerCount);
        TVector<int32> Order;
        Order.SetNum(CornerCount);

        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            const TSpan<const uint32> Loop = Mesh.FaceVertices(Face);
            const uint32 Start = Mesh.FaceStart(Face);
            for (int32 k = 0; k < Loop.Num(); ++k)
            {
                CornerKeys[Start + k] = SPolyMesh::EdgeKey(Loop[k], Loop[(k + 1) % Loop.Num()]);
                Order[Start + k] = (int32)(Start + k);
            }
        }

        Algo::Sort(Order, [&](int32 A, int32 B) { return CornerKeys[A] < CornerKeys[B]; });

        TVector<int32> CornerFace;
        CornerFace.SetNum(CornerCount);
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            const uint32 Start = Mesh.FaceStart(Face);
            for (int32 k = 0; k < Mesh.FaceSize(Face); ++k)
            {
                CornerFace[Start + k] = Face;
            }
        }

        CornerEdges.SetNum(CornerCount, -1);
        for (int32 i = 0; i < Order.Num(); ++i)
        {
            const int32 Corner = Order[i];
            const uint64 Key = CornerKeys[Corner];
            if (SortedKeys.IsEmpty() || SortedKeys.Last() != Key)
            {
                FEdge& Edge = Edges.AddDefaultedGetRef();
                Edge.A = SPolyMesh::EdgeLow(Key);
                Edge.B = SPolyMesh::EdgeHigh(Key);
                SortedKeys.Add(Key);
                SortedEdges.Add(Edges.Num() - 1);
            }

            const int32 EdgeIndex = SortedEdges.Last();
            FEdge& Edge = Edges[EdgeIndex];
            if (Edge.FaceCount < 2)
            {
                Edge.Faces[Edge.FaceCount] = CornerFace[Corner];
            }
            ++Edge.FaceCount;
            CornerEdges[Corner] = EdgeIndex;
        }

        const int32 VertexCount = Mesh.NumVertices();
        VertexFaceStarts.Reset();
        VertexFaceStarts.SetNum(VertexCount + 1, 0u);
        for (uint32 Vertex : Mesh.Corners)
        {
            ++VertexFaceStarts[Vertex + 1];
        }
        for (int32 Vertex = 0; Vertex < VertexCount; ++Vertex)
        {
            VertexFaceStarts[Vertex + 1] += VertexFaceStarts[Vertex];
        }

        VertexFaces.Reset();
        VertexFaces.SetNum(CornerCount, -1);
        TVector<uint32> Fill = VertexFaceStarts;
        for (int32 Corner = 0; Corner < CornerCount; ++Corner)
        {
            VertexFaces[Fill[Mesh.Corners[Corner]]++] = CornerFace[Corner];
        }
    }

    int32 FPolyTopology::FindEdge(uint32 A, uint32 B) const
    {
        const uint64 Key = SPolyMesh::EdgeKey(A, B);
        auto It = Algo::LowerBound(SortedKeys, Key);
        const int32 Index = (int32)(It - SortedKeys.begin());
        return Index < SortedKeys.Num() && SortedKeys[Index] == Key ? SortedEdges[Index] : -1;
    }

    TSpan<const int32> FPolyTopology::FacesOfVertex(uint32 Vertex) const
    {
        const uint32 Start = VertexFaceStarts[Vertex];
        return TSpan<const int32>(VertexFaces.GetData() + Start, (int32)(VertexFaceStarts[Vertex + 1] - Start));
    }

    int32 FPolyTopology::OtherFace(int32 Edge, int32 Face) const
    {
        const FEdge& E = Edges[Edge];
        if (E.FaceCount != 2)
        {
            return -1;
        }
        return E.Faces[0] == Face ? E.Faces[1] : E.Faces[0];
    }
}
