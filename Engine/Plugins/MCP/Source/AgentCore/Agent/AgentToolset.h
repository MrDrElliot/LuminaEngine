#pragma once

#include "Core/Object/Object.h"
#include "Core/Object/ObjectMacros.h"

#include "AgentToolset.generated.h"

namespace Lumina
{
    // Each static FUNCTION of a subclass is a tool, returning an empty string on success or the reason it failed.
    REFLECT()
    class AGENTCORE_API CAgentToolset : public CObject
    {
        GENERATED_BODY()
    };
}
