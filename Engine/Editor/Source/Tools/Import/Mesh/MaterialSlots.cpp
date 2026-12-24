#include "EditorPCH.h"
#include "MaterialSlots.h"

#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Package/Package.h"
#include "Renderer/MeshData.h"

namespace Lumina::Import::Mesh
{
    int32 CountMaterialSlots(const FMeshResource& Resource)
    {
        int32 SlotCount = 0;
        for (const FGeometrySurface& Surface : Resource.GeometrySurfaces)
        {
            SlotCount = Math::Max(SlotCount, (int32)Surface.MaterialIndex + 1);
        }
        return SlotCount > 0 ? SlotCount : Resource.GeometrySurfaces.Num();
    }

    // A parser indexes by position in the whole file, which leaves dangling slots behind.
    TVector<int16> DensifyMaterialSlots(FMeshResource& Resource)
    {
        TVector<int16> SlotToSource;
        THashMap<int16, int16> SourceToSlot;

        for (FGeometrySurface& Surface : Resource.GeometrySurfaces)
        {
            if (Surface.MaterialIndex < 0)
            {
                continue;
            }

            const int16 Source = Surface.MaterialIndex;
            if (const int16* Slot = SourceToSlot.Find(Source))
            {
                Surface.MaterialIndex = *Slot;
                continue;
            }

            const int16 NewSlot = (int16)SlotToSource.Num();
            SourceToSlot.TryAdd(Source, NewSlot);
            SlotToSource.Add(Source);
            Surface.MaterialIndex = NewSlot;
        }

        // A source with no materials still gets one slot per surface, pointed at, so assigning a material later takes effect.
        if (SlotToSource.IsEmpty())
        {
            for (FGeometrySurface& Surface : Resource.GeometrySurfaces)
            {
                Surface.MaterialIndex = (int16)SlotToSource.Num();
                SlotToSource.Add(-1);
            }
        }

        return SlotToSource;
    }

    FSlotMaterials SourceSlotMaterials(const TVector<int16>& SlotToSource, const TVector<CMaterialInterface*>& Materials)
    {
        FSlotMaterials Slots(SlotToSource.Num());
        for (int32 Slot = 0; Slot < Slots.Num(); ++Slot)
        {
            if (Materials.IsValidIndex(SlotToSource[Slot]))
            {
                Slots[Slot] = Materials[SlotToSource[Slot]];
            }
        }
        return Slots;
    }

    // Keyed off surface names so reordered materials keep their overrides, with index as the fallback.
    FSlotMaterials RemapMaterialSlots(const FMeshResource& OldResource, const FSlotMaterials& OldMaterials, const FMeshResource& NewResource)
    {
        const int32 SlotCount = CountMaterialSlots(NewResource);
        FSlotMaterials Materials(SlotCount);
        TVector<bool>  bResolved(SlotCount, false);

        for (const FGeometrySurface& NewSurface : NewResource.GeometrySurfaces)
        {
            const int32 Slot = NewSurface.MaterialIndex;
            if (Slot < 0 || bResolved[Slot])
            {
                continue;
            }

            const auto OldSurface = Algo::FindIf(OldResource.GeometrySurfaces, [&](const FGeometrySurface& Old) { return Old.ID == NewSurface.ID; });
            if (OldSurface != OldResource.GeometrySurfaces.end() && OldMaterials.IsValidIndex(OldSurface->MaterialIndex))
            {
                Materials[Slot] = OldMaterials[OldSurface->MaterialIndex];
                bResolved[Slot] = true;
            }
        }

        for (int32 Slot = 0; Slot < Math::Min(SlotCount, OldMaterials.Num()); ++Slot)
        {
            if (!bResolved[Slot])
            {
                Materials[Slot] = OldMaterials[Slot];
            }
        }
        return Materials;
    }

    void AdoptGeneratedMaterials(FSlotMaterials& Materials, const FSlotMaterials& Generated, const FFixedString& MaterialsDir)
    {
        for (int32 Slot = 0; Slot < Materials.Num() && Slot < Generated.Num(); ++Slot)
        {
            if (!Generated[Slot].IsValid())
            {
                continue;
            }
            const CPackage* Package = Materials[Slot].IsValid() ? Materials[Slot]->GetPackage() : nullptr;
            if (!Materials[Slot].IsValid() || (Package != nullptr && Package->GetPackagePath().StartsWith(MaterialsDir.View())))
            {
                Materials[Slot] = Generated[Slot];
            }
        }
    }
}
