#include <gtest/gtest.h>

#include "Containers/String.h"
#include "Core/Object/ObjectCore.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompiler.h"
#include "UI/Tools/NodeGraph/Material/Nodes/MaterialNode_PrimitiveData.h"

using namespace Lumina;

namespace
{
    FString EmitPrimitiveData(FMaterialCompiler& Compiler, EMaterialCompileStage Stage)
    {
        auto Node = NewObject<CMaterialExpression_CustomPrimitiveData>();
        Node->BuildNode();
        Compiler.SetStage(Stage);
        Node->GenerateDefinition(Compiler);
        return Compiler.GetActiveChunk();
    }
}

// The vertex templates hold the instance as Inst and have no pixel input to look it up by.
TEST(MaterialPrimitiveData, VertexStageReadsTheInstanceInHand)
{
    FMaterialCompiler Compiler;
    const FString Code = EmitPrimitiveData(Compiler, EMaterialCompileStage::Vertex);

    EXPECT_NE(Code.Find("Inst.CustomData.AsFloat"), Constants::kIndexNone);
    EXPECT_EQ(Code.Find("Input.InstanceIndex"), Constants::kIndexNone);
    EXPECT_FALSE(Compiler.HasErrors());
}

TEST(MaterialPrimitiveData, PixelStageLooksTheInstanceUp)
{
    FMaterialCompiler Compiler;
    const FString Code = EmitPrimitiveData(Compiler, EMaterialCompileStage::Pixel);

    EXPECT_NE(Code.Find("GetInstance(Input.InstanceIndex).CustomData.AsFloat"), Constants::kIndexNone);
    EXPECT_FALSE(Compiler.HasErrors());
}
