#include <gtest/gtest.h>

#include "Formula.h"
#include "FormulaGraph.h"
#include "FormulaNodes.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "UI/Tools/NodeGraph/EdNodeGraphPin.h"
#include "UI/Tools/NodeGraph/NodeGraphOps.h"

using namespace Lumina;

namespace
{
    class FormulaGraphTest : public testing::Test
    {
    protected:

        void SetUp() override
        {
            RegisterPendingTypes();
            CPackage* Package = CPackage::CreatePackage(Format("/FormulaGraphTests/{}", testing::UnitTest::GetInstance()->current_test_info()->name()));
            Formula = NewObjectUnowned<CFormula>(Package, "Formula");
            Graph = NewObjectUnowned<CFormulaGraph>(Package, "NodeGraph");
            Graph->Initialize();
            Result = Graph->Nodes[0].Get();
        }

        CEdGraphNode* Number(float Value)
        {
            CFormulaNode_Number* Node = static_cast<CFormulaNode_Number*>(Graph->CreateNode(CFormulaNode_Number::StaticClass()));
            Node->Value = Value;
            return Node;
        }

        bool Connect(CEdGraphNode* From, CEdGraphNode* To, int32 Input, FString* OutReason = nullptr)
        {
            return Graph->ConnectPins(From->GetOutputPins()[0].Get(), To->GetInputPins()[Input].Get(), OutReason);
        }

        CFormula*      Formula = nullptr;
        CFormulaGraph* Graph   = nullptr;
        CEdGraphNode*  Result  = nullptr;
    };
}

TEST_F(FormulaGraphTest, AGraphCompilesIntoAProgramTheAssetEvaluates)
{
    CEdGraphNode* Sum     = Graph->CreateNode(CFormulaNode_Add::StaticClass());
    CEdGraphNode* Product = Graph->CreateNode(CFormulaNode_Multiply::StaticClass());
    ASSERT_TRUE(Connect(Number(2.0f), Sum, 0));
    ASSERT_TRUE(Connect(Number(3.0f), Sum, 1));
    ASSERT_TRUE(Connect(Sum, Product, 0));
    ASSERT_TRUE(Connect(Number(4.0f), Product, 1));
    ASSERT_TRUE(Connect(Product, Result, 0));

    FString Log;
    ASSERT_TRUE(Graph->Compile(*Formula, Log)) << *Log;
    EXPECT_EQ(Formula->Steps.Num(), 5);
    EXPECT_EQ(Formula->Evaluate(), 20.0f);
}

TEST_F(FormulaGraphTest, AFlagPicksBetweenTwoNumbers)
{
    CEdGraphNode* Greater = Graph->CreateNode(CFormulaNode_Greater::StaticClass());
    CEdGraphNode* Select  = Graph->CreateNode(CFormulaNode_Select::StaticClass());
    ASSERT_TRUE(Connect(Number(5.0f), Greater, 0));
    ASSERT_TRUE(Connect(Number(3.0f), Greater, 1));
    ASSERT_TRUE(Connect(Greater, Select, 0));
    ASSERT_TRUE(Connect(Number(10.0f), Select, 1));
    ASSERT_TRUE(Connect(Number(20.0f), Select, 2));
    ASSERT_TRUE(Connect(Select, Result, 0));

    FString Log;
    ASSERT_TRUE(Graph->Compile(*Formula, Log)) << *Log;
    EXPECT_EQ(Formula->Evaluate(), 10.0f);
}

TEST_F(FormulaGraphTest, ThePinTypesDecideWhatConnects)
{
    CEdGraphNode* Greater = Graph->CreateNode(CFormulaNode_Greater::StaticClass());
    CEdGraphNode* Select  = Graph->CreateNode(CFormulaNode_Select::StaticClass());

    FString Reason;
    EXPECT_FALSE(Connect(Number(1.0f), Select, 0, &Reason));
    EXPECT_NE(Reason.Find("Number does not convert to Flag."), Constants::kIndexNone) << *Reason;

    EXPECT_TRUE(Connect(Greater, Select, 0));
    EXPECT_TRUE(Connect(Greater, Result, 0));
    EXPECT_EQ(Greater->GetOutputPins()[0]->GetPinShape(), EGraphPinShape::Diamond);
}

TEST_F(FormulaGraphTest, PinsComeFromTheNodesTaggedMembers)
{
    CFormulaNode_Add* Sum = static_cast<CFormulaNode_Add*>(Graph->CreateNode(CFormulaNode_Add::StaticClass()));
    ASSERT_EQ(Sum->GetInputPins().Num(), 2);
    ASSERT_EQ(Sum->GetOutputPins().Num(), 1);
    EXPECT_EQ(Sum->GetInputPins()[1]->GetPinName(), "B");
    EXPECT_EQ(Sum->GetInputPins()[1]->GetPinTypeName(), "Number");
    EXPECT_TRUE(Sum->GetInputPins()[1]->HasInlineEditor());
    EXPECT_EQ(Result->GetInputPins()[0]->GetPinTooltip(), "What the formula evaluates to.");

    // An unwired member pin compiles to the value typed on it.
    Sum->B = 5.0f;
    ASSERT_TRUE(Connect(Number(2.0f), Sum, 0));
    ASSERT_TRUE(Connect(Sum, Result, 0));

    FString Log;
    ASSERT_TRUE(Graph->Compile(*Formula, Log)) << *Log;
    EXPECT_EQ(Formula->Evaluate(), 7.0f);
}

TEST_F(FormulaGraphTest, AWildcardTakesTheTypeWiredToIt)
{
    CEdGraphNode* Greater = Graph->CreateNode(CFormulaNode_Greater::StaticClass());
    CEdGraphNode* Select  = Graph->CreateNode(CFormulaNode_Select::StaticClass());
    CEdGraphNode* Outer   = Graph->CreateNode(CFormulaNode_Select::StaticClass());
    EXPECT_TRUE(Select->GetOutputPins()[0]->GetPinTypeName().IsEmpty());
    EXPECT_EQ(Select->GetNodeSubtitle(), "Takes the wired type");

    ASSERT_TRUE(Connect(Greater, Select, 1));
    EXPECT_EQ(Select->GetOutputPins()[0]->GetPinTypeName(), "Flag");
    EXPECT_EQ(Select->GetNodeSubtitle(), "Flag");
    EXPECT_EQ(Select->GetInputPins()[2]->GetPinShape(), EGraphPinShape::Diamond);

    // A select of flags is itself a flag, so it can drive another select's condition.
    EXPECT_TRUE(Connect(Select, Outer, 0));

    FString Reason;
    EXPECT_FALSE(Connect(Number(1.0f), Select, 2, &Reason));
    EXPECT_NE(Reason.Find("Number does not convert to Flag."), Constants::kIndexNone) << *Reason;
}

TEST_F(FormulaGraphTest, AnUnfedInputFailsTheCompileOnItsNode)
{
    CEdGraphNode* Select = Graph->CreateNode(CFormulaNode_Select::StaticClass());
    ASSERT_TRUE(Connect(Number(2.0f), Select, 1));
    ASSERT_TRUE(Connect(Select, Result, 0));
    Formula->Steps.Add({ EFormulaOp::Push, 9.0f });

    FString Log;
    EXPECT_FALSE(Graph->Compile(*Formula, Log));
    EXPECT_NE(Log.Find("Missing Input on Select. If False needs a value."), Constants::kIndexNone) << *Log;
    ASSERT_EQ(Select->GetErrors().Num(), 1);

    // A failed compile leaves the last good program in place.
    EXPECT_EQ(Formula->Evaluate(), 9.0f);
}

TEST_F(FormulaGraphTest, AWarningLeavesTheCompileStanding)
{
    CEdGraphNode* Greater = Graph->CreateNode(CFormulaNode_Greater::StaticClass());
    CEdGraphNode* Select  = Graph->CreateNode(CFormulaNode_Select::StaticClass());
    CEdGraphNode* Six     = Number(6.0f);
    ASSERT_TRUE(Connect(Six, Greater, 0));
    ASSERT_TRUE(Connect(Number(1.0f), Greater, 1));
    ASSERT_TRUE(Connect(Greater, Select, 0));
    ASSERT_TRUE(Connect(Six, Select, 1));
    ASSERT_TRUE(Connect(Six, Select, 2));
    ASSERT_TRUE(Connect(Select, Result, 0));

    FString Log;
    EXPECT_TRUE(Graph->Compile(*Formula, Log)) << *Log;
    EXPECT_TRUE(Select->HasWarning());
    EXPECT_EQ(Formula->Evaluate(), 6.0f);
}

TEST_F(FormulaGraphTest, EveryPlaceableNodeIsFoundThroughReflection)
{
    const TVector<CClass*> Types = NodeGraphOps::GetPlaceableNodeTypes(CFormulaGraph::StaticClass());
    EXPECT_TRUE(Types.Contains(CFormulaNode_Number::StaticClass()));
    EXPECT_TRUE(Types.Contains(CFormulaNode_Select::StaticClass()));
    EXPECT_FALSE(Types.Contains(CFormulaNode_Result::StaticClass()));
    EXPECT_FALSE(Types.Contains(CFormulaNode_Binary::StaticClass()));
}
