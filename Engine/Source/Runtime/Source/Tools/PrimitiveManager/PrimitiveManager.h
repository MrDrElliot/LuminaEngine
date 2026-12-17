#pragma once

#include "Assets/AssetTypes/Mesh/MeshLibrary.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Core/Object/ObjectHandleTyped.h"

namespace Lumina
{
    // The engine's built-in one-meter meshes, owned by FEngine and read through Meshes::GetPrimitiveMesh.
    class RUNTIME_API FPrimitiveManager
    {
    public:

        void Initialize();

        NODISCARD CStaticMesh* Get(EPrimitiveShape Shape) const;

    private:

        TStrongObjectPtr<CStaticMesh> CubeMesh;
        TStrongObjectPtr<CStaticMesh> SphereMesh;
        TStrongObjectPtr<CStaticMesh> PlaneMesh;
        TStrongObjectPtr<CStaticMesh> CylinderMesh;
        TStrongObjectPtr<CStaticMesh> ConeMesh;
        TStrongObjectPtr<CStaticMesh> CapsuleMesh;
    };
}
