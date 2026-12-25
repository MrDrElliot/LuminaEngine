#include "MaterialNode_VectorOps.h"

#include "Core/Object/Cast.h"
#include "UI/Tools/NodeGraph/Material/MaterialOutput.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompiler.h"

#include "MaterialNodePinHelpers.h"
#include "Containers/StringFormat.h"

namespace Lumina
{
    void CMaterialExpression_ComponentMask::BuildNode()
    {
        Super::BuildNode();

        InputPin = MakeIn(this, "Input", EMaterialInputType::Float4);
    }

    FString CMaterialExpression_ComponentMask::GetNodeTitleText() const
    {
        FString Channels;
        if (R) Channels += "R";
        if (G) Channels += "G";
        if (B) Channels += "B";
        if (A) Channels += "A";
        return Format("Mask ({})", Channels.IsEmpty() ? FString("None") : Channels);
    }

    void CMaterialExpression_ComponentMask::GetFormerDisplayNames(TVector<FStringView>& OutNames) const
    {
        // The channels used to be part of the name pin ids hash, so a saved wire may carry any of these.
        constexpr const char* kChannelNames[] =
        {
            "ComponentMask_",  "ComponentMask_R",  "ComponentMask_G",  "ComponentMask_RG",
            "ComponentMask_B", "ComponentMask_RB", "ComponentMask_GB", "ComponentMask_RGB",
            "ComponentMask_A", "ComponentMask_RA", "ComponentMask_GA", "ComponentMask_RGA",
            "ComponentMask_BA", "ComponentMask_RBA", "ComponentMask_GBA", "ComponentMask_RGBA",
        };
        for (const char* Name : kChannelNames)
        {
            OutNames.Add(Name);
        }
    }

    void CMaterialExpression_ComponentMask::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.ComponentMask(InputPin); }

    void CMaterialExpression_Append::BuildNode()
    {
        Super::BuildNode();

        InputA = MakeIn(this, "A", EMaterialInputType::Float4);

        InputB = MakeIn(this, "B", EMaterialInputType::Float4);

        Output->SetComponentMask(EComponentMask::RGBA);
    }
    void CMaterialExpression_Append::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.Append(InputA, InputB); }

    void CMaterialExpression_MakeFloat2::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float2);
        Output->SetComponentMask(EComponentMask::RG);

        R = MakeIn(this, "R", EMaterialInputType::Float, EComponentMask::R);
        G = MakeIn(this, "G", EMaterialInputType::Float, EComponentMask::G);
    }
    void CMaterialExpression_MakeFloat2::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.MakeFloat2(R, G); }

    void CMaterialExpression_MakeFloat3::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);

        R = MakeIn(this, "R", EMaterialInputType::Float, EComponentMask::R);
        G = MakeIn(this, "G", EMaterialInputType::Float, EComponentMask::G);
        B = MakeIn(this, "B", EMaterialInputType::Float, EComponentMask::B);
    }
    void CMaterialExpression_MakeFloat3::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.MakeFloat3(R, G, B); }

    void CMaterialExpression_MakeFloat4::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float4);
        Output->SetComponentMask(EComponentMask::RGBA);

        R = MakeIn(this, "R", EMaterialInputType::Float, EComponentMask::R);
        G = MakeIn(this, "G", EMaterialInputType::Float, EComponentMask::G);
        B = MakeIn(this, "B", EMaterialInputType::Float, EComponentMask::B);
        A = MakeIn(this, "A", EMaterialInputType::Float, EComponentMask::A);
    }
    void CMaterialExpression_MakeFloat4::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.MakeFloat4(R, G, B, A); }

    void CMaterialExpression_BreakFloat2::BuildNode()
    {
        InputPin = MakeValueIn(this, "Vec2", 0);

        R = MakeChannelOut(this, "R", EComponentMask::R);
        G = MakeChannelOut(this, "G", EComponentMask::G);
    }
    void CMaterialExpression_BreakFloat2::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.BreakFloat2(InputPin); }

    void CMaterialExpression_BreakFloat3::BuildNode()
    {
        InputPin = MakeValueIn(this, "Vec3", 0);

        R = MakeChannelOut(this, "R", EComponentMask::R);
        G = MakeChannelOut(this, "G", EComponentMask::G);
        B = MakeChannelOut(this, "B", EComponentMask::B);
    }
    void CMaterialExpression_BreakFloat3::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.BreakFloat3(InputPin); }

    void CMaterialExpression_BreakFloat4::BuildNode()
    {
        InputPin = MakeValueIn(this, "Vec4", 0);

        R = MakeChannelOut(this, "R", EComponentMask::R);
        G = MakeChannelOut(this, "G", EComponentMask::G);
        B = MakeChannelOut(this, "B", EComponentMask::B);
        A = MakeChannelOut(this, "A", EComponentMask::A);
    }
    void CMaterialExpression_BreakFloat4::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.BreakFloat4(InputPin); }

    void CMaterialExpression_Normalize::BuildNode() { Super::BuildNode(); BuildUnaryPins(); }
    void CMaterialExpression_Normalize::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.Normalize(A); }

    void CMaterialExpression_Distance::BuildNode() { Super::BuildNode(); BuildBinaryPins(); }
    void CMaterialExpression_Distance::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.Distance(A, B); }

    void CMaterialExpression_Length::BuildNode() { Super::BuildNode(); BuildUnaryPins(); }
    void CMaterialExpression_Length::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.Length(A); }

    void CMaterialExpression_Dot::BuildNode() { Super::BuildNode(); BuildBinaryPins(); }
    void CMaterialExpression_Dot::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.Dot(A, B); }

    void CMaterialExpression_Cross::BuildNode()
    {
        Super::BuildNode(); 
        BuildBinaryPins();
    }
    
    void CMaterialExpression_Cross::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.Cross(A, B);
    }

    void CMaterialExpression_Reflect::BuildNode()
    {
        Super::BuildNode();
        I = MakeIn(this, "I");
        N = MakeIn(this, "N");
    }
    
    void CMaterialExpression_Reflect::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.Reflect(I, N);
    }

    void CMaterialExpression_Refract::BuildNode()
    {
        Super::BuildNode();
        I = MakeIn(this, "I");
        N = MakeIn(this, "N");
        Eta = MakeIn(this, "Eta");
    }
    
    void CMaterialExpression_Refract::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.Refract(I, N, Eta);
    }

    void CMaterialExpression_RotateAboutAxis::BuildNode()
    {
        Super::BuildNode();
        Position = MakeIn(this, "Position");
        Axis = MakeIn(this, "Axis");
        Angle = MakeIn(this, "Angle");
        Pivot = MakeIn(this, "Pivot");

        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);
    }
    
    void CMaterialExpression_RotateAboutAxis::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.RotateAboutAxis(Position, Axis, Angle, Pivot);
    }

    void CMaterialExpression_TransformPosition::BuildNode()
    {
        Super::BuildNode();
        Position = MakeIn(this, "Position", EMaterialInputType::Float3);

        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);
    }

    void CMaterialExpression_TransformPosition::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.TransformPosition(FullName, this, Position, SourceSpace, DestinationSpace);
    }
}
