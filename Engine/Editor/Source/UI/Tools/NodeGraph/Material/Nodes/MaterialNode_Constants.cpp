#include "MaterialNode_Constants.h"

#include "Core/Object/Cast.h"
#include "Core/Math/Math.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "UI/Tools/NodeGraph/Material/MaterialOutput.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompiler.h"
#include "MaterialNodePinHelpers.h"

namespace Lumina
{
    void CMaterialExpression_Constant::DrawContextMenu()
    {
        const char* MenuItem = bDynamic ? "Make Constant" : "Make Parameter";
        if (ImGui::MenuItem(MenuItem))
        {
            bDynamic = !bDynamic;
            if (bDynamic)
            {
                ParameterName = FString(GetNodeDisplayName()) + "_Param";
            }
        }
    }

    void CMaterialExpression_Constant::BuildNode()
    {
        switch (ValueType)
        {
        case EMaterialInputType::Float:
            MakeOut(this, "X", EMaterialInputType::Float);
            break;
        case EMaterialInputType::Float2:
            MakeOut(this, "XY", EMaterialInputType::Float2, EComponentMask::RG);
            MakeChannelOut(this, "X", EComponentMask::R);
            MakeChannelOut(this, "Y", EComponentMask::G);
            break;
        case EMaterialInputType::Float3:
            MakeOut(this, "RGB", EMaterialInputType::Float3, EComponentMask::RGB);
            MakeChannelOut(this, "R", EComponentMask::R);
            MakeChannelOut(this, "G", EComponentMask::G);
            MakeChannelOut(this, "B", EComponentMask::B);
            break;
        case EMaterialInputType::Float4:
            MakeOut(this, "RGBA", EMaterialInputType::Float4, EComponentMask::RGBA);
            MakeChannelOut(this, "R", EComponentMask::R);
            MakeChannelOut(this, "G", EComponentMask::G);
            MakeChannelOut(this, "B", EComponentMask::B);
            MakeChannelOut(this, "A", EComponentMask::A);
            break;

        // A constant node is only ever built for the numeric types; texture constants do not exist.
        default:
            break;
        }
    }

    void CMaterialExpression_ConstantFloat::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        if (bDynamic) Compiler.DefineFloatParameter(FullName, ParameterName, Value.r, this);
        else          Compiler.DefineConstantFloat(FullName, Value.r);
    }
    void CMaterialExpression_ConstantFloat::DrawNodeBody()
    {
        ImGui::SetNextItemWidth(126.0f);
        if (ImGuiX::DragFloat("##", Math::ValuePtr(Value), 0.01f))
        {
            NotifyValueEdited();
        }
    }

    void CMaterialExpression_ConstantFloat2::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        if (bDynamic)
        {
            Compiler.DefineFloat2Parameter(FullName, ParameterName, &Value.r, this);
        }
        else
        {
            Compiler.DefineConstantFloat2(FullName, &Value.r);
        }
    }
    void CMaterialExpression_ConstantFloat2::DrawNodeBody()
    {
        ImGui::SetNextItemWidth(126.0f);
        if (ImGuiX::DragFloat2("##", Math::ValuePtr(Value), 0.01f))
        {
            NotifyValueEdited();
        }
    }

    void CMaterialExpression_ConstantFloat3::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        if (bDynamic)
        {
            Compiler.DefineFloat3Parameter(FullName, ParameterName, &Value.r, this);
        }
        else
        {
            Compiler.DefineConstantFloat3(FullName, &Value.r);
        }
    }
    void CMaterialExpression_ConstantFloat3::DrawNodeBody()
    {
        ImGui::SetNextItemWidth(126.0f);
        if (ImGui::ColorPicker3("##", Math::ValuePtr(Value)))
        {
            NotifyValueEdited();
        }
    }

    void CMaterialExpression_ConstantFloat4::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        if (bDynamic)
        {
            Compiler.DefineFloat4Parameter(FullName, ParameterName, &Value.r, this);
        }
        else
        {
            Compiler.DefineConstantFloat4(FullName, &Value.r);
        }
    }
    void CMaterialExpression_ConstantFloat4::DrawNodeBody()
    {
        ImGui::SetNextItemWidth(126.0f);
        if (ImGui::ColorPicker4("##", Math::ValuePtr(Value)))
        {
            NotifyValueEdited();
        }
    }

    void CMaterialExpression_NumericConstant::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float);
        Output->SetComponentMask(EComponentMask::R);
    }

    FStringView CMaterialExpression_NumericConstant::GetNodeDisplayName() const
    {
        switch (Constant)
        {
        case EBuiltinConstant::Pi:          return "Pi";
        case EBuiltinConstant::TwoPi:       return "TwoPi";
        case EBuiltinConstant::HalfPi:      return "HalfPi";
        case EBuiltinConstant::E:           return "e";
        case EBuiltinConstant::Sqrt2:       return "Sqrt2";
        case EBuiltinConstant::GoldenRatio: return "GoldenRatio";
        case EBuiltinConstant::DegToRad:    return "DegToRad";
        case EBuiltinConstant::RadToDeg:    return "RadToDeg";
        case EBuiltinConstant::Zero:        return "Zero";
        case EBuiltinConstant::One:         return "One";
        default:                            return "Constant";
        }
    }

    void CMaterialExpression_NumericConstant::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        float V = 0.0f;
        switch (Constant)
        {
        case EBuiltinConstant::Pi:          V = 3.14159265359f; break;
        case EBuiltinConstant::TwoPi:       V = 6.28318530718f; break;
        case EBuiltinConstant::HalfPi:      V = 1.57079632679f; break;
        case EBuiltinConstant::E:           V = 2.71828182846f; break;
        case EBuiltinConstant::Sqrt2:       V = 1.41421356237f; break;
        case EBuiltinConstant::GoldenRatio: V = 1.61803398875f; break;
        case EBuiltinConstant::DegToRad:    V = 0.01745329252f; break;
        case EBuiltinConstant::RadToDeg:    V = 57.29577951308f; break;
        case EBuiltinConstant::Zero:        V = 0.0f; break;
        case EBuiltinConstant::One:         V = 1.0f; break;
        }
        Compiler.NumericConstant(FullName, V);
    }
}
