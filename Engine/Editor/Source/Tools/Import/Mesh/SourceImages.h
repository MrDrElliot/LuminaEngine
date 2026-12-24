#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"

namespace Lumina
{
    class CObject;
    class CTexture;
}

namespace Lumina::Import::Mesh
{
    struct FMeshImportData;

    // The texture asset behind every parsed image, by image index.
    struct FImportedImages
    {
        TVector<CTexture*>                 Textures;
        TVector<TStrongObjectPtr<CObject>> Created;
        // Already there, and recooked in place because the source bytes changed.
        TVector<TStrongObjectPtr<CObject>> Recooked;
    };

    FImportedImages ImportSourceImages(FMeshImportData& Data, const FFixedString& TexturesDir);
}
