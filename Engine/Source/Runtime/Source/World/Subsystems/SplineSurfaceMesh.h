#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "World/Entity/Components/SplineComponent.h"
#include "World/Subsystems/TerrainSculptSystem.h"

namespace Lumina
{
    struct FSplineSurfaceShape
    {
        float Width         = 4.0f;
        float Offset        = 0.0f;
        int32 Columns       = 4;
        float TextureLength = 8.0f;
        // Level across at the spline's height, where otherwise each vertex stands on the ground under it.
        bool  bLevel        = false;
        bool  bNeverClimbs  = false;
    };

    struct FSplineSurfaceMesh
    {
        TVector<FVector3> Positions;
        TVector<FVector3> Normals;
        TVector<FVector2> UVs;
        TVector<uint32>   Indices;
    };

    namespace SplineSurface
    {
        // A ribbon in the entity's local space along world space samples, standing on the first ground that holds each vertex.
        RUNTIME_API void Build(const FSplineSurfaceShape& Shape, TSpan<const FSplineSample> Samples, const FMatrix4& LocalToWorld, TSpan<const FTerrainHeightView> Grounds, FSplineSurfaceMesh& Out);
    }
}
