#pragma once

#include <stdexcept>

#include "Agent/AgentToolset.h"
#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"
#include "MCPDataTableTools.h"

#include "MCPTestToolset.generated.h"

namespace Lumina
{
    // Tools only the MCP server tests register, which a running editor never finds.
    REFLECT(NoCSharp)
    class CMcpTestToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // Echoes Value.
        FUNCTION(ReadOnly, AnyThread)
        static FString Echo(const SSetRowPropertyParams& Params, SRowPropertyResult& Result)
        {
            Result.Current = Params.Value;
            return {};
        }

        // Always fails.
        FUNCTION(AnyThread)
        static FString Fails(const FString& Name)
        {
            return "broken on purpose";
        }

        // Always throws.
        FUNCTION(AnyThread)
        static FString Throws()
        {
            throw std::runtime_error("kaboom");
        }
    };
}
