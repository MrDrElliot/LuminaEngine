#include "MaterialNode_Inputs.h"

#include "Core/Object/Cast.h"
#include "UI/Tools/NodeGraph/Material/MaterialOutput.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompiler.h"

#include "MaterialNodePinHelpers.h"

namespace Lumina
{
    void CMaterialExpression_Panner::BuildNode()
    {
        Super::BuildNode();

        UV = MakeIn(this, "UV", EMaterialInputType::Float2);

        Time = MakeIn(this, "Time");

        Speed = MakeIn(this, "Speed", EMaterialInputType::Float2);

        Output->SetInputType(EMaterialInputType::Float2);
    }
    
    void CMaterialExpression_Panner::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.Panner(UV, Time, Speed);
    }

    void CMaterialExpression_TexCoords::BuildNode()
    {
        CMaterialExpression::BuildNode();

        Tiling = MakeIn(this, "Tiling", EMaterialInputType::Float2);

        Rotation = MakeIn(this, "Rotation");

        Output->SetInputType(EMaterialInputType::Float2);
        Output->SetComponentMask(EComponentMask::RG);
    }

    void CMaterialExpression_TexCoords::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.TexCoords(FullName, TextureIndex, Tiling, UTiling, VTiling, Rotation, RotationDegrees);
    }

    void CMaterialExpression_WorldPos::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);
    }
    void CMaterialExpression_WorldPos::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        const bool bCameraRelative = PositionType == EWorldPositionType::CameraRelative
                                  || PositionType == EWorldPositionType::CameraRelativeExcludingOffsets;
        const bool bExcludeOffsets = PositionType == EWorldPositionType::AbsoluteExcludingOffsets
                                  || PositionType == EWorldPositionType::CameraRelativeExcludingOffsets;

        Compiler.WorldPos(FullName, bCameraRelative, bExcludeOffsets, this);
    }

    void CMaterialExpression_CameraPos::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);
    }
    void CMaterialExpression_CameraPos::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.CameraPos(FullName, this); }

    void CMaterialExpression_ObjectScale::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);
    }
    void CMaterialExpression_ObjectScale::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.ObjectScale(FullName, this); }

    void CMaterialExpression_ObjectPosition::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);
    }
    void CMaterialExpression_ObjectPosition::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.ObjectPosition(FullName, this); }

    void CMaterialExpression_LocalBounds::BuildNode()
    {
        HalfExtentsOut = MakeOut(this, "HalfExtents", EMaterialInputType::Float3);
        FullExtentsOut = MakeOut(this, "FullExtents", EMaterialInputType::Float3);
        MinOut         = MakeOut(this, "Min",         EMaterialInputType::Float3);
        MaxOut         = MakeOut(this, "Max",         EMaterialInputType::Float3);
    }

    void CMaterialExpression_LocalBounds::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.LocalBounds(this, HalfExtentsOut, FullExtentsOut, MinOut, MaxOut);
    }

    void CMaterialExpression_EntityID::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float);
    }
    void CMaterialExpression_EntityID::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.EntityID(FullName); }

    void CMaterialExpression_VertexNormal::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);
    }
    void CMaterialExpression_VertexNormal::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.VertexNormal(FullName, this); }

    void CMaterialExpression_VertexTangent::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);
    }
    void CMaterialExpression_VertexTangent::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        if (!Compiler.RequirePixelStage(this, "VertexTangentWS")) return;
        Compiler.VertexTangent(FullName, this);
    }

    void CMaterialExpression_VertexBitangent::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);
    }
    void CMaterialExpression_VertexBitangent::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        if (!Compiler.RequirePixelStage(this, "VertexBitangentWS")) return;
        Compiler.VertexBitangent(FullName, this);
    }

    void CMaterialExpression_VertexColor::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float4);
        Output->SetComponentMask(EComponentMask::RGBA);
    }
    void CMaterialExpression_VertexColor::GenerateDefinition(FMaterialCompiler& Compiler) { Compiler.VertexColor(FullName, this); }
}
