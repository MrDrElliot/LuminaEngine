#include <gtest/gtest.h>

#include "NodeGraphTestTypes.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"

using namespace Lumina;

namespace
{
    template<typename TGraph = CEdNodeGraph>
    TGraph* MakeGraph(const char* PackagePath)
    {
        CEdNodeGraph::StaticClass()->GetDefaultObject();
        TGraph::StaticClass()->GetDefaultObject();
        return NewObjectUnowned<TGraph>(CPackage::CreatePackage(PackagePath), "Graph");
    }

    // A loaded node arrives with the id it was saved under, which its pin ids hash.
    CEdGraphNode* AddNodeWithID(CEdNodeGraph* Graph, CClass* NodeClass, int64 NodeID)
    {
        CEdGraphNode* Node = NewObjectUnowned<CEdGraphNode>(NodeClass, Graph->GetPackage());
        Node->NodeID = NodeID;
        Graph->AddNode(Node);
        return Node;
    }
}

TEST(NodeGraphBase, APlainGraphKeepsItsSavedLinkListCurrent)
{
    CEdNodeGraph* Graph = MakeGraph("/NodeGraphBase/SavedLinks");
    CEdGraphNode* Feed   = Graph->CreateNode(CEdGraphNode::StaticClass());
    CEdGraphNode* Target = Graph->CreateNode(CEdGraphNode::StaticClass());
    CEdNodeGraphPin* Output = Feed->CreatePin(CEdNodeGraphPin::StaticClass(), "Out", ENodePinDirection::Output);
    CEdNodeGraphPin* Input  = Target->CreatePin(CEdNodeGraphPin::StaticClass(), "In", ENodePinDirection::Input);

    ASSERT_TRUE(Graph->ConnectPins(Output, Input));
    ASSERT_EQ(Graph->Connections.Num(), 2);
    EXPECT_EQ(Graph->Connections[0], Input->PinID);
    EXPECT_EQ(Graph->Connections[1], Output->PinID);

    Graph->BreakPinLinks(Input);
    EXPECT_TRUE(Graph->Connections.IsEmpty());
}

TEST(NodeGraphBase, ARenamedPinKeepsTheLinkSavedUnderItsOldName)
{
    CRenamedPinTestNode::StaticClass()->GetDefaultObject();

    CEdNodeGraph* Before = MakeGraph("/NodeGraphBase/RenameBefore");
    CEdGraphNode* OldFeed   = Before->CreateNode(CEdGraphNode::StaticClass());
    CEdGraphNode* OldTarget = Before->CreateNode(CEdGraphNode::StaticClass());
    ASSERT_TRUE(Before->ConnectPins(
        OldFeed->CreatePin(CEdNodeGraphPin::StaticClass(), "Out", ENodePinDirection::Output),
        OldTarget->CreatePin(CEdNodeGraphPin::StaticClass(), "Volume", ENodePinDirection::Input)));

    CEdNodeGraph* After = MakeGraph("/NodeGraphBase/RenameAfter");
    CEdGraphNode* Feed   = AddNodeWithID(After, CEdGraphNode::StaticClass(), OldFeed->GetNodeID());
    CEdGraphNode* Target = AddNodeWithID(After, CRenamedPinTestNode::StaticClass(), OldTarget->GetNodeID());
    CEdNodeGraphPin* Output = Feed->CreatePin(CEdNodeGraphPin::StaticClass(), "Out", ENodePinDirection::Output);

    After->Connections = Before->Connections;
    After->PostLoad();

    ASSERT_EQ(Target->GetInputPins().Num(), 1);
    CEdNodeGraphPin* Level = Target->GetInputPins()[0].Get();
    ASSERT_TRUE(Level->HasConnection());
    EXPECT_EQ(Level->GetConnection(0), Output);

    // The reload rewrote the list under the pin's new id, so the old name is only needed once.
    ASSERT_EQ(After->Connections.Num(), 2);
    EXPECT_EQ(After->Connections[0], Level->PinID);
}

TEST(NodeGraphBase, ALinkToAPinThatIsGoneIsDroppedOnLoad)
{
    CEdNodeGraph* Before = MakeGraph("/NodeGraphBase/GoneBefore");
    CEdGraphNode* OldFeed   = Before->CreateNode(CEdGraphNode::StaticClass());
    CEdGraphNode* OldTarget = Before->CreateNode(CEdGraphNode::StaticClass());
    ASSERT_TRUE(Before->ConnectPins(
        OldFeed->CreatePin(CEdNodeGraphPin::StaticClass(), "Out", ENodePinDirection::Output),
        OldTarget->CreatePin(CEdNodeGraphPin::StaticClass(), "Volume", ENodePinDirection::Input)));

    CEdNodeGraph* After = MakeGraph("/NodeGraphBase/GoneAfter");
    CEdGraphNode* Feed   = AddNodeWithID(After, CEdGraphNode::StaticClass(), OldFeed->GetNodeID());
    CEdGraphNode* Target = AddNodeWithID(After, CEdGraphNode::StaticClass(), OldTarget->GetNodeID());
    Feed->CreatePin(CEdNodeGraphPin::StaticClass(), "Out", ENodePinDirection::Output);
    CEdNodeGraphPin* Level = Target->CreatePin(CEdNodeGraphPin::StaticClass(), "Level", ENodePinDirection::Input);

    After->Connections = Before->Connections;
    After->PostLoad();

    EXPECT_FALSE(Level->HasConnection());
    EXPECT_TRUE(After->Connections.IsEmpty());
}

TEST(NodeGraphBase, TypedPinsConnectByTypeAndSayWhyNot)
{
    CTypedTestGraph* Graph = MakeGraph<CTypedTestGraph>("/NodeGraphBase/TypedPins");
    CEdGraphNode* Source = Graph->CreateNode(CEdGraphNode::StaticClass());
    CEdGraphNode* Target = Graph->CreateNode(CEdGraphNode::StaticClass());
    CEdNodeGraphPin* NumberOut = Source->CreateTypedPin("Number", ENodePinDirection::Output, "Number");
    CEdNodeGraphPin* TextOut   = Source->CreateTypedPin("Text", ENodePinDirection::Output, "Text");
    CEdNodeGraphPin* PulseOut  = Source->CreateTypedPin("Pulse", ENodePinDirection::Output, "Pulse");
    CEdNodeGraphPin* NumberIn  = Target->CreateTypedPin("Number", ENodePinDirection::Input, "Number");
    CEdNodeGraphPin* TextIn    = Target->CreateTypedPin("Text", ENodePinDirection::Input, "Text");
    CEdNodeGraphPin* PulseIn   = Target->CreateTypedPin("Pulse", ENodePinDirection::Input, "Pulse");
    CEdNodeGraphPin* AnyIn     = Target->CreatePin(CEdNodeGraphPin::StaticClass(), "Any", ENodePinDirection::Input);

    EXPECT_EQ(NumberOut->GetPinColor(), IM_COL32(120, 200, 120, 255));
    EXPECT_EQ(TextOut->GetPinShape(), EGraphPinShape::Square);
    EXPECT_EQ(PulseOut->GetPinShape(), EGraphPinShape::Execution);
    EXPECT_TRUE(PulseOut->IsExecutionPin());
    EXPECT_EQ(NumberOut->GetPinTypeName(), "Number");

    EXPECT_TRUE(Graph->ConnectPins(NumberOut, NumberIn));
    EXPECT_TRUE(Graph->ConnectPins(NumberOut, TextIn));
    EXPECT_TRUE(Graph->ConnectPins(PulseOut, PulseIn));
    EXPECT_TRUE(Graph->ConnectPins(TextOut, AnyIn));

    FString Reason;
    EXPECT_FALSE(Graph->ConnectPins(TextOut, NumberIn, &Reason));
    EXPECT_NE(Reason.Find("Text does not convert to Number."), Constants::kIndexNone) << *Reason;

    Reason.Reset();
    EXPECT_FALSE(Graph->ConnectPins(PulseOut, NumberIn, &Reason));
    EXPECT_NE(Reason.Find("An execution pin connects only to another execution pin."), Constants::kIndexNone) << *Reason;
}

TEST(NodeGraphBase, TaggedMembersBecomePinsTypedByTheSchema)
{
    CMemberPinTestNode::StaticClass()->GetDefaultObject();
    CTypedTestGraph* Graph = MakeGraph<CTypedTestGraph>("/NodeGraphBase/MemberPins");
    CMemberPinTestNode* Node = static_cast<CMemberPinTestNode*>(Graph->CreateNode(CMemberPinTestNode::StaticClass()));
    CEdGraphNode* Source = Graph->CreateNode(CEdGraphNode::StaticClass());

    ASSERT_EQ(Node->GetInputPins().Num(), 3);
    ASSERT_EQ(Node->GetOutputPins().Num(), 1);
    CEdNodeGraphPin* Gain = Node->GetInputPins()[0].Get();
    EXPECT_EQ(Gain->GetPinName(), "Gain");
    EXPECT_EQ(Gain->GetPinTypeName(), "Number");
    EXPECT_EQ(Gain->GetPinTooltip(), "Scales the level.");
    EXPECT_TRUE(Gain->HasInlineEditor());
    EXPECT_EQ(Node->GetOutputPins()[0]->GetPinName(), "Level");
    EXPECT_FALSE(Node->GetOutputPins()[0]->HasInlineEditor());

    // The member is the pin's value until a wire drives it.
    Node->Gain = 2.5f;
    EXPECT_EQ(Gain->ReadFloatDefault(), 2.5f);

    CEdNodeGraphPin* Any = Node->GetInputPins()[1].Get();
    EXPECT_TRUE(Any->GetPinTypeName().IsEmpty());
    ASSERT_TRUE(Graph->ConnectPins(Source->CreateTypedPin("Text", ENodePinDirection::Output, "Text"), Any));
    EXPECT_EQ(Any->GetPinTypeName(), "Text");
    EXPECT_EQ(Any->GetPinShape(), EGraphPinShape::Square);
}

TEST(NodeGraphBase, RebuildingPinsKeepsTheWiresWhosePinsRemain)
{
    CMemberPinTestNode::StaticClass()->GetDefaultObject();
    CTypedTestGraph* Graph = MakeGraph<CTypedTestGraph>("/NodeGraphBase/RebuildPins");
    CMemberPinTestNode* Node = static_cast<CMemberPinTestNode*>(Graph->CreateNode(CMemberPinTestNode::StaticClass()));
    CEdGraphNode* Source = Graph->CreateNode(CEdGraphNode::StaticClass());
    CEdGraphNode* Target = Graph->CreateNode(CEdGraphNode::StaticClass());
    CEdNodeGraphPin* Kept    = Source->CreateTypedPin("Kept", ENodePinDirection::Output, "Number");
    CEdNodeGraphPin* Dropped = Source->CreateTypedPin("Dropped", ENodePinDirection::Output, "Number");
    CEdNodeGraphPin* Reader  = Target->CreateTypedPin("In", ENodePinDirection::Input, "Number");

    ASSERT_TRUE(Graph->ConnectPins(Kept, Node->GetInputPins()[0].Get()));
    ASSERT_TRUE(Graph->ConnectPins(Dropped, Node->GetInputPins()[2].Get()));
    ASSERT_TRUE(Graph->ConnectPins(Node->GetOutputPins()[0].Get(), Reader));

    Node->bExtra = false;
    Node->RebuildPins();

    ASSERT_EQ(Node->GetInputPins().Num(), 2);
    ASSERT_TRUE(Node->GetInputPins()[0]->HasConnection());
    EXPECT_EQ(Node->GetInputPins()[0]->GetConnection(0), Kept);
    ASSERT_TRUE(Reader->HasConnection());
    EXPECT_EQ(Reader->GetConnection(0), Node->GetOutputPins()[0].Get());
    EXPECT_FALSE(Dropped->HasConnection());
    EXPECT_EQ(Graph->Connections.Num(), 4);
}

TEST(NodeGraphBase, ANodeListsEveryProblemOnce)
{
    CEdNodeGraph* Graph = MakeGraph("/NodeGraphBase/Diagnostics");
    CEdGraphNode* Node = Graph->CreateNode(CEdGraphNode::StaticClass());

    Node->AddError({ "Missing Input", "Level is not connected.", Node });
    Node->AddError({ "Bad Range", "Minimum is above maximum.", Node });
    Node->AddError({ "Missing Input", "Level is not connected.", Node });
    Node->AddWarning({ "Unused", "Nothing reads this node.", Node });

    ASSERT_EQ(Node->GetErrors().Num(), 2);
    EXPECT_EQ(Node->GetErrors()[1].Name, "Bad Range");
    EXPECT_EQ(Node->GetWarnings().Num(), 1);

    Node->ClearDiagnostics();
    EXPECT_FALSE(Node->HasError());
    EXPECT_FALSE(Node->HasWarning());
}

TEST(NodeGraphBase, ArrangeLaysUnrootedNodesOutByTheirLinks)
{
    CEdNodeGraph* Graph = MakeGraph("/NodeGraphBase/Arrange");
    CEdGraphNode* First  = Graph->CreateNode(CEdGraphNode::StaticClass());
    CEdGraphNode* Second = Graph->CreateNode(CEdGraphNode::StaticClass());
    CEdGraphNode* Third  = Graph->CreateNode(CEdGraphNode::StaticClass());
    CEdGraphNode* Alone  = Graph->CreateNode(CEdGraphNode::StaticClass());

    ASSERT_TRUE(Graph->ConnectPins(
        First->CreatePin(CEdNodeGraphPin::StaticClass(), "Out", ENodePinDirection::Output),
        Second->CreatePin(CEdNodeGraphPin::StaticClass(), "In", ENodePinDirection::Input)));
    ASSERT_TRUE(Graph->ConnectPins(
        Second->CreatePin(CEdNodeGraphPin::StaticClass(), "Out", ENodePinDirection::Output),
        Third->CreatePin(CEdNodeGraphPin::StaticClass(), "In", ENodePinDirection::Input)));

    Graph->TidyGraph();

    EXPECT_LT(First->GetNodeX(), Second->GetNodeX());
    EXPECT_LT(Second->GetNodeX(), Third->GetNodeX());
    EXPECT_EQ(Alone->GetNodeX(), Third->GetNodeX());
    EXPECT_GT(Alone->GetNodeY(), Third->GetNodeY());
}
