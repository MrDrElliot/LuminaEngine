#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"

namespace Lumina
{
    class CMaterialInstance;
    class CMaterialInterface;
    class CMesh;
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

    // What the meshes being replaced draw each material of their source file with, so a reimport can update that instead of adding to it.
    struct FCurrentMaterials
    {
        struct FEntry
        {
            CMaterialInstance* Instance = nullptr;
            // False when no slot would take what the source has, because each holds a material assigned by hand.
            bool               bNeeded  = false;
        };

        // One per source material, and empty on a first import.
        TVector<FEntry> Entries;
        // The file the meshes came from, and whether it still reads as it did then.
        FString         SourcePath;
        bool            bSourceUnchanged = true;

        // Slots holds the mesh's materials in the order of its new surfaces.
        void AddMesh(const CMesh& Mesh, const FSlotMaterials& Slots, const TVector<int16>& SlotToSource, const FFixedString& MaterialsDir, uint64 SourceHash);
        void AddNewMesh(const TVector<int16>& SlotToSource) { AddSlots({}, SlotToSource, {}); }

        NODISCARD bool IsNeeded(int32 Source) const { return Entries.IsEmpty() || Entries[Source].bNeeded; }
        NODISCARD CMaterialInstance* GetInstance(int32 Source) const { return Entries.IsEmpty() ? nullptr : Entries[Source].Instance; }

    private:

        void AddSlots(const FSlotMaterials& Slots, const TVector<int16>& SlotToSource, const FFixedString& MaterialsDir);
    };

    // A slot still holding what an import generated follows the source, and one assigned by hand keeps its material.
    void AdoptGeneratedMaterials(FSlotMaterials& Materials, const FSlotMaterials& Generated, const FFixedString& MaterialsDir);
}
