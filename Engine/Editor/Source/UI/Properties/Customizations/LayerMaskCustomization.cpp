#include "CoreTypeCustomization.h"
#include "imgui.h"
#include "Containers/FunctionRef.h"
#include "Containers/StringFormat.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Physics/PhysicsTypes.h"
#include "Renderer/RenderLayers.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    namespace
    {
        // A layer's label, false when nobody named it so the combo lists it only while it is set.
        using FLayerLabelFn = TFunctionRef<bool(uint32 Layer, FFixedString& OutLabel)>;

        FFixedString MaskPreview(uint32 Bits, uint32 AllBits, uint32 LayerCount, FLayerLabelFn Label)
        {
            if (Bits == AllBits)
            {
                return FFixedString("Everything");
            }
            if (Bits == 0u)
            {
                return FFixedString("Nothing");
            }

            // Leaves room for the ellipsis, since the fixed string cannot grow past its capacity.
            constexpr SIZE_T MaxPreview = 200;
            FFixedString Preview;
            for (uint32 Layer = 0; Layer < LayerCount; ++Layer)
            {
                if ((Bits & (1u << Layer)) == 0u)
                {
                    continue;
                }
                FFixedString Name;
                Label(Layer, Name);
                if (static_cast<size_t>(Preview.Len() + Name.Len() + 2) > MaxPreview)
                {
                    Preview += ", ...";
                    break;
                }
                if (!Preview.IsEmpty())
                {
                    Preview += ", ";
                }
                Preview += *Name;
            }
            return Preview;
        }

        bool DrawLayerMaskCombo(uint32& Bits, uint32 LayerCount, FLayerLabelFn Label)
        {
            const uint32 AllBits = LayerCount >= 32 ? 0xFFFFFFFFu : (1u << LayerCount) - 1u;

            // What clicking each row leaves behind, the first two setting them all and clearing them all.
            TVector<uint32> Results = { AllBits, 0u };
            TVector<FFixedString> Labels = { FFixedString("Everything"), FFixedString("Nothing") };
            if (ImGuiX::IsSearchableComboOpen("##layers"))
            {
                for (uint32 Layer = 0; Layer < LayerCount; ++Layer)
                {
                    FFixedString Name;
                    if (Label(Layer, Name) || (Bits & (1u << Layer)) != 0u)
                    {
                        Results.Add(Bits ^ (1u << Layer));
                        Labels.Add(Name);
                    }
                }
            }

            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x);
            const int32 Picked = ImGuiX::SearchableCheckCombo("##layers", *MaskPreview(Bits, AllBits, LayerCount, Label), Results.Num(),
                [&](int32 Row) { return Labels[Row]; },
                [&](int32 Row) { return Row < 2 ? Results[Row] == Bits : Results[Row] < Bits; });
            ImGui::PopItemWidth();

            if (Picked == Constants::kIndexNone || Results[Picked] == Bits)
            {
                return false;
            }
            Bits = Results[Picked];
            return true;
        }

        bool RenderLayerLabel(uint32 Layer, FFixedString& OutLabel)
        {
            const FName Name = SRenderLayerMask::GetLayerName((int32)Layer);
            if (Name == NAME_None)
            {
                AppendFormat(OutLabel, "Layer {}", Layer);
                return false;
            }
            OutLabel = *Name;
            return true;
        }

        bool CollisionLayerLabel(uint32 Layer, FFixedString& OutLabel)
        {
            const FName Name = SCollisionProfile::GetLayerName((int32)Layer);
            if (Name == NAME_None)
            {
                AppendFormat(OutLabel, "Channel {}", Layer - CollisionLayers::kFirstChannel);
                return false;
            }
            OutLabel = *Name;
            return true;
        }
    }

    EPropertyChangeOp FRenderLayerMaskPropertyCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        return EditSession.Advance(DrawLayerMaskCombo(CachedBits, RenderLayers::kCount, RenderLayerLabel), false);
    }

    void FRenderLayerMaskPropertyCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        Property->SetValue(SRenderLayerMask(CachedBits));
    }

    void FRenderLayerMaskPropertyCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        SRenderLayerMask Value;
        Property->GetValue(&Value);
        CachedBits = Value.Bits;
    }

    EPropertyChangeOp FCollisionLayersPropertyCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        return EditSession.Advance(DrawLayerMaskCombo(CachedBits, CollisionLayers::kCount, CollisionLayerLabel), false);
    }

    void FCollisionLayersPropertyCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        static_cast<FEnumProperty*>(Property->Property)->GetInnerProperty()->SetIntPropertyValue(Property->GetValuePtr(), (int64)CachedBits);
    }

    void FCollisionLayersPropertyCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        CachedBits = (uint32)static_cast<FEnumProperty*>(Property->Property)->GetInnerProperty()->GetSignedIntPropertyValue(Property->GetValuePtr());
    }
}
