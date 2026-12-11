#include "RuntimePCH.h"
#include "PolyGeometry.h"

#include <cfloat>

#include "Containers/Algorithm.h"

namespace Lumina::PolyGeometry
{
    namespace
    {
        double Cross2(const FVector2& O, const FVector2& A, const FVector2& B)
        {
            return ((double)A.x - O.x) * ((double)B.y - O.y) - ((double)A.y - O.y) * ((double)B.x - O.x);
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

    FVector3 NewellNormal(TSpan<const FVector3> Face)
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

    double SignedArea(TSpan<const FVector2> Loop)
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

    bool PointInLoop(const FVector2& P, TSpan<const FVector2> Loop)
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

    bool SegmentsCross(const FVector2& A, const FVector2& B, const FVector2& C, const FVector2& D)
    {
        const double D1 = Cross2(C, D, A);
        const double D2 = Cross2(C, D, B);
        const double D3 = Cross2(A, B, C);
        const double D4 = Cross2(A, B, D);
        return ((D1 > 0.0 && D2 < 0.0) || (D1 < 0.0 && D2 > 0.0)) && ((D3 > 0.0 && D4 < 0.0) || (D3 < 0.0 && D4 > 0.0));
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

    void TriangulatePolygon(TSpan<const FVector3> Loop, TVector<uint32>& OutIndices)
    {
        const int32 Count = Loop.Num();
        if (Count < 3)
        {
            return;
        }

        const auto Fan = [&]()
        {
            for (int32 k = 1; k + 1 < Count; ++k)
            {
                OutIndices.Add(0u);
                OutIndices.Add((uint32)k);
                OutIndices.Add((uint32)(k + 1));
            }
        };

        const FVector3 Newell = NewellNormal(Loop);
        const float Length = Math::Length(Newell);
        if (Count == 3 || Length < 1e-12f)
        {
            Fan();
            return;
        }

        const FVector3 N = Newell / Length;
        bool bConvex = true;
        for (int32 k = 0; k < Count && bConvex; ++k)
        {
            const FVector3 In  = Loop[k] - Loop[(k + Count - 1) % Count];
            const FVector3 Out = Loop[(k + 1) % Count] - Loop[k];
            bConvex = Math::Dot(Math::Cross(In, Out), N) >= -1e-9f;
        }

        if (bConvex)
        {
            Fan();
            return;
        }

        FVector3 U;
        FVector3 V;
        PlaneBasis(N, U, V);

        TVector<TVector<FVector2>> Loops;
        TVector<FVector2>& Flat = Loops.AddDefaultedGetRef();
        Flat.Reserve(Count);
        for (const FVector3& P : Loop)
        {
            Flat.Add(FVector2(Math::Dot(P, U), Math::Dot(P, V)));
        }

        const int32 Before = OutIndices.Num();
        if (!TriangulateLoops(Loops, OutIndices) || OutIndices.Num() == Before)
        {
            OutIndices.SetNum(Before);
            Fan();
        }
    }
}
