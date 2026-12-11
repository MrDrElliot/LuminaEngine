#pragma once

#include "Containers/String.h"
#include "Core/Object/ObjectHandleTyped.h"

namespace Lumina
{
    class CStaticMesh;
    struct SModelComponent;
    struct SPolyMesh;

    // Editor-only, because both directions create or read assets on disk.
    namespace ModelAssetBridge
    {
        // A new static mesh asset at PackagePath, saved, with the model's materials and its triangles as collision.
        EDITOR_API TStrongObjectPtr<CStaticMesh> SaveAsStaticMesh(const SModelComponent& Model, FStringView PackagePath, FString& OutError);

        // The mesh's surface as editable polygons, welded, with flat triangle pairs merged back into quads.
        EDITOR_API bool ReadStaticMesh(const CStaticMesh* Mesh, SPolyMesh& Out);
    }
}
