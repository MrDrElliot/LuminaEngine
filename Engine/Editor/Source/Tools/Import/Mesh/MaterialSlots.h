#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"

namespace Lumina
{
    class CMaterialInterface;
    struct FMeshResource;
}

// How a mesh's material slots relate to the materials its source file lists.
namespace Lumina::Import::Mesh
{
    using FSlotMaterials = TVector<TStrongObjectPtr<CMaterialInterface>>;

    int32 CountMaterialSlots(const FMeshResource& Resource);

    // Renumbers the surfaces to use only the slots they need, and returns the source material behind each slot.
    TVector<int16> DensifyMaterialSlots(FMeshResource& Resource);

    // What each slot gets from the source, where Materials holds one entry per source material.
    FSlotMaterials SourceSlotMaterials(const TVector<int16>& SlotToSource, const TVector<CMaterialInterface*>& Materials);

    // Carries the materials assigned on the old mesh over to the new one.
    FSlotMaterials RemapMaterialSlots(const FMeshResource& OldResource, const FSlotMaterials& OldMaterials, const FMeshResource& NewResource);

    // A slot still holding what an import generated follows the source, and one assigned by hand keeps its material.
    void AdoptGeneratedMaterials(FSlotMaterials& Materials, const FSlotMaterials& Generated, const FFixedString& MaterialsDir);
}
