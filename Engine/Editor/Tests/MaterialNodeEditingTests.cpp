#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "UI/Tools/NodeGraph/Material/MaterialInput.h"
#include "UI/Tools/NodeGraph/Material/Nodes/MaterialNode_Math.h"
#include "UI/Tools/NodeGraph/Material/Nodes/MaterialNode_VectorOps.h"

using namespace Lumina;

namespace
{
    template<typename TNode>
    TNode* BuildNode()
    {
        TNode* Node = NewObjectUnowned<TNode>();
        Node->BuildNode();
        return Node;
    }

    float* EditedBy(CMaterialGraphNode* Node, const CMaterialInput* Pin)
    {
        return Node->GetPinDefaultValue(Pin->GetIndex());
    }
}

TEST(MaterialNodeEditing, AThirdPinEditsTheMemberTheCompilerReadsForIt)
{
    CMaterialExpression_Lerp* Lerp = BuildNode<CMaterialExpression_Lerp>();
    EXPECT_EQ(EditedBy(Lerp, Lerp->A), &Lerp->ConstA);
    EXPECT_EQ(EditedBy(Lerp, Lerp->B), &Lerp->ConstB);
    EXPECT_EQ(EditedBy(Lerp, Lerp->C), &Lerp->Alpha);

    CMaterialExpression_SmoothStep* Step = BuildNode<CMaterialExpression_SmoothStep>();
    EXPECT_EQ(EditedBy(Step, Step->A), &Step->ConstA);
    EXPECT_EQ(EditedBy(Step, Step->B), &Step->ConstB);
    EXPECT_EQ(EditedBy(Step, Step->C), &Step->X);
}

TEST(MaterialNodeEditing, ClampEditsTheRangeItsPinsName)
{
    CMaterialExpression_Clamp* Clamp = BuildNode<CMaterialExpression_Clamp>();
    EXPECT_EQ(EditedBy(Clamp, Clamp->A), &Clamp->ConstA);
    EXPECT_EQ(EditedBy(Clamp, Clamp->B), &Clamp->ConstB);

    // The value being clamped has no stored constant, so its pin offers no editor that could write over one.
    EXPECT_FALSE(Clamp->X->HasInlineEditor());
    EXPECT_TRUE(Clamp->A->HasInlineEditor());
    EXPECT_TRUE(Clamp->B->HasInlineEditor());
}

TEST(MaterialNodeEditing, AMasksChannelsShowInItsTitleAndStayOutOfItsName)
{
    CMaterialExpression_ComponentMask* Mask = BuildNode<CMaterialExpression_ComponentMask>();
    EXPECT_EQ(Mask->GetNodeTitleText(), "Mask (RGBA)");

    Mask->B = false;
    Mask->A = false;
    EXPECT_EQ(Mask->GetNodeTitleText(), "Mask (RG)");
    EXPECT_EQ(Mask->GetNodeDisplayName(), FStringView("Component Mask"));

    // Pin ids hash the name, and graphs saved while the channels were part of it still have to find their wires.
    TVector<FStringView> Former;
    Mask->GetFormerDisplayNames(Former);
    EXPECT_TRUE(Former.Contains(FStringView("ComponentMask_RG")));
    EXPECT_TRUE(Former.Contains(FStringView("ComponentMask_RGBA")));
}
