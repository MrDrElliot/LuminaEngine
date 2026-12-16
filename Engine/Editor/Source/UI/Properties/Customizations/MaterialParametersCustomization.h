#pragma once

#include "MaterialParameterRows.h"

namespace Lumina
{
    // A component's material parameters as the materials it draws with declare them, one table per material slot.
    class EDITOR_API FMaterialParametersCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FMaterialParametersCustomization> MakeInstance();

        bool FillsRow() const override { return true; }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

        // The material on each slot of the component holding Property, read through its GetNumMaterialSlots and GetMaterialForSlot functions.
        static TVector<CMaterialInterface*> GatherSlotMaterials(const FPropertyHandle& Property);

    private:

        // Entries no slot's material declares, kept rather than dropped so a recompile that brings the name back restores them.
        bool DrawUnused(TSpan<CMaterialInterface* const> Slots);

        SMaterialParameters   Value;
        FMaterialParameterRows Rows;
        FPropertyEditSession  Session;
    };
}
