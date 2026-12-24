#pragma once

#include "Containers/FunctionRef.h"
#include "Formats/FbxFile.h"
#include "Renderer/MeshData.h"

namespace Lumina::Import
{
    // Fills Resource with one surface per material. NodeToBone holds the bone each node of the file became, and only a skinned one reads it.
    void BuildFbxMesh(const FFbxFile& File, const FFbxFile::FMesh& Mesh, TSpan<const int32> NodeToBone, FStringView Name,
                      TFunctionRef<int16(int32 Material)> MaterialSlot, FMeshResource& Resource);
}
