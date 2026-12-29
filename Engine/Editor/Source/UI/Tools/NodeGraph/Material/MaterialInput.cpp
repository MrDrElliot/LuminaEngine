#include "MaterialInput.h"
#include "MaterialCompiler.h"
#include "Nodes/MaterialGraphNode.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "UI/Tools/NodeGraph/GraphEditor.h"

namespace Lumina
{
    const void* FMaterialInput::StaticPinKind()
    {
        static constexpr uint8 Tag = 0;
        return &Tag;
    }

    FString FMaterialInput::GetPinTypeName() const
    {
        return FMaterialCompiler::GetHLSLTypeName(InputType);
    }

    bool FMaterialInput::HasInlineEditor() const
    {
        return ShouldDrawEditor() && InputType == EMaterialInputType::Float;
    }

    EGraphPinShape FMaterialInput::GetPinShape() const
    {
        return ShapeFor(InputType, EComponentMask::None);
    }

    EGraphPinShape FMaterialInput::ShapeFor(EMaterialInputType Type, EComponentMask Mask)
    {
        if (Type == EMaterialInputType::TextureHandle || Type == EMaterialInputType::Surface)
        {
            return EGraphPinShape::Hexagon;
        }

        // A texture sample's pins are typed Texture yet carry the float4 their mask names.
        const int32 Masked = Mask != EComponentMask::None ? FMaterialCompiler::GetComponentCount(Mask) : 0;
        if (Masked == 0 && Type == EMaterialInputType::Texture)
        {
            return EGraphPinShape::Hexagon;
        }

        switch (Masked > 0 ? Masked : FMaterialCompiler::GetComponentCount(Type))
        {
            case 2:  return EGraphPinShape::Diamond;
            case 3:  return EGraphPinShape::Triangle;
            case 4:  return EGraphPinShape::Square;
            default: return EGraphPinShape::Circle;
        }
    }

    void FMaterialInput::DrawPin()
    {
        CMaterialGraphNode* MaterialNode = static_cast<CMaterialGraphNode*>(OwningNode);
        float* NodeValue = MaterialNode->GetPinDefaultValue(Index);
        if (NodeValue == nullptr)
        {
            return;
        }

        // The value is written in place, so the edit must be reported or nothing marks a recompile.
        ImGui::SetNextItemWidth(FGraphNodeStyle::EditorWidth(1));
        if (ImGuiX::DragFloat("##Value", NodeValue, 0.01f, 0.0f, 0.0f, "%.3g"))
        {
            MaterialNode->NotifyValueEdited();
        }
    }
}
