#pragma once
#include "EdGraphNode.h"
#include "Core/Object/ObjectMacros.h"
#include "EdNode_Reroute.generated.h"

namespace Lumina
{
    class CClass;
    class CEdNodeGraphPin;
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

        // Called from BuildNode at construction, so changing the return value afterward has no effect.
        virtual CClass* GetInputPinClass() const;
        virtual CClass* GetOutputPinClass() const;

        CEdNodeGraphPin* GetInputPin() const { return Input; }
        CEdNodeGraphPin* GetOutputPin() const { return Output; }

    protected:

        CEdNodeGraphPin* Input = nullptr;
        CEdNodeGraphPin* Output = nullptr;
    };
}
