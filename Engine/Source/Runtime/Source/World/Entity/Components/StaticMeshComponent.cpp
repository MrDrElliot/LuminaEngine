#include "RuntimePCH.h"
#include "StaticMeshComponent.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"



namespace Lumina
{
    uint32 SStaticMeshComponent::GetNumMaterialSlots() const
    {
        return Math::Max((uint32)MaterialOverrides.Num(), StaticMesh.IsValid() ? StaticMesh->GetNumMaterials() : 0u);
    }

    CMaterialInterface* SStaticMeshComponent::GetMaterialForSlot(uint32 Slot) const
    {
        if (Slot < static_cast<uint32>(MaterialOverrides.Num()))
        {
            if (CMaterialInterface* Interface = MaterialOverrides[Slot].Get())
            {
                return Interface;
            }
        }
        
        if (StaticMesh.IsValid())
        {
            return StaticMesh->GetMaterialAtSlot(Slot);
        }

        return nullptr;
    }

    SAABB SStaticMeshComponent::GetAABB() const
    {
        return StaticMesh ? StaticMesh->GetAABB() : SAABB();
    }

}
