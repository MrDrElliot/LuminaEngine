#pragma once

#include "Core/Math/Math.h"
#include "PolyMesh.h"

namespace Lumina
{
    enum class EPolyBooleanOp : uint8
    {
        Union,
        Subtract,
        Intersect,
    };

    enum class EPolyBooleanResult : uint8
    {
        Success,
        OpenInput,
        EmptyResult,
    };

    struct FPolyBooleanOptions
    {
        // Material slot every face taken from the other mesh gets, or keep its own when negative.
        int32 OtherMaterial = -1;
        float WeldDistance  = 1e-4f;
    };

    namespace PolyBoolean
    {
        // Combines two closed meshes, Other placed into Mesh's space by OtherToMesh, writing the result to Out.
        RUNTIME_API EPolyBooleanResult Apply(const SPolyMesh& Mesh, const SPolyMesh& Other, const FMatrix4& OtherToMesh, EPolyBooleanOp Op, SPolyMesh& Out, const FPolyBooleanOptions& Options = {});
    }
}
