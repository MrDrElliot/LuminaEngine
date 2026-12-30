#pragma once

#include "Core/Object/ObjectMacros.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "BillboardComponent.generated.h"

namespace Lumina
{
    class CTexture;
    
    REFLECT(Component, Replicated, Category = "Rendering")
    struct RUNTIME_API SBillboardComponent
    {
        GENERATED_BODY()
        
        /** Texture displayed on the billboard quad. */
        PROPERTY(Editable, Required)
        TStrongObjectPtr<CTexture> Texture;

        /** Uniform scale of the billboard quad in world space. */
        PROPERTY(Editable)
        float Scale = 1.0f;

        /** RGBA tint multiplied with the billboard texture color. */
        PROPERTY(Editable, Color)
        FVector4 Tint = FVector4(1.0f);
    };
}
