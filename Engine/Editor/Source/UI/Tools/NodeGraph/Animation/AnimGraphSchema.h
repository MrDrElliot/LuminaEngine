#pragma once

#include "UI/Tools/NodeGraph/EdGraphSchema.h"

namespace Lumina
{
    // Declares one pin type per EAnimPinType, so a pin connects only to another of its own kind.
    struct FAnimGraphSchema : public FEdGraphSchema
    {
        FAnimGraphSchema();

        // Honors bAllowMultipleConnections so the State Machine's States pin can collect every state.
        bool AllowsMultipleConnections(CEdNodeGraphPin* InputPin) const override;
    };

    const FAnimGraphSchema& GetAnimGraphSchema();
}
