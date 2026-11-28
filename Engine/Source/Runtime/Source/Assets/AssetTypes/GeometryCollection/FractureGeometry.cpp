#include "RuntimePCH.h"
#include "FractureGeometry.h"

#include <cfloat>
#include <cmath>

#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Containers/Algorithm.h"
#include "Containers/HashTable.h"
#include "Physics/CollisionGen.h"
#include "Renderer/MeshData.h"
#include "Renderer/MeshQuantization.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina::Fracture::Geometry
{
    namespace
    {
        // A deterministic xorshift32, so the same seed reproduces the same fracture.
        struct FRng
        {
            uint32 State;
            explicit FRng(uint32 Seed) : State(Seed ? Seed : 0x9E3779B9u) {}
            uint32 Next() { State ^= State << 13; State ^= State >> 17; State ^= State << 5; return State; }
            float  Unit() { return static_cast<float>(Next() & 0xFFFFFFu) / static_cast<float>(0x1000000); }
        };

        constexpr float kCutShade = 0.55f;

        // Order coplanar points on a plane with normal N into a convex CCW loop.
        FFace OrderCoplanarLoop(const TVector<FVector3>& Pts, const FVector3& N, float Eps)
        {
            TVector<FVector3> Unique;
            for (const FVector3& P : Pts)
            {
                if (!Algo::AnyOf(Unique, [&](const FVector3& Q) { return Math::Distance(P, Q) <= Eps; }))
                {
                    Unique.Add(P);
                }
            }
            if (Unique.Num() < 3)
            {
                return {};
            }

            FVector3 Center(0.0f);
            for (const FVector3& P : Unique) Center += P;
            Center /= static_cast<float>(Unique.Num());

            const FVector3 Ref = Math::Abs(N.x) < 0.9f ? FVector3(1, 0, 0) : FVector3(0, 1, 0);
            const FVector3 U = Math::Normalize(Math::Cross(N, Ref));
            const FVector3 V = Math::Cross(N, U);

            Algo::Sort(Unique, [&](const FVector3& A, const FVector3& B)
            {
                return std::atan2(Math::Dot(A - Center, V), Math::Dot(A - Center, U)) < std::atan2(Math::Dot(B - Center, V), Math::Dot(B - Center, U));
            });
            return Unique;
        }

        FVector3 NewellNormal(const FFace& Face)
        {
            FVector3 N(0.0f);
            const int32 L = Face.Num();
            for (int32 k = 0; k < L; ++k)
            {
                const FVector3& A = Face[k];
                const FVector3& B = Face[(k + 1) % L];
                N.x += (A.y - B.y) * (A.z + B.z);
                N.y += (A.z - B.z) * (A.x + B.x);
                N.z += (A.x - B.x) * (A.y + B.y);
            }
            return N;
        }

        void PlaneBasis(const FVector3& N, FVector3& OutU, FVector3& OutV)
        {
            const FVector3 Ref = Math::Abs(N.x) < 0.9f ? FVector3(1, 0, 0) : FVector3(0, 1, 0);
            OutU = Math::Normalize(Ref - N * Math::Dot(Ref, N));
            OutV = Math::Cross(N, OutU);
        }

        FSourceVertex MakeFlatVertex(const FVector3& P, const FVector3& Normal, const FVector3& U, const FVector3& V, float UVScale, uint32 Color)
        {
            FSourceVertex Vert;
            Vert.Position = P;
            Vert.Normal   = PackNormal(Normal);
            Vert.Tangent  = PackTangent(U, 1.0f);
            Vert.UV       = Math::PackHalf2x16(FVector2(Math::Dot(P, U), Math::Dot(P, V)) / UVScale);
            Vert.UV1      = Vert.UV;
            Vert.Color    = Color;
            return Vert;
        }

        bool LexicographicLess(const FVector3& A, const FVector3& B)
        {
            return A.x != B.x ? A.x < B.x : (A.y != B.y ? A.y < B.y : A.z < B.z);
        }

        // Ordered by position, so the two triangles sharing an edge land on the same cut point.
        FSourceVertex LerpVertex(const FSourceVertex& A, float DA, const FSourceVertex& B, float DB)
        {
            const bool bSwap = LexicographicLess(B.Position, A.Position);
            const FSourceVertex& From = bSwap ? B : A;
            const FSourceVertex& To   = bSwap ? A : B;
            const float DFrom = bSwap ? DB : DA;
            const float DTo   = bSwap ? DA : DB;
            const float T = DFrom / (DFrom - DTo);

            FSourceVertex Out;
            Out.Position = From.Position + (To.Position - From.Position) * T;
            Out.Normal   = PackNormal(Math::Normalize(Math::Mix(UnpackNormal(From.Normal), UnpackNormal(To.Normal), T)));
            const FVector4 TanFrom = UnpackTangent(From.Tangent);
            const FVector4 TanTo   = UnpackTangent(To.Tangent);
            const FVector3 Tangent = Math::Mix(FVector3(TanFrom), FVector3(TanTo), T);
            Out.Tangent  = PackTangent(Math::Length(Tangent) > 1e-6f ? Math::Normalize(Tangent) : FVector3(TanFrom), TanFrom.w);
            Out.UV       = Math::PackHalf2x16(Math::Mix(Math::UnpackHalf2x16(From.UV), Math::UnpackHalf2x16(To.UV), T));
            Out.UV1      = Math::PackHalf2x16(Math::Mix(Math::UnpackHalf2x16(From.UV1), Math::UnpackHalf2x16(To.UV1), T));
            Out.Color    = PackColor(Math::Mix(UnpackColor(From.Color), UnpackColor(To.Color), T));
            return Out;
        }

        // Every cut uses the pair's canonical plane, so both neighbors and the cross-section agree on which side a point is.
        struct FCellPlane
        {
            FVector3 Normal;
            float    Distance;
            int32    Pair;
            bool     bKeepNegative;

            FORCEINLINE float SignedDistance(const FVector3& P) const { return Math::Dot(Normal, P) - Distance; }
            FORCEINLINE bool Keeps(float D) const { return bKeepNegative ? D < 0.0f : D >= 0.0f; }
        };

        template<typename TVertex, typename TPosition, typename TLerp>
        void ClipPolygon(TVector<TVertex>& Poly, TVector<TVertex>& Scratch, const FCellPlane& Plane, TPosition&& PositionOf, TLerp&& Lerp)
        {
            Scratch.Reset();
            const int32 Count = Poly.Num();
            for (int32 k = 0; k < Count; ++k)
            {
                const TVertex& A = Poly[k];
                const TVertex& B = Poly[(k + 1) % Count];
                const float DA = Plane.SignedDistance(PositionOf(A));
                const float DB = Plane.SignedDistance(PositionOf(B));
                const bool bKeepA = Plane.Keeps(DA);
                if (bKeepA)
                {
                    Scratch.Add(A);
                }
                if (bKeepA != Plane.Keeps(DB))
                {
                    Scratch.Add(Lerp(A, DA, B, DB));
                }
            }
            swap(Poly, Scratch);
        }

        struct FPlanePair
        {
            int32    Lo;
            int32    Hi;
            FVector3 Normal;
            float    Distance;
        };

        struct FCrossSection
        {
            TVector<FVector3> Points;
            TVector<uint32>   Indices;
            SAABB             Bounds;
        };

        bool SliceCrossSection(const FSourceSurface& Surface, const FPlanePair& Pair, FCrossSection& Out)
        {
            const FVector3& N = Pair.Normal;
            const float D = Pair.Distance;
            const TVector<FVector3>& P = Surface.WeldedPositions;

            auto EdgeKey = [](uint32 A, uint32 B) { return A < B ? (uint64(A) << 32) | B : (uint64(B) << 32) | A; };

            THashMap<uint64, uint32> PointOfEdge;
            TVector<FVector3> Points;
            auto CrossingPoint = [&](uint32 A, uint32 B) -> uint32
            {
                const uint64 Key = EdgeKey(A, B);
                if (const uint32* Found = PointOfEdge.Find(Key))
                {
                    return *Found;
                }
                const uint32 Lo = Math::Min(A, B);
                const uint32 Hi = Math::Max(A, B);
                const float DLo = Math::Dot(N, P[Lo]) - D;
                const float DHi = Math::Dot(N, P[Hi]) - D;
                const uint32 Index = (uint32)Points.Num();
                Points.Add(P[Lo] + (P[Hi] - P[Lo]) * (DLo / (DLo - DHi)));
                PointOfEdge.Add(Key, Index);
                return Index;
            };

            // A segment runs from the edge entering the negative side to the edge leaving it, which winds the negative side's cap counterclockwise about N.
            THashMap<uint32, uint32> NextPoint;
            for (const FSourceTriangle& Tri : Surface.Triangles)
            {
                bool bNegative[3];
                for (int32 k = 0; k < 3; ++k)
                {
                    bNegative[k] = Math::Dot(N, P[Tri.Welded[k]]) - D < 0.0f;
                }
                if (bNegative[0] == bNegative[1] && bNegative[1] == bNegative[2])
                {
                    continue;
                }

                uint32 Enter = 0;
                uint32 Exit = 0;
                for (int32 k = 0; k < 3; ++k)
                {
                    const int32 Next = (k + 1) % 3;
                    if (bNegative[k] == bNegative[Next])
                    {
                        continue;
                    }
                    const uint32 Crossing = CrossingPoint(Tri.Welded[k], Tri.Welded[Next]);
                    (bNegative[Next] ? Enter : Exit) = Crossing;
                }
                if (!NextPoint.TryAdd(Enter, Exit))
                {
                    return false;
                }
            }

            if (NextPoint.IsEmpty())
            {
                return true;
            }

            FVector3 U;
            FVector3 V;
            PlaneBasis(N, U, V);

            TVector<TVector<FVector2>> Loops;
            TVector<uint32> LoopPoints;
            THashSet<uint32> Visited;
            for (const auto& [Start, First] : NextPoint)
            {
                if (Visited.Contains(Start))
                {
                    continue;
                }
                TVector<FVector2>& Loop = Loops.EmplaceGetRef();
                uint32 Current = Start;
                do
                {
                    if (!Visited.TryAdd(Current))
                    {
                        return false;
                    }
                    Loop.Add(FVector2(Math::Dot(Points[Current], U), Math::Dot(Points[Current], V)));
                    LoopPoints.Add(Current);
                    const uint32* Next = NextPoint.Find(Current);
                    if (Next == nullptr)
                    {
                        return false;
                    }
                    Current = *Next;
                }
                while (Current != Start);
            }

            TVector<uint32> Triangles;
            if (!TriangulateLoops(Loops, Triangles))
            {
                return false;
            }

            Out.Points.Reserve(LoopPoints.Num());
            FVector3 Min(FLT_MAX);
            FVector3 Max(-FLT_MAX);
            for (uint32 Index : LoopPoints)
            {
                Out.Points.Add(Points[Index]);
                Min = Math::Min(Min, Points[Index]);
                Max = Math::Max(Max, Points[Index]);
            }
            Out.Indices = Move(Triangles);
            Out.Bounds = SAABB(Min, Max);
            return true;
        }

        FORCEINLINE bool Overlaps(const SAABB& A, const SAABB& B)
        {
            return A.Min.x <= B.Max.x && A.Max.x >= B.Min.x && A.Min.y <= B.Max.y && A.Max.y >= B.Min.y && A.Min.z <= B.Max.z && A.Max.z >= B.Min.z;
        }

        uint64 HashWords(const void* Data, size_t Bytes)
        {
            const uint32* Words = static_cast<const uint32*>(Data);
            uint64 Hash = 1469598103934665603ull;
            for (size_t i = 0; i < Bytes / sizeof(uint32); ++i)
            {
                Hash = (Hash ^ Words[i]) * 1099511628211ull;
            }
            return Hash ^ (Hash >> 29);
        }

        // Bitwise equal vertices merge, which every fan of a clipped polygon produces along its shared edges.
        struct FVertexKey
        {
            FSourceVertex Vertex;
            bool operator==(const FVertexKey& Other) const { return Memory::Memcmp(&Vertex, &Other.Vertex, sizeof(FSourceVertex)) == 0; }
            friend uint64 GetTypeHash(const FVertexKey& Key) { return HashWords(&Key.Vertex, sizeof(FSourceVertex)); }
        };

        // Meshlet positions decode from one grid, so coincident corners are bitwise equal.
        struct FPositionKey
        {
            FVector3 Position;
            bool operator==(const FPositionKey& Other) const { return Memory::Memcmp(&Position, &Other.Position, sizeof(FVector3)) == 0; }
            friend uint64 GetTypeHash(const FPositionKey& Key) { return HashWords(&Key.Position, sizeof(FVector3)); }
        };

        struct FPieceBuilder
        {
            TVector<TVector<FSourceVertex>> TrianglesByMaterial;

            void AddFan(uint32 Material, const TVector<FSourceVertex>& Poly)
            {
                if (Poly.Num() < 3)
                {
                    return;
                }
                if (TrianglesByMaterial.Num() <= (int32)Material)
                {
                    TrianglesByMaterial.SetNum(Material + 1);
                }
                TVector<FSourceVertex>& Out = TrianglesByMaterial[Material];
                for (int32 k = 1; k + 1 < Poly.Num(); ++k)
                {
                    Out.Add(Poly[0]);
                    Out.Add(Poly[k]);
                    Out.Add(Poly[k + 1]);
                }
            }

            bool Build(FFracturePiece& Piece) const
            {
                THashMap<FVertexKey, uint32> Unique;
                for (uint32 Material = 0; Material < (uint32)TrianglesByMaterial.Num(); ++Material)
                {
                    const TVector<FSourceVertex>& Triangles = TrianglesByMaterial[Material];
                    if (Triangles.IsEmpty())
                    {
                        continue;
                    }
                    FFracturePieceSection& Section = Piece.Sections.EmplaceGetRef();
                    Section.MaterialIndex = Material;
                    Section.FirstIndex = (uint32)Piece.Indices.Num();
                    for (const FSourceVertex& Vertex : Triangles)
                    {
                        uint32& Index = Unique.FindOrAdd(FVertexKey{ Vertex }, ~0u);
                        if (Index == ~0u)
                        {
                            Index = (uint32)Piece.Vertices.Num();
                            Piece.Vertices.Add(Vertex);
                        }
                        Piece.Indices.Add(Index);
                    }
                    Section.IndexCount = (uint32)Piece.Indices.Num() - Section.FirstIndex;
                }
                return Piece.Indices.Num() >= 12;
            }
        };

        double SignedArea(const TVector<FVector2>& Loop)
        {
            double Area = 0.0;
            for (int32 i = 0, n = Loop.Num(); i < n; ++i)
            {
                const FVector2& A = Loop[i];
                const FVector2& B = Loop[(i + 1) % n];
                Area += (double)A.x * B.y - (double)B.x * A.y;
            }
            return Area * 0.5;
        }

        bool PointInLoop(const FVector2& P, const TVector<FVector2>& Loop)
        {
            bool bInside = false;
            for (int32 i = 0, j = Loop.Num() - 1; i < Loop.Num(); j = i++)
            {
                const FVector2& A = Loop[i];
                const FVector2& B = Loop[j];
                if ((A.y > P.y) != (B.y > P.y) && P.x < (B.x - A.x) * (P.y - A.y) / (B.y - A.y) + A.x)
                {
                    bInside = !bInside;
                }
            }
            return bInside;
        }

        double Cross2(const FVector2& O, const FVector2& A, const FVector2& B)
        {
            return ((double)A.x - O.x) * ((double)B.y - O.y) - ((double)A.y - O.y) * ((double)B.x - O.x);
        }

        bool SegmentsCross(const FVector2& A, const FVector2& B, const FVector2& C, const FVector2& D)
        {
            const double D1 = Cross2(C, D, A);
            const double D2 = Cross2(C, D, B);
            const double D3 = Cross2(A, B, C);
            const double D4 = Cross2(A, B, D);
            return ((D1 > 0.0 && D2 < 0.0) || (D1 < 0.0 && D2 > 0.0)) && ((D3 > 0.0 && D4 < 0.0) || (D3 < 0.0 && D4 > 0.0));
        }

        bool PointInTriangle(const FVector2& P, const FVector2& A, const FVector2& B, const FVector2& C)
        {
            return Cross2(A, B, P) >= 0.0 && Cross2(B, C, P) >= 0.0 && Cross2(C, A, P) >= 0.0;
        }

        // Ear clipping over a simple counterclockwise ring of point indices.
        bool EarClip(const TVector<FVector2>& Points, TVector<uint32> Ring, TVector<uint32>& OutIndices)
        {
            int32 Guard = Ring.Num() * Ring.Num() + 16;
            while (Ring.Num() > 3 && Guard-- > 0)
            {
                const int32 Count = Ring.Num();
                int32 Ear = -1;
                double BestArea = -1.0;
                for (int32 i = 0; i < Count; ++i)
                {
                    const uint32 Prev = Ring[(i + Count - 1) % Count];
                    const uint32 Curr = Ring[i];
                    const uint32 Next = Ring[(i + 1) % Count];
                    const double Area = Cross2(Points[Prev], Points[Curr], Points[Next]);
                    if (Area <= 0.0)
                    {
                        continue;
                    }

                    bool bBlocked = false;
                    for (int32 k = 0; k < Count && !bBlocked; ++k)
                    {
                        const uint32 Other = Ring[k];
                        if (Other == Prev || Other == Curr || Other == Next)
                        {
                            continue;
                        }
                        const FVector2& O = Points[Other];
                        if (O == Points[Prev] || O == Points[Curr] || O == Points[Next])
                        {
                            continue;
                        }
                        bBlocked = PointInTriangle(O, Points[Prev], Points[Curr], Points[Next]);
                    }
                    if (!bBlocked)
                    {
                        Ear = i;
                        break;
                    }
                    if (Area > BestArea)
                    {
                        BestArea = Area;
                    }
                }

                // Rounding can leave no clean ear, so the flattest corner goes, which keeps the cap closed at a sliver's cost.
                if (Ear < 0)
                {
                    double Largest = -DBL_MAX;
                    for (int32 i = 0; i < Count; ++i)
                    {
                        const double Area = Cross2(Points[Ring[(i + Count - 1) % Count]], Points[Ring[i]], Points[Ring[(i + 1) % Count]]);
                        if (Area > Largest)
                        {
                            Largest = Area;
                            Ear = i;
                        }
                    }
                }

                const uint32 Prev = Ring[(Ear + Count - 1) % Count];
                const uint32 Next = Ring[(Ear + 1) % Count];
                if (Cross2(Points[Prev], Points[Ring[Ear]], Points[Next]) > 0.0)
                {
                    OutIndices.Add(Prev);
                    OutIndices.Add(Ring[Ear]);
                    OutIndices.Add(Next);
                }
                Ring.RemoveAt(Ear);
            }

            if (Ring.Num() == 3 && Cross2(Points[Ring[0]], Points[Ring[1]], Points[Ring[2]]) > 0.0)
            {
                OutIndices.Add(Ring[0]);
                OutIndices.Add(Ring[1]);
                OutIndices.Add(Ring[2]);
            }
            return Guard > 0;
        }
    }

    FConvexPoly MakeBox(const FVector3& Mn, const FVector3& Mx)
    {
        auto Quad = [](const FVector3& A, const FVector3& B, const FVector3& C, const FVector3& D)
        {
            FFace F; F.Add(A); F.Add(B); F.Add(C); F.Add(D); return F;
        };

        FConvexPoly P;
        P.Faces.Add(Quad({ Mn.x, Mn.y, Mn.z }, { Mn.x, Mx.y, Mn.z }, { Mn.x, Mx.y, Mx.z }, { Mn.x, Mn.y, Mx.z }));
        P.Faces.Add(Quad({ Mx.x, Mn.y, Mn.z }, { Mx.x, Mx.y, Mn.z }, { Mx.x, Mx.y, Mx.z }, { Mx.x, Mn.y, Mx.z }));
        P.Faces.Add(Quad({ Mn.x, Mn.y, Mn.z }, { Mx.x, Mn.y, Mn.z }, { Mx.x, Mn.y, Mx.z }, { Mn.x, Mn.y, Mx.z }));
        P.Faces.Add(Quad({ Mn.x, Mx.y, Mn.z }, { Mx.x, Mx.y, Mn.z }, { Mx.x, Mx.y, Mx.z }, { Mn.x, Mx.y, Mx.z }));
        P.Faces.Add(Quad({ Mn.x, Mn.y, Mn.z }, { Mx.x, Mn.y, Mn.z }, { Mx.x, Mx.y, Mn.z }, { Mn.x, Mx.y, Mn.z }));
        P.Faces.Add(Quad({ Mn.x, Mn.y, Mx.z }, { Mx.x, Mn.y, Mx.z }, { Mx.x, Mx.y, Mx.z }, { Mn.x, Mx.y, Mx.z }));
        P.FacePlanes.SetNum(P.Faces.Num(), FConvexPoly::kBoundsPlane);
        return P;
    }

    void ClipPolyByPlane(FConvexPoly& Poly, const FVector3& N, float D, float Eps, int32 PlaneId)
    {
        TVector<FVector3> CapPoints;

        // A face wholly inside the half-space clips to itself, so it stays in place without a rebuild.
        int32 Kept = 0;
        for (int32 FaceIndex = 0; FaceIndex < Poly.Faces.Num(); ++FaceIndex)
        {
            FFace& Face = Poly.Faces[FaceIndex];
            if (!Algo::AllOf(Face, [&](const FVector3& P) { return Math::Dot(N, P) - D <= Eps; }))
            {
                FFace Out;
                const int32 L = Face.Num();
                for (int32 k = 0; k < L; ++k)
                {
                    const FVector3& A = Face[k];
                    const FVector3& B = Face[(k + 1) % L];
                    const float da = Math::Dot(N, A) - D;
                    const float db = Math::Dot(N, B) - D;

                    if (da <= Eps)
                    {
                        Out.Add(A);
                    }
                    if ((da < -Eps && db > Eps) || (da > Eps && db < -Eps))
                    {
                        const float t = da / (da - db);
                        const FVector3 P = A + t * (B - A);
                        Out.Add(P);
                        CapPoints.Add(P);
                    }
                }
                Face = Move(Out);
            }

            if (Face.Num() >= 3)
            {
                if (Kept != FaceIndex)
                {
                    Poly.Faces[Kept] = Move(Face);
                    Poly.FacePlanes[Kept] = Poly.FacePlanes[FaceIndex];
                }
                ++Kept;
            }
        }
        Poly.Faces.SetNum(Kept);
        Poly.FacePlanes.SetNum(Kept);

        if (CapPoints.Num() >= 3)
        {
            FFace Cap = OrderCoplanarLoop(CapPoints, N, Eps);
            if (Cap.Num() >= 3)
            {
                Poly.Faces.Add(Move(Cap));
                Poly.FacePlanes.Add(PlaneId);
            }
        }
    }

    bool FSourceSurface::IsClosedManifold() const
    {
        THashMap<uint64, int32> EdgeUses;
        for (const FSourceTriangle& Tri : Triangles)
        {
            for (int32 k = 0; k < 3; ++k)
            {
                const uint32 A = Tri.Welded[k];
                const uint32 B = Tri.Welded[(k + 1) % 3];
                const uint64 Key = A < B ? (uint64(A) << 32) | B : (uint64(B) << 32) | A;
                EdgeUses.FindOrAdd(Key, 0) += A < B ? 1 : 1 << 16;
            }
        }
        return Algo::AllOf(EdgeUses, [](const auto& Entry) { return Entry.Value == ((1 << 16) | 1); });
    }

    bool FSourceSurface::ContainsPoint(const FVector3& Point) const
    {
        // A slightly skewed ray, so it does not run exactly along an axis-aligned edge.
        const FVector3 Dir = Math::Normalize(FVector3(1.0f, 0.000317f, 0.000211f));
        int32 Crossings = 0;
        for (const FSourceTriangle& Tri : Triangles)
        {
            const FVector3& A = WeldedPositions[Tri.Welded[0]];
            const FVector3 E1 = WeldedPositions[Tri.Welded[1]] - A;
            const FVector3 E2 = WeldedPositions[Tri.Welded[2]] - A;
            const FVector3 H = Math::Cross(Dir, E2);
            const float Det = Math::Dot(E1, H);
            if (Math::Abs(Det) < 1e-12f)
            {
                continue;
            }
            const float InvDet = 1.0f / Det;
            const FVector3 S = Point - A;
            const float U = Math::Dot(S, H) * InvDet;
            if (U < 0.0f || U > 1.0f)
            {
                continue;
            }
            const FVector3 Q = Math::Cross(S, E1);
            const float V = Math::Dot(Dir, Q) * InvDet;
            if (V < 0.0f || U + V > 1.0f)
            {
                continue;
            }
            if (Math::Dot(E2, Q) * InvDet > 0.0f)
            {
                ++Crossings;
            }
        }
        return (Crossings & 1) != 0;
    }

    void GatherSourceSurface(const CMesh* Mesh, FSourceSurface& Out)
    {
        Out = FSourceSurface();
        const FMeshResource* Resource = Mesh != nullptr ? Mesh->TryGetNewestMeshResource() : nullptr;
        if (Resource == nullptr || Resource->MeshletData.IsEmpty() || Resource->bSkinnedMesh)
        {
            return;
        }

        const FMeshletData& MD = Resource->MeshletData;
        THashMap<FPositionKey, uint32> WeldedOf;
        auto Weld = [&](const FVector3& P)
        {
            uint32& Slot = WeldedOf.FindOrAdd(FPositionKey{ P }, ~0u);
            if (Slot == ~0u)
            {
                Slot = (uint32)Out.WeldedPositions.Num();
                Out.WeldedPositions.Add(P);
            }
            return Slot;
        };

        uint32 MaxMaterial = 0;
        Mesh->ForEachSurface([&](const FGeometrySurface& Surface, uint32)
        {
            const uint32 Material = (uint32)Math::Max<int32>(Surface.MaterialIndex, 0);
            MaxMaterial = Math::Max(MaxMaterial, Material);
            const uint32 Offset = Surface.LODMeshletOffset[0];
            const uint32 Count  = Surface.FinestMeshletCount(MD);
            for (uint32 m = 0; m < Count; ++m)
            {
                const FMeshlet& M = MD.Meshlets[Offset + m];
                for (uint32 t = 0; t < M.TriangleCount; ++t)
                {
                    const uint32 Packed = MD.MeshletTriangles[M.TriangleOffset + t];
                    const uint32 Local[3] = { Packed & 0xFFu, (Packed >> 8) & 0xFFu, (Packed >> 16) & 0xFFu };

                    FSourceTriangle Tri;
                    Tri.MaterialIndex = Material;
                    for (int32 k = 0; k < 3; ++k)
                    {
                        const uint32 Vertex = GetStaticVertexIndex(MD, M, Local[k]);
                        const FMeshVertexAttributes& Attributes = MD.VertexAttributes[Vertex];
                        FSourceVertex& V = Tri.Vertices[k];
                        V.Position = GetMeshletVertexPosition(MD, M, Local[k], false);
                        V.Normal   = Attributes.Normal;
                        V.Tangent  = Attributes.Tangent;
                        V.UV       = Attributes.UV;
                        V.UV1      = MD.VertexUV1s.IsEmpty() ? Attributes.UV : MD.VertexUV1s[Vertex];
                        V.Color    = MD.VertexColors.IsEmpty() ? 0xFFFFFFFFu : MD.VertexColors[Vertex];
                        Tri.Welded[k] = Weld(V.Position);
                    }
                    if (Tri.Welded[0] != Tri.Welded[1] && Tri.Welded[1] != Tri.Welded[2] && Tri.Welded[0] != Tri.Welded[2])
                    {
                        Out.Triangles.Add(Tri);
                    }
                }
            }
        });
        Out.NumMaterials = Math::Max(MaxMaterial + 1, (uint32)Mesh->GetNumMaterials());
    }

    void GatherMeshGeometry(const CMesh* Mesh, TVector<FVector3>& OutPositions, TVector<FUIntVector3>& OutTriangles, TVector<uint32>* OutColors)
    {
        const FMeshResource* Resource = Mesh != nullptr ? Mesh->TryGetNewestMeshResource() : nullptr;
        if (Resource == nullptr || Resource->MeshletData.IsEmpty() || Resource->bSkinnedMesh)
        {
            return;
        }
        const FMeshletData& MD = Resource->MeshletData;

        Mesh->ForEachSurface([&](const FGeometrySurface& Surface, uint32)
        {
            const uint32 Offset = Surface.LODMeshletOffset[0];
            const uint32 Count  = Surface.FinestMeshletCount(MD);
            for (uint32 i = 0; i < Count; ++i)
            {
                const FMeshlet& M       = MD.Meshlets[Offset + i];
                const uint32 BaseVertex = static_cast<uint32>(OutPositions.Num());

                for (uint32 v = 0; v < M.VertexCount; ++v)
                {
                    OutPositions.Add(GetMeshletVertexPosition(MD, M, v, false));
                    if (OutColors != nullptr)
                    {
                        OutColors->Add(MD.VertexColors.IsEmpty() ? 0xFFFFFFFFu : MD.VertexColors[GetStaticVertexIndex(MD, M, v)]);
                    }
                }

                for (uint32 t = 0; t < M.TriangleCount; ++t)
                {
                    const uint32 Packed = MD.MeshletTriangles[M.TriangleOffset + t];
                    OutTriangles.Emplace(
                        BaseVertex + ( Packed        & 0xFFu),
                        BaseVertex + ((Packed >>  8) & 0xFFu),
                        BaseVertex + ((Packed >> 16) & 0xFFu));
                }
            }
        });
    }

    FSurfaceColors::FSurfaceColors(const TVector<FVector3>& Positions, const TVector<FUIntVector3>& SourceTriangles, const TVector<uint32>& Colors, const FVector3& Size, float InTolerance)
        : Axis(Size.x >= Size.y && Size.x >= Size.z ? 0 : (Size.y >= Size.z ? 1 : 2))
        , Tolerance(InTolerance)
    {
        if (Colors.Num() != Positions.Num())
        {
            return;
        }
        Triangles.Reserve(SourceTriangles.Num());
        for (const FUIntVector3& Tri : SourceTriangles)
        {
            const FVector3& A = Positions[Tri.x];
            const FVector3& B = Positions[Tri.y];
            const FVector3& C = Positions[Tri.z];
            const FVector3 Cross = Math::Cross(B - A, C - A);
            const float Length = Math::Length(Cross);
            Triangles.Add({ (A + B + C) / 3.0f, Length < 1e-12f ? FVector3(0.0f) : Cross / Length, A, Colors[Tri.x], static_cast<uint32>(Triangles.Num()) });
        }
        Algo::Sort(Triangles, [this](const FTriangle& L, const FTriangle& R) { return L.Centroid[Axis] < R.Centroid[Axis]; });
    }

    uint32 FSurfaceColors::ColorFor(const FVector3& FaceCenter, const FVector3& Normal, bool& bOnSurface) const
    {
        const FTriangle* BestSurface = nullptr;
        const FTriangle* BestAny = nullptr;
        float BestSurfaceSq = FLT_MAX;
        float BestAnySq = FLT_MAX;

        // Ties go to the lower source index, as the unsorted scan did.
        auto Closer = [](float DistanceSq, const FTriangle& Tri, float BestSq, const FTriangle* Best)
        {
            return DistanceSq < BestSq || (DistanceSq == BestSq && Best != nullptr && Tri.Index < Best->Index);
        };

        const float Key = FaceCenter[Axis];
        const int32 Split = static_cast<int32>(Algo::LowerBound(Triangles, Key, [&](const FTriangle& Tri, float Value) { return Tri.Centroid[Axis] < Value; }) - Triangles.begin());
        int32 Above = Split;
        int32 Below = Split - 1;
        while (Above < Triangles.Num() || Below >= 0)
        {
            const float GapAbove = Above < Triangles.Num() ? Triangles[Above].Centroid[Axis] - Key : FLT_MAX;
            const float GapBelow = Below >= 0 ? Key - Triangles[Below].Centroid[Axis] : FLT_MAX;
            const bool bTakeAbove = GapAbove <= GapBelow;
            const float Gap = bTakeAbove ? GapAbove : GapBelow;
            if (Gap * Gap > BestSurfaceSq)
            {
                break;
            }

            const FTriangle& Tri = Triangles[bTakeAbove ? Above++ : Below--];
            const FVector3 Offset = Tri.Centroid - FaceCenter;
            const float DistanceSq = Math::Dot(Offset, Offset);
            if (Closer(DistanceSq, Tri, BestAnySq, BestAny))
            {
                BestAnySq = DistanceSq;
                BestAny = &Tri;
            }
            const bool bCoplanar = Math::Dot(Tri.Normal, Normal) > 0.9f
                && Math::Abs(Math::Dot(FaceCenter - Tri.Corner, Tri.Normal)) <= Tolerance;
            if (bCoplanar && Closer(DistanceSq, Tri, BestSurfaceSq, BestSurface))
            {
                BestSurfaceSq = DistanceSq;
                BestSurface = &Tri;
            }
        }

        bOnSurface = BestSurface != nullptr;
        if (bOnSurface)
        {
            return BestSurface->Color;
        }
        const FVector4 Cut = UnpackColor(BestAny->Color);
        return PackColor(FVector4(FVector3(Cut) * kCutShade, Cut.w));
    }

    bool BuildPieceFromPoly(const FConvexPoly& Poly, FFracturePiece& Out, const FSurfaceColors* Colors, uint32 InteriorSlot, float InteriorUVScale)
    {
        if (Poly.Faces.Num() < 4)
        {
            return false;
        }

        FVector3 Centroid(0.0f);
        uint32 Count = 0;
        for (const FFace& Face : Poly.Faces)
        {
            for (const FVector3& V : Face) { Centroid += V; ++Count; }
        }
        if (Count == 0)
        {
            return false;
        }
        Centroid /= static_cast<float>(Count);

        FPieceBuilder Builder;
        for (const FFace& SrcFace : Poly.Faces)
        {
            if (SrcFace.Num() < 3)
            {
                continue;
            }

            FVector3 Newell = NewellNormal(SrcFace);
            if (Math::Length(Newell) < 1e-10f)
            {
                continue;
            }
            Newell = Math::Normalize(Newell);

            FVector3 FaceCenter(0.0f);
            for (const FVector3& V : SrcFace) FaceCenter += V;
            FaceCenter /= static_cast<float>(SrcFace.Num());

            // Reverse the loop if its winding faces inward, so emitted triangles face outward.
            FFace Face = SrcFace;
            FVector3 Normal = Newell;
            if (Math::Dot(Newell, FaceCenter - Centroid) < 0.0f)
            {
                Algo::Reverse(Face);
                Normal = -Newell;
            }

            FVector3 U;
            FVector3 V;
            PlaneBasis(Normal, U, V);

            bool bOnSurface = Colors == nullptr;
            const uint32 Color = Colors != nullptr ? Colors->ColorFor(FaceCenter, Normal, bOnSurface) : PackColor(FVector4(1.0f));

            TVector<FSourceVertex> Loop;
            for (const FVector3& P : Face)
            {
                Loop.Add(MakeFlatVertex(P, Normal, U, V, bOnSurface ? 1.0f : InteriorUVScale, Color));
            }
            Builder.AddFan(bOnSurface ? 0u : InteriorSlot, Loop);
        }

        if (!Builder.Build(Out) || Out.Vertices.Num() < 4)
        {
            return false;
        }
        FinalizePiece(Out);
        return true;
    }

    bool TriangulateLoops(const TVector<TVector<FVector2>>& Loops, TVector<uint32>& OutIndices)
    {
        TVector<FVector2> Points;
        TVector<uint32> LoopStart;
        for (const TVector<FVector2>& Loop : Loops)
        {
            LoopStart.Add((uint32)Points.Num());
            for (const FVector2& P : Loop)
            {
                Points.Add(P);
            }
        }

        struct FOuter
        {
            int32           Loop;
            double          Area;
            TVector<int32>  Holes;
        };
        TVector<FOuter> Outers;
        TVector<int32> Holes;
        for (int32 i = 0; i < Loops.Num(); ++i)
        {
            const double Area = SignedArea(Loops[i]);
            if (Loops[i].Num() < 3 || Math::Abs(Area) < 1e-14)
            {
                continue;
            }
            if (Area > 0.0)
            {
                Outers.Add({ i, Area, {} });
            }
            else
            {
                Holes.Add(i);
            }
        }

        // A hole belongs to the smallest outer that holds it, and one that sits in no outer is a broken cut.
        for (int32 Hole : Holes)
        {
            int32 Owner = -1;
            for (int32 o = 0; o < Outers.Num(); ++o)
            {
                if (PointInLoop(Loops[Hole][0], Loops[Outers[o].Loop]) && (Owner < 0 || Outers[o].Area < Outers[Owner].Area))
                {
                    Owner = o;
                }
            }
            if (Owner < 0)
            {
                return false;
            }
            Outers[Owner].Holes.Add(Hole);
        }

        for (FOuter& Outer : Outers)
        {
            TVector<uint32> Ring;
            for (int32 k = 0; k < Loops[Outer.Loop].Num(); ++k)
            {
                Ring.Add(LoopStart[Outer.Loop] + k);
            }

            // Rightmost holes bridge first, each to the nearest ring point the bridge reaches without crossing an edge.
            Algo::Sort(Outer.Holes, [&](int32 A, int32 B)
            {
                auto MaxX = [&](int32 L) { float X = -FLT_MAX; for (const FVector2& P : Loops[L]) X = Math::Max(X, P.x); return X; };
                return MaxX(A) > MaxX(B);
            });
            for (int32 HoleIndex = 0; HoleIndex < Outer.Holes.Num(); ++HoleIndex)
            {
                const int32 Hole = Outer.Holes[HoleIndex];
                const TVector<FVector2>& HoleLoop = Loops[Hole];
                int32 Start = 0;
                for (int32 k = 1; k < HoleLoop.Num(); ++k)
                {
                    if (HoleLoop[k].x > HoleLoop[Start].x)
                    {
                        Start = k;
                    }
                }
                const FVector2 M = HoleLoop[Start];

                auto BridgeClear = [&](const FVector2& P)
                {
                    for (int32 k = 0; k < Ring.Num(); ++k)
                    {
                        if (SegmentsCross(M, P, Points[Ring[k]], Points[Ring[(k + 1) % Ring.Num()]]))
                        {
                            return false;
                        }
                    }
                    for (int32 Later = HoleIndex; Later < Outer.Holes.Num(); ++Later)
                    {
                        const TVector<FVector2>& Other = Loops[Outer.Holes[Later]];
                        for (int32 k = 0; k < Other.Num(); ++k)
                        {
                            if (SegmentsCross(M, P, Other[k], Other[(k + 1) % Other.Num()]))
                            {
                                return false;
                            }
                        }
                    }
                    return true;
                };

                TVector<int32> Order;
                for (int32 k = 0; k < Ring.Num(); ++k)
                {
                    Order.Add(k);
                }
                Algo::Sort(Order, [&](int32 A, int32 B) { return Math::Distance(Points[Ring[A]], M) < Math::Distance(Points[Ring[B]], M); });
                int32 Bridge = -1;
                for (int32 Candidate : Order)
                {
                    if (BridgeClear(Points[Ring[Candidate]]))
                    {
                        Bridge = Candidate;
                        break;
                    }
                }
                if (Bridge < 0)
                {
                    Bridge = Order[0];
                }

                TVector<uint32> Merged;
                Merged.Reserve(Ring.Num() + HoleLoop.Num() + 2);
                for (int32 k = 0; k <= Bridge; ++k)
                {
                    Merged.Add(Ring[k]);
                }
                for (int32 k = 0; k <= HoleLoop.Num(); ++k)
                {
                    Merged.Add(LoopStart[Hole] + (uint32)((Start + k) % HoleLoop.Num()));
                }
                for (int32 k = Bridge; k < Ring.Num(); ++k)
                {
                    Merged.Add(Ring[k]);
                }
                Ring = Move(Merged);
            }

            if (!EarClip(Points, Move(Ring), OutIndices))
            {
                return false;
            }
        }
        return true;
    }

    void FinalizePiece(FFracturePiece& Piece)
    {
        double Volume = 0.0;
        FVector3 Moment(0.0f);
        FVector3 Min(FLT_MAX);
        FVector3 Max(-FLT_MAX);
        for (const FSourceVertex& V : Piece.Vertices)
        {
            Min = Math::Min(Min, V.Position);
            Max = Math::Max(Max, V.Position);
        }

        // Tetrahedra fanned from a point inside the bounds keep the sums small, which holds the float error down.
        const FVector3 Origin = (Min + Max) * 0.5f;
        for (int32 i = 0; i + 2 < Piece.Indices.Num(); i += 3)
        {
            const FVector3 A = Piece.Vertices[Piece.Indices[i]].Position - Origin;
            const FVector3 B = Piece.Vertices[Piece.Indices[i + 1]].Position - Origin;
            const FVector3 C = Piece.Vertices[Piece.Indices[i + 2]].Position - Origin;
            const float Tetra = Math::Dot(A, Math::Cross(B, C)) / 6.0f;
            Volume += Tetra;
            Moment += (A + B + C) * (Tetra * 0.25f);
        }

        Piece.Bounds = SAABB(Min, Max);
        Piece.Volume = (float)Math::Abs(Volume);
        Piece.Center = Math::Abs(Volume) > 1e-12 ? Origin + Moment / (float)Volume : Origin;

        TVector<FVector3> Positions;
        Positions.Reserve(Piece.Vertices.Num());
        for (const FSourceVertex& V : Piece.Vertices)
        {
            Positions.Add(V.Position);
        }
        Piece.HullPoints.Reset();
        Physics::CollisionGen::BuildHullPoints(Positions, Piece.HullPoints);
    }

    void ScatterSeeds(const FFractureSettings& Settings, const SAABB& Bounds, const TFunctionRef<bool(const FVector3&)>& Inside, TVector<FVector3>& OutSeeds)
    {
        const FVector3 Mn = Bounds.Min;
        const FVector3 Size = Math::Max(Bounds.Max - Bounds.Min, FVector3(1e-4f));
        const int32 N = Math::Clamp(Settings.NumPieces, 2, 512);
        const FVector3 Impact = Mn + Size * Math::Clamp(Settings.ImpactPoint, FVector3(0.0f), FVector3(1.0f));
        const float Pull = 1.0f + 3.0f * Math::Clamp(Settings.Clustering, 0.0f, 1.0f);
        FRng Rng(Settings.Seed);

        auto UniformPoint = [&]() { return Mn + Size * FVector3(Rng.Unit(), Rng.Unit(), Rng.Unit()); };
        auto ClusteredPoint = [&]() { return Impact + (UniformPoint() - Impact) * std::pow(Rng.Unit(), Pull - 1.0f); };

        const float Reach = Math::Length(Size) * 0.5f;
        const int32 Shells = Math::Max(2, (int32)std::lround(std::sqrt((float)N) * 0.75f));
        auto RadialPoint = [&](int32 Index)
        {
            // Shell k of Shells sits at a radius that packs inner shells tighter as Clustering grows, with directions on a jittered spiral.
            const int32 Shell = Math::Min(Shells - 1, (int32)(std::sqrt((float)Index / (float)N) * (float)Shells));
            const float Radius = Reach * std::pow(((float)Shell + 0.35f + 0.3f * Rng.Unit()) / (float)Shells, Pull * 0.5f);
            const float Golden = 2.39996323f;
            const float Z = 1.0f - 2.0f * ((float)Index + 0.5f) / (float)N;
            const float Ring = std::sqrt(Math::Max(0.0f, 1.0f - Z * Z));
            const float Angle = Golden * (float)Index + Rng.Unit() * 0.6f;
            return Impact + FVector3(Ring * std::cos(Angle), Z, Ring * std::sin(Angle)) * Radius;
        };

        OutSeeds.Reset();
        OutSeeds.Reserve(N);
        for (int32 i = 0; i < N; ++i)
        {
            auto Draw = [&]()
            {
                switch (Settings.Pattern)
                {
                    case EFracturePattern::Clustered: return ClusteredPoint();
                    case EFracturePattern::Radial:    return RadialPoint(i);
                    default:                          return UniformPoint();
                }
            };
            FVector3 S = Draw();
            for (int32 Attempt = 0; Attempt < 64 && !Inside(S); ++Attempt)
            {
                S = Settings.Pattern == EFracturePattern::Radial ? Math::Mix(Impact, RadialPoint(i), Rng.Unit()) : Draw();
            }
            OutSeeds.Add(S);
        }
    }

    bool GenerateSurfaceFracture(const FSourceSurface& Surface, const FSurfaceColors* Colors, const TVector<FVector3>& Seeds, const SAABB& Bounds, const FFractureSettings& Settings, TVector<FFracturePiece>& OutPieces, FString& OutReason)
    {
        LUMINA_PROFILE_SCOPE();
        OutPieces.Reset();

        const int32 N = Seeds.Num();
        const FVector3 Size = Math::Max(Bounds.Max - Bounds.Min, FVector3(1e-4f));
        const float Diag = Math::Length(Size);
        const float Eps = Diag * 1e-5f + 1e-6f;
        const FVector3 Margin(Diag * 0.01f + 1e-3f);
        const FConvexPoly Box = MakeBox(Bounds.Min - Margin, Bounds.Max + Margin);

        TVector<FConvexPoly> Cells((size_t)N);
        Jobs::ParallelFor((uint32)N, [&](uint32 CellIndex)
        {
            const int32 i = (int32)CellIndex;
            FConvexPoly Poly = Box;
            for (int32 j = 0; j < N && !Poly.Faces.IsEmpty(); ++j)
            {
                const FVector3 Delta = Seeds[j] - Seeds[i];
                const float Length = Math::Length(Delta);
                if (j == i || Length < Eps)
                {
                    continue;
                }
                const FVector3 Normal = Delta / Length;
                ClipPolyByPlane(Poly, Normal, Math::Dot(Normal, 0.5f * (Seeds[i] + Seeds[j])), Eps, j);
            }
            Cells[i] = Move(Poly);
        });

        // Each pair's plane is canonical from the lower seed toward the higher, so both cells and the cross-section cut identically.
        TVector<FPlanePair> Pairs;
        THashMap<uint64, int32> PairOf;
        for (int32 i = 0; i < N; ++i)
        {
            for (int32 Plane : Cells[i].FacePlanes)
            {
                if (Plane < 0)
                {
                    continue;
                }
                const int32 Lo = Math::Min(i, Plane);
                const int32 Hi = Math::Max(i, Plane);
                const uint64 Key = (uint64(Lo) << 32) | (uint32)Hi;
                if (PairOf.Contains(Key))
                {
                    continue;
                }
                const FVector3 Normal = Math::Normalize(Seeds[Hi] - Seeds[Lo]);
                PairOf.Add(Key, Pairs.Num());
                Pairs.Add({ Lo, Hi, Normal, Math::Dot(Normal, 0.5f * (Seeds[Lo] + Seeds[Hi])) });
            }
        }

        TVector<FCrossSection> Sections((size_t)Pairs.Num());
        TVector<uint8> SectionOk((size_t)Pairs.Num(), 0);
        Jobs::ParallelFor((uint32)Pairs.Num(), [&](uint32 PairIndex)
        {
            SectionOk[PairIndex] = SliceCrossSection(Surface, Pairs[PairIndex], Sections[PairIndex]) ? 1 : 0;
        });
        if (Algo::AnyOf(SectionOk, [](uint8 Ok) { return Ok == 0; }))
        {
            OutReason = "A cut through the source did not close, so the mesh has holes or overlapping surfaces.";
            return false;
        }

        TVector<SAABB> TriangleBounds;
        TriangleBounds.Reserve(Surface.Triangles.Num());
        for (const FSourceTriangle& Tri : Surface.Triangles)
        {
            SAABB Box3(Tri.Vertices[0].Position, Tri.Vertices[0].Position);
            for (int32 k = 1; k < 3; ++k)
            {
                Box3.Min = Math::Min(Box3.Min, Tri.Vertices[k].Position);
                Box3.Max = Math::Max(Box3.Max, Tri.Vertices[k].Position);
            }
            TriangleBounds.Add(Box3);
        }

        const uint32 InteriorSlot = Surface.NumMaterials;
        const float UVScale = Math::Max(Settings.InteriorUVScale, 0.01f);

        TVector<FFracturePiece> Pieces((size_t)N);
        TVector<uint8> PieceBuilt((size_t)N, 0);
        Jobs::ParallelFor((uint32)N, [&](uint32 CellIndex)
        {
            const int32 i = (int32)CellIndex;
            const FConvexPoly& Cell = Cells[i];

            TVector<FCellPlane> Planes;
            FVector3 Min(FLT_MAX);
            FVector3 Max(-FLT_MAX);
            for (int32 f = 0; f < Cell.Faces.Num(); ++f)
            {
                for (const FVector3& P : Cell.Faces[f])
                {
                    Min = Math::Min(Min, P);
                    Max = Math::Max(Max, P);
                }
                const int32 Neighbor = Cell.FacePlanes[f];
                if (Neighbor < 0)
                {
                    continue;
                }
                const uint64 Key = (uint64(Math::Min(i, Neighbor)) << 32) | (uint32)Math::Max(i, Neighbor);
                const int32 Pair = PairOf.FindChecked(Key);
                Planes.Add({ Pairs[Pair].Normal, Pairs[Pair].Distance, Pair, i < Neighbor });
            }
            if (Cell.Faces.Num() < 4)
            {
                return;
            }
            const SAABB CellBounds(Min - FVector3(Eps), Max + FVector3(Eps));

            FPieceBuilder Builder;
            TVector<FSourceVertex> Poly;
            TVector<FSourceVertex> Scratch;
            auto VertexPosition = [](const FSourceVertex& V) -> const FVector3& { return V.Position; };
            for (int32 t = 0; t < Surface.Triangles.Num(); ++t)
            {
                if (!Overlaps(TriangleBounds[t], CellBounds))
                {
                    continue;
                }
                const FSourceTriangle& Tri = Surface.Triangles[t];
                Poly.Reset();
                Poly.Add(Tri.Vertices[0]);
                Poly.Add(Tri.Vertices[1]);
                Poly.Add(Tri.Vertices[2]);
                for (const FCellPlane& Plane : Planes)
                {
                    ClipPolygon(Poly, Scratch, Plane, VertexPosition, LerpVertex);
                    if (Poly.Num() < 3)
                    {
                        break;
                    }
                }
                Builder.AddFan(Tri.MaterialIndex, Poly);
            }

            TVector<FVector3> CapPoly;
            TVector<FVector3> CapScratch;
            auto PointPosition = [](const FVector3& P) -> const FVector3& { return P; };
            auto LerpPoint = [](const FVector3& A, float DA, const FVector3& B, float DB)
            {
                const bool bSwap = LexicographicLess(B, A);
                const FVector3& From = bSwap ? B : A;
                const FVector3& To = bSwap ? A : B;
                const float DFrom = bSwap ? DB : DA;
                const float DTo = bSwap ? DA : DB;
                return From + (To - From) * (DFrom / (DFrom - DTo));
            };
            for (const FCellPlane& Face : Planes)
            {
                const FCrossSection& Section = Sections[Face.Pair];
                if (Section.Indices.IsEmpty() || !Overlaps(Section.Bounds, CellBounds))
                {
                    continue;
                }
                const FVector3 Outward = Face.bKeepNegative ? Face.Normal : -Face.Normal;
                FVector3 U;
                FVector3 V;
                PlaneBasis(Outward, U, V);

                for (int32 k = 0; k + 2 < Section.Indices.Num(); k += 3)
                {
                    CapPoly.Reset();
                    CapPoly.Add(Section.Points[Section.Indices[k]]);
                    if (Face.bKeepNegative)
                    {
                        CapPoly.Add(Section.Points[Section.Indices[k + 1]]);
                        CapPoly.Add(Section.Points[Section.Indices[k + 2]]);
                    }
                    else
                    {
                        CapPoly.Add(Section.Points[Section.Indices[k + 2]]);
                        CapPoly.Add(Section.Points[Section.Indices[k + 1]]);
                    }
                    for (const FCellPlane& Plane : Planes)
                    {
                        if (Plane.Pair != Face.Pair)
                        {
                            ClipPolygon(CapPoly, CapScratch, Plane, PointPosition, LerpPoint);
                            if (CapPoly.Num() < 3)
                            {
                                break;
                            }
                        }
                    }
                    if (CapPoly.Num() < 3)
                    {
                        continue;
                    }

                    FVector3 Center(0.0f);
                    for (const FVector3& P : CapPoly) Center += P;
                    Center /= (float)CapPoly.Num();
                    bool bOnSurface = false;
                    const uint32 Color = Colors != nullptr && !Colors->IsEmpty() ? Colors->ColorFor(Center, Outward, bOnSurface) : PackColor(FVector4(FVector3(kCutShade), 1.0f));

                    Poly.Reset();
                    for (const FVector3& P : CapPoly)
                    {
                        Poly.Add(MakeFlatVertex(P, Outward, U, V, UVScale, Color));
                    }
                    Builder.AddFan(InteriorSlot, Poly);
                }
            }

            if (Builder.Build(Pieces[i]))
            {
                FinalizePiece(Pieces[i]);
                PieceBuilt[i] = Pieces[i].Volume > 0.0f ? 1 : 0;
            }
        });

        OutPieces.Reserve(N);
        for (int32 i = 0; i < N; ++i)
        {
            if (PieceBuilt[i] != 0)
            {
                OutPieces.Add(Move(Pieces[i]));
            }
        }
        if (OutPieces.IsEmpty())
        {
            OutReason = "No cell overlapped the source surface.";
            return false;
        }
        return true;
    }
}
