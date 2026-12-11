#include "RuntimePCH.h"
#include "PolyMeshOps.h"

#include "Containers/Algorithm.h"
#include "Containers/HashTable.h"
#include "PolyGeometry.h"
#include "PolyMeshWork.h"

namespace Lumina
{
    using PolyWork::FAdjacency;
    using PolyWork::FFace;
    using PolyWork::FMesh;
    using PolyWork::FUVFrame;
    using PolyWork::SafeNormalize;

    namespace
    {
        TVector<int32> ValidFaces(const FMesh& Mesh, TSpan<const int32> Faces)
        {
            TVector<int32> Out;
            for (int32 Face : Faces)
            {
                if (Face >= 0 && Face < Mesh.Faces.Num() && !Mesh.Faces[Face].bDead)
                {
                    Out.Add(Face);
                }
            }
            Algo::Sort(Out);
            Out.SetNum((int32)(Algo::Unique(Out) - Out.begin()));
            return Out;
        }

        TVector<uint64> SortedEdges(TSpan<const uint64> Edges)
        {
            TVector<uint64> Out;
            Out.Append(Edges.GetData(), Edges.Num());
            Algo::Sort(Out);
            Out.SetNum((int32)(Algo::Unique(Out) - Out.begin()));
            return Out;
        }

        TVector<uint8> VertexMask(int32 Count, TSpan<const uint32> Vertices)
        {
            TVector<uint8> Mask;
            Mask.SetNum(Count, (uint8)0);
            for (uint32 Vertex : Vertices)
            {
                if (Vertex < (uint32)Count)
                {
                    Mask[Vertex] = 1;
                }
            }
            return Mask;
        }

        // Index of the corner starting the directed edge A to B, or -1.
        int32 DirectedEdgeIndex(const FFace& Face, uint32 A, uint32 B)
        {
            for (int32 k = 0; k < Face.Num(); ++k)
            {
                if (Face.Verts[k] == A && Face.Verts[(k + 1) % Face.Num()] == B)
                {
                    return k;
                }
            }
            return -1;
        }

        float AngleBetween(const FVector3& A, const FVector3& B)
        {
            const float Lengths = Math::Length(A) * Math::Length(B);
            if (Lengths < 1e-20f)
            {
                return Math::HalfPi<float>();
            }
            return Math::Acos(Math::Clamp(Math::Dot(A, B) / Lengths, -1.0f, 1.0f));
        }

        struct FUnionFind
        {
            TVector<int32> Parent;

            explicit FUnionFind(int32 Count)
            {
                Parent.SetNum(Count);
                Algo::Iota(Parent, 0);
            }

            int32 Find(int32 X)
            {
                while (Parent[X] != X)
                {
                    Parent[X] = Parent[Parent[X]];
                    X = Parent[X];
                }
                return X;
            }

            void Join(int32 A, int32 B)
            {
                A = Find(A);
                B = Find(B);
                if (A != B)
                {
                    Parent[Math::Max(A, B)] = Math::Min(A, B);
                }
            }
        };

        struct FRegionSplit
        {
            struct FBoundary
            {
                int32  Face;
                uint32 A;
                uint32 B;
                uint32 NewA;
                uint32 NewB;
            };

            TVector<FBoundary> Boundary;
            TVector<uint32>    NewVertices;
        };

        // Gives each region its own copy of its vertices and repoints the region's faces to them.
        FRegionSplit SplitRegions(FMesh& Mesh, TSpan<const int32> Faces, bool bIndividual)
        {
            FRegionSplit Split;
            TVector<int32> RegionOf;
            RegionOf.SetNum(Mesh.Faces.Num(), -1);
            for (int32 Face : Faces)
            {
                RegionOf[Face] = bIndividual ? Face : 0;
            }

            const FAdjacency Adjacency(Mesh);
            for (int32 Face : Faces)
            {
                const FFace& F = Mesh.Faces[Face];
                for (int32 k = 0; k < F.Num(); ++k)
                {
                    const uint32 A = F.Verts[k];
                    const uint32 B = F.Verts[(k + 1) % F.Num()];
                    bool bInterior = false;
                    if (const TVector<int32>* Across = Adjacency.FacesOfEdge(A, B))
                    {
                        for (int32 Other : *Across)
                        {
                            bInterior = bInterior || (Other != Face && RegionOf[Other] == RegionOf[Face]);
                        }
                    }
                    if (!bInterior)
                    {
                        Split.Boundary.Add({ Face, A, B, 0u, 0u });
                    }
                }
            }

            THashMap<uint64, uint32> NewVertex;
            const auto NewOf = [&](int32 Region, uint32 Old)
            {
                const uint64 Key = ((uint64)(uint32)Region << 32) | Old;
                if (const uint32* Found = NewVertex.Find(Key))
                {
                    return *Found;
                }
                const FVector3 Position = Mesh.Positions[Old];
                const uint32 Created = Mesh.AddVertex(Position);
                NewVertex.FindOrAdd(Key) = Created;
                Split.NewVertices.Add(Created);
                return Created;
            };

            for (FRegionSplit::FBoundary& Edge : Split.Boundary)
            {
                Edge.NewA = NewOf(RegionOf[Edge.Face], Edge.A);
                Edge.NewB = NewOf(RegionOf[Edge.Face], Edge.B);
            }
            for (int32 Face : Faces)
            {
                for (uint32& Vertex : Mesh.Faces[Face].Verts)
                {
                    Vertex = NewOf(RegionOf[Face], Vertex);
                }
            }

            // Hard edges inside a region follow the region onto its new vertices.
            const int32 HardCount = Mesh.HardEdges.Num();
            for (int32 Index = 0; Index < HardCount; ++Index)
            {
                const uint64 Key = Mesh.HardEdges[Index];
                const uint32 A = SPolyMesh::EdgeLow(Key);
                const uint32 B = SPolyMesh::EdgeHigh(Key);
                for (int32 Face : Faces)
                {
                    const uint64 KeyA = ((uint64)(uint32)RegionOf[Face] << 32) | A;
                    const uint64 KeyB = ((uint64)(uint32)RegionOf[Face] << 32) | B;
                    const uint32* NewA = NewVertex.Find(KeyA);
                    const uint32* NewB = NewVertex.Find(KeyB);
                    if (NewA != nullptr && NewB != nullptr)
                    {
                        Mesh.SetHard(*NewA, *NewB);
                        break;
                    }
                }
            }
            return Split;
        }

        // Region vertex normals, averaged over the faces of the set that use each vertex.
        void RegionVertexNormals(const FMesh& Mesh, TSpan<const int32> Faces, TVector<FVector3>& OutNormals, TVector<float>& OutMinDot)
        {
            TVector<FVector3> FaceNormals;
            OutNormals.Reset();
            OutNormals.SetNum(Mesh.Positions.Num(), FVector3(0.0f));
            for (int32 Face : Faces)
            {
                const FVector3 N = Mesh.FaceNormal(Face);
                FaceNormals.Add(N);
                for (uint32 Vertex : Mesh.Faces[Face].Verts)
                {
                    OutNormals[Vertex] += N;
                }
            }
            for (FVector3& N : OutNormals)
            {
                N = SafeNormalize(N, FVector3(0.0f));
            }

            OutMinDot.Reset();
            OutMinDot.SetNum(Mesh.Positions.Num(), 1.0f);
            for (int32 Index = 0; Index < Faces.Num(); ++Index)
            {
                for (uint32 Vertex : Mesh.Faces[Faces[Index]].Verts)
                {
                    OutMinDot[Vertex] = Math::Min(OutMinDot[Vertex], Math::Dot(OutNormals[Vertex], FaceNormals[Index]));
                }
            }
        }

        // Rebuilds a face's loop, letting Expand replace each corner with any number of vertices.
        template<typename TExpand>
        void RebuildFace(FMesh& Mesh, int32 FaceIndex, const FUVFrame& Frame, TExpand&& Expand)
        {
            FFace& Face = Mesh.Faces[FaceIndex];
            TVector<uint32> Verts;
            TVector<FVector2> UVs;
            TVector<uint32> Replacement;
            for (int32 k = 0; k < Face.Num(); ++k)
            {
                Replacement.Reset();
                Expand(k, Replacement);
                for (uint32 Vertex : Replacement)
                {
                    Verts.Add(Vertex);
                    UVs.Add(Vertex == Face.Verts[k] ? Face.UVs[k] : (Face.IsAutoUV() ? FVector2(0.0f) : Frame.At(Mesh.Positions[Vertex])));
                }
            }
            Face.Verts = Move(Verts);
            Face.UVs = Move(UVs);
        }

        // Inserts the points each split edge carries into every face that uses the edge.
        void InsertEdgePoints(FMesh& Mesh, const THashMap<uint64, TVector<uint32>>& PointsLowToHigh, TSpan<const uint8> SkipFace)
        {
            for (int32 FaceIndex = 0; FaceIndex < Mesh.Faces.Num(); ++FaceIndex)
            {
                FFace& Face = Mesh.Faces[FaceIndex];
                if (Face.bDead || (FaceIndex < SkipFace.Num() && SkipFace[FaceIndex]))
                {
                    continue;
                }

                bool bTouched = false;
                for (int32 k = 0; k < Face.Num() && !bTouched; ++k)
                {
                    bTouched = PointsLowToHigh.Find(SPolyMesh::EdgeKey(Face.Verts[k], Face.Verts[(k + 1) % Face.Num()])) != nullptr;
                }
                if (!bTouched)
                {
                    continue;
                }

                TVector<uint32> Verts;
                TVector<FVector2> UVs;
                for (int32 k = 0; k < Face.Num(); ++k)
                {
                    const uint32 A = Face.Verts[k];
                    const uint32 B = Face.Verts[(k + 1) % Face.Num()];
                    Verts.Add(A);
                    UVs.Add(Face.UVs[k]);

                    const TVector<uint32>* Points = PointsLowToHigh.Find(SPolyMesh::EdgeKey(A, B));
                    if (Points == nullptr)
                    {
                        continue;
                    }

                    const float Length = Math::Max(Math::Length(Mesh.Positions[B] - Mesh.Positions[A]), 1e-12f);
                    const bool bForward = A < B;
                    for (int32 i = 0; i < Points->Num(); ++i)
                    {
                        const uint32 Point = (*Points)[bForward ? i : Points->Num() - 1 - i];
                        const float T = Math::Length(Mesh.Positions[Point] - Mesh.Positions[A]) / Length;
                        Verts.Add(Point);
                        UVs.Add(Math::Lerp(Face.UVs[k], Face.UVs[(k + 1) % Face.Num()], T));
                    }
                }
                Face.Verts = Move(Verts);
                Face.UVs = Move(UVs);
            }
        }

        void SplitFaceAt(FMesh& Mesh, int32 FaceIndex, int32 I, int32 J, TVector<int32>* OutFaces = nullptr)
        {
            const FFace Face = Mesh.Faces[FaceIndex];
            const int32 Count = Face.Num();
            TVector<uint32> VertsA, VertsB;
            TVector<FVector2> UVsA, UVsB;
            for (int32 k = I; ; k = (k + 1) % Count)
            {
                VertsA.Add(Face.Verts[k]);
                UVsA.Add(Face.UVs[k]);
                if (k == J)
                {
                    break;
                }
            }
            for (int32 k = J; ; k = (k + 1) % Count)
            {
                VertsB.Add(Face.Verts[k]);
                UVsB.Add(Face.UVs[k]);
                if (k == I)
                {
                    break;
                }
            }
            Mesh.Faces[FaceIndex].Verts = Move(VertsA);
            Mesh.Faces[FaceIndex].UVs = Move(UVsA);
            const int32 Added = Mesh.AddFace(Move(VertsB), Move(UVsB), Face.Material, Face.Flags);
            if (OutFaces != nullptr)
            {
                OutFaces->Add(FaceIndex);
                OutFaces->Add(Added);
            }
        }

        // Bridges two loops wound as faces that would cover them, picking the pairing with the shortest rungs.
        TVector<int32> BridgeLoops(FMesh& Mesh, const TVector<uint32>& LoopA, const TVector<uint32>& LoopB, uint32 Material)
        {
            TVector<int32> Added;
            const int32 Count = LoopA.Num();
            if (Count < 3 || LoopB.Num() != Count)
            {
                return Added;
            }
            for (uint32 Vertex : LoopA)
            {
                if (Algo::Contains(LoopB, Vertex))
                {
                    return Added;
                }
            }

            const auto Wrap = [Count](int32 Index) { return ((Index % Count) + Count) % Count; };
            int32 BestShift = 0;
            float BestCost = FLT_MAX;
            for (int32 Shift = 0; Shift < Count; ++Shift)
            {
                float Cost = 0.0f;
                for (int32 i = 0; i < Count; ++i)
                {
                    Cost += Math::Length(Mesh.Positions[LoopA[i]] - Mesh.Positions[LoopB[Wrap(Shift - i)]]);
                }
                if (Cost < BestCost)
                {
                    BestCost = Cost;
                    BestShift = Shift;
                }
            }

            for (int32 i = 0; i < Count; ++i)
            {
                Added.Add(Mesh.AddAutoFace({ LoopA[i], LoopA[Wrap(i + 1)], LoopB[Wrap(BestShift - i - 1)], LoopB[Wrap(BestShift - i)] }, Material));
            }
            return Added;
        }

        bool IsConvexLoop(const FMesh& Mesh, const TVector<uint32>& Loop, const FVector3& Normal)
        {
            const int32 Count = Loop.Num();
            for (int32 k = 0; k < Count; ++k)
            {
                const FVector3 In = Mesh.Positions[Loop[k]] - Mesh.Positions[Loop[(k + Count - 1) % Count]];
                const FVector3 Out = Mesh.Positions[Loop[(k + 1) % Count]] - Mesh.Positions[Loop[k]];
                if (Math::Dot(Math::Cross(In, Out), Normal) < -1e-7f)
                {
                    return false;
                }
            }
            return true;
        }

        int32 SharedVertexCount(const FFace& First, const FFace& Second)
        {
            int32 Count = 0;
            for (uint32 Vertex : First.Verts)
            {
                Count += Second.IndexOf(Vertex) >= 0 ? 1 : 0;
            }
            return Count;
        }

        // Joins the faces across a directed edge A to B of First into First, returning false when they cannot merge.
        bool MergeAcrossEdge(FMesh& Mesh, int32 First, int32 Second, uint32 A, uint32 B)
        {
            FFace& F1 = Mesh.Faces[First];
            FFace& F2 = Mesh.Faces[Second];
            int32 I1 = DirectedEdgeIndex(F1, A, B);
            int32 I2 = DirectedEdgeIndex(F2, B, A);
            if (I1 < 0 || I2 < 0)
            {
                I1 = DirectedEdgeIndex(F1, B, A);
                I2 = DirectedEdgeIndex(F2, A, B);
                Memory::Swap(A, B);
            }
            if (I1 < 0 || I2 < 0)
            {
                return false;
            }

            TVector<uint32> Verts;
            TVector<FVector2> UVs;
            for (int32 Step = 1; Step <= F1.Num(); ++Step)
            {
                const int32 k = (I1 + Step) % F1.Num();
                Verts.Add(F1.Verts[k]);
                UVs.Add(F1.UVs[k]);
            }
            for (int32 Step = 2; Step < F2.Num(); ++Step)
            {
                const int32 k = (I2 + Step) % F2.Num();
                Verts.Add(F2.Verts[k]);
                UVs.Add(F2.UVs[k]);
            }

            const bool bBothAuthored = !F1.IsAutoUV() && !F2.IsAutoUV();
            F1.Verts = Move(Verts);
            F1.UVs = Move(UVs);
            if (!bBothAuthored)
            {
                F1.Flags |= PolyFaceFlags::AutoUV;
            }
            F2.bDead = true;
            return true;
        }
    }

    void PolyOps::TransformVertices(SPolyMesh& Mesh, TSpan<const uint32> Vertices, const FMatrix4& Transform, float Falloff)
    {
        const TVector<FVector3> Original = Mesh.Positions;
        const TVector<uint8> Selected = VertexMask(Mesh.NumVertices(), Vertices);
        for (uint32 Vertex : Vertices)
        {
            if (Vertex < (uint32)Mesh.NumVertices())
            {
                Mesh.Positions[Vertex] = PolyWork::Transform(Transform, Original[Vertex]);
            }
        }

        if (Falloff <= 0.0f)
        {
            return;
        }

        for (int32 Vertex = 0; Vertex < Mesh.NumVertices(); ++Vertex)
        {
            if (Selected[Vertex])
            {
                continue;
            }
            float Nearest = FLT_MAX;
            for (uint32 Source : Vertices)
            {
                if (Source < (uint32)Mesh.NumVertices())
                {
                    Nearest = Math::Min(Nearest, Math::Length(Original[Vertex] - Original[Source]));
                }
            }
            if (Nearest >= Falloff)
            {
                continue;
            }
            const float T = 1.0f - Nearest / Falloff;
            const float Weight = T * T * (3.0f - 2.0f * T);
            Mesh.Positions[Vertex] = Math::Lerp(Original[Vertex], PolyWork::Transform(Transform, Original[Vertex]), Weight);
        }
    }

    namespace
    {
        // True when every wall the move would build lies back over the face already across that border, as pushing a box side inward does.
        bool MoveFoldsOntoNeighbors(const FMesh& Mesh, const TVector<int32>& Selected, const FVector3& Move)
        {
            const float Length = Math::Length(Move);
            if (Length < 1e-6f)
            {
                return false;
            }
            const FVector3 Along = Move / Length;
            const FAdjacency Adjacency(Mesh);
            TVector<uint8> InRegion;
            InRegion.SetNum(Mesh.Faces.Num(), 0);
            for (int32 Face : Selected)
            {
                InRegion[Face] = 1;
            }

            int32 Borders = 0;
            for (int32 Face : Selected)
            {
                const FFace& Loop = Mesh.Faces[Face];
                for (int32 k = 0; k < Loop.Num(); ++k)
                {
                    const uint32 A = Loop.Verts[k];
                    const uint32 B = Loop.Verts[(k + 1) % Loop.Num()];
                    const TVector<int32>* Around = Adjacency.FacesOfEdge(A, B);
                    int32 Outside = -1;
                    if (Around != nullptr)
                    {
                        for (int32 Other : *Around)
                        {
                            if (!InRegion[Other])
                            {
                                Outside = Other;
                            }
                        }
                    }
                    if (Outside < 0)
                    {
                        continue;
                    }
                    ++Borders;
                    const FVector3 EdgeMid = (Mesh.Positions[A] + Mesh.Positions[B]) * 0.5f;
                    const bool bInPlane = Math::Abs(Math::Dot(Mesh.FaceNormal(Outside), Along)) < 1e-3f;
                    const bool bTowardNeighbor = Math::Dot(Mesh.FaceCenter(Outside) - EdgeMid, Along) > 1e-5f;
                    if (!bInPlane || !bTowardNeighbor)
                    {
                        return false;
                    }
                }
            }
            return Borders > 0;
        }
    }

    FPolySelection PolyOps::ExtrudeFaces(SPolyMesh& Mesh, TSpan<const int32> Faces, float Distance, bool bIndividual, const FVector3& Direction)
    {
        FMesh Work(Mesh);
        const TVector<int32> Selected = ValidFaces(Work, Faces);
        if (Selected.IsEmpty())
        {
            return {};
        }

        // Faces pushed into their own solid move rather than leave walls folded back over their neighbors.
        if (!bIndividual)
        {
            const FVector3 Normal = Work.FaceNormal(Selected[0]);
            bool bPlanar = true;
            for (int32 Face : Selected)
            {
                bPlanar &= Math::Dot(Work.FaceNormal(Face), Normal) > 0.9999f;
            }
            const FVector3 Move = Math::Length(Direction) > 1e-6f ? Math::Normalize(Direction) * Distance : Normal * Distance;
            if (bPlanar && MoveFoldsOntoNeighbors(Work, Selected, Move))
            {
                TVector<uint8> Moved;
                Moved.SetNum(Work.Positions.Num(), 0);
                for (int32 Face : Selected)
                {
                    for (uint32 Vertex : Work.Faces[Face].Verts)
                    {
                        if (!Moved[Vertex])
                        {
                            Moved[Vertex] = 1;
                            Work.Positions[Vertex] += Move;
                        }
                    }
                }
                return PolyWork::Finish(Work, Mesh, Selected, {}, {});
            }
        }

        const FRegionSplit Split = SplitRegions(Work, Selected, bIndividual);

        TVector<FVector3> Normals;
        TVector<float> MinDot;
        RegionVertexNormals(Work, Selected, Normals, MinDot);
        const bool bFixed = Math::Length(Direction) > 1e-6f;
        const FVector3 Fixed = bFixed ? Math::Normalize(Direction) * Distance : FVector3(0.0f);
        for (uint32 Vertex : Split.NewVertices)
        {
            Work.Positions[Vertex] += bFixed ? Fixed : Normals[Vertex] * (Distance / Math::Max(MinDot[Vertex], 0.3f));
        }

        for (const FRegionSplit::FBoundary& Edge : Split.Boundary)
        {
            Work.AddAutoFace({ Edge.A, Edge.B, Edge.NewB, Edge.NewA }, Work.Faces[Edge.Face].Material);
        }
        return PolyWork::Finish(Work, Mesh, Selected, {}, {});
    }

    FPolySelection PolyOps::MergeCoplanarFaces(SPolyMesh& Mesh, TSpan<const int32> Faces, float MaxAngleDegrees)
    {
        FMesh Work(Mesh);
        const TVector<int32> Selected = ValidFaces(Work, Faces);
        if (Selected.Num() < 2)
        {
            return {};
        }

        const int32 OldCount = Work.Faces.Num();
        TVector<uint8> InSet;
        InSet.SetNum(OldCount, 0);
        for (int32 Face : Selected)
        {
            InSet[Face] = 1;
        }

        TVector<FVector3> Normals;
        Normals.SetNum(OldCount);
        for (int32 Face : Selected)
        {
            Normals[Face] = Work.FaceNormal(Face);
        }

        // Each face takes the group of the plane it was flooded from, so a curved run of faces never chains into one.
        const float MinDot = Math::Cos(Math::Radians(MaxAngleDegrees));
        const FAdjacency Adjacency(Work);
        TVector<int32> Group;
        Group.SetNum(OldCount, -1);
        int32 NextGroup = OldCount;
        TVector<int32> Stack;
        for (int32 Seed : Selected)
        {
            if (Group[Seed] >= 0)
            {
                continue;
            }
            const FVector3 SeedNormal = Normals[Seed];
            const float SeedOffset = Math::Dot(SeedNormal, Work.FaceCenter(Seed));
            Group[Seed] = NextGroup;
            Stack.Add(Seed);
            while (!Stack.IsEmpty())
            {
                const int32 Face = Stack.Pop();
                const FFace& Loop = Work.Faces[Face];
                for (int32 k = 0; k < Loop.Num(); ++k)
                {
                    const TVector<int32>* Around = Adjacency.FacesOfEdge(Loop.Verts[k], Loop.Verts[(k + 1) % Loop.Num()]);
                    if (Around == nullptr)
                    {
                        continue;
                    }
                    for (int32 Other : *Around)
                    {
                        const bool bJoins = InSet[Other] && Group[Other] < 0 && Work.Faces[Other].Material == Work.Faces[Seed].Material
                            && Math::Dot(Normals[Other], SeedNormal) >= MinDot
                            && Math::Abs(Math::Dot(SeedNormal, Work.FaceCenter(Other)) - SeedOffset) < 1e-4f;
                        if (bJoins)
                        {
                            Group[Other] = NextGroup;
                            Stack.Add(Other);
                        }
                    }
                }
            }
            ++NextGroup;
        }
        for (int32 Face = 0; Face < OldCount; ++Face)
        {
            if (Group[Face] < 0)
            {
                Group[Face] = Face;
            }
        }

        // Regions without holes become one face each, and the rest merge one shared edge at a time short of wrapping around their hole.
        PolyWork::MergeFragments(Work, Group);
        const FAdjacency Remaining(Work);
        const auto GroupOf = [&](int32 Face) { return Face < OldCount ? Group[Face] : -1 - Face; };
        FUnionFind Owner(Work.Faces.Num());
        for (int32 Face = 0; Face < OldCount; ++Face)
        {
            if (!InSet[Face] || Work.Faces[Face].bDead)
            {
                continue;
            }
            const TVector<uint32> Loop = Work.Faces[Face].Verts;
            for (int32 k = 0; k < Loop.Num(); ++k)
            {
                const uint32 A = Loop[k];
                const uint32 B = Loop[(k + 1) % Loop.Num()];
                const TVector<int32>* Around = Remaining.FacesOfEdge(A, B);
                if (Around == nullptr || Around->Num() != 2 || GroupOf((*Around)[0]) != GroupOf((*Around)[1]))
                {
                    continue;
                }
                const int32 F1 = Owner.Find((*Around)[0]);
                const int32 F2 = Owner.Find((*Around)[1]);
                if (F1 == F2 || SharedVertexCount(Work.Faces[F1], Work.Faces[F2]) != 2)
                {
                    continue;
                }
                const int32 Keep = Math::Min(F1, F2);
                const int32 Drop = Math::Max(F1, F2);
                if (MergeAcrossEdge(Work, Keep, Drop, A, B))
                {
                    Owner.Join(Keep, Drop);
                }
            }
        }
        PolyWork::RemoveCollinear(Work, 1e-5f);

        TVector<int32> Result;
        for (int32 Face = 0; Face < Work.Faces.Num(); ++Face)
        {
            if (!Work.Faces[Face].bDead && (Face >= OldCount || InSet[Face]))
            {
                Result.Add(Face);
            }
        }
        return PolyWork::Finish(Work, Mesh, Result, {}, {});
    }

    FPolySelection PolyOps::ExtrudeEdges(SPolyMesh& Mesh, TSpan<const uint64> Edges, const FVector3& Offset)
    {
        FMesh Work(Mesh);
        const FAdjacency Adjacency(Work);
        THashMap<uint32, uint32> NewOf;
        const auto Lift = [&](uint32 Vertex)
        {
            if (const uint32* Found = NewOf.Find(Vertex))
            {
                return *Found;
            }
            const FVector3 Position = Work.Positions[Vertex] + Offset;
            const uint32 Created = Work.AddVertex(Position);
            NewOf.FindOrAdd(Vertex) = Created;
            return Created;
        };

        TVector<int32> Added;
        TVector<uint64> NewEdges;
        for (uint64 Key : SortedEdges(Edges))
        {
            const uint32 A = SPolyMesh::EdgeLow(Key);
            const uint32 B = SPolyMesh::EdgeHigh(Key);
            const TVector<int32>* Around = Adjacency.FacesOfEdge(A, B);
            if (Around == nullptr || Around->IsEmpty())
            {
                continue;
            }
            const int32 Face = (*Around)[0];
            const bool bForward = DirectedEdgeIndex(Work.Faces[Face], A, B) >= 0;
            const uint32 From = bForward ? A : B;
            const uint32 To = bForward ? B : A;
            const uint32 NewFrom = Lift(From);
            const uint32 NewTo = Lift(To);
            Added.Add(Work.AddAutoFace({ To, From, NewFrom, NewTo }, Work.Faces[Face].Material));
            NewEdges.Add(SPolyMesh::EdgeKey(NewFrom, NewTo));
        }
        return PolyWork::Finish(Work, Mesh, {}, {}, NewEdges);
    }

    FPolySelection PolyOps::InsetFaces(SPolyMesh& Mesh, TSpan<const int32> Faces, float Thickness, float Depth, bool bIndividual)
    {
        FMesh Work(Mesh);
        const TVector<int32> Selected = ValidFaces(Work, Faces);
        if (Selected.IsEmpty())
        {
            return {};
        }

        TVector<FVector3> FaceNormals;
        FaceNormals.SetNum(Work.Faces.Num(), FVector3(0.0f));
        TVector<FUVFrame> Frames;
        Frames.SetNum(Work.Faces.Num());
        for (int32 Face : Selected)
        {
            FaceNormals[Face] = Work.FaceNormal(Face);
            Frames[Face] = Work.UVFrame(Face);
        }

        const FRegionSplit Split = SplitRegions(Work, Selected, bIndividual);

        TVector<FVector3> InwardSum;
        InwardSum.SetNum(Work.Positions.Num(), FVector3(0.0f));
        TVector<TVector<FVector3>> Inwards;
        Inwards.SetNum(Work.Positions.Num());
        for (const FRegionSplit::FBoundary& Edge : Split.Boundary)
        {
            const FVector3 Along = Work.Positions[Edge.B] - Work.Positions[Edge.A];
            const FVector3 In = SafeNormalize(Math::Cross(FaceNormals[Edge.Face], Along), FVector3(0.0f));
            InwardSum[Edge.NewA] += In;
            InwardSum[Edge.NewB] += In;
            Inwards[Edge.NewA].Add(In);
            Inwards[Edge.NewB].Add(In);
        }

        const TVector<FVector3> Before = Work.Positions;
        for (uint32 Vertex : Split.NewVertices)
        {
            if (Inwards[Vertex].IsEmpty())
            {
                continue;
            }
            const FVector3 Dir = SafeNormalize(InwardSum[Vertex], FVector3(0.0f));
            float MinDot = 1.0f;
            for (const FVector3& In : Inwards[Vertex])
            {
                MinDot = Math::Min(MinDot, Math::Dot(Dir, In));
            }
            Work.Positions[Vertex] = Before[Vertex] + Dir * (Thickness / Math::Max(MinDot, 0.2f));
        }

        if (Depth != 0.0f)
        {
            TVector<FVector3> Normals;
            TVector<float> MinDot;
            RegionVertexNormals(Work, Selected, Normals, MinDot);
            for (uint32 Vertex : Split.NewVertices)
            {
                Work.Positions[Vertex] += Normals[Vertex] * Depth;
            }
        }

        // The shrunken faces keep their texture where it was rather than squeezing it onto the smaller face.
        for (int32 Face : Selected)
        {
            FFace& F = Work.Faces[Face];
            if (!F.IsAutoUV())
            {
                for (int32 k = 0; k < F.Num(); ++k)
                {
                    F.UVs[k] = Frames[Face].At(Work.Positions[F.Verts[k]]);
                }
            }
        }

        for (const FRegionSplit::FBoundary& Edge : Split.Boundary)
        {
            Work.AddAutoFace({ Edge.A, Edge.B, Edge.NewB, Edge.NewA }, Work.Faces[Edge.Face].Material);
        }
        return PolyWork::Finish(Work, Mesh, Selected, {}, {});
    }

    FPolySelection PolyOps::BevelEdges(SPolyMesh& Mesh, TSpan<const uint64> Edges, float Width, int32 Segments, float Profile)
    {
        FMesh Work(Mesh);
        const FAdjacency Adjacency(Work);
        Segments = Math::Clamp(Segments, 1, 32);
        Width = Math::Max(Width, 0.0f);

        TVector<uint64> Selected;
        for (uint64 Key : SortedEdges(Edges))
        {
            if (Adjacency.EdgeFaceCount(SPolyMesh::EdgeLow(Key), SPolyMesh::EdgeHigh(Key)) == 2)
            {
                Selected.Add(Key);
            }
        }
        if (Selected.IsEmpty() || Width <= 0.0f)
        {
            return {};
        }

        const int32 OriginalVertexCount = Work.Positions.Num();
        const TVector<FVector3> Original = Work.Positions;
        TVector<uint8> Beveled;
        Beveled.SetNum(OriginalVertexCount, (uint8)0);
        for (uint64 Key : Selected)
        {
            Beveled[SPolyMesh::EdgeLow(Key)] = 1;
            Beveled[SPolyMesh::EdgeHigh(Key)] = 1;
        }
        const auto IsSelected = [&](uint32 A, uint32 B) { return Algo::BinarySearch(Selected, SPolyMesh::EdgeKey(A, B)); };

        // One point per beveled vertex and the edge it slides along, shared by both faces of that edge.
        THashMap<uint64, uint32> Slides;
        const auto SlideKey = [](uint32 Vertex, uint32 Toward) { return ((uint64)Vertex << 32) | Toward; };
        const auto GetSlide = [&](uint32 Vertex, uint32 Toward, float Theta)
        {
            if (const uint32* Found = Slides.Find(SlideKey(Vertex, Toward)))
            {
                return *Found;
            }
            const FVector3 Along = Original[Toward] - Original[Vertex];
            const float Length = Math::Length(Along);
            const float Limit = Length * (Beveled[Toward] ? 0.45f : 0.9f);
            const float Distance = Math::Min(Width / Math::Max(Math::Sin(Theta), 0.1f), Limit);
            const uint32 Created = Work.AddVertex(Original[Vertex] + SafeNormalize(Along, FVector3(0.0f)) * Distance);
            Slides.FindOrAdd(SlideKey(Vertex, Toward)) = Created;
            return Created;
        };

        const int32 FaceCount = Work.Faces.Num();
        TVector<TVector<TVector<uint32>>> Replacement;
        Replacement.SetNum(FaceCount);
        TVector<FUVFrame> Frames;
        Frames.SetNum(FaceCount);

        for (int32 FaceIndex = 0; FaceIndex < FaceCount; ++FaceIndex)
        {
            const FFace& Face = Work.Faces[FaceIndex];
            Frames[FaceIndex] = Work.UVFrame(FaceIndex);
            Replacement[FaceIndex].SetNum(Face.Num());
            for (int32 k = 0; k < Face.Num(); ++k)
            {
                const uint32 V = Face.Verts[k];
                if (!Beveled[V])
                {
                    continue;
                }
                const uint32 U = Face.Verts[(k + Face.Num() - 1) % Face.Num()];
                const uint32 W = Face.Verts[(k + 1) % Face.Num()];
                const bool bPrev = IsSelected(U, V);
                const bool bNext = IsSelected(V, W);
                const float Theta = AngleBetween(Original[U] - Original[V], Original[W] - Original[V]);

                if (bPrev && bNext)
                {
                    const FVector3 D1 = SafeNormalize(Original[U] - Original[V], FVector3(0.0f));
                    const FVector3 D2 = SafeNormalize(Original[W] - Original[V], FVector3(0.0f));
                    const float Limit = 0.45f * Math::Min(Math::Length(Original[U] - Original[V]), Math::Length(Original[W] - Original[V]));
                    const float Distance = Math::Min(Width / Math::Max(Math::Sin(Theta * 0.5f), 0.1f), Limit);
                    Replacement[FaceIndex][k].Add(Work.AddVertex(Original[V] + SafeNormalize(D1 + D2, FVector3(0.0f)) * Distance));
                }
                else if (bPrev)
                {
                    Replacement[FaceIndex][k].Add(GetSlide(V, W, Theta));
                }
                else if (bNext)
                {
                    Replacement[FaceIndex][k].Add(GetSlide(V, U, Theta));
                }
            }
        }

        // Corners away from every beveled edge pick up the slide points their edges carry.
        for (int32 FaceIndex = 0; FaceIndex < FaceCount; ++FaceIndex)
        {
            const FFace& Face = Work.Faces[FaceIndex];
            for (int32 k = 0; k < Face.Num(); ++k)
            {
                const uint32 V = Face.Verts[k];
                TVector<uint32>& Out = Replacement[FaceIndex][k];
                if (!Out.IsEmpty())
                {
                    continue;
                }
                if (!Beveled[V])
                {
                    Out.Add(V);
                    continue;
                }
                const uint32 U = Face.Verts[(k + Face.Num() - 1) % Face.Num()];
                const uint32 W = Face.Verts[(k + 1) % Face.Num()];
                const uint32* OnPrev = Slides.Find(SlideKey(V, U));
                const uint32* OnNext = Slides.Find(SlideKey(V, W));
                if (OnPrev != nullptr)
                {
                    Out.Add(*OnPrev);
                }
                if (OnPrev == nullptr || OnNext == nullptr)
                {
                    Out.Add(V);
                }
                if (OnNext != nullptr)
                {
                    Out.Add(*OnNext);
                }
            }
        }

        TVector<int32> Result;
        const float ControlWeight = Math::Clamp(Profile * 2.0f, 0.0f, 1.5f);
        for (uint64 Key : Selected)
        {
            const uint32 A = SPolyMesh::EdgeLow(Key);
            const uint32 B = SPolyMesh::EdgeHigh(Key);
            const TVector<int32>& Around = *Adjacency.FacesOfEdge(A, B);
            int32 F1 = Around[0];
            int32 F2 = Around[1];
            if (DirectedEdgeIndex(Work.Faces[F1], A, B) < 0)
            {
                Memory::Swap(F1, F2);
            }
            if (DirectedEdgeIndex(Work.Faces[F1], A, B) < 0 || DirectedEdgeIndex(Work.Faces[F2], B, A) < 0)
            {
                continue;
            }

            const auto CornerPoint = [&](int32 Face, uint32 Vertex) { return Replacement[Face][Work.Faces[Face].IndexOf(Vertex)][0]; };
            const auto Profiled = [&](uint32 From, uint32 To, uint32 Corner)
            {
                TVector<uint32> Points;
                Points.Add(From);
                const FVector3 Start = Work.Positions[From];
                const FVector3 End = Work.Positions[To];
                const FVector3 Control = Math::Lerp((Start + End) * 0.5f, Original[Corner], ControlWeight);
                for (int32 Step = 1; Step < Segments; ++Step)
                {
                    const float T = float(Step) / float(Segments);
                    const FVector3 P = Start * ((1.0f - T) * (1.0f - T)) + Control * (2.0f * T * (1.0f - T)) + End * (T * T);
                    Points.Add(Work.AddVertex(P));
                }
                Points.Add(To);
                return Points;
            };

            const TVector<uint32> AtA = Profiled(CornerPoint(F1, A), CornerPoint(F2, A), A);
            const TVector<uint32> AtB = Profiled(CornerPoint(F1, B), CornerPoint(F2, B), B);
            for (int32 Step = 0; Step < Segments; ++Step)
            {
                Result.Add(Work.AddAutoFace({ AtA[Step], AtA[Step + 1], AtB[Step + 1], AtB[Step] }, Work.Faces[F1].Material));
            }
        }

        for (int32 FaceIndex = 0; FaceIndex < FaceCount; ++FaceIndex)
        {
            RebuildFace(Work, FaceIndex, Frames[FaceIndex], [&](int32 k, TVector<uint32>& Out) { Out = Replacement[FaceIndex][k]; });
        }

        const uint32 FillMaterial = Result.IsEmpty() ? 0u : Work.Faces[Result[0]].Material;
        Result.Append(PolyWork::FillHolesWhere(Work, FillMaterial, [&](uint32 Vertex)
        {
            return Vertex >= (uint32)OriginalVertexCount || Beveled[Vertex];
        }));
        return PolyWork::Finish(Work, Mesh, Result, {}, {});
    }

    FPolySelection PolyOps::BevelVertices(SPolyMesh& Mesh, TSpan<const uint32> Vertices, float Width)
    {
        FMesh Work(Mesh);
        const int32 OriginalVertexCount = Work.Positions.Num();
        const TVector<FVector3> Original = Work.Positions;
        const TVector<uint8> Beveled = VertexMask(OriginalVertexCount, Vertices);
        if (Width <= 0.0f)
        {
            return {};
        }

        THashMap<uint64, uint32> Slides;
        const auto Slide = [&](uint32 Vertex, uint32 Toward)
        {
            const uint64 Key = ((uint64)Vertex << 32) | Toward;
            if (const uint32* Found = Slides.Find(Key))
            {
                return *Found;
            }
            const FVector3 Along = Original[Toward] - Original[Vertex];
            const float Distance = Math::Min(Width, Math::Length(Along) * (Beveled[Toward] ? 0.45f : 0.9f));
            const uint32 Created = Work.AddVertex(Original[Vertex] + SafeNormalize(Along, FVector3(0.0f)) * Distance);
            Slides.FindOrAdd(Key) = Created;
            return Created;
        };

        const int32 FaceCount = Work.Faces.Num();
        for (int32 FaceIndex = 0; FaceIndex < FaceCount; ++FaceIndex)
        {
            const FUVFrame Frame = Work.UVFrame(FaceIndex);
            const FFace Face = Work.Faces[FaceIndex];
            RebuildFace(Work, FaceIndex, Frame, [&](int32 k, TVector<uint32>& Out)
            {
                const uint32 V = Face.Verts[k];
                if (!Beveled[V])
                {
                    Out.Add(V);
                    return;
                }
                Out.Add(Slide(V, Face.Verts[(k + Face.Num() - 1) % Face.Num()]));
                Out.Add(Slide(V, Face.Verts[(k + 1) % Face.Num()]));
            });
        }

        const TVector<int32> Caps = PolyWork::FillHolesWhere(Work, 0u, [&](uint32 Vertex) { return Vertex >= (uint32)OriginalVertexCount; });
        return PolyWork::Finish(Work, Mesh, Caps, {}, {});
    }

    FPolySelection PolyOps::LoopCut(SPolyMesh& Mesh, uint32 A, uint32 B, int32 Cuts, float Offset)
    {
        FMesh Work(Mesh);
        const FAdjacency Adjacency(Work);
        const TVector<int32>* StartFaces = Adjacency.FacesOfEdge(A, B);
        if (StartFaces == nullptr || StartFaces->IsEmpty())
        {
            return {};
        }
        Cuts = Math::Clamp(Cuts, 1, 64);

        // Every cut edge oriented the same way along the ring, so its points line up from side to side.
        THashMap<uint64, TPair<uint32, uint32>> CutEdges;
        CutEdges.FindOrAdd(SPolyMesh::EdgeKey(A, B)) = TPair<uint32, uint32>(A, B);
        TVector<uint8> InRing;
        InRing.SetNum(Work.Faces.Num(), (uint8)0);

        for (int32 StartFace : *StartFaces)
        {
            int32 Face = StartFace;
            uint32 From = A;
            uint32 To = B;
            while (Face >= 0 && !InRing[Face] && Work.Faces[Face].Num() == 4)
            {
                const FFace& Quad = Work.Faces[Face];
                int32 k = DirectedEdgeIndex(Quad, From, To);
                const bool bForward = k >= 0;
                if (!bForward)
                {
                    k = DirectedEdgeIndex(Quad, To, From);
                }
                if (k < 0)
                {
                    break;
                }
                InRing[Face] = 1;
                const uint32 AcrossK = Quad.Verts[(k + 3) % 4];
                const uint32 AcrossK1 = Quad.Verts[(k + 2) % 4];
                const uint32 NextFrom = bForward ? AcrossK : AcrossK1;
                const uint32 NextTo = bForward ? AcrossK1 : AcrossK;
                const uint64 Key = SPolyMesh::EdgeKey(NextFrom, NextTo);
                if (CutEdges.Find(Key) != nullptr)
                {
                    break;
                }
                CutEdges.FindOrAdd(Key) = TPair<uint32, uint32>(NextFrom, NextTo);
                Face = Adjacency.OtherFace(NextFrom, NextTo, Face);
                From = NextFrom;
                To = NextTo;
            }
        }

        THashMap<uint64, TVector<uint32>> PointsLowToHigh;
        for (const auto& [Key, Ends] : CutEdges)
        {
            TVector<uint32> Points;
            for (int32 Cut = 0; Cut < Cuts; ++Cut)
            {
                const float Base = float(Cut + 1) / float(Cuts + 1);
                const float T = Math::Clamp(Base + Offset * 0.5f / float(Cuts + 1), 0.01f, 0.99f);
                const FVector3 P = Math::Lerp(Work.Positions[Ends.Key], Work.Positions[Ends.Value], T);
                Points.Add(Work.AddVertex(P));
            }
            if (Ends.Key > Ends.Value)
            {
                Algo::Reverse(Points);
            }
            PointsLowToHigh.FindOrAdd(Key) = Move(Points);
        }

        const auto Along = [&](uint32 From, uint32 To)
        {
            TVector<uint32> Points = *PointsLowToHigh.Find(SPolyMesh::EdgeKey(From, To));
            if (From > To)
            {
                Algo::Reverse(Points);
            }
            return Points;
        };

        TVector<uint64> NewEdges;
        const int32 FaceCount = Work.Faces.Num();
        for (int32 FaceIndex = 0; FaceIndex < FaceCount; ++FaceIndex)
        {
            if (!InRing[FaceIndex])
            {
                continue;
            }
            const FFace Quad = Work.Faces[FaceIndex];
            int32 k = -1;
            for (int32 i = 0; i < 2 && k < 0; ++i)
            {
                const bool bThis = PointsLowToHigh.Find(SPolyMesh::EdgeKey(Quad.Verts[i], Quad.Verts[i + 1])) != nullptr;
                const bool bOpposite = PointsLowToHigh.Find(SPolyMesh::EdgeKey(Quad.Verts[i + 2], Quad.Verts[(i + 3) % 4])) != nullptr;
                k = bThis && bOpposite ? i : -1;
            }
            if (k < 0)
            {
                InRing[FaceIndex] = 0;
                continue;
            }

            const FUVFrame Frame = Work.UVFrame(FaceIndex);
            const auto UVOf = [&](uint32 Vertex, int32 Corner)
            {
                return Corner >= 0 ? Quad.UVs[Corner] : (Quad.IsAutoUV() ? FVector2(0.0f) : Frame.At(Work.Positions[Vertex]));
            };

            TVector<uint32> SideA = { Quad.Verts[k] };
            SideA.Append(Along(Quad.Verts[k], Quad.Verts[k + 1]));
            SideA.Add(Quad.Verts[k + 1]);
            TVector<uint32> SideB = { Quad.Verts[(k + 3) % 4] };
            SideB.Append(Along(Quad.Verts[(k + 3) % 4], Quad.Verts[k + 2]));
            SideB.Add(Quad.Verts[k + 2]);

            const int32 Last = SideA.Num() - 1;
            for (int32 i = 0; i < Last; ++i)
            {
                const int32 CornerA0 = i == 0 ? k : -1;
                const int32 CornerA1 = i + 1 == Last ? k + 1 : -1;
                const int32 CornerB0 = i == 0 ? (k + 3) % 4 : -1;
                const int32 CornerB1 = i + 1 == Last ? k + 2 : -1;
                TVector<uint32> Verts = { SideA[i], SideA[i + 1], SideB[i + 1], SideB[i] };
                TVector<FVector2> UVs = { UVOf(SideA[i], CornerA0), UVOf(SideA[i + 1], CornerA1), UVOf(SideB[i + 1], CornerB1), UVOf(SideB[i], CornerB0) };
                if (i == 0)
                {
                    Work.Faces[FaceIndex].Verts = Move(Verts);
                    Work.Faces[FaceIndex].UVs = Move(UVs);
                }
                else
                {
                    Work.AddFace(Move(Verts), Move(UVs), Quad.Material, Quad.Flags);
                }
                if (i > 0)
                {
                    NewEdges.Add(SPolyMesh::EdgeKey(SideA[i], SideB[i]));
                }
            }
        }

        InRing.SetNum(Work.Faces.Num(), (uint8)1);
        InsertEdgePoints(Work, PointsLowToHigh, InRing);
        return PolyWork::Finish(Work, Mesh, {}, {}, NewEdges);
    }

    FPolySelection PolyOps::ConnectVertices(SPolyMesh& Mesh, uint32 A, uint32 B)
    {
        FMesh Work(Mesh);
        for (int32 FaceIndex = 0; FaceIndex < Work.Faces.Num(); ++FaceIndex)
        {
            const FFace& Face = Work.Faces[FaceIndex];
            const int32 I = Face.IndexOf(A);
            const int32 J = Face.IndexOf(B);
            if (I < 0 || J < 0)
            {
                continue;
            }
            const int32 Gap = (J - I + Face.Num()) % Face.Num();
            if (Gap == 1 || Gap == Face.Num() - 1)
            {
                continue;
            }
            SplitFaceAt(Work, FaceIndex, I, J);
            const uint64 Edge[] = { SPolyMesh::EdgeKey(A, B) };
            return PolyWork::Finish(Work, Mesh, {}, {}, Edge);
        }
        return {};
    }

    FPolySelection PolyOps::Bisect(SPolyMesh& Mesh, TSpan<const int32> Faces, const FVector3& PlanePoint, const FVector3& PlaneNormal)
    {
        FMesh Work(Mesh);
        const FVector3 N = SafeNormalize(PlaneNormal);
        TVector<uint8> Target;
        Target.SetNum(Work.Faces.Num(), (uint8)(Faces.IsEmpty() ? 1 : 0));
        for (int32 Face : ValidFaces(Work, Faces))
        {
            Target[Face] = 1;
        }

        constexpr float kOnPlane = 1e-5f;
        TVector<float> Side;
        for (const FVector3& P : Work.Positions)
        {
            Side.Add(Math::Dot(P - PlanePoint, N));
        }

        THashMap<uint64, TVector<uint32>> PointsLowToHigh;
        for (int32 FaceIndex = 0; FaceIndex < Work.Faces.Num(); ++FaceIndex)
        {
            if (!Target[FaceIndex] || Work.Faces[FaceIndex].bDead)
            {
                continue;
            }
            const FFace& Face = Work.Faces[FaceIndex];
            for (int32 k = 0; k < Face.Num(); ++k)
            {
                const uint32 X = Face.Verts[k];
                const uint32 Y = Face.Verts[(k + 1) % Face.Num()];
                const uint64 Key = SPolyMesh::EdgeKey(X, Y);
                if (Math::Abs(Side[X]) <= kOnPlane || Math::Abs(Side[Y]) <= kOnPlane || (Side[X] > 0.0f) == (Side[Y] > 0.0f) || PointsLowToHigh.Find(Key) != nullptr)
                {
                    continue;
                }
                const float T = Side[X] / (Side[X] - Side[Y]);
                const FVector3 P = Math::Lerp(Work.Positions[X], Work.Positions[Y], T);
                const uint32 Created = Work.AddVertex(P);
                Side.Add(0.0f);
                PointsLowToHigh.FindOrAdd(Key) = { Created };
            }
        }

        InsertEdgePoints(Work, PointsLowToHigh, {});

        TVector<uint64> NewEdges;
        const int32 FaceCount = Work.Faces.Num();
        for (int32 FaceIndex = 0; FaceIndex < FaceCount; ++FaceIndex)
        {
            if (FaceIndex >= Target.Num() || !Target[FaceIndex] || Work.Faces[FaceIndex].bDead)
            {
                continue;
            }
            const FFace& Face = Work.Faces[FaceIndex];
            TVector<int32> OnPlane;
            for (int32 k = 0; k < Face.Num(); ++k)
            {
                if (Math::Abs(Side[Face.Verts[k]]) <= kOnPlane)
                {
                    OnPlane.Add(k);
                }
            }
            if (OnPlane.Num() != 2)
            {
                continue;
            }
            const int32 Gap = (OnPlane[1] - OnPlane[0] + Face.Num()) % Face.Num();
            if (Gap == 1 || Gap == Face.Num() - 1)
            {
                continue;
            }
            NewEdges.Add(SPolyMesh::EdgeKey(Face.Verts[OnPlane[0]], Face.Verts[OnPlane[1]]));
            SplitFaceAt(Work, FaceIndex, OnPlane[0], OnPlane[1]);
        }
        return PolyWork::Finish(Work, Mesh, {}, {}, NewEdges);
    }

    FPolySelection PolyOps::BridgeFaces(SPolyMesh& Mesh, int32 FaceA, int32 FaceB)
    {
        FMesh Work(Mesh);
        if (FaceA == FaceB || FaceA < 0 || FaceB < 0 || FaceA >= Work.Faces.Num() || FaceB >= Work.Faces.Num())
        {
            return {};
        }
        const TVector<uint32> LoopA = Work.Faces[FaceA].Verts;
        const TVector<uint32> LoopB = Work.Faces[FaceB].Verts;
        const uint32 Material = Work.Faces[FaceA].Material;
        Work.Faces[FaceA].bDead = true;
        Work.Faces[FaceB].bDead = true;
        const TVector<int32> Added = BridgeLoops(Work, LoopA, LoopB, Material);
        if (Added.IsEmpty())
        {
            return {};
        }
        return PolyWork::Finish(Work, Mesh, Added, {}, {});
    }

    FPolySelection PolyOps::BridgeEdgeLoops(SPolyMesh& Mesh, TSpan<const uint64> Edges)
    {
        FMesh Work(Mesh);
        const TVector<uint64> Wanted = SortedEdges(Edges);
        const TVector<TVector<uint32>> Loops = PolyWork::BoundaryLoops(Work, Wanted);
        if (Loops.Num() != 2)
        {
            return {};
        }
        const TVector<int32> Added = BridgeLoops(Work, Loops[0], Loops[1], 0u);
        if (Added.IsEmpty())
        {
            return {};
        }
        return PolyWork::Finish(Work, Mesh, Added, {}, {});
    }

    FPolySelection PolyOps::FillHoles(SPolyMesh& Mesh, TSpan<const uint64> Edges)
    {
        FMesh Work(Mesh);
        const FAdjacency Adjacency(Work);
        TVector<int32> Added;
        for (TVector<uint32>& Loop : PolyWork::BoundaryLoops(Work, SortedEdges(Edges)))
        {
            uint32 Material = 0;
            if (const TVector<int32>* Around = Adjacency.FacesOfEdge(Loop[0], Loop[1]))
            {
                Material = Work.Faces[(*Around)[0]].Material;
            }
            Added.Add(Work.AddAutoFace(Move(Loop), Material));
        }
        return PolyWork::Finish(Work, Mesh, Added, {}, {});
    }

    FPolySelection PolyOps::MergeVertices(SPolyMesh& Mesh, TSpan<const uint32> Vertices, EPolyMergeTarget Target)
    {
        FMesh Work(Mesh);
        TVector<uint32> Valid;
        for (uint32 Vertex : Vertices)
        {
            if (Vertex < (uint32)Work.Positions.Num())
            {
                Valid.Add(Vertex);
            }
        }
        if (Valid.Num() < 2)
        {
            return {};
        }

        FVector3 Center(0.0f);
        for (uint32 Vertex : Valid)
        {
            Center += Work.Positions[Vertex];
        }
        Center /= (float)Valid.Num();

        const uint32 Keep = Target == EPolyMergeTarget::Last ? Valid.Last() : Valid[0];
        if (Target == EPolyMergeTarget::Center)
        {
            Work.Positions[Keep] = Center;
        }

        TVector<uint32> Remap;
        Remap.SetNum(Work.Positions.Num());
        Algo::Iota(Remap, 0u);
        for (uint32 Vertex : Valid)
        {
            Remap[Vertex] = Keep;
        }
        Work.RemapVertices(Remap);
        const uint32 Kept[] = { Keep };
        return PolyWork::Finish(Work, Mesh, {}, Kept, {});
    }

    int32 PolyOps::WeldByDistance(SPolyMesh& Mesh, TSpan<const uint32> Vertices, float Distance)
    {
        FMesh Work(Mesh);
        TVector<uint32> Candidates;
        if (Vertices.IsEmpty())
        {
            for (int32 Vertex = 0; Vertex < Work.Positions.Num(); ++Vertex)
            {
                Candidates.Add((uint32)Vertex);
            }
        }
        else
        {
            for (uint32 Vertex : Vertices)
            {
                if (Vertex < (uint32)Work.Positions.Num())
                {
                    Candidates.Add(Vertex);
                }
            }
        }

        Algo::Sort(Candidates, [&](uint32 L, uint32 R) { return Work.Positions[L].x < Work.Positions[R].x; });
        FUnionFind Clusters(Work.Positions.Num());
        for (int32 i = 0; i < Candidates.Num(); ++i)
        {
            const FVector3& P = Work.Positions[Candidates[i]];
            for (int32 j = i + 1; j < Candidates.Num() && Work.Positions[Candidates[j]].x - P.x <= Distance; ++j)
            {
                if (Math::Length(Work.Positions[Candidates[j]] - P) <= Distance)
                {
                    Clusters.Join((int32)Candidates[i], (int32)Candidates[j]);
                }
            }
        }

        int32 Merged = 0;
        TVector<uint32> Remap;
        Remap.SetNum(Work.Positions.Num());
        for (int32 Vertex = 0; Vertex < Work.Positions.Num(); ++Vertex)
        {
            Remap[Vertex] = (uint32)Clusters.Find(Vertex);
            Merged += Remap[Vertex] != (uint32)Vertex ? 1 : 0;
        }
        if (Merged == 0)
        {
            return 0;
        }
        Work.RemapVertices(Remap);
        PolyWork::Pack(Work, Mesh);
        return Merged;
    }

    FPolySelection PolyOps::CollapseEdges(SPolyMesh& Mesh, TSpan<const uint64> Edges)
    {
        FMesh Work(Mesh);
        FUnionFind Clusters(Work.Positions.Num());
        for (uint64 Key : Edges)
        {
            const uint32 A = SPolyMesh::EdgeLow(Key);
            const uint32 B = SPolyMesh::EdgeHigh(Key);
            if (A < (uint32)Work.Positions.Num() && B < (uint32)Work.Positions.Num())
            {
                Clusters.Join((int32)A, (int32)B);
            }
        }

        TVector<FVector3> Sums;
        Sums.SetNum(Work.Positions.Num(), FVector3(0.0f));
        TVector<int32> Counts;
        Counts.SetNum(Work.Positions.Num(), 0);
        TVector<uint32> Remap;
        Remap.SetNum(Work.Positions.Num());
        TVector<uint32> Kept;
        for (int32 Vertex = 0; Vertex < Work.Positions.Num(); ++Vertex)
        {
            const int32 Root = Clusters.Find(Vertex);
            Remap[Vertex] = (uint32)Root;
            Sums[Root] += Work.Positions[Vertex];
            ++Counts[Root];
        }
        for (int32 Vertex = 0; Vertex < Work.Positions.Num(); ++Vertex)
        {
            if (Counts[Vertex] > 1)
            {
                Work.Positions[Vertex] = Sums[Vertex] / (float)Counts[Vertex];
                Kept.Add((uint32)Vertex);
            }
        }
        Work.RemapVertices(Remap);
        return PolyWork::Finish(Work, Mesh, {}, Kept, {});
    }

    void PolyOps::DeleteFaces(SPolyMesh& Mesh, TSpan<const int32> Faces)
    {
        FMesh Work(Mesh);
        for (int32 Face : ValidFaces(Work, Faces))
        {
            Work.Faces[Face].bDead = true;
        }
        PolyWork::Pack(Work, Mesh);
    }

    void PolyOps::DeleteEdges(SPolyMesh& Mesh, TSpan<const uint64> Edges)
    {
        FMesh Work(Mesh);
        const TVector<uint64> Wanted = SortedEdges(Edges);
        for (FFace& Face : Work.Faces)
        {
            for (int32 k = 0; k < Face.Num() && !Face.bDead; ++k)
            {
                Face.bDead = Algo::BinarySearch(Wanted, SPolyMesh::EdgeKey(Face.Verts[k], Face.Verts[(k + 1) % Face.Num()]));
            }
        }
        PolyWork::Pack(Work, Mesh);
    }

    void PolyOps::DeleteVertices(SPolyMesh& Mesh, TSpan<const uint32> Vertices)
    {
        FMesh Work(Mesh);
        const TVector<uint8> Wanted = VertexMask(Work.Positions.Num(), Vertices);
        for (FFace& Face : Work.Faces)
        {
            for (uint32 Vertex : Face.Verts)
            {
                Face.bDead = Face.bDead || Wanted[Vertex];
            }
        }
        PolyWork::Pack(Work, Mesh);
    }

    FPolySelection PolyOps::DissolveEdges(SPolyMesh& Mesh, TSpan<const uint64> Edges)
    {
        FMesh Work(Mesh);
        const FAdjacency Adjacency(Work);
        FUnionFind Owner(Work.Faces.Num());
        TVector<int32> Merged;
        for (uint64 Key : SortedEdges(Edges))
        {
            const uint32 A = SPolyMesh::EdgeLow(Key);
            const uint32 B = SPolyMesh::EdgeHigh(Key);
            const TVector<int32>* Around = Adjacency.FacesOfEdge(A, B);
            if (Around == nullptr || Around->Num() != 2)
            {
                continue;
            }
            const int32 F1 = Owner.Find((*Around)[0]);
            const int32 F2 = Owner.Find((*Around)[1]);
            if (F1 == F2)
            {
                continue;
            }
            const int32 Keep = Math::Min(F1, F2);
            const int32 Drop = Math::Max(F1, F2);
            if (MergeAcrossEdge(Work, Keep, Drop, A, B))
            {
                Owner.Join(Keep, Drop);
                Merged.Add(Keep);
            }
        }
        for (int32& Face : Merged)
        {
            Face = Owner.Find(Face);
        }
        return PolyWork::Finish(Work, Mesh, Merged, {}, {});
    }

    FPolySelection PolyOps::DissolveVertices(SPolyMesh& Mesh, TSpan<const uint32> Vertices)
    {
        FMesh Work(Mesh);
        TVector<int32> Merged;
        for (uint32 Vertex : Vertices)
        {
            if (Vertex >= (uint32)Work.Positions.Num())
            {
                continue;
            }

            TVector<int32> Around;
            for (int32 FaceIndex = 0; FaceIndex < Work.Faces.Num(); ++FaceIndex)
            {
                if (!Work.Faces[FaceIndex].bDead && Work.Faces[FaceIndex].IndexOf(Vertex) >= 0)
                {
                    Around.Add(FaceIndex);
                }
            }
            if (Around.IsEmpty())
            {
                continue;
            }

            // Each face contributes its loop from the corner after the vertex to the corner before it.
            TVector<TVector<uint32>> Paths;
            for (int32 FaceIndex : Around)
            {
                const FFace& Face = Work.Faces[FaceIndex];
                const int32 At = Face.IndexOf(Vertex);
                TVector<uint32>& Path = Paths.AddDefaultedGetRef();
                for (int32 Step = 1; Step < Face.Num(); ++Step)
                {
                    Path.Add(Face.Verts[(At + Step) % Face.Num()]);
                }
            }

            TVector<uint32> Chain = Paths[0];
            TVector<uint8> Used;
            Used.SetNum(Paths.Num(), (uint8)0);
            Used[0] = 1;
            int32 UsedCount = 1;
            for (bool bProgress = true; bProgress && UsedCount < Paths.Num(); )
            {
                bProgress = false;
                for (int32 i = 0; i < Paths.Num(); ++i)
                {
                    if (!Used[i] && Paths[i][0] == Chain.Last())
                    {
                        for (int32 j = 1; j < Paths[i].Num(); ++j)
                        {
                            Chain.Add(Paths[i][j]);
                        }
                        Used[i] = 1;
                        ++UsedCount;
                        bProgress = true;
                    }
                }
            }
            if (UsedCount != Paths.Num())
            {
                continue;
            }
            if (Chain.Num() > 1 && Chain.Last() == Chain[0])
            {
                Chain.Pop();
            }
            if (Chain.Num() < 3)
            {
                continue;
            }

            const uint32 Material = Work.Faces[Around[0]].Material;
            for (int32 FaceIndex : Around)
            {
                Work.Faces[FaceIndex].bDead = true;
            }
            Merged.Add(Work.AddAutoFace(Move(Chain), Material));
        }
        return PolyWork::Finish(Work, Mesh, Merged, {}, {});
    }

    FPolySelection PolyOps::Subdivide(SPolyMesh& Mesh, TSpan<const int32> Faces, int32 Levels, bool bSmooth)
    {
        TVector<int32> Current;
        Current.Append(Faces.GetData(), Faces.Num());
        if (Current.IsEmpty())
        {
            for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
            {
                Current.Add(Face);
            }
        }

        FPolySelection Result;
        for (int32 Level = 0; Level < Math::Clamp(Levels, 1, 4); ++Level)
        {
            FMesh Work(Mesh);
            const TVector<int32> Selected = ValidFaces(Work, Current);
            if (Selected.IsEmpty())
            {
                return Result;
            }
            const FAdjacency Adjacency(Work);
            const TVector<FVector3> Original = Work.Positions;
            const int32 OriginalCount = Original.Num();

            TVector<uint8> InSet;
            InSet.SetNum(Work.Faces.Num(), (uint8)0);
            for (int32 Face : Selected)
            {
                InSet[Face] = 1;
            }

            TVector<uint32> FacePoint;
            FacePoint.SetNum(Work.Faces.Num(), 0u);
            for (int32 Face : Selected)
            {
                FacePoint[Face] = Work.AddVertex(Work.FaceCenter(Face));
            }

            THashMap<uint64, uint32> EdgePoint;
            for (int32 Face : Selected)
            {
                const FFace& F = Work.Faces[Face];
                for (int32 k = 0; k < F.Num(); ++k)
                {
                    const uint32 A = F.Verts[k];
                    const uint32 B = F.Verts[(k + 1) % F.Num()];
                    const uint64 Key = SPolyMesh::EdgeKey(A, B);
                    if (EdgePoint.Find(Key) != nullptr)
                    {
                        continue;
                    }
                    FVector3 P = (Original[A] + Original[B]) * 0.5f;
                    const TVector<int32>* Around = Adjacency.FacesOfEdge(A, B);
                    if (bSmooth && Around->Num() == 2 && InSet[(*Around)[0]] && InSet[(*Around)[1]] && !Work.IsHard(A, B))
                    {
                        P = (Original[A] + Original[B] + Work.Positions[FacePoint[(*Around)[0]]] + Work.Positions[FacePoint[(*Around)[1]]]) * 0.25f;
                    }
                    EdgePoint.FindOrAdd(Key) = Work.AddVertex(P);
                }
            }

            if (bSmooth)
            {
                for (int32 Vertex = 0; Vertex < OriginalCount; ++Vertex)
                {
                    const TVector<int32>& Around = Adjacency.VertexFaces[Vertex];
                    if (Around.IsEmpty())
                    {
                        continue;
                    }
                    bool bInside = true;
                    for (int32 Face : Around)
                    {
                        bInside = bInside && InSet[Face];
                    }
                    if (!bInside)
                    {
                        continue;
                    }

                    TVector<uint32> Neighbors;
                    TVector<uint32> Creases;
                    for (int32 Face : Around)
                    {
                        const FFace& F = Work.Faces[Face];
                        const int32 At = F.IndexOf((uint32)Vertex);
                        for (const uint32 Other : { F.Verts[(At + 1) % F.Num()], F.Verts[(At + F.Num() - 1) % F.Num()] })
                        {
                            if (Algo::Contains(Neighbors, Other))
                            {
                                continue;
                            }
                            Neighbors.Add(Other);
                            if (Adjacency.EdgeFaceCount((uint32)Vertex, Other) != 2 || Work.IsHard((uint32)Vertex, Other))
                            {
                                Creases.Add(Other);
                            }
                        }
                    }

                    if (Creases.Num() == 2)
                    {
                        Work.Positions[Vertex] = (Original[Vertex] * 6.0f + Original[Creases[0]] + Original[Creases[1]]) * 0.125f;
                    }
                    else if (Creases.IsEmpty())
                    {
                        const float N = (float)Around.Num();
                        FVector3 Q(0.0f);
                        for (int32 Face : Around)
                        {
                            Q += Work.Positions[FacePoint[Face]];
                        }
                        FVector3 R(0.0f);
                        for (uint32 Other : Neighbors)
                        {
                            R += (Original[Vertex] + Original[Other]) * 0.5f;
                        }
                        Q /= N;
                        R /= (float)Neighbors.Num();
                        Work.Positions[Vertex] = (Q + R * 2.0f + Original[Vertex] * (N - 3.0f)) / N;
                    }
                }
            }

            THashMap<uint64, TVector<uint32>> PointsLowToHigh;
            for (const auto& [Key, Point] : EdgePoint)
            {
                PointsLowToHigh.FindOrAdd(Key) = { Point };
                if (Algo::Contains(Work.HardEdges, Key))
                {
                    Work.SetHard(SPolyMesh::EdgeLow(Key), Point);
                    Work.SetHard(Point, SPolyMesh::EdgeHigh(Key));
                }
            }

            TVector<int32> Added;
            for (int32 Face : Selected)
            {
                const FFace F = Work.Faces[Face];
                FVector2 CenterUV(0.0f);
                for (const FVector2& UV : F.UVs)
                {
                    CenterUV += UV;
                }
                CenterUV /= (float)F.Num();
                for (int32 k = 0; k < F.Num(); ++k)
                {
                    const int32 Prev = (k + F.Num() - 1) % F.Num();
                    const int32 Next = (k + 1) % F.Num();
                    TVector<uint32> Verts = { F.Verts[k], *EdgePoint.Find(SPolyMesh::EdgeKey(F.Verts[k], F.Verts[Next])), FacePoint[Face], *EdgePoint.Find(SPolyMesh::EdgeKey(F.Verts[Prev], F.Verts[k])) };
                    TVector<FVector2> UVs = { F.UVs[k], (F.UVs[k] + F.UVs[Next]) * 0.5f, CenterUV, (F.UVs[Prev] + F.UVs[k]) * 0.5f };
                    Added.Add(Work.AddFace(Move(Verts), Move(UVs), F.Material, F.Flags));
                }
                Work.Faces[Face].bDead = true;
            }

            TVector<uint8> Skip;
            Skip.SetNum(Work.Faces.Num(), (uint8)0);
            for (int32 Face : Added)
            {
                Skip[Face] = 1;
            }
            InsertEdgePoints(Work, PointsLowToHigh, Skip);
            Result = PolyWork::Finish(Work, Mesh, Added, {}, {});
            Current = Result.Faces;
        }
        return Result;
    }

    FPolySelection PolyOps::Triangulate(SPolyMesh& Mesh, TSpan<const int32> Faces)
    {
        FMesh Work(Mesh);
        TVector<int32> Added;
        TVector<FVector3> Loop;
        TVector<uint32> Triangles;
        for (int32 FaceIndex : ValidFaces(Work, Faces))
        {
            const FFace Face = Work.Faces[FaceIndex];
            if (Face.Num() == 3)
            {
                Added.Add(FaceIndex);
                continue;
            }
            Loop.Reset();
            for (uint32 Vertex : Face.Verts)
            {
                Loop.Add(Work.Positions[Vertex]);
            }
            Triangles.Reset();
            PolyGeometry::TriangulatePolygon(Loop, Triangles);
            for (int32 Tri = 0; Tri + 2 < Triangles.Num(); Tri += 3)
            {
                TVector<uint32> Verts = { Face.Verts[Triangles[Tri]], Face.Verts[Triangles[Tri + 1]], Face.Verts[Triangles[Tri + 2]] };
                TVector<FVector2> UVs = { Face.UVs[Triangles[Tri]], Face.UVs[Triangles[Tri + 1]], Face.UVs[Triangles[Tri + 2]] };
                Added.Add(Work.AddFace(Move(Verts), Move(UVs), Face.Material, Face.Flags));
            }
            Work.Faces[FaceIndex].bDead = true;
        }
        return PolyWork::Finish(Work, Mesh, Added, {}, {});
    }

    FPolySelection PolyOps::Quadrangulate(SPolyMesh& Mesh, TSpan<const int32> Faces, float MaxAngleDegrees)
    {
        FMesh Work(Mesh);
        const TVector<int32> Selected = ValidFaces(Work, Faces);
        TVector<uint8> Candidate;
        Candidate.SetNum(Work.Faces.Num(), (uint8)0);
        for (int32 Face : Selected)
        {
            Candidate[Face] = Work.Faces[Face].Num() == 3 ? 1 : 0;
        }

        struct FPair
        {
            int32  A;
            int32  B;
            uint32 V0;
            uint32 V1;
            float  Score;
        };
        TVector<FPair> Pairs;
        const FAdjacency Adjacency(Work);
        const float MinCos = Math::Cos(Math::Radians(MaxAngleDegrees));
        for (int32 Face : Selected)
        {
            if (!Candidate[Face])
            {
                continue;
            }
            const FFace& F = Work.Faces[Face];
            for (int32 k = 0; k < 3; ++k)
            {
                const uint32 V0 = F.Verts[k];
                const uint32 V1 = F.Verts[(k + 1) % 3];
                const int32 Other = Adjacency.OtherFace(V0, V1, Face);
                if (Other <= Face || !Candidate[Other] || Math::Dot(Work.FaceNormal(Face), Work.FaceNormal(Other)) < MinCos)
                {
                    continue;
                }
                Pairs.Add({ Face, Other, V0, V1, Math::Length(Work.Positions[V1] - Work.Positions[V0]) });
            }
        }
        Algo::Sort(Pairs, [](const FPair& L, const FPair& R) { return L.Score > R.Score; });

        TVector<int32> Result;
        TVector<uint8> Used;
        Used.SetNum(Work.Faces.Num(), (uint8)0);
        for (const FPair& Pair : Pairs)
        {
            if (Used[Pair.A] || Used[Pair.B])
            {
                continue;
            }
            const FFace SavedA = Work.Faces[Pair.A];
            const FFace SavedB = Work.Faces[Pair.B];
            const FVector3 Normal = Work.FaceNormal(Pair.A);
            if (!MergeAcrossEdge(Work, Pair.A, Pair.B, Pair.V0, Pair.V1) || !IsConvexLoop(Work, Work.Faces[Pair.A].Verts, Normal))
            {
                Work.Faces[Pair.A] = SavedA;
                Work.Faces[Pair.B] = SavedB;
                continue;
            }
            Used[Pair.A] = 1;
            Used[Pair.B] = 1;
            Result.Add(Pair.A);
        }
        return PolyWork::Finish(Work, Mesh, Result, {}, {});
    }

    void PolyOps::FlipFaces(SPolyMesh& Mesh, TSpan<const int32> Faces)
    {
        FMesh Work(Mesh);
        for (int32 Face : ValidFaces(Work, Faces))
        {
            Work.Faces[Face].Reverse();
        }
        PolyWork::Pack(Work, Mesh);
    }

    void PolyOps::Mirror(SPolyMesh& Mesh, const FVector3& PlanePoint, const FVector3& PlaneNormal, float WeldDistance)
    {
        FMesh Work(Mesh);
        const FVector3 N = SafeNormalize(PlaneNormal);
        const int32 VertexCount = Work.Positions.Num();
        const int32 FaceCount = Work.Faces.Num();

        TVector<uint32> MirrorOf;
        TVector<uint8> OnPlane;
        MirrorOf.SetNum(VertexCount);
        OnPlane.SetNum(VertexCount);
        for (int32 Vertex = 0; Vertex < VertexCount; ++Vertex)
        {
            const FVector3 P = Work.Positions[Vertex];
            const float Distance = Math::Dot(P - PlanePoint, N);
            OnPlane[Vertex] = Math::Abs(Distance) <= WeldDistance ? 1 : 0;
            if (OnPlane[Vertex])
            {
                Work.Positions[Vertex] = P - N * Distance;
                MirrorOf[Vertex] = (uint32)Vertex;
            }
            else
            {
                MirrorOf[Vertex] = Work.AddVertex(P - N * (2.0f * Distance));
            }
        }

        for (int32 FaceIndex = 0; FaceIndex < FaceCount; ++FaceIndex)
        {
            const FFace Face = Work.Faces[FaceIndex];
            bool bFlat = true;
            for (uint32 Vertex : Face.Verts)
            {
                bFlat = bFlat && OnPlane[Vertex];
            }
            if (bFlat)
            {
                Work.Faces[FaceIndex].bDead = true;
                continue;
            }

            TVector<uint32> Verts;
            for (uint32 Vertex : Face.Verts)
            {
                Verts.Add(MirrorOf[Vertex]);
            }
            const int32 Added = Work.AddFace(Move(Verts), Face.UVs, Face.Material, Face.Flags);
            Work.Faces[Added].Reverse();
        }

        const int32 HardCount = Work.HardEdges.Num();
        for (int32 Index = 0; Index < HardCount; ++Index)
        {
            const uint64 Key = Work.HardEdges[Index];
            Work.SetHard(MirrorOf[SPolyMesh::EdgeLow(Key)], MirrorOf[SPolyMesh::EdgeHigh(Key)]);
        }
        PolyWork::Pack(Work, Mesh);
    }

    void PolyOps::Detach(SPolyMesh& Mesh, TSpan<const int32> Faces, SPolyMesh& OutDetached)
    {
        FMesh Work(Mesh);
        FMesh Detached;
        Detached.Positions = Work.Positions;
        Detached.HardEdges = Work.HardEdges;
        for (int32 Face : ValidFaces(Work, Faces))
        {
            Detached.Faces.Add(Work.Faces[Face]);
            Work.Faces[Face].bDead = true;
        }
        PolyWork::Pack(Detached, OutDetached);
        PolyWork::Pack(Work, Mesh);
    }

    void PolyOps::Append(SPolyMesh& Mesh, const SPolyMesh& Other, const FMatrix4& OtherToMesh)
    {
        const uint32 Offset = (uint32)Mesh.NumVertices();
        const bool bFlip = Math::Determinant(OtherToMesh) < 0.0f;
        for (const FVector3& P : Other.Positions)
        {
            Mesh.AddVertex(PolyWork::Transform(OtherToMesh, P));
        }

        TVector<uint32> Verts;
        TVector<FVector2> UVs;
        for (int32 Face = 0; Face < Other.NumFaces(); ++Face)
        {
            Verts.Reset();
            UVs.Reset();
            for (uint32 Vertex : Other.FaceVertices(Face))
            {
                Verts.Add(Vertex + Offset);
            }
            for (const FVector2& UV : Other.FaceUVs(Face))
            {
                UVs.Add(UV);
            }
            if (bFlip)
            {
                Algo::Reverse(Verts);
                Algo::Reverse(UVs);
            }
            Mesh.AddFace(Verts, UVs, Other.FaceMaterials[Face], Other.FaceFlags[Face]);
        }
        for (uint64 Key : Other.HardEdges)
        {
            Mesh.SetHardEdge(SPolyMesh::EdgeLow(Key) + Offset, SPolyMesh::EdgeHigh(Key) + Offset, true);
        }
    }

    void PolyOps::SetFaceMaterial(SPolyMesh& Mesh, TSpan<const int32> Faces, uint32 Material)
    {
        for (int32 Face : Faces)
        {
            if (Face >= 0 && Face < Mesh.NumFaces())
            {
                Mesh.FaceMaterials[Face] = Material;
            }
        }
    }

    void PolyOps::SetEdgesHard(SPolyMesh& Mesh, TSpan<const uint64> Edges, bool bHard)
    {
        for (uint64 Key : Edges)
        {
            Mesh.SetHardEdge(SPolyMesh::EdgeLow(Key), SPolyMesh::EdgeHigh(Key), bHard);
        }
    }

    void PolyOps::SetHardEdgesByAngle(SPolyMesh& Mesh, float AngleDegrees)
    {
        FPolyTopology Topology;
        Topology.Build(Mesh);
        const float MinCos = Math::Cos(Math::Radians(AngleDegrees));
        Mesh.HardEdges.Reset();
        for (const FPolyTopology::FEdge& Edge : Topology.Edges)
        {
            if (Edge.FaceCount == 2 && Math::Dot(Mesh.FaceNormal(Edge.Faces[0]), Mesh.FaceNormal(Edge.Faces[1])) < MinCos)
            {
                Mesh.HardEdges.Add(SPolyMesh::EdgeKey(Edge.A, Edge.B));
            }
        }
        Algo::Sort(Mesh.HardEdges);
    }

    bool PolyOps::IsClosed(const SPolyMesh& Mesh)
    {
        if (Mesh.IsEmpty())
        {
            return false;
        }
        FPolyTopology Topology;
        Topology.Build(Mesh);
        for (const FPolyTopology::FEdge& Edge : Topology.Edges)
        {
            if (Edge.FaceCount != 2)
            {
                return false;
            }
        }
        return true;
    }

    double PolyOps::Volume(const SPolyMesh& Mesh)
    {
        double Total = 0.0;
        TVector<FVector3> Loop;
        TVector<uint32> Triangles;
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            Mesh.GatherFacePositions(Face, Loop);
            Triangles.Reset();
            PolyGeometry::TriangulatePolygon(Loop, Triangles);
            for (int32 Tri = 0; Tri + 2 < Triangles.Num(); Tri += 3)
            {
                Total += (double)Math::Dot(Loop[Triangles[Tri]], Math::Cross(Loop[Triangles[Tri + 1]], Loop[Triangles[Tri + 2]]));
            }
        }
        return Total / 6.0;
    }
}
