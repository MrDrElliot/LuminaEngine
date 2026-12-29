#include "MaterialParameterRows.h"

#include "CoreTypeCustomization.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Core/Math/Math.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "imgui.h"

namespace Lumina
{
    namespace
    {
        const char* TypeLabel(EMaterialParameterType Type)
        {
            switch (Type)
            {
            case EMaterialParameterType::Scalar:  return "Scalar parameter";
            case EMaterialParameterType::Vector:  return "Vector parameter";
            case EMaterialParameterType::Texture: return "Texture parameter";
            }
            return "Parameter";
        }
    }

    bool FMaterialParameterRows::Draw(const char* TableId, CMaterialInterface* Base, FFindOverride Find, FWriteOverride Write, bool bReadOnly)
    {
        CMaterial* Root = Base != nullptr ? Base->GetMaterial() : nullptr;
        if (Root == nullptr)
        {
            ImGui::TextDisabled("No material");
            return false;
        }
        if (Root->Parameters.IsEmpty())
        {
            ImGui::TextDisabled("%s exposes no parameters", *Base->GetName());
            return false;
        }

        constexpr ImGuiTableFlags TableFlags = ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit;
        if (!ImGui::BeginTable(TableId, 3, TableFlags))
        {
            return false;
        }
        // As wide as the longest name and no wider, so the values get the rest of a narrow details panel.
        float NameWidth = 0.0f;
        for (const SMaterialParameter& Param : Root->Parameters)
        {
            NameWidth = Math::Max(NameWidth, ImGui::CalcTextSize(*Param.ParameterName).x);
        }
        NameWidth = Math::Min(NameWidth + ImGui::GetStyle().ItemSpacing.x, ImGui::GetContentRegionAvail().x * 0.4f);

        ImGui::TableSetupColumn("##Override", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
        ImGui::TableSetupColumn("##Name", ImGuiTableColumnFlags_WidthFixed, NameWidth);
        ImGui::TableSetupColumn("##Value", ImGuiTableColumnFlags_WidthStretch);

        const FMaterialUniforms& Defaults = *Base->GetMaterialUniforms();
        bool bActive = false;

        // The list belongs to the root, so nothing a row writes can reallocate it under the loop.
        for (const SMaterialParameter& Param : Root->Parameters)
        {
            ImGui::PushID(*Param.ParameterName);
            ImGui::TableNextRow();

            const FFound Found = Find(Param.ParameterName);
            const bool bEnabled = Found.Override != nullptr && Found.Override->bEnabled;

            // An override not yet made starts from what the row already shows, so ticking it changes nothing on screen.
            SMaterialParameterOverride Edited;
            if (Found.Override != nullptr)
            {
                Edited = *Found.Override;
            }
            else
            {
                Edited.ParameterName = Param.ParameterName;
                Edited.bEnabled      = false;
                Edited.SeedFrom(Param, Defaults, Base->GetTextureParameterTexture(Param.ParameterName, Param.Index));
            }

            ImGui::BeginDisabled(bReadOnly);

            ImGui::TableNextColumn();
            bool bToggle = bEnabled;
            if (ImGui::Checkbox("##Override", &bToggle))
            {
                Edited.bEnabled = bToggle;
                Write(Param, Edited);
            }

            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            if (bEnabled)
            {
                ImGui::TextUnformatted(*Param.ParameterName);
            }
            else
            {
                ImGui::TextDisabled("%s", *Param.ParameterName);
            }
            if (ImGui::IsItemHovered())
            {
                FString Hover = TypeLabel(Param.Type);
                if (Found.Note != nullptr && bEnabled)
                {
                    Hover += ". ";
                    Hover += Found.Note;
                }
                else if (!bEnabled && InheritedTooltip)
                {
                    Hover += ". ";
                    Hover += InheritedTooltip(Param);
                }
                ImGui::SetTooltip("%s", *Hover);
            }

            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::BeginDisabled(!bEnabled);
            switch (Param.Type)
            {
            case EMaterialParameterType::Scalar:
                if (ImGuiX::DragScalarTrimmed("##Scalar", ImGuiDataType_Float, &Edited.Scalar, 0.01f, nullptr, nullptr, "%.3f"))
                {
                    Write(Param, Edited);
                }
                bActive |= ImGui::IsItemActive();
                break;

            case EMaterialParameterType::Vector:
                if (DrawColor(Edited.Vector, bActive))
                {
                    Write(Param, Edited);
                }
                break;

            case EMaterialParameterType::Texture:
                if (DrawTexture(Edited, bEnabled && !bReadOnly))
                {
                    Write(Param, Edited);
                }
                break;
            }
            ImGui::EndDisabled();

            ImGui::EndDisabled();
            ImGui::PopID();
        }

        ImGui::EndTable();
        return bActive;
    }

    bool FMaterialParameterRows::DrawColor(FVector4& Color, bool& bActive)
    {
        // One swatch across the cell, with the channel values in its tooltip and picker rather than squeezed beside the name.
        const ImVec4 Swatch(Color.x, Color.y, Color.z, Color.w);
        if (ImGui::ColorButton("##Swatch", Swatch, ImGuiColorEditFlags_AlphaPreviewHalf | ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR,
                               ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight())))
        {
            ImGui::OpenPopup("##Picker");
        }

        bool bChanged = false;
        if (ImGui::BeginPopup("##Picker"))
        {
            constexpr ImGuiColorEditFlags PickerFlags = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_AlphaBar
                                                      | ImGuiColorEditFlags_AlphaPreviewHalf | ImGuiColorEditFlags_DisplayRGB;
            bChanged = ImGui::ColorPicker4("##Color", Math::ValuePtr(Color), PickerFlags);
            bActive |= ImGui::IsItemActive();
            ImGui::EndPopup();
        }
        return bChanged;
    }

    bool FMaterialParameterRows::DrawTexture(SMaterialParameterOverride& Edited, bool bEnabled)
    {
        // Delegates to the engine's object picker rather than a second one that could drift from it.
        if (TexturePicker == nullptr)
        {
            FProperty* TextureProp = SMaterialParameterOverride::StaticStruct()->GetProperty(FName("Texture"));
            if (TextureProp == nullptr)
            {
                return false;
            }
            TexturePicker = FCObjectPropertyCustomization::MakeInstance();
            TextureHandle = MakeShared<FPropertyHandle>(&TextureScratch, TextureProp);
        }

        // Seeded before the draw, since UpdateAndDraw syncs the picker from the handle first.
        TextureScratch.Texture = Edited.Texture;

        const EPropertyChangeOp Op = TexturePicker->UpdateAndDraw(TextureHandle, FPropertyDrawArgs{ !bEnabled });
        if (Op == EPropertyChangeOp::None || !bEnabled)
        {
            return false;
        }

        TexturePicker->UpdatePropertyValue(TextureHandle);
        if (TextureScratch.Texture.Get() == Edited.Texture.Get())
        {
            return false;
        }
        Edited.Texture = TextureScratch.Texture;
        return true;
    }
}
