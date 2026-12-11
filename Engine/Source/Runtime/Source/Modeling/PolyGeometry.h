#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"

namespace Lumina::PolyGeometry
{
    // Twice the polygon's area along its normal, so it is a weighting as well as a direction.
    RUNTIME_API FVector3 NewellNormal(TSpan<const FVector3> Loop);

    // Orthonormal U and V spanning the plane whose normal is N.
    RUNTIME_API void PlaneBasis(const FVector3& N, FVector3& OutU, FVector3& OutV);

    // Positive for a counterclockwise loop.
    RUNTIME_API double SignedArea(TSpan<const FVector2> Loop);

    RUNTIME_API bool PointInLoop(const FVector2& P, TSpan<const FVector2> Loop);

    // True only for a proper crossing, so segments that share an endpoint do not count.
    RUNTIME_API bool SegmentsCross(const FVector2& A, const FVector2& B, const FVector2& C, const FVector2& D);

    // Triangulates closed 2D loops, counterclockwise outers and clockwise holes, into indices over the concatenated loop points.
    RUNTIME_API bool TriangulateLoops(const TVector<TVector<FVector2>>& Loops, TVector<uint32>& OutIndices);

    // Triangles of one planar 3D polygon as indices into the loop, wound like the loop, convex loops fanned without clipping.
    RUNTIME_API void TriangulatePolygon(TSpan<const FVector3> Loop, TVector<uint32>& OutIndices);
}
