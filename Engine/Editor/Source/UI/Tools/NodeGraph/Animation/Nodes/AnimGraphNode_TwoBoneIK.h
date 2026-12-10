#pragma once

#include "UI/Tools/NodeGraph/Animation/AnimGraphNode.h"
#include "AnimGraphNode_TwoBoneIK.generated.h"

namespace Lumina
{
    // Analytical two-bone IK that rotates Root and Mid so End reaches a component-space target, with Pole picking the bend side.
    REFLECT()
    class CAnimGraphNode_TwoBoneIK : public CAnimGraphNode
    {
        GENERATED_BODY()
    public:

        FStringView GetNodeDisplayName() const override { return "Two-Bone IK"; }
        FStringView GetNodeTooltip() const override { return "Analytical IK for a 3-joint chain (e.g. shoulder/elbow/wrist or hip/knee/ankle)."; }
        FFixedString GetNodeCategory() const override { return "Animation|IK"; }
        uint32 GetNodeTitleColor() const override { return IM_COL32(160, 100, 60, 255); }

        void BuildNode() override;
        void GenerateBytecode(FAnimationGraphCompiler& Compiler) override;
        bool GetViewportTargetPins(CAnimGraphPin*& OutX, CAnimGraphPin*& OutY, CAnimGraphPin*& OutZ) const override { OutX = TargetXPin; OutY = TargetYPin; OutZ = TargetZPin; return true; }

        /** Root joint (e.g. shoulder, hip). */
        PROPERTY(Editable, Category = "Chain", Picker = "Bone")
        FName RootBone;

        /** Mid joint between Root and End (e.g. elbow, knee). Its parent must be Root. */
        PROPERTY(Editable, Category = "Chain", Picker = "Bone")
        FName MidBone;

        /** End / tip joint (e.g. wrist, ankle). Its parent must be Mid. */
        PROPERTY(Editable, Category = "Chain", Picker = "Bone")
        FName EndBone;

        /** Component-space "pole" point that picks the bend side of the chain
         *  (e.g. in front of the elbow). The chain bends toward this point. */
        PROPERTY(Editable, Category = "Pole")
        FVector3 PoleVector = FVector3(0.0f, 0.0f, 1.0f);

        CAnimGraphPin* PoseInPin = nullptr;
        CAnimGraphPin* AlphaPin = nullptr;
        CAnimGraphPin* TargetXPin = nullptr;
        CAnimGraphPin* TargetYPin = nullptr;
        CAnimGraphPin* TargetZPin = nullptr;
        CAnimGraphPin* PoseOutPin = nullptr;
    };
}
