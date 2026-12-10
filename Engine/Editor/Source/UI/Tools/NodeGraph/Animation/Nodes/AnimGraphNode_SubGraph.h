#pragma once

#include "UI/Tools/NodeGraph/Animation/AnimGraphNode.h"
#include "Assets/AssetTypes/Animation/AnimationGraph/AnimationGraph.h"
#include "AnimGraphNode_SubGraph.generated.h"

namespace Lumina
{
    // One input a graph asks of whichever graph embeds it, saved on the Sub Graph node because pins are rebuilt on load.
    REFLECT()
    struct SAnimSubGraphPin
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FName Name;

        PROPERTY(Hidden)
        bool bPose = true;

        PROPERTY(Hidden)
        float Default = 0.0f;
    };

    REFLECT()
    class EDITOR_API CAnimGraphNode_InputPose : public CAnimGraphNode
    {
        GENERATED_BODY()
    public:

        FStringView GetNodeDisplayName() const override { return "Input Pose"; }
        FStringView GetNodeTooltip() const override { return "A pose this graph takes from the graph that embeds it through a Sub Graph node. On its own the graph sees the bind pose here."; }
        FFixedString GetNodeCategory() const override { return "Animation|Sub Graph"; }
        FString GetNodeTitleText() const override { return "Input " + InputName.ToString(); }

        void BuildNode() override;
        void GenerateBytecode(FAnimationGraphCompiler& Compiler) override;

        PROPERTY(Editable, Category = "Input", ToolTip = "The pin this input shows as on a Sub Graph node.")
        FName InputName = "Pose";

        CAnimGraphPin* PosePin = nullptr;
    };

    REFLECT()
    class EDITOR_API CAnimGraphNode_InputValue : public CAnimGraphNode
    {
        GENERATED_BODY()
    public:

        FStringView GetNodeDisplayName() const override { return "Input Value"; }
        FStringView GetNodeTooltip() const override { return "A number this graph takes from the graph that embeds it through a Sub Graph node. On its own the graph sees the default here."; }
        FFixedString GetNodeCategory() const override { return "Animation|Sub Graph"; }
        FString GetNodeTitleText() const override { return "Input " + InputName.ToString(); }

        void BuildNode() override;
        void GenerateBytecode(FAnimationGraphCompiler& Compiler) override;

        PROPERTY(Editable, Category = "Input", ToolTip = "The pin this input shows as on a Sub Graph node.")
        FName InputName = "Value";

        PROPERTY(Editable, Category = "Input", ToolTip = "Used when the Sub Graph node leaves the pin unwired and unedited.")
        float DefaultValue = 0.0f;

        CAnimGraphPin* ValuePin = nullptr;
    };

    // Runs another animation graph in place, its Input nodes becoming this node's pins.
    REFLECT()
    class EDITOR_API CAnimGraphNode_SubGraph : public CAnimGraphNode
    {
        GENERATED_BODY()
    public:

        FStringView GetNodeDisplayName() const override { return "Sub Graph"; }
        FStringView GetNodeTooltip() const override { return "Runs another animation graph here and outputs its pose. The other graph's Input Pose and Input Value nodes show as pins, and its bones resolve by name on this graph's skeleton."; }
        FFixedString GetNodeCategory() const override { return "Animation|Sub Graph"; }
        uint32 GetNodeTitleColor() const override { return IM_COL32(80, 110, 170, 255); }
        FString GetNodeTitleText() const override;

        void BuildNode() override;
        void GenerateBytecode(FAnimationGraphCompiler& Compiler) override;

        // Brings the pins in line with the embedded graph's inputs, keeping wires whose pin kept its name.
        bool SyncPins();

        PROPERTY(Editable, Category = "Sub Graph", ToolTip = "The animation graph to run here.")
        TStrongObjectPtr<CAnimationGraph> Graph;

        PROPERTY(Hidden)
        TVector<SAnimSubGraphPin> Pins;

        CAnimGraphPin* PoseOutPin = nullptr;
    };
}
