#pragma once

#include "UI/Tools/NodeGraph/Animation/AnimGraphNode.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "AnimGraphNode_BlendSpace.generated.h"

namespace Lumina
{
    class CBlendSpace;

    // Samples a blend space with one playback phase shared across clips, so different lengths stay stride-aligned.
    REFLECT()
    class CAnimGraphNode_BlendSpace : public CAnimGraphNode
    {
        GENERATED_BODY()
    public:

        FStringView GetNodeDisplayName() const override { return "Blend Space"; }
        FStringView GetNodeTooltip() const override { return "Blends between animation clips placed in a 1D or 2D value space."; }

        void BuildNode() override;
        void GenerateBytecode(FAnimationGraphCompiler& Compiler) override;
        bool HasPreview() const override { return BlendSpace.IsValid(); }
        void DrawPreview(const FAnimGraphDebugView* View) override;

        /** Blend space sampled by this node. */
        PROPERTY(Editable, Category = "Animation")
        TStrongObjectPtr<CBlendSpace> BlendSpace;

        FAnimGraphPin* BlendSpacePin = nullptr;
        FAnimGraphPin* XPin = nullptr;
        FAnimGraphPin* YPin = nullptr;
        FAnimGraphPin* SpeedPin = nullptr;
        FAnimGraphPin* StartPositionPin = nullptr;
        FAnimGraphPin* PosePin = nullptr;
    };
}
