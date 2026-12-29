#pragma once

namespace Lumina
{
    enum class EImportTextureFilter : uint8;
}

// What an import decides about the materials of its source file before any asset is made from them.
namespace Lumina::Import::Mesh
{
    struct FMeshImportData;
    struct FMeshImportMaterial;

    // Makes each blended material solid or cut out where its texture's alpha says so, and leaves alone what is truly see-through.
    void SettleTransparency(FMeshImportData& Data, float CutoutThreshold);

    void SetTextureFilter(FMeshImportMaterial& Material, EImportTextureFilter Filter);
}
