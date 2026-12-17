#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "MCPGraphTools.h"
#include "MCPToolTestUtil.h"
#include "UI/Tools/NodeGraph/EdNodeGraph.h"
#include "UI/Tools/NodeGraph/EdNodeGraphPin.h"
#include "UI/Tools/NodeGraph/Material/Nodes/MaterialNode_StaticSwitch.h"

using namespace Lumina;

TEST(MCPGraphTools, AnOutputFeedingTwoInputsReportsBothConnections)
{
    CEdNodeGraph::StaticClass()->GetDefaultObject();
    CMaterialExpression_StaticSwitch::StaticClass()->GetDefaultObject();

    CPackage* Package = CPackage::CreatePackage("/MCPGraphTools/FanOut");
    CEdNodeGraph* Graph = NewObjectUnowned<CEdNodeGraph>(Package, "Graph");
    CMaterialExpression_StaticSwitch* Feed   = NewObjectUnowned<CMaterialExpression_StaticSwitch>(Package, "Feed");
    CMaterialExpression_StaticSwitch* First  = NewObjectUnowned<CMaterialExpression_StaticSwitch>(Package, "First");
    CMaterialExpression_StaticSwitch* Second = NewObjectUnowned<CMaterialExpression_StaticSwitch>(Package, "Second");
    Graph->AddNode(Feed);
    Graph->AddNode(First);
    Graph->AddNode(Second);
    ASSERT_TRUE(Graph->ConnectPins(Feed->Output, First->True));
    ASSERT_TRUE(Graph->ConnectPins(Feed->Output, Second->False));

    TVector<SGraphPinInfo> Pins;
    MCP::CollectPins(Feed, Pins);

    const SGraphPinInfo* Output = Pins.FindByPredicate([&](const SGraphPinInfo& Pin) { return Pin.Name == Feed->Output->GetPinName(); });
    ASSERT_NE(Output, nullptr);
    ASSERT_EQ(Output->Connections.Num(), 2);
    EXPECT_EQ(Output->Connections[0].Node, First->GetNodeID());
    EXPECT_EQ(Output->Connections[0].Pin, First->True->GetPinName());
    EXPECT_EQ(Output->Connections[1].Node, Second->GetNodeID());
    EXPECT_EQ(Output->Connections[1].Pin, Second->False->GetPinName());
}

TEST(MCPGraphTools, ADescribedNodeCarriesItsPinTypesAndProblems)
{
    CEdNodeGraph::StaticClass()->GetDefaultObject();

    TStrongObjectPtr<CEdNodeGraph> Graph = NewObject<CEdNodeGraph>(CPackage::CreatePackage("/MCPGraphTools/Describe"), "Graph");
    CEdGraphNode* Node = Graph->CreateNode(CEdGraphNode::StaticClass());
    Node->CreateExecutionPin("Then", ENodePinDirection::Output);
    Node->CreatePin(CEdNodeGraphPin::StaticClass(), "Value", ENodePinDirection::Input);
    Node->AddError({ "Missing Input", "Value is not connected.", Node });

    SGraphNodeInfo Info;
    MCP::DescribeNode(Node, Info);

    EXPECT_EQ(Info.Id, Node->GetNodeID());
    ASSERT_EQ(Info.Pins.Num(), 2);
    EXPECT_EQ(Info.Pins[0].Name, "Value");
    EXPECT_TRUE(Info.Pins[0].Type.IsEmpty());
    EXPECT_EQ(Info.Pins[1].Type, "Execution");
    ASSERT_EQ(Info.Errors.Num(), 1);
    EXPECT_EQ(Info.Errors[0], "Missing Input Value is not connected.");
    EXPECT_TRUE(Info.Warnings.IsEmpty());
}

namespace MCPGraphToolsTestsInternal
{
    class MCPGraphToolsetTest : public MCP::FRegisteredToolsTest
    {
    protected:

        MCPGraphToolsetTest() : FRegisteredToolsTest("MCPGraphToolsTests", &MCP::RegisterToolsets<CGraphToolset>) {}
    };

    TEST_F(MCPGraphToolsetTest, EveryToolRefusesWithoutAnEditorTab)
    {
        const char* Expected = "The editor has no tools running.";
        ExpectRefused("graph.describe", R"({"Tab":"Nothing"})", Expected);
        ExpectRefused("graph.list_node_types", R"({"Tab":"Nothing"})", Expected);
        ExpectRefused("graph.node", R"({"Tab":"Nothing","NodeType":"CEdGraphNode"})", Expected);
        ExpectRefused("graph.link", R"({"Tab":"Nothing","FromNode":1,"FromPin":"Out","ToNode":2,"ToPin":"In"})", Expected);
        ExpectRefused("graph.set_node_property", R"({"Tab":"Nothing","Node":1,"Path":"Value","Value":1})", Expected);
        ExpectRefused("graph.compile", R"({"Tab":"Nothing"})", Expected);
    }
}
