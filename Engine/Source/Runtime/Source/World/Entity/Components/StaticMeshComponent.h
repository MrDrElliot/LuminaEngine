#pragma once


#include "MeshComponent.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "StaticMeshComponent.generated.h"

namespace Lumina
{
    REFLECT(Component, Category = "Rendering")
    struct RUNTIME_API CACHE_ALIGN SStaticMeshComponent : SMeshComponent
    {
        GENERATED_BODY()
        
        FUNCTION()
        CMaterialInterface* GetMaterialForSlot(uint32 Slot) const;

        FUNCTION()
        uint32 GetNumMaterialSlots() const;


        FUNCTION()
        SAABB GetAABB() const;
        
        FUNCTION()
        void SetStaticMesh(CStaticMesh* InMesh) { StaticMesh = InMesh; InvalidateRenderResolve(); }
        
        FUNCTION()
        CStaticMesh* GetStaticMesh() const { return StaticMesh.Get(); }
        
        /** The static mesh asset to render for this component. */
        PROPERTY(Editable, Required, Sync, Category = "Rendering")
        TStrongObjectPtr<CStaticMesh> StaticMesh;
    };
}
