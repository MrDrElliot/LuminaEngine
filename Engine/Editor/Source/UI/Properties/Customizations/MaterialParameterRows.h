#pragma once

#include "Assets/AssetTypes/Material/MaterialParameterOverride.h"
#include "Containers/Function.h"
#include "Containers/FunctionRef.h"
#include "Containers/String.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"

namespace Lumina
{
    class CMaterialInterface;

    // A table row per parameter a material declares, each with an override toggle and the editor its declared type calls for.
    class FMaterialParameterRows
    {
    public:

        struct FFound
        {
            const SMaterialParameterOverride* Override = nullptr;

            // Hover text on the row, for an override that comes from somewhere other than the row itself.
            const char* Note = nullptr;
        };

        using FFindOverride  = TFunctionRef<FFound(const FName&)>;
        using FWriteOverride = TFunctionRef<void(const SMaterialParameter&, const SMaterialParameterOverride&)>;

        // Defaults come from Base, Find gives the override in effect for a name, and Write receives one a row changed. True while a row is still being dragged.
        bool Draw(const char* TableId, CMaterialInterface* Base, FFindOverride Find, FWriteOverride Write, bool bReadOnly = false);

        // Hover text for a parameter that is not overridden, naming where its value comes from.
        TFunction<FString(const SMaterialParameter&)> InheritedTooltip;

    private:

        bool DrawTexture(SMaterialParameterOverride& Edited, bool bEnabled);
        static bool DrawColor(FVector4& Color, bool& bActive);

        // Shared across texture rows through a handle over the scratch value, which each row seeds before it draws.
        TSharedPtr<IPropertyTypeCustomization> TexturePicker;
        TSharedPtr<FPropertyHandle>            TextureHandle;
        SMaterialParameterOverride             TextureScratch;
    };
}
