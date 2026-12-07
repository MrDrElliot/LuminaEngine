#include "MaterialNode_Terrain.h"

#include "Core/Object/Cast.h"
#include "UI/Tools/NodeGraph/Material/MaterialOutput.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompiler.h"

namespace Lumina
{
    void CMaterialExpression_TerrainLayerWeight::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float);
        Output->SetComponentMask(EComponentMask::R);
    }
    void CMaterialExpression_TerrainLayerWeight::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.TerrainLayerWeight(FullName, LayerIndex, this);
    }

    void CMaterialExpression_TerrainLayerWeights::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float4);
        Output->SetComponentMask(EComponentMask::RGBA);
    }
    void CMaterialExpression_TerrainLayerWeights::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.TerrainLayerWeights(FullName, this);
    }

    void CMaterialExpression_TerrainLayerBlend::BuildNode()
    {
        Super::BuildNode();
        Output->SetInputType(EMaterialInputType::Float3);
        Output->SetComponentMask(EComponentMask::RGB);

        for (int32 Index = 0; Index < 8; ++Index)
        {
            const FString Name = Format("Layer{}", Index);
            CMaterialInput* Layer = Cast<CMaterialInput>(CreatePin(CMaterialInput::StaticClass(), Name, ENodePinDirection::Input));
            Layer->SetPinName(Name);
            Layer->SetInputType(EMaterialInputType::Float3);
            Layer->SetComponentMask(EComponentMask::RGB);
            Layer->SetIndex(Index);
            Layers[Index] = Layer;
        }
    }
    void CMaterialExpression_TerrainLayerBlend::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        Compiler.TerrainLayerBlend(Layers);
    }
}
