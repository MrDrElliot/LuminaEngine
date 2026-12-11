#include "RuntimePCH.h"
#include "PolyMeshWork.h"

#include "Containers/Algorithm.h"
#include "PolyGeometry.h"

namespace Lumina::PolyWork
{
    int32 FFace::IndexOf(uint32 Vertex) const
    {
        for (int32 k = 0; k < Verts.Num(); ++k)
        {
            if (Verts[k] == Vertex)
            {
                return k;
            }
        }
        return -1;
    }

    void FFace::Reverse()
    {
        Algo::Reverse(Verts);
        Algo::Reverse(UVs);
    }

    FVector2 FUVFrame::At(const FVector3& P) const
    {
        const FVector3 D = P - Origin;
        return OriginUV + FVector2(Math::Dot(D, GradU), Math::Dot(D, GradV));
    }

    FMesh::FMesh(const SPolyMesh& Mesh)
    {
        Positions = Mesh.Positions;
        HardEdges = Mesh.HardEdges;
        Faces.Reserve(Mesh.NumFaces());
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            FFace& Out = Faces.AddDefaultedGetRef();
            for (uint32 Vertex : Mesh.FaceVertices(Face))
            {
                Out.Verts.Add(Vertex);
            }
            for (const FVector2& UV : Mesh.FaceUVs(Face))
            {
                Out.UVs.Add(UV);
            }
            Out.Material = Mesh.FaceMaterials[Face];
            Out.Flags = Mesh.FaceFlags[Face];
        }
    }

    int32 FMesh::AddFace(TVector<uint32> Verts, TVector<FVector2> UVs, uint32 Material, uint8 Flags)
    {
        FFace& Face = Faces.AddDefaultedGetRef();
        if (UVs.Num() != Verts.Num())
        {
            UVs.Reset();
            UVs.SetNum(Verts.Num(), FVector2(0.0f));
            Flags |= PolyFaceFlags::AutoUV;
        }
        Face.Verts = Move(Verts);
        Face.UVs = Move(UVs);
        Face.Material = Material;
        Face.Flags = Flags;
        return Faces.Num() - 1;
    }

    int32 FMesh::AddAutoFace(TVector<uint32> Verts, uint32 Material)
    {
        return AddFace(Move(Verts), {}, Material, PolyFaceFlags::AutoUV);
    }

    FVector3 FMesh::FaceNormal(int32 Face) const
    {
        TVector<FVector3> Loop;
        for (uint32 Vertex : Faces[Face].Verts)
        {
            Loop.Add(Positions[Vertex]);
        }
        return SafeNormalize(PolyGeometry::NewellNormal(Loop));
    }

    FVector3 FMesh::FaceCenter(int32 Face) const
    {
        FVector3 Sum(0.0f);
        for (uint32 Vertex : Faces[Face].Verts)
        {
            Sum += Positions[Vertex];
        }
        return Faces[Face].Verts.IsEmpty() ? Sum : Sum / (float)Faces[Face].Verts.Num();
    }

    FUVFrame FMesh::UVFrame(int32 FaceIndex) const
    {
        const FFace& Face = Faces[FaceIndex];
        FUVFrame Frame;
        if (Face.Verts.IsEmpty())
        {
            return Frame;
        }

        Frame.Origin = Positions[Face.Verts[0]];
        Frame.OriginUV = Face.UVs[0];

        float BestArea = 0.0f;
        int32 Best = -1;
        for (int32 k = 1; k + 1 < Face.Num(); ++k)
        {
            const float Area = Math::Length(Math::Cross(Positions[Face.Verts[k]] - Frame.Origin, Positions[Face.Verts[k + 1]] - Frame.Origin));
            if (Area > BestArea)
            {
                BestArea = Area;
                Best = k;
            }
        }
        if (Best < 0 || BestArea < 1e-12f)
        {
            return Frame;
        }

        const FVector3 E1 = Positions[Face.Verts[Best]] - Frame.Origin;
        const FVector3 E2 = Positions[Face.Verts[Best + 1]] - Frame.Origin;
        const FVector2 D1 = Face.UVs[Best] - Frame.OriginUV;
        const FVector2 D2 = Face.UVs[Best + 1] - Frame.OriginUV;

        const float A11 = Math::Dot(E1, E1);
        const float A12 = Math::Dot(E1, E2);
        const float A22 = Math::Dot(E2, E2);
        const float Det = A11 * A22 - A12 * A12;
        if (Math::Abs(Det) < 1e-20f)
        {
            return Frame;
        }

        // Gradients live in the face plane, so solve for their weights on the two edges.
        const auto Solve = [&](float R1, float R2)
        {
            const float Wa = ( A22 * R1 - A12 * R2) / Det;
            const float Wb = (-A12 * R1 + A11 * R2) / Det;
            return E1 * Wa + E2 * Wb;
        };
        Frame.GradU = Solve(D1.x, D2.x);
        Frame.GradV = Solve(D1.y, D2.y);
        return Frame;
    }

    FVector2 FMesh::UVAt(int32 Face, const FVector3& P) const
    {
        return Faces[Face].IsAutoUV() ? FVector2(0.0f) : UVFrame(Face).At(P);
    }

    bool FMesh::IsHard(uint32 A, uint32 B) const
    {
        return Algo::Contains(HardEdges, SPolyMesh::EdgeKey(A, B));
    }

    void FMesh::SetHard(uint32 A, uint32 B)
    {
        HardEdges.Add(SPolyMesh::EdgeKey(A, B));
    }

    void FMesh::RemapVertices(TSpan<const uint32> Remap)
    {
        for (FFace& Face : Faces)
        {
            if (Face.bDead)
            {
                continue;
            }

            TVector<uint32> Verts;
            TVector<FVector2> UVs;
            for (int32 k = 0; k < Face.Num(); ++k)
            {
                const uint32 Vertex = Remap[Face.Verts[k]];
                if (!Verts.IsEmpty() && Verts.Last() == Vertex)
                {
                    continue;
                }
                Verts.Add(Vertex);
                UVs.Add(Face.UVs[k]);
            }
            while (Verts.Num() > 1 && Verts.Last() == Verts[0])
            {
                Verts.Pop();
                UVs.Pop();
            }

            Face.bDead = Verts.Num() < 3;
            Face.Verts = Move(Verts);
            Face.UVs = Move(UVs);
        }

        for (uint64& Key : HardEdges)
        {
            Key = SPolyMesh::EdgeKey(Remap[SPolyMesh::EdgeLow(Key)], Remap[SPolyMesh::EdgeHigh(Key)]);
        }
    }

    FPackResult Pack(const FMesh& Work, SPolyMesh& Out)
    {
        FPackResult Result;
        Result.FaceRemap.SetNum(Work.Faces.Num(), -1);

        Out.Reset();
        Out.Positions = Work.Positions;

        TVector<uint32> Verts;
        TVector<FVector2> UVs;
        for (int32 FaceIndex = 0; FaceIndex < Work.Faces.Num(); ++FaceIndex)
        {
            const FFace& Face = Work.Faces[FaceIndex];
            if (Face.bDead)
            {
                continue;
            }

            Verts.Reset();
            UVs.Reset();
            for (int32 k = 0; k < Face.Num(); ++k)
            {
                if (!Verts.IsEmpty() && Verts.Last() == Face.Verts[k])
                {
                    continue;
                }
                Verts.Add(Face.Verts[k]);
                UVs.Add(Face.UVs[k]);
            }
            while (Verts.Num() > 1 && Verts.Last() == Verts[0])
            {
                Verts.Pop();
                UVs.Pop();
            }
            if (Verts.Num() < 3)
            {
                continue;
            }

            Result.FaceRemap[FaceIndex] = Out.AddFace(Verts, UVs, Face.Material, Face.Flags);
        }

        Out.HardEdges = Work.HardEdges;
        Algo::Sort(Out.HardEdges);
        Out.HardEdges.SetNum((int32)(Algo::Unique(Out.HardEdges) - Out.HardEdges.begin()));
        Out.RemoveUnusedVertices(&Result.VertexRemap);
        Out.PruneHardEdges();
        return Result;
    }

    FPolySelection Finish(const FMesh& Work, SPolyMesh& Out, TSpan<const int32> Faces, TSpan<const uint32> Vertices, TSpan<const uint64> Edges)
    {
        const FPackResult Packed = Pack(Work, Out);

        FPolySelection Selection;
        for (int32 Face : Faces)
        {
            if (Face >= 0 && Face < Packed.FaceRemap.Num() && Packed.FaceRemap[Face] >= 0)
            {
                Selection.Faces.Add(Packed.FaceRemap[Face]);
            }
        }
        for (uint32 Vertex : Vertices)
        {
            if (Vertex < (uint32)Packed.VertexRemap.Num() && Packed.VertexRemap[Vertex] >= 0)
            {
                Selection.Vertices.Add((uint32)Packed.VertexRemap[Vertex]);
            }
        }
        for (uint64 Key : Edges)
        {
            const uint32 A = SPolyMesh::EdgeLow(Key);
            const uint32 B = SPolyMesh::EdgeHigh(Key);
            if (A < (uint32)Packed.VertexRemap.Num() && B < (uint32)Packed.VertexRemap.Num()
                && Packed.VertexRemap[A] >= 0 && Packed.VertexRemap[B] >= 0 && Packed.VertexRemap[A] != Packed.VertexRemap[B])
            {
                Selection.Edges.Add(SPolyMesh::EdgeKey((uint32)Packed.VertexRemap[A], (uint32)Packed.VertexRemap[B]));
            }
        }
        Selection.Normalize();
        Selection.Validate(Out);
        return Selection;
    }

    FAdjacency::FAdjacency(const FMesh& Mesh)
    {
        VertexFaces.SetNum(Mesh.Positions.Num());
        for (int32 FaceIndex = 0; FaceIndex < Mesh.Faces.Num(); ++FaceIndex)
        {
            const FFace& Face = Mesh.Faces[FaceIndex];
            if (Face.bDead)
            {
                continue;
            }
            for (int32 k = 0; k < Face.Num(); ++k)
            {
                EdgeFaces.FindOrAdd(SPolyMesh::EdgeKey(Face.Verts[k], Face.Verts[(k + 1) % Face.Num()])).Add(FaceIndex);
                TVector<int32>& Around = VertexFaces[Face.Verts[k]];
                if (Around.IsEmpty() || Around.Last() != FaceIndex)
                {
                    Around.Add(FaceIndex);
                }
            }
        }
    }

    int32 FAdjacency::EdgeFaceCount(uint32 A, uint32 B) const
    {
        const TVector<int32>* Faces = FacesOfEdge(A, B);
        return Faces != nullptr ? Faces->Num() : 0;
    }

    int32 FAdjacency::OtherFace(uint32 A, uint32 B, int32 Face) const
    {
        const TVector<int32>* Faces = FacesOfEdge(A, B);
        if (Faces == nullptr || Faces->Num() != 2)
        {
            return -1;
        }
        return (*Faces)[0] == Face ? (*Faces)[1] : (*Faces)[0];
    }

    TVector<TVector<uint32>> BoundaryLoops(const FMesh& Mesh, TSpan<const uint64> OnlyEdges)
    {
        const FAdjacency Adjacency(Mesh);

        // A face edge A to B with no neighbor leaves a hole whose filling face runs B to A.
        THashMap<uint32, uint32> HoleNext;
        for (const FFace& Face : Mesh.Faces)
        {
            if (Face.bDead)
            {
                continue;
            }
            for (int32 k = 0; k < Face.Num(); ++k)
            {
                const uint32 A = Face.Verts[k];
                const uint32 B = Face.Verts[(k + 1) % Face.Num()];
                if (Adjacency.EdgeFaceCount(A, B) == 1)
                {
                    HoleNext.FindOrAdd(B) = A;
                }
            }
        }

        TVector<TVector<uint32>> Loops;
        THashMap<uint32, bool> Visited;
        for (const auto& [Start, FirstNext] : HoleNext)
        {
            if (Visited.Find(Start) != nullptr)
            {
                continue;
            }

            TVector<uint32> Loop;
            uint32 Current = Start;
            bool bClosed = false;
            while (Loop.Num() <= (int32)HoleNext.Num())
            {
                if (Visited.Find(Current) != nullptr)
                {
                    bClosed = Current == Start && !Loop.IsEmpty();
                    break;
                }
                Visited.FindOrAdd(Current) = true;
                Loop.Add(Current);
                const uint32* Next = HoleNext.Find(Current);
                if (Next == nullptr)
                {
                    break;
                }
                Current = *Next;
            }

            if (!bClosed || Loop.Num() < 3)
            {
                continue;
            }

            if (!OnlyEdges.IsEmpty())
            {
                bool bTouches = false;
                for (int32 k = 0; k < Loop.Num() && !bTouches; ++k)
                {
                    bTouches = Algo::BinarySearch(OnlyEdges, SPolyMesh::EdgeKey(Loop[k], Loop[(k + 1) % Loop.Num()]));
                }
                if (!bTouches)
                {
                    continue;
                }
            }
            Loops.Add(Move(Loop));
        }
        return Loops;
    }

    void MergeFragments(FMesh& Work, const TVector<int32>& Group)
    {
        THashMap<int32, TVector<int32>> Groups;
        for (int32 Face = 0; Face < Work.Faces.Num(); ++Face)
        {
            if (!Work.Faces[Face].bDead)
            {
                Groups.FindOrAdd(Group[Face]).Add(Face);
            }
        }

        for (auto& [Key, Faces] : Groups)
        {
            if (Faces.Num() < 2)
            {
                continue;
            }

            // Components of fragments joined by a shared edge, each merged on its own.
            THashMap<uint64, int32> FirstByEdge;
            TVector<int32> Parent;
            Parent.SetNum(Faces.Num());
            Algo::Iota(Parent, 0);
            const auto Find = [&](int32 X)
            {
                while (Parent[X] != X)
                {
                    X = Parent[X] = Parent[Parent[X]];
                }
                return X;
            };
            for (int32 i = 0; i < Faces.Num(); ++i)
            {
                const FFace& Face = Work.Faces[Faces[i]];
                for (int32 k = 0; k < Face.Num(); ++k)
                {
                    const uint64 Edge = SPolyMesh::EdgeKey(Face.Verts[k], Face.Verts[(k + 1) % Face.Num()]);
                    if (const int32* Other = FirstByEdge.Find(Edge))
                    {
                        Parent[Find(i)] = Find(*Other);
                    }
                    else
                    {
                        FirstByEdge.FindOrAdd(Edge) = i;
                    }
                }
            }

            THashMap<int32, TVector<int32>> Components;
            for (int32 i = 0; i < Faces.Num(); ++i)
            {
                Components.FindOrAdd(Find(i)).Add(Faces[i]);
            }

            for (auto& [Root, Members] : Components)
            {
                if (Members.Num() < 2)
                {
                    continue;
                }

                THashMap<uint64, int32> Directed;
                THashMap<uint32, FVector2> CornerUV;
                for (int32 Face : Members)
                {
                    const FFace& F = Work.Faces[Face];
                    for (int32 k = 0; k < F.Num(); ++k)
                    {
                        const uint32 A = F.Verts[k];
                        const uint32 B = F.Verts[(k + 1) % F.Num()];
                        const uint64 Reverse = ((uint64)B << 32) | A;
                        if (int32* Opposite = Directed.Find(Reverse); Opposite != nullptr && *Opposite > 0)
                        {
                            --*Opposite;
                        }
                        else
                        {
                            ++Directed.FindOrAdd(((uint64)A << 32) | B);
                        }
                        if (CornerUV.Find(A) == nullptr)
                        {
                            CornerUV.FindOrAdd(A) = F.UVs[k];
                        }
                    }
                }

                THashMap<uint32, uint32> Next;
                int32 Remaining = 0;
                bool bBranches = false;
                for (const auto& [Edge, Count] : Directed)
                {
                    if (Count <= 0)
                    {
                        continue;
                    }
                    const uint32 A = (uint32)(Edge >> 32);
                    bBranches = bBranches || Count > 1 || Next.Find(A) != nullptr;
                    Next.FindOrAdd(A) = (uint32)Edge;
                    ++Remaining;
                }
                if (bBranches || Remaining < 3)
                {
                    continue;
                }

                TVector<uint32> Loop;
                const uint32 Start = Next.begin()->Key;
                uint32 Current = Start;
                do
                {
                    Loop.Add(Current);
                    const uint32* Step = Next.Find(Current);
                    if (Step == nullptr)
                    {
                        break;
                    }
                    Current = *Step;
                }
                while (Current != Start && Loop.Num() <= Remaining);

                if (Current != Start || Loop.Num() != Remaining)
                {
                    continue;
                }

                const FFace& First = Work.Faces[Members[0]];
                TVector<FVector2> UVs;
                for (uint32 Vertex : Loop)
                {
                    UVs.Add(*CornerUV.Find(Vertex));
                }
                const uint32 Material = First.Material;
                const uint8 Flags = First.Flags;
                for (int32 Face : Members)
                {
                    Work.Faces[Face].bDead = true;
                }
                Work.AddFace(Move(Loop), Move(UVs), Material, Flags);
            }
        }
    }

    void RemoveCollinear(FMesh& Work, float Distance)
    {
        for (bool bChanged = true; bChanged; )
        {
            bChanged = false;
            TVector<TVector<uint32>> Neighbors;
            Neighbors.SetNum(Work.Positions.Num());
            for (const FFace& Face : Work.Faces)
            {
                if (Face.bDead)
                {
                    continue;
                }
                for (int32 k = 0; k < Face.Num(); ++k)
                {
                    const uint32 A = Face.Verts[k];
                    const uint32 B = Face.Verts[(k + 1) % Face.Num()];
                    if (!Algo::Contains(Neighbors[A], B))
                    {
                        Neighbors[A].Add(B);
                    }
                    if (!Algo::Contains(Neighbors[B], A))
                    {
                        Neighbors[B].Add(A);
                    }
                }
            }

            TVector<uint8> Remove;
            Remove.SetNum(Work.Positions.Num(), (uint8)0);
            for (int32 Vertex = 0; Vertex < Work.Positions.Num(); ++Vertex)
            {
                if (Neighbors[Vertex].Num() != 2)
                {
                    continue;
                }
                const uint32 A = Neighbors[Vertex][0];
                const uint32 B = Neighbors[Vertex][1];
                if (Remove[A] || Remove[B])
                {
                    continue;
                }
                const FVector3 PA = Work.Positions[A];
                const FVector3 AB = Work.Positions[B] - PA;
                const float LengthSq = Math::Dot(AB, AB);
                if (LengthSq < 1e-12f)
                {
                    continue;
                }
                const float T = Math::Dot(Work.Positions[Vertex] - PA, AB) / LengthSq;
                if (T > 0.0f && T < 1.0f && Math::Length(PA + AB * T - Work.Positions[Vertex]) <= Distance)
                {
                    Remove[Vertex] = 1;
                    bChanged = true;
                }
            }

            if (!bChanged)
            {
                break;
            }
            for (FFace& Face : Work.Faces)
            {
                if (Face.bDead)
                {
                    continue;
                }
                TVector<uint32> Verts;
                TVector<FVector2> UVs;
                for (int32 k = 0; k < Face.Num(); ++k)
                {
                    if (!Remove[Face.Verts[k]])
                    {
                        Verts.Add(Face.Verts[k]);
                        UVs.Add(Face.UVs[k]);
                    }
                }
                Face.bDead = Verts.Num() < 3;
                Face.Verts = Move(Verts);
                Face.UVs = Move(UVs);
            }
        }
    }
}
