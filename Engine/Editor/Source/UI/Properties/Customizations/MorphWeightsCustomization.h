#pragma once

#include "Assets/AssetTypes/Mesh/MorphPose.h"
#include "CoreTypeCustomization.h"

namespace Lumina
{
    // Blend shape weights as one slider per shape of the owner's mesh, with those left alone following the animation.
    class EDITOR_API FMorphWeightsCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FMorphWeightsCustomization> MakeInstance();

        bool FillsRow() const override { return true; }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

        // The shapes the struct holding Property can weigh, read through its GetMorphTargetNames function and empty without one.
        static TVector<FName> GatherTargetNames(const FPropertyHandle& Property);

    private:

        SMorphWeights        Value;
        ImGuiTextFilter      Search;
        FPropertyEditSession Session;
    };
}
