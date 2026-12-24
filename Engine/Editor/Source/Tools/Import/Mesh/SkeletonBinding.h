#pragma once

namespace Lumina
{
    class CSkeleton;
}

namespace Lumina::Import::Mesh
{
    struct FMeshImportData;

    // Rewrites the parsed skinning to number bones the way Target does, matched by name. False leaves the file's own order.
    bool BindSkinning(FMeshImportData& Data, const CSkeleton& Target);
}
