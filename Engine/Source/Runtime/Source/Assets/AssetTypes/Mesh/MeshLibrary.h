#pragma once

#include "Core/Object/ObjectMacros.h"
#include "MeshLibrary.generated.h"

namespace Lumina
{
    class CStaticMesh;
    class CMaterialInterface;

    REFLECT()
    enum class EPrimitiveShape : uint8
    {
        Cube,
        Sphere,
        Plane,
        Cylinder,
        Cone,
        Capsule,
    };

    namespace Meshes
    {
        // The engine's built-in primitives span one meter, so a box of size S is this mesh at scale S.
        FUNCTION()
        RUNTIME_API CStaticMesh* GetPrimitiveMesh(EPrimitiveShape Shape);
    }
}
