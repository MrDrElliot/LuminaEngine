#include "RuntimePCH.h"
#include "PolyMeshOps.h"

#include "Containers/Algorithm.h"
#include "PolyMeshWork.h"

namespace Lumina
{
    namespace
    {
        template<typename T>
        void SortUnique(TVector<T>& Values)
        {
            Algo::Sort(Values);
            Values.SetNum((int32)(Algo::Unique(Values) - Values.begin()));
        }

        // Every edge of a face, in loop order.
        template<typename TFunc>
        void ForEachFaceEdge(const SPolyMesh& Mesh, int32 Face, TFunc&& Func)
        {
            const TSpan<const uint32> Loop = Mesh.FaceVertices(Face);
            for (int32 k = 0; k < Loop.Num(); ++k)
            {
                Func(Loop[k], Loop[(k + 1) % Loop.Num()]);
            }
        }

        TVector<TVector<uint32>> VertexNeighbors(const SPolyMesh& Mesh)
        {
            TVector<TVector<uint32>> Neighbors;
            Neighbors.SetNum(Mesh.NumVertices());
            for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
            {
                ForEachFaceEdge(Mesh, Face, [&](uint32 A, uint32 B)
                {
                    Neighbors[A].Add(B);
                    Neighbors[B].Add(A);
                });
            }
            for (TVector<uint32>& List : Neighbors)
            {
                SortUnique(List);
            }
            return Neighbors;
        }

        // The quad edge opposite A-B, oriented so its first vertex sits across from A.
        bool OppositeQuadEdge(const SPolyMesh& Mesh, int32 Face, uint32 A, uint32 B, uint32& OutA, uint32& OutB)
        {
            if (Mesh.FaceSize(Face) != 4)
            {
                return false;
            }
            const TSpan<const uint32> Loop = Mesh.FaceVertices(Face);
            for (int32 k = 0; k < 4; ++k)
            {
                const uint32 V0 = Loop[k];
                const uint32 V1 = Loop[(k + 1) % 4];
                if ((V0 == A && V1 == B) || (V0 == B && V1 == A))
                {
                    const uint32 Across0 = Loop[(k + 3) % 4];
                    const uint32 Across1 = Loop[(k + 2) % 4];
                    OutA = V0 == A ? Across0 : Across1;
                    OutB = V0 == A ? Across1 : Across0;
                    return true;
                }
            }
            return false;
        }
    }

    void FPolySelection::Reset()
    {
        Vertices.Reset();
        Edges.Reset();
        Faces.Reset();
    }

    void FPolySelection::Normalize()
    {
        SortUnique(Vertices);
        SortUnique(Edges);
        SortUnique(Faces);
    }

    bool FPolySelection::HasVertex(uint32 Vertex) const { return Algo::BinarySearch(Vertices, Vertex); }
    bool FPolySelection::HasEdge(uint32 A, uint32 B) const { return Algo::BinarySearch(Edges, SPolyMesh::EdgeKey(A, B)); }
    bool FPolySelection::HasFace(int32 Face) const { return Algo::BinarySearch(Faces, Face); }

    int32 FPolySelection::Count(EPolyElement Mode) const
    {
        switch (Mode)
        {
            case EPolyElement::Vertex: return Vertices.Num();
            case EPolyElement::Edge:   return Edges.Num();
            case EPolyElement::Face:   return Faces.Num();
        }
        return 0;
    }

    void FPolySelection::Validate(const SPolyMesh& Mesh)
    {
        Vertices.RemoveAll([&](uint32 Vertex) { return Vertex >= (uint32)Mesh.NumVertices(); });
        Faces.RemoveAll([&](int32 Face) { return Face < 0 || Face >= Mesh.NumFaces(); });
        if (!Edges.IsEmpty())
        {
            const TVector<uint64> All = PolyOps::AllEdges(Mesh);
            Edges.RemoveAll([&](uint64 Key) { return !Algo::BinarySearch(All, Key); });
        }
    }

    TVector<uint64> PolyOps::AllEdges(const SPolyMesh& Mesh)
    {
        TVector<uint64> Edges;
        Edges.Reserve(Mesh.NumCorners());
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            ForEachFaceEdge(Mesh, Face, [&](uint32 A, uint32 B) { Edges.Add(SPolyMesh::EdgeKey(A, B)); });
        }
        SortUnique(Edges);
        return Edges;
    }

    TVector<uint32> PolyOps::VerticesOf(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode)
    {
        TVector<uint32> Out;
        switch (Mode)
        {
            case EPolyElement::Vertex:
                Out = Selection.Vertices;
                break;
            case EPolyElement::Edge:
                for (uint64 Key : Selection.Edges)
                {
                    Out.Add(SPolyMesh::EdgeLow(Key));
                    Out.Add(SPolyMesh::EdgeHigh(Key));
                }
                break;
            case EPolyElement::Face:
                for (int32 Face : Selection.Faces)
                {
                    for (uint32 Vertex : Mesh.FaceVertices(Face))
                    {
                        Out.Add(Vertex);
                    }
                }
                break;
        }
        SortUnique(Out);
        return Out;
    }

    TVector<uint64> PolyOps::EdgesOf(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode)
    {
        TVector<uint64> Out;
        switch (Mode)
        {
            case EPolyElement::Vertex:
                for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
                {
                    ForEachFaceEdge(Mesh, Face, [&](uint32 A, uint32 B)
                    {
                        if (Selection.HasVertex(A) && Selection.HasVertex(B))
                        {
                            Out.Add(SPolyMesh::EdgeKey(A, B));
                        }
                    });
                }
                break;
            case EPolyElement::Edge:
                Out = Selection.Edges;
                break;
            case EPolyElement::Face:
                for (int32 Face : Selection.Faces)
                {
                    ForEachFaceEdge(Mesh, Face, [&](uint32 A, uint32 B) { Out.Add(SPolyMesh::EdgeKey(A, B)); });
                }
                break;
        }
        SortUnique(Out);
        return Out;
    }

    TVector<int32> PolyOps::FacesOf(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode)
    {
        TVector<int32> Out;
        switch (Mode)
        {
            case EPolyElement::Vertex:
                for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
                {
                    bool bAll = true;
                    for (uint32 Vertex : Mesh.FaceVertices(Face))
                    {
                        bAll = bAll && Selection.HasVertex(Vertex);
                    }
                    if (bAll)
                    {
                        Out.Add(Face);
                    }
                }
                break;
            case EPolyElement::Edge:
                for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
                {
                    bool bAll = true;
                    ForEachFaceEdge(Mesh, Face, [&](uint32 A, uint32 B) { bAll = bAll && Selection.HasEdge(A, B); });
                    if (bAll)
                    {
                        Out.Add(Face);
                    }
                }
                break;
            case EPolyElement::Face:
                Out = Selection.Faces;
                break;
        }
        SortUnique(Out);
        return Out;
    }

    FPolySelection PolyOps::ConvertSelection(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement From, EPolyElement To)
    {
        FPolySelection Out;
        switch (To)
        {
            case EPolyElement::Vertex: Out.Vertices = VerticesOf(Mesh, Selection, From); break;
            case EPolyElement::Edge:   Out.Edges = EdgesOf(Mesh, Selection, From); break;
            case EPolyElement::Face:   Out.Faces = FacesOf(Mesh, Selection, From); break;
        }
        return Out;
    }

    FPolySelection PolyOps::SelectAll(const SPolyMesh& Mesh, EPolyElement Mode)
    {
        FPolySelection Out;
        switch (Mode)
        {
            case EPolyElement::Vertex:
                Out.Vertices.SetNum(Mesh.NumVertices());
                Algo::Iota(Out.Vertices, 0u);
                break;
            case EPolyElement::Edge:
                Out.Edges = AllEdges(Mesh);
                break;
            case EPolyElement::Face:
                Out.Faces.SetNum(Mesh.NumFaces());
                Algo::Iota(Out.Faces, 0);
                break;
        }
        return Out;
    }

    FPolySelection PolyOps::InvertSelection(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode)
    {
        FPolySelection All = SelectAll(Mesh, Mode);
        All.Vertices.RemoveAll([&](uint32 Vertex) { return Selection.HasVertex(Vertex); });
        All.Edges.RemoveAll([&](uint64 Key) { return Algo::BinarySearch(Selection.Edges, Key); });
        All.Faces.RemoveAll([&](int32 Face) { return Selection.HasFace(Face); });
        return All;
    }

    FPolySelection PolyOps::GrowSelection(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode)
    {
        const TVector<uint32> Seeds = VerticesOf(Mesh, Selection, Mode);
        FPolySelection Touching;
        Touching.Vertices = Seeds;

        FPolySelection Out = Selection;
        if (Mode == EPolyElement::Vertex)
        {
            const TVector<TVector<uint32>> Neighbors = VertexNeighbors(Mesh);
            for (uint32 Vertex : Seeds)
            {
                Out.Vertices.Append(Neighbors[Vertex]);
            }
        }
        else if (Mode == EPolyElement::Edge)
        {
            for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
            {
                ForEachFaceEdge(Mesh, Face, [&](uint32 A, uint32 B)
                {
                    if (Touching.HasVertex(A) || Touching.HasVertex(B))
                    {
                        Out.Edges.Add(SPolyMesh::EdgeKey(A, B));
                    }
                });
            }
        }
        else
        {
            for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
            {
                for (uint32 Vertex : Mesh.FaceVertices(Face))
                {
                    if (Touching.HasVertex(Vertex))
                    {
                        Out.Faces.Add(Face);
                        break;
                    }
                }
            }
        }
        Out.Normalize();
        return Out;
    }

    FPolySelection PolyOps::ShrinkSelection(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode)
    {
        // A vertex stays only when every face around it is fully inside the selection.
        const TVector<int32> Inside = Mode == EPolyElement::Face ? Selection.Faces : FacesOf(Mesh, Selection, Mode);
        TVector<uint8> Interior;
        Interior.SetNum(Mesh.NumVertices(), (uint8)1);
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            if (Algo::BinarySearch(Inside, Face))
            {
                continue;
            }
            for (uint32 Vertex : Mesh.FaceVertices(Face))
            {
                Interior[Vertex] = 0;
            }
        }

        FPolySelection Out;
        if (Mode == EPolyElement::Vertex)
        {
            for (uint32 Vertex : Selection.Vertices)
            {
                if (Interior[Vertex])
                {
                    Out.Vertices.Add(Vertex);
                }
            }
        }
        else if (Mode == EPolyElement::Edge)
        {
            for (uint64 Key : Selection.Edges)
            {
                if (Interior[SPolyMesh::EdgeLow(Key)] && Interior[SPolyMesh::EdgeHigh(Key)])
                {
                    Out.Edges.Add(Key);
                }
            }
        }
        else
        {
            for (int32 Face : Selection.Faces)
            {
                bool bKeep = true;
                for (uint32 Vertex : Mesh.FaceVertices(Face))
                {
                    bKeep = bKeep && Interior[Vertex];
                }
                if (bKeep)
                {
                    Out.Faces.Add(Face);
                }
            }
        }
        return Out;
    }

    FPolySelection PolyOps::SelectConnected(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode)
    {
        const TVector<TVector<uint32>> Neighbors = VertexNeighbors(Mesh);
        TVector<uint8> Reached;
        Reached.SetNum(Mesh.NumVertices(), (uint8)0);
        TVector<uint32> Stack = VerticesOf(Mesh, Selection, Mode);
        for (uint32 Vertex : Stack)
        {
            Reached[Vertex] = 1;
        }
        while (!Stack.IsEmpty())
        {
            const uint32 Vertex = Stack.Pop();
            for (uint32 Next : Neighbors[Vertex])
            {
                if (!Reached[Next])
                {
                    Reached[Next] = 1;
                    Stack.Add(Next);
                }
            }
        }

        FPolySelection Vertices;
        for (int32 Vertex = 0; Vertex < Mesh.NumVertices(); ++Vertex)
        {
            if (Reached[Vertex])
            {
                Vertices.Vertices.Add((uint32)Vertex);
            }
        }
        return ConvertSelection(Mesh, Vertices, EPolyElement::Vertex, Mode);
    }

    FPolySelection PolyOps::SelectEdgeLoop(const SPolyMesh& Mesh, uint32 A, uint32 B)
    {
        FPolyTopology Topology;
        Topology.Build(Mesh);
        const TVector<TVector<uint32>> Neighbors = VertexNeighbors(Mesh);

        FPolySelection Out;
        Out.Edges.Add(SPolyMesh::EdgeKey(A, B));

        // Through a four-way vertex the loop takes the edge sharing no face with the one it arrived on.
        const auto Walk = [&](uint32 From, uint32 To)
        {
            for (int32 Guard = 0; Guard < Mesh.NumCorners(); ++Guard)
            {
                const int32 Edge = Topology.FindEdge(From, To);
                if (Edge < 0)
                {
                    return;
                }

                uint32 Next = UINT32_MAX;
                const TVector<uint32>& Around = Neighbors[To];
                if (Topology.IsBoundary(Edge))
                {
                    for (uint32 Candidate : Around)
                    {
                        const int32 Other = Topology.FindEdge(To, Candidate);
                        if (Candidate != From && Other >= 0 && Topology.IsBoundary(Other))
                        {
                            Next = Candidate;
                            break;
                        }
                    }
                }
                else if (Around.Num() == 4)
                {
                    const FPolyTopology::FEdge& Arrived = Topology.Edges[Edge];
                    for (uint32 Candidate : Around)
                    {
                        if (Candidate == From)
                        {
                            continue;
                        }
                        const FPolyTopology::FEdge& Leaving = Topology.Edges[Topology.FindEdge(To, Candidate)];
                        bool bSharesFace = false;
                        for (int32 i = 0; i < Math::Min(Arrived.FaceCount, 2); ++i)
                        {
                            for (int32 j = 0; j < Math::Min(Leaving.FaceCount, 2); ++j)
                            {
                                bSharesFace = bSharesFace || Arrived.Faces[i] == Leaving.Faces[j];
                            }
                        }
                        if (!bSharesFace)
                        {
                            Next = Candidate;
                            break;
                        }
                    }
                }

                if (Next == UINT32_MAX)
                {
                    return;
                }
                const uint64 Key = SPolyMesh::EdgeKey(To, Next);
                if (Algo::Contains(Out.Edges, Key))
                {
                    return;
                }
                Out.Edges.Add(Key);
                From = To;
                To = Next;
            }
        };

        Walk(A, B);
        Walk(B, A);
        Out.Normalize();
        return Out;
    }

    FPolySelection PolyOps::SelectEdgeRing(const SPolyMesh& Mesh, uint32 A, uint32 B)
    {
        FPolyTopology Topology;
        Topology.Build(Mesh);

        FPolySelection Out;
        Out.Edges.Add(SPolyMesh::EdgeKey(A, B));

        const int32 StartEdge = Topology.FindEdge(A, B);
        if (StartEdge < 0)
        {
            return Out;
        }

        const FPolyTopology::FEdge& Start = Topology.Edges[StartEdge];
        for (int32 Side = 0; Side < Math::Min(Start.FaceCount, 2); ++Side)
        {
            int32 Face = Start.Faces[Side];
            uint32 From = A;
            uint32 To = B;
            for (int32 Guard = 0; Guard < Mesh.NumFaces() && Face >= 0; ++Guard)
            {
                uint32 NextA = 0;
                uint32 NextB = 0;
                if (!OppositeQuadEdge(Mesh, Face, From, To, NextA, NextB))
                {
                    break;
                }
                const uint64 Key = SPolyMesh::EdgeKey(NextA, NextB);
                if (Algo::Contains(Out.Edges, Key))
                {
                    break;
                }
                Out.Edges.Add(Key);
                const int32 Edge = Topology.FindEdge(NextA, NextB);
                Face = Edge >= 0 ? Topology.OtherFace(Edge, Face) : -1;
                From = NextA;
                To = NextB;
            }
        }
        Out.Normalize();
        return Out;
    }

    FPolySelection PolyOps::SelectByMaterial(const SPolyMesh& Mesh, uint32 Material)
    {
        FPolySelection Out;
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            if (Mesh.FaceMaterials[Face] == Material)
            {
                Out.Faces.Add(Face);
            }
        }
        return Out;
    }

    FPolySelection PolyOps::SelectByNormal(const SPolyMesh& Mesh, const FVector3& Direction, float MaxAngleDegrees)
    {
        FPolySelection Out;
        const FVector3 Want = PolyWork::SafeNormalize(Direction);
        const float MinCos = Math::Cos(Math::Radians(MaxAngleDegrees));
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            if (Math::Dot(Mesh.FaceNormal(Face), Want) >= MinCos - 1e-5f)
            {
                Out.Faces.Add(Face);
            }
        }
        return Out;
    }

    FVector3 PolyOps::SelectionCenter(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode)
    {
        const TVector<uint32> Vertices = VerticesOf(Mesh, Selection, Mode);
        FVector3 Sum(0.0f);
        for (uint32 Vertex : Vertices)
        {
            Sum += Mesh.Positions[Vertex];
        }
        return Vertices.IsEmpty() ? Sum : Sum / (float)Vertices.Num();
    }

    FVector3 PolyOps::SelectionNormal(const SPolyMesh& Mesh, const FPolySelection& Selection, EPolyElement Mode)
    {
        FVector3 Sum(0.0f);
        if (Mode == EPolyElement::Face)
        {
            for (int32 Face : Selection.Faces)
            {
                Sum += Mesh.FaceNormal(Face) * Math::Max(Mesh.FaceArea(Face), 1e-6f);
            }
        }
        else
        {
            FPolySelection Touching;
            Touching.Vertices = VerticesOf(Mesh, Selection, Mode);
            for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
            {
                for (uint32 Vertex : Mesh.FaceVertices(Face))
                {
                    if (Touching.HasVertex(Vertex))
                    {
                        Sum += Mesh.FaceNormal(Face);
                        break;
                    }
                }
            }
        }
        return PolyWork::SafeNormalize(Sum);
    }
}
