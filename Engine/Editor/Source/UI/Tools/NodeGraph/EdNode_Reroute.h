#pragma once
#include "EdGraphNode.h"
#include "Core/Object/ObjectMacros.h"
#include "EdNode_Reroute.generated.h"

namespace Lumina
{
    class CClass;
    class FEdNodeGraphPin;
}

namespace Lumina
{
    // Wire-passthrough node drawn as a dot, with virtual pin classes so derived graphs can swap in typed pins.
    REFLECT()
    class CEdNode_Reroute : public CEdGraphNode
    {
        GENERATED_BODY()
    public:

        void BuildNode() override;

        bool WantsTitlebar() const override { return false; }
        bool IsRerouteNode() const override { return true; }

        FStringView GetNodeDisplayName() const override { return "Reroute"; }
        FFixedString GetNodeCategory() const override { return "Utility"; }
        FStringView GetNodeTooltip() const override { return "Reroute -- visual wire passthrough."; }

        // Called from BuildNode, so a derived graph can hand back its own typed pins.
        virtual TUniquePtr<FEdNodeGraphPin> MakeInputPin() const;
        virtual TUniquePtr<FEdNodeGraphPin> MakeOutputPin() const;

        FEdNodeGraphPin* GetInputPin() const { return Input; }
        FEdNodeGraphPin* GetOutputPin() const { return Output; }

    protected:

        FEdNodeGraphPin* Input = nullptr;
        FEdNodeGraphPin* Output = nullptr;
    };
}
