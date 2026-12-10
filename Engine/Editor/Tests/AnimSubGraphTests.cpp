#include <gtest/gtest.h>

#include "Animation/AnimGraphOps.h"
#include "Assets/AssetTypes/Animation/AnimationGraph/AnimationGraph.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "UI/Tools/NodeGraph/Animation/AnimationGraphCompiler.h"
#include "UI/Tools/NodeGraph/Animation/AnimationGraphNodeGraph.h"
#include "UI/Tools/NodeGraph/Animation/Nodes/AnimGraphNode_Blend.h"
#include "UI/Tools/NodeGraph/Animation/Nodes/AnimGraphNode_Output.h"
#include "UI/Tools/NodeGraph/Animation/Nodes/AnimGraphNode_SubGraph.h"

using namespace Lumina;

namespace
{
    struct FTestGraph
    {
        CPackage*                 Package = nullptr;
        CAnimationGraph*          Asset   = nullptr;
        CAnimationGraphNodeGraph* Nodes   = nullptr;
        CAnimGraphNode_Output*    Output  = nullptr;

        template<typename T>
        T* Add(const char* Name)
        {
            T* Node = NewObjectUnowned<T>(Package, Name);
            Nodes->AddNode(Node);
            return Node;
        }

        bool Compile()
        {
            FAnimationGraphCompiler Compiler;
            return AnimGraphOps::Compile(Asset, Nodes, Compiler);
        }
    };

    FTestGraph MakeGraph(const char* Path)
    {
        CAnimGraphNode_Output::StaticClass()->GetDefaultObject();
        CAnimGraphNode_Blend::StaticClass()->GetDefaultObject();
        CAnimGraphNode_SubGraph::StaticClass()->GetDefaultObject();
        CAnimGraphNode_InputPose::StaticClass()->GetDefaultObject();
        CAnimGraphNode_InputValue::StaticClass()->GetDefaultObject();

        FTestGraph Out;
        Out.Package = CPackage::CreatePackage(Path);
        Out.Asset   = NewObjectUnowned<CAnimationGraph>(Out.Package, "Graph");
        Out.Nodes   = AnimGraphOps::FindOrCreateGraph(Out.Asset);
        for (const TStrongObjectPtr<CEdGraphNode>& Node : Out.Nodes->Nodes)
        {
            Out.Output = Out.Output != nullptr ? Out.Output : Cast<CAnimGraphNode_Output>(Node.Get());
        }
        return Out;
    }

    // A rig that blends its input pose toward the bind pose by an input amount.
    FTestGraph MakeRig(const char* Path)
    {
        FTestGraph Rig = MakeGraph(Path);
        CAnimGraphNode_InputPose* Base = Rig.Add<CAnimGraphNode_InputPose>("Base");
        Base->InputName = "Base";
        CAnimGraphNode_InputValue* Amount = Rig.Add<CAnimGraphNode_InputValue>("Amount");
        Amount->InputName    = "Amount";
        Amount->DefaultValue = 0.5f;
        CAnimGraphNode_Blend* Blend = Rig.Add<CAnimGraphNode_Blend>("Blend");
        EXPECT_TRUE(Rig.Nodes->ConnectPins(Base->PosePin, Blend->PoseAPin));
        EXPECT_TRUE(Rig.Nodes->ConnectPins(Amount->ValuePin, Blend->AlphaPin));
        EXPECT_TRUE(Rig.Nodes->ConnectPins(Blend->ResultPin, Rig.Output->ResultPosePin));
        return Rig;
    }
}

TEST(AnimSubGraph, ARigCompilesOnItsOwnAndInsideAnotherGraph)
{
    FTestGraph Rig = MakeRig("/AnimSubGraph/Rig");
    ASSERT_TRUE(Rig.Compile());

    FTestGraph Character = MakeGraph("/AnimSubGraph/Character");
    CAnimGraphNode_SubGraph* Call = Character.Add<CAnimGraphNode_SubGraph>("Call");
    Call->Graph = Rig.Asset;
    EXPECT_TRUE(Call->SyncPins());
    EXPECT_FALSE(Call->SyncPins());

    ASSERT_EQ(Call->Pins.Num(), 2);
    EXPECT_EQ(Call->Pins[0].Name, FName("Base"));
    EXPECT_TRUE(Call->Pins[0].bPose);
    EXPECT_EQ(Call->Pins[1].Name, FName("Amount"));
    EXPECT_FLOAT_EQ(Call->Pins[1].Default, 0.5f);
    ASSERT_EQ(Call->GetInputPins().Num(), 2);

    ASSERT_TRUE(Character.Nodes->ConnectPins(Call->PoseOutPin, Character.Output->ResultPosePin));
    EXPECT_TRUE(Character.Compile());
    EXPECT_GT(Character.Asset->Bytecode.Num(), Rig.Asset->Bytecode.Num() - 1);
}

TEST(AnimSubGraph, ARenamedInputKeepsTheOtherWire)
{
    FTestGraph Rig = MakeRig("/AnimSubGraph/RenameRig");
    FTestGraph Character = MakeGraph("/AnimSubGraph/RenameCharacter");
    CAnimGraphNode_SubGraph* Call = Character.Add<CAnimGraphNode_SubGraph>("Call");
    Call->Graph = Rig.Asset;
    Call->SyncPins();

    CAnimGraphNode_InputPose* Source = Character.Add<CAnimGraphNode_InputPose>("Source");
    ASSERT_TRUE(Character.Nodes->ConnectPins(Source->PosePin, Call->GetInputPins()[0].Get()));

    CAnimGraphNode_InputValue* Extra = Rig.Add<CAnimGraphNode_InputValue>("Extra");
    Extra->InputName = "Extra";
    EXPECT_TRUE(Call->SyncPins());
    ASSERT_EQ(Call->GetInputPins().Num(), 3);
    EXPECT_TRUE(Call->GetInputPins()[0]->HasConnection());
}

TEST(AnimSubGraph, AGraphThatRunsItselfIsAnError)
{
    FTestGraph Rig = MakeRig("/AnimSubGraph/Loop");
    CAnimGraphNode_SubGraph* Call = Rig.Add<CAnimGraphNode_SubGraph>("Call");
    Call->Graph = Rig.Asset;
    Rig.Output->ResultPosePin->ClearConnections();
    ASSERT_TRUE(Rig.Nodes->ConnectPins(Call->PoseOutPin, Rig.Output->ResultPosePin));
    EXPECT_FALSE(Rig.Compile());
}

TEST(AnimSubGraph, CompilingARigRecompilesTheGraphsThatEmbedIt)
{
    FTestGraph Rig = MakeRig("/AnimSubGraph/DependRig");
    FTestGraph Character = MakeGraph("/AnimSubGraph/DependCharacter");
    CAnimGraphNode_SubGraph* Call = Character.Add<CAnimGraphNode_SubGraph>("Call");
    Call->Graph = Rig.Asset;
    ASSERT_TRUE(Character.Nodes->ConnectPins(Call->PoseOutPin, Character.Output->ResultPosePin));
    ASSERT_TRUE(Character.Compile());
    const int32 Before = Character.Asset->Bytecode.Num();

    CAnimGraphNode_Blend* Second = Rig.Add<CAnimGraphNode_Blend>("Second");
    CEdNodeGraphPin* RigResult = Rig.Output->ResultPosePin->GetConnection(0);
    Rig.Output->ResultPosePin->ClearConnections();
    RigResult->ClearConnections();
    ASSERT_TRUE(Rig.Nodes->ConnectPins(RigResult, Second->PoseAPin));
    ASSERT_TRUE(Rig.Nodes->ConnectPins(Second->ResultPin, Rig.Output->ResultPosePin));
    ASSERT_TRUE(Rig.Compile());

    AnimGraphOps::CompileDependents(Rig.Asset);
    EXPECT_GT(Character.Asset->Bytecode.Num(), Before);
}
