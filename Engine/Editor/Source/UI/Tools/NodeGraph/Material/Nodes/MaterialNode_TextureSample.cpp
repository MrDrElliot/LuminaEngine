#include "MaterialNode_TextureSample.h"
#include "Renderer/RHICore.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Assets/AssetTypes/Textures/TextureArray.h"
#include "Core/Object/Cast.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompiler.h"
#include "Containers/StringFormat.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "UI/Tools/NodeGraph/EdNodeGraph.h"

namespace Lumina
{
    static const char* SampleColorSpaceLabel(EMaterialSampleColorSpace ColorSpace)
    {
        switch (ColorSpace)
        {
            case EMaterialSampleColorSpace::SRGB:      return "sRGB";
            case EMaterialSampleColorSpace::Linear:    return "Linear";
            case EMaterialSampleColorSpace::NormalMap: return "Normal map";
            default:                                   return "From texture";
        }
    }

    static const char* TextureColorSpaceLabel(ETextureColorSpace ColorSpace)
    {
        switch (ColorSpace)
        {
            case ETextureColorSpace::SRGB:        return "sRGB";
            case ETextureColorSpace::NormalMap:   return "Normal map";
            case ETextureColorSpace::PackedData:  return "Packed";
            case ETextureColorSpace::Environment: return "HDR";
            default:                              return "Linear";
        }
    }

    // GlobalRHI.slang is the third copy of this ordering and has no compile-time link to these.
    static_assert((uint32)EMaterialSampler::LinearWrap   == (uint32)RHI::EStockSampler::LinearWrap);
    static_assert((uint32)EMaterialSampler::LinearClamp  == (uint32)RHI::EStockSampler::LinearClamp);
    static_assert((uint32)EMaterialSampler::LinearMirror == (uint32)RHI::EStockSampler::LinearMirror);
    static_assert((uint32)EMaterialSampler::PointWrap    == (uint32)RHI::EStockSampler::PointWrap);
    static_assert((uint32)EMaterialSampler::PointClamp   == (uint32)RHI::EStockSampler::PointClamp);
    static_assert((uint32)EMaterialSampler::AnisoWrap    == (uint32)RHI::EStockSampler::AnisoWrap);
    static_assert((uint32)EMaterialSampler::AnisoClamp   == (uint32)RHI::EStockSampler::AnisoClamp);
    static_assert((uint32)EMaterialSampler::PointMirror  == (uint32)RHI::EStockSampler::PointMirror);
    static_assert((uint32)EMaterialSampler::AnisoMirror  == (uint32)RHI::EStockSampler::AnisoMirror);

    EMaterialSampler ResolveMaterialSampler(EMaterialSampler Sampler, const CTexture* Texture)
    {
        if (Sampler != EMaterialSampler::FromTexture)
        {
            return Sampler;
        }

        // With no texture to read, LinearWrap is what every node used before FromTexture existed.
        if (Texture == nullptr)
        {
            return EMaterialSampler::LinearWrap;
        }

        return (EMaterialSampler)(uint32)Texture->GetStockSampler();
    }

    FStringView MaterialSamplerToSlang(EMaterialSampler Sampler)
    {
        switch (Sampler)
        {
        case EMaterialSampler::LinearClamp:  return "SAMPLER_LINEAR_CLAMP";
        case EMaterialSampler::LinearMirror: return "SAMPLER_LINEAR_MIRROR";
        case EMaterialSampler::PointWrap:    return "SAMPLER_POINT_WRAP";
        case EMaterialSampler::PointClamp:   return "SAMPLER_POINT_CLAMP";
        case EMaterialSampler::AnisoWrap:    return "SAMPLER_ANISO_WRAP";
        case EMaterialSampler::AnisoClamp:   return "SAMPLER_ANISO_CLAMP";
        case EMaterialSampler::PointMirror:  return "SAMPLER_POINT_MIRROR";
        case EMaterialSampler::AnisoMirror:  return "SAMPLER_ANISO_MIRROR";
        case EMaterialSampler::LinearWrap:
        default:                             return "SAMPLER_LINEAR_WRAP";
        }
    }

    CMaterialInput* BuildTextureSamplePins(CMaterialExpression* Node)
    {
        CMaterialOutput* ValuePin = Cast<CMaterialOutput>(Node->CreatePin(CMaterialOutput::StaticClass(), "RGBA", ENodePinDirection::Output));
        ValuePin->SetShouldDrawEditor(true);
        ValuePin->SetHideDuringConnection(false);
        ValuePin->SetPinName("RGBA");
        ValuePin->SetComponentMask(EComponentMask::RGBA);
        ValuePin->SetInputType(EMaterialInputType::Texture);

        CMaterialInput* UV = Cast<CMaterialInput>(Node->CreatePin(CMaterialInput::StaticClass(), "UV", ENodePinDirection::Input));
        UV->SetHideDuringConnection(false);
        UV->SetPinName("UV");
        
        CMaterialOutput* R = Cast<CMaterialOutput>(Node->CreatePin(CMaterialOutput::StaticClass(), "R", ENodePinDirection::Output));
        R->SetPinColor(IM_COL32(255, 10, 10, 255));
        R->SetHideDuringConnection(false);
        R->SetPinName("R");
        R->SetComponentMask(EComponentMask::R);
        
        CMaterialOutput* G = Cast<CMaterialOutput>(Node->CreatePin(CMaterialOutput::StaticClass(), "G", ENodePinDirection::Output));
        G->SetPinColor(IM_COL32(10, 255, 10, 255));
        G->SetHideDuringConnection(false);
        G->SetPinName("G");
        G->SetComponentMask(EComponentMask::G);
        
        CMaterialOutput* B = Cast<CMaterialOutput>(Node->CreatePin(CMaterialOutput::StaticClass(), "B", ENodePinDirection::Output));
        B->SetPinColor(IM_COL32(10, 10, 255, 255));
        B->SetHideDuringConnection(false);
        B->SetPinName("B");
        B->SetComponentMask(EComponentMask::B);
        
        CMaterialOutput* A = Cast<CMaterialOutput>(Node->CreatePin(CMaterialOutput::StaticClass(), "A", ENodePinDirection::Output));
        A->SetHideDuringConnection(false);
        A->SetPinName("A");
        A->SetComponentMask(EComponentMask::A);

        return UV;
    }

    void CMaterialExpression_TextureSample::BuildNode()
    {
        UV = BuildTextureSamplePins(this);
    }

    void CMaterialExpression_TextureSample::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        // Sampling an array through the 2D path is a descriptor mismatch that resolves to the null slot.
        if (Texture.IsValid() && Texture->IsA<CTextureArray>())
        {
            // Downstream nodes bind by name, so leaving it undeclared turns one error into a cascade.
            Compiler.AddRaw("float4 " + FullName + " = float4(0.0, 0.0, 0.0, 1.0);\n");

            EdNodeGraph::FError NodeError;
            NodeError.Node        = this;
            NodeError.Name        = "Texture Sample";
            NodeError.Description = "TextureSample cannot sample a Texture Array. Use a TextureSampleArray node "
                                "instead, which takes a Slice input to pick the layer.";
            Compiler.AddError(NodeError);
            return;
        }

        const EMaterialSampler Resolved = ResolveMaterialSampler(Sampler, Texture.Get());

        if (bDynamic && !ParameterName.IsNone())
        {
            Compiler.TextureSampleParameter(FullName, ParameterName, Texture.Get(), UV, this, MaterialSamplerToSlang(Resolved), ColorSpace);
        }
        else
        {
            Compiler.TextureSample(FullName, Texture.Get(), UV, this, MaterialSamplerToSlang(Resolved), ColorSpace);
        }
    }

    void CMaterialExpression_TextureSample::SetNodeValue(void* Value)
    {
        Texture = (CTexture*)Value;
    }

    void CMaterialExpression_TextureSample::DrawNodeBody()
    {
        // An empty body reads as nothing-valid-assigned rather than as a purple square.
        if (Texture.IsValid() && Texture->GetResourceID() >= 0 && !Texture->IsA<CTextureArray>())
        {
            ImGuiX::TextureImage(Texture.Get(), ImVec2(126.0f, 126.f));
        }

        DrawColorSpacePill();
    }

    void CMaterialExpression_TextureSample::DrawColorSpacePill()
    {
        const bool bOverridden = ColorSpace != EMaterialSampleColorSpace::FromTexture;
        const char* Name = bOverridden ? SampleColorSpaceLabel(ColorSpace)
            : Texture.IsValid() ? TextureColorSpaceLabel(Texture->ColorSpace) : "Auto";
        const FString Label = Format(LE_ICON_CIRCLE_HALF_FULL " {} " LE_ICON_CHEVRON_DOWN, Name);

        ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Small);
        const ImVec2 Padding(7.0f, 2.0f);
        const ImVec2 TextSize = ImGui::CalcTextSize(*Label);
        const ImVec2 Size(TextSize.x + Padding.x * 2.0f, TextSize.y + Padding.y * 2.0f);

        const bool bClicked = ImGui::InvisibleButton("##ColorSpace", Size);
        const bool bHovered = ImGui::IsItemHovered();
        const ImVec2 Min = ImGui::GetItemRectMin();
        const ImVec2 Max = ImGui::GetItemRectMax();

        // An override is tinted so a material that reads a texture against its import stands out on the canvas.
        const ImVec4 Tint = bOverridden ? EditorColors::Accent() : EditorColors::TextDim();
        const float  Fill = bHovered ? 0.28f : 0.14f;
        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        DrawList->AddRectFilled(Min, Max, EditorColors::U32(EditorColors::WithAlpha(Tint, Fill)), Size.y * 0.5f);
        DrawList->AddRect(Min, Max, EditorColors::U32(EditorColors::WithAlpha(Tint, bOverridden ? 0.55f : 0.25f)), Size.y * 0.5f);
        DrawList->AddText(ImVec2(Min.x + Padding.x, Min.y + Padding.y),
            EditorColors::U32(bOverridden ? EditorColors::Lighten(Tint, 0.15f) : EditorColors::TextDim()), *Label);
        ImGuiX::Font::PopFont();

        if (bClicked)
        {
            RequestBodyPopup();
        }
        if (bHovered && GetOwningGraph() != nullptr)
        {
            GetOwningGraph()->GetEditor().SetTooltip(bOverridden
                ? Format("Reads the texture as {}, overriding its import as {}.", Name,
                    Texture.IsValid() ? TextureColorSpaceLabel(Texture->ColorSpace) : "unknown")
                : FString("Reads the texture as it was imported. Click to override."));
        }
    }

    void CMaterialExpression_TextureSample::DrawBodyPopup()
    {
        ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Small);
        ImGui::TextDisabled("Read texture as");
        ImGuiX::Font::PopFont();
        ImGui::Separator();

        constexpr EMaterialSampleColorSpace Choices[] = { EMaterialSampleColorSpace::FromTexture, EMaterialSampleColorSpace::SRGB,
            EMaterialSampleColorSpace::Linear, EMaterialSampleColorSpace::NormalMap };
        for (EMaterialSampleColorSpace Choice : Choices)
        {
            const char* Imported = Choice == EMaterialSampleColorSpace::FromTexture && Texture.IsValid() ? TextureColorSpaceLabel(Texture->ColorSpace) : nullptr;
            if (ImGui::MenuItem(SampleColorSpaceLabel(Choice), Imported, Choice == ColorSpace) && Choice != ColorSpace)
            {
                ColorSpace = Choice;
                NotifyValueEdited();
            }
        }
    }

    void CMaterialExpression_TextureSample::DrawContextMenu()
    {
        const char* MenuItem = bDynamic ? "Make Static Texture" : "Make Texture Parameter";
        if (ImGui::MenuItem(MenuItem))
        {
            bDynamic = !bDynamic;
            if (bDynamic && ParameterName.IsNone())
            {
                ParameterName = "TextureParam";
            }
        }
    }
}
