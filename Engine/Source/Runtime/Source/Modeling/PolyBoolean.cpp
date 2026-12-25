#include "RuntimePCH.h"
#include "PolyBoolean.h"

#include "Containers/Algorithm.h"
#include "Containers/HashTable.h"
#include "PolyMeshOps.h"
#include "PolyMeshWork.h"

namespace Lumina
{
    namespace
    {
        struct FDVec
        {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;

            FDVec operator+(const FDVec& O) const { return { x + O.x, y + O.y, z + O.z }; }
            FDVec operator-(const FDVec& O) const { return { x - O.x, y - O.y, z - O.z }; }
            FDVec operator*(double S) const { return { x * S, y * S, z * S }; }
        };

        double Dot(const FDVec& A, const FDVec& B) { return A.x * B.x + A.y * B.y + A.z * B.z; }
        FDVec ToD(const FVector3& V) { return { V.x, V.y, V.z }; }
        FVector3 ToF(const FDVec& V) { return FVector3((float)V.x, (float)V.y, (float)V.z); }

        constexpr double kPlaneEpsilon = 1e-6;

        struct FPlane
        {
            FDVec  Normal;
            double W = 0.0;

            void Flip()
            {
                Normal = Normal * -1.0;
                W = -W;
            }
        };

        struct FVertex
        {
            FDVec    P;
            FVector2 UV;
        };

        struct FPolygon
        {
            TVector<FVertex> Verts;
            FPlane Plane;
            int32  Source   = 0;
            uint32 Material = 0;
            uint8  Flags    = 0;

            void Flip()
            {
                Algo::Reverse(Verts);
                Plane.Flip();
            }
        };

        bool MakePlane(const TVector<FVertex>& Verts, FPlane& Out)
        {
            FDVec Normal;
            FDVec Center;
            for (int32 i = 0; i < Verts.Num(); ++i)
            {
                const FDVec& A = Verts[i].P;
                const FDVec& B = Verts[(i + 1) % Verts.Num()].P;
                Normal.x += (A.y - B.y) * (A.z + B.z);
                Normal.y += (A.z - B.z) * (A.x + B.x);
                Normal.z += (A.x - B.x) * (A.y + B.y);
                Center = Center + A;
            }
            const double Length = std::sqrt(Dot(Normal, Normal));
            if (Length < 1e-14)
            {
                return false;
            }
            Out.Normal = Normal * (1.0 / Length);
            Out.W = Dot(Out.Normal, Center * (1.0 / Verts.Num()));
            return true;
        }

        enum : uint8
        {
            Coplanar = 0,
            Front    = 1,
            Back     = 2,
            Spanning = 3,
        };

        void SplitPolygon(const FPlane& Plane, const FPolygon& Polygon, TVector<FPolygon>& CoplanarFront, TVector<FPolygon>& CoplanarBack, TVector<FPolygon>& OutFront, TVector<FPolygon>& OutBack)
        {
            uint8 PolygonType = 0;
            TVector<uint8> Types;
            Types.SetNum(Polygon.Verts.Num());
            for (int32 i = 0; i < Polygon.Verts.Num(); ++i)
            {
                const double T = Dot(Plane.Normal, Polygon.Verts[i].P) - Plane.W;
                Types[i] = T < -kPlaneEpsilon ? Back : (T > kPlaneEpsilon ? Front : Coplanar);
                PolygonType |= Types[i];
            }

            switch (PolygonType)
            {
                case Coplanar:
                    (Dot(Plane.Normal, Polygon.Plane.Normal) > 0.0 ? CoplanarFront : CoplanarBack).Add(Polygon);
                    break;
                case Front:
                    OutFront.Add(Polygon);
                    break;
                case Back:
                    OutBack.Add(Polygon);
                    break;
                default:
                {
                    FPolygon F;
                    FPolygon B;
                    F.Plane = B.Plane = Polygon.Plane;
                    F.Source = B.Source = Polygon.Source;
                    F.Material = B.Material = Polygon.Material;
                    F.Flags = B.Flags = Polygon.Flags;
                    for (int32 i = 0; i < Polygon.Verts.Num(); ++i)
                    {
                        const int32 j = (i + 1) % Polygon.Verts.Num();
                        const uint8 Ti = Types[i];
                        const uint8 Tj = Types[j];
                        const FVertex& Vi = Polygon.Verts[i];
                        const FVertex& Vj = Polygon.Verts[j];
                        if (Ti != Back)
                        {
                            F.Verts.Add(Vi);
                        }
                        if (Ti != Front)
                        {
                            B.Verts.Add(Vi);
                        }
                        if ((Ti | Tj) == Spanning)
                        {
                            const double T = (Plane.W - Dot(Plane.Normal, Vi.P)) / Dot(Plane.Normal, Vj.P - Vi.P);
                            const FVertex Cut = { Vi.P + (Vj.P - Vi.P) * T, Math::Lerp(Vi.UV, Vj.UV, (float)T) };
                            F.Verts.Add(Cut);
                            B.Verts.Add(Cut);
                        }
                    }
                    if (F.Verts.Num() >= 3)
                    {
                        OutFront.Add(Move(F));
                    }
                    if (B.Verts.Num() >= 3)
                    {
                        OutBack.Add(Move(B));
                    }
                    break;
                }
            }
        }

        // Solid BSP tree after the csg.js formulation, kept in an arena and walked without recursion.
        class FBspTree
        {
        public:
            struct FNode
            {
                FPlane Plane;
                bool   bHasPlane = false;
                int32  Front = -1;
                int32  Back  = -1;
                TVector<FPolygon> Polygons;
            };

            explicit FBspTree(TVector<FPolygon> Polygons)
            {
                Nodes.AddDefaulted();
                Build(Move(Polygons));
            }

            void Invert()
            {
                for (FNode& Node : Nodes)
                {
                    for (FPolygon& Polygon : Node.Polygons)
                    {
                        Polygon.Flip();
                    }
                    Node.Plane.Flip();
                    Memory::Swap(Node.Front, Node.Back);
                }
            }

            TVector<FPolygon> ClipPolygons(TVector<FPolygon> Polygons) const
            {
                TVector<FPolygon> Result;
                TVector<TPair<int32, TVector<FPolygon>>> Stack;
                Stack.Add({ 0, Move(Polygons) });
                while (!Stack.IsEmpty())
                {
                    TPair<int32, TVector<FPolygon>> Item = Stack.Pop();
                    const FNode& Node = Nodes[Item.Key];
                    if (!Node.bHasPlane)
                    {
                        Result.Append(Move(Item.Value));
                        continue;
                    }

                    TVector<FPolygon> FrontList;
                    TVector<FPolygon> BackList;
                    for (const FPolygon& Polygon : Item.Value)
                    {
                        SplitPolygon(Node.Plane, Polygon, FrontList, BackList, FrontList, BackList);
                    }
                    if (Node.Front >= 0)
                    {
                        Stack.Add({ Node.Front, Move(FrontList) });
                    }
                    else
                    {
                        Result.Append(Move(FrontList));
                    }
                    if (Node.Back >= 0)
                    {
                        Stack.Add({ Node.Back, Move(BackList) });
                    }
                }
                return Result;
            }

            void ClipTo(const FBspTree& Other)
            {
                for (FNode& Node : Nodes)
                {
                    Node.Polygons = Other.ClipPolygons(Move(Node.Polygons));
                }
            }

            TVector<FPolygon> AllPolygons() const
            {
                TVector<FPolygon> Result;
                for (const FNode& Node : Nodes)
                {
                    Result.Append(Node.Polygons);
                }
                return Result;
            }

            void Build(TVector<FPolygon> Polygons)
            {
                TVector<TPair<int32, TVector<FPolygon>>> Stack;
                Stack.Add({ 0, Move(Polygons) });
                while (!Stack.IsEmpty())
                {
                    TPair<int32, TVector<FPolygon>> Item = Stack.Pop();
                    if (Item.Value.IsEmpty())
                    {
                        continue;
                    }
                    const int32 Index = Item.Key;
                    if (!Nodes[Index].bHasPlane)
                    {
                        Nodes[Index].Plane = Item.Value[0].Plane;
                        Nodes[Index].bHasPlane = true;
                    }

                    const FPlane Plane = Nodes[Index].Plane;
                    TVector<FPolygon> Coplanar;
                    TVector<FPolygon> FrontList;
                    TVector<FPolygon> BackList;
                    for (const FPolygon& Polygon : Item.Value)
                    {
                        SplitPolygon(Plane, Polygon, Coplanar, Coplanar, FrontList, BackList);
                    }
                    Nodes[Index].Polygons.Append(Move(Coplanar));

                    if (!FrontList.IsEmpty())
                    {
                        if (Nodes[Index].Front < 0)
                        {
                            Nodes[Index].Front = Nodes.Num();
                            Nodes.AddDefaulted();
                        }
                        Stack.Add({ Nodes[Index].Front, Move(FrontList) });
                    }
                    if (!BackList.IsEmpty())
                    {
                        if (Nodes[Index].Back < 0)
                        {
                            Nodes[Index].Back = Nodes.Num();
                            Nodes.AddDefaulted();
                        }
                        Stack.Add({ Nodes[Index].Back, Move(BackList) });
                    }
                }
            }

        private:
            TVector<FNode> Nodes;
        };

        void GatherPolygons(const SPolyMesh& Mesh, const FMatrix4* Transform, int32 SourceOffset, int32 MaterialOverride, TVector<FPolygon>& Out)
        {
            const bool bFlip = Transform != nullptr && Math::Determinant(*Transform) < 0.0f;
            for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
            {
                FPolygon Polygon;
                const TSpan<const uint32> Verts = Mesh.FaceVertices(Face);
                const TSpan<const FVector2> UVs = Mesh.FaceUVs(Face);
                for (int32 k = 0; k < Verts.Num(); ++k)
                {
                    const FVector3 P = Transform != nullptr ? Math::TransformPoint(*Transform, Mesh.Positions[Verts[k]]) : Mesh.Positions[Verts[k]];
                    Polygon.Verts.Add({ ToD(P), UVs[k] });
                }
                if (bFlip)
                {
                    Algo::Reverse(Polygon.Verts);
                }
                if (!MakePlane(Polygon.Verts, Polygon.Plane))
                {
                    continue;
                }
                Polygon.Source = SourceOffset + Face;
                Polygon.Material = MaterialOverride >= 0 ? (uint32)MaterialOverride : Mesh.FaceMaterials[Face];
                Polygon.Flags = Mesh.FaceFlags[Face];
                Out.Add(Move(Polygon));
            }
        }

        void Weld(PolyWork::FMesh& Work, float Distance)
        {
            const int32 Count = Work.Positions.Num();
            TVector<uint32> Order;
            Order.SetNum(Count);
            Algo::Iota(Order, 0u);
            Algo::Sort(Order, [&](uint32 L, uint32 R) { return Work.Positions[L].x < Work.Positions[R].x; });

            TVector<uint32> Remap;
            Remap.SetNum(Count);
            Algo::Iota(Remap, 0u);
            for (int32 i = 0; i < Count; ++i)
            {
                const uint32 I = Order[i];
                if (Remap[I] != I)
                {
                    continue;
                }
                const FVector3 P = Work.Positions[I];
                for (int32 j = i + 1; j < Count && Work.Positions[Order[j]].x - P.x <= Distance; ++j)
                {
                    const uint32 J = Order[j];
                    if (Remap[J] == J && Math::Length(Work.Positions[J] - P) <= Distance)
                    {
                        Remap[J] = I;
                    }
                }
            }
            Work.RemapVertices(Remap);
        }

        // Splits every edge at the vertices that sit on it, so neighboring fragments share their edges exactly.
        void FixTJunctions(PolyWork::FMesh& Work, float Distance)
        {
            TVector<uint8> Used;
            Used.SetNum(Work.Positions.Num(), (uint8)0);
            for (const PolyWork::FFace& Face : Work.Faces)
            {
                if (!Face.bDead)
                {
                    for (uint32 Vertex : Face.Verts)
                    {
                        Used[Vertex] = 1;
                    }
                }
            }
            TVector<uint32> Sorted;
            for (int32 Vertex = 0; Vertex < Work.Positions.Num(); ++Vertex)
            {
                if (Used[Vertex])
                {
                    Sorted.Add((uint32)Vertex);
                }
            }
            Algo::Sort(Sorted, [&](uint32 L, uint32 R) { return Work.Positions[L].x < Work.Positions[R].x; });

            struct FHit
            {
                float  T;
                uint32 Vertex;
            };
            TVector<FHit> Hits;
            for (PolyWork::FFace& Face : Work.Faces)
            {
                if (Face.bDead)
                {
                    continue;
                }
                TVector<uint32> Verts;
                TVector<FVector2> UVs;
                bool bChanged = false;
                for (int32 k = 0; k < Face.Num(); ++k)
                {
                    const uint32 A = Face.Verts[k];
                    const uint32 B = Face.Verts[(k + 1) % Face.Num()];
                    Verts.Add(A);
                    UVs.Add(Face.UVs[k]);

                    const FVector3 PA = Work.Positions[A];
                    const FVector3 PB = Work.Positions[B];
                    const FVector3 AB = PB - PA;
                    const float LengthSq = Math::Dot(AB, AB);
                    if (LengthSq < 1e-12f)
                    {
                        continue;
                    }

                    const float MinX = Math::Min(PA.x, PB.x) - Distance;
                    const float MaxX = Math::Max(PA.x, PB.x) + Distance;
                    const auto First = Algo::LowerBound(Sorted, MinX, [&](uint32 V, float X) { return Work.Positions[V].x < X; });
                    Hits.Reset();
                    for (auto It = First; It != Sorted.end() && Work.Positions[*It].x <= MaxX; ++It)
                    {
                        const uint32 V = *It;
                        if (V == A || V == B)
                        {
                            continue;
                        }
                        const float T = Math::Dot(Work.Positions[V] - PA, AB) / LengthSq;
                        if (T <= 1e-4f || T >= 1.0f - 1e-4f)
                        {
                            continue;
                        }
                        if (Math::Length(PA + AB * T - Work.Positions[V]) <= Distance)
                        {
                            Hits.Add({ T, V });
                        }
                    }
                    Algo::Sort(Hits, [](const FHit& L, const FHit& R) { return L.T < R.T; });
                    for (const FHit& Hit : Hits)
                    {
                        Verts.Add(Hit.Vertex);
                        UVs.Add(Math::Lerp(Face.UVs[k], Face.UVs[(k + 1) % Face.Num()], Hit.T));
                        bChanged = true;
                    }
                }
                if (bChanged)
                {
                    Face.Verts = Move(Verts);
                    Face.UVs = Move(UVs);
                }
            }
        }
    }

    EPolyBooleanResult PolyBoolean::Apply(const SPolyMesh& Mesh, const SPolyMesh& Other, const FMatrix4& OtherToMesh, EPolyBooleanOp Op, SPolyMesh& Out, const FPolyBooleanOptions& Options)
    {
        if (!PolyOps::IsClosed(Mesh) || !PolyOps::IsClosed(Other))
        {
            return EPolyBooleanResult::OpenInput;
        }

        TVector<FPolygon> PolygonsA;
        TVector<FPolygon> PolygonsB;
        GatherPolygons(Mesh, nullptr, 0, -1, PolygonsA);
        GatherPolygons(Other, &OtherToMesh, Mesh.NumFaces(), Options.OtherMaterial, PolygonsB);

        FBspTree A(Move(PolygonsA));
        FBspTree B(Move(PolygonsB));
        switch (Op)
        {
            case EPolyBooleanOp::Union:
                A.ClipTo(B);
                B.ClipTo(A);
                B.Invert();
                B.ClipTo(A);
                B.Invert();
                A.Build(B.AllPolygons());
                break;
            case EPolyBooleanOp::Subtract:
                A.Invert();
                A.ClipTo(B);
                B.ClipTo(A);
                B.Invert();
                B.ClipTo(A);
                B.Invert();
                A.Build(B.AllPolygons());
                A.Invert();
                break;
            case EPolyBooleanOp::Intersect:
                A.Invert();
                B.ClipTo(A);
                B.Invert();
                A.ClipTo(B);
                B.ClipTo(A);
                A.Build(B.AllPolygons());
                A.Invert();
                break;
        }

        const TVector<FPolygon> Result = A.AllPolygons();
        if (Result.IsEmpty())
        {
            Out.Reset();
            return EPolyBooleanResult::EmptyResult;
        }

        PolyWork::FMesh Work;
        TVector<int32> Group;
        for (const FPolygon& Polygon : Result)
        {
            TVector<uint32> Verts;
            TVector<FVector2> UVs;
            for (const FVertex& Vertex : Polygon.Verts)
            {
                Verts.Add(Work.AddVertex(ToF(Vertex.P)));
                UVs.Add(Vertex.UV);
            }
            Work.AddFace(Move(Verts), Move(UVs), Polygon.Material, Polygon.Flags);
            Group.Add(Polygon.Source);
        }

        const float Distance = Math::Max(Options.WeldDistance, 1e-7f);
        Weld(Work, Distance);
        FixTJunctions(Work, Distance);
        PolyWork::MergeFragments(Work, Group);
        PolyWork::RemoveCollinear(Work, Distance);
        PolyWork::Pack(Work, Out);
        Out.HardEdges.Reset();
        return Out.IsEmpty() ? EPolyBooleanResult::EmptyResult : EPolyBooleanResult::Success;
    }
}
