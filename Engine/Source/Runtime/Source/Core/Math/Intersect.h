#pragma once

#include "Math.h"

namespace Lumina::Math
{
    // Where a ray meets either face of a triangle. U and V weigh B and C, so the point is A * (1 - U - V) + B * U + C * V.
    struct FTriangleHit
    {
        float Distance = 0.0f;
        float U        = 0.0f;
        float V        = 0.0f;
    };

    NODISCARD inline bool RayTriangle(const FVector3& Origin, const FVector3& Direction, const FVector3& A, const FVector3& B, const FVector3& C, FTriangleHit& OutHit)
    {
        const FVector3 E1  = B - A;
        const FVector3 E2  = C - A;
        const FVector3 P   = Cross(Direction, E2);
        const float    Det = Dot(E1, P);
        if (Abs(Det) < 1.0e-12f)
        {
            return false;
        }
        const float    InvDet = 1.0f / Det;
        const FVector3 S      = Origin - A;
        OutHit.U = Dot(S, P) * InvDet;
        if (OutHit.U < 0.0f || OutHit.U > 1.0f)
        {
            return false;
        }
        const FVector3 Q = Cross(S, E1);
        OutHit.V = Dot(Direction, Q) * InvDet;
        if (OutHit.V < 0.0f || OutHit.U + OutHit.V > 1.0f)
        {
            return false;
        }
        OutHit.Distance = Dot(E2, Q) * InvDet;
        return OutHit.Distance > 0.0f;
    }

    // The nearest point of a triangle, with OutU and OutV its weights of B and C.
    NODISCARD inline FVector3 ClosestPointOnTriangle(const FVector3& Point, const FVector3& A, const FVector3& B, const FVector3& C, float& OutU, float& OutV)
    {
        const FVector3 AB = B - A;
        const FVector3 AC = C - A;
        const FVector3 AP = Point - A;
        const float    D1 = Dot(AB, AP);
        const float    D2 = Dot(AC, AP);
        const float    AA = Dot(AB, AB);
        const float    BB = Dot(AC, AC);
        const float    AB_AC = Dot(AB, AC);
        const float    Det = AA * BB - AB_AC * AB_AC;

        OutU = 0.0f;
        OutV = 0.0f;
        if (Det > 1.0e-12f * AA * BB)
        {
            const float U = (BB * D1 - AB_AC * D2) / Det;
            const float V = (AA * D2 - AB_AC * D1) / Det;
            if (U >= 0.0f && V >= 0.0f && U + V <= 1.0f)
            {
                OutU = U;
                OutV = V;
                return A + AB * U + AC * V;
            }
        }

        // Outside the face, so the nearest point is on one of the three edges.
        const FVector3 BC = C - B;
        const float    S  = AA > 0.0f ? Clamp(D1 / AA, 0.0f, 1.0f) : 0.0f;
        const float    T  = BB > 0.0f ? Clamp(D2 / BB, 0.0f, 1.0f) : 0.0f;
        const float    Length2 = Dot(BC, BC);
        const float    W  = Length2 > 0.0f ? Clamp(Dot(BC, Point - B) / Length2, 0.0f, 1.0f) : 0.0f;
        const FVector3 OnAB = A + AB * S;
        const FVector3 OnAC = A + AC * T;
        const FVector3 OnBC = B + BC * W;
        const float    ToAB = Dot(Point - OnAB, Point - OnAB);
        const float    ToAC = Dot(Point - OnAC, Point - OnAC);
        const float    ToBC = Dot(Point - OnBC, Point - OnBC);
        if (ToAB <= ToAC && ToAB <= ToBC)
        {
            OutU = S;
            return OnAB;
        }
        if (ToAC <= ToBC)
        {
            OutV = T;
            return OnAC;
        }
        OutU = 1.0f - W;
        OutV = W;
        return OnBC;
    }
}
