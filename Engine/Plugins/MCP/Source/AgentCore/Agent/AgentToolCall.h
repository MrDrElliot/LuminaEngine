#pragma once

#include "Agent/AgentTool.h"
#include "Agent/AgentToolSchema.h"
#include "Core/Json/Json.h"

namespace Lumina::Agent
{
    struct FToolCallResult
    {
        // Set when the arguments were refused before the tool ran, which a transport reports as a bad request.
        FString ArgumentError;

        // What the tool returned, empty when it succeeded.
        FString Failure;

        // The result as compact JSON, null when the tool failed.
        FJsonValue Structured;

        NODISCARD bool Failed() const { return !Failure.IsEmpty(); }
    };

    // Reads the arguments as the tool's schema describes them, runs it on the thread it asks for and writes its result.
    NODISCARD AGENTCORE_API FToolCallResult CallTool(const FTool& Tool, FJsonValue Arguments);

    // The JSON schema of the arguments object a tool takes.
    NODISCARD AGENTCORE_API FSchemaResult GenerateArgumentsSchema(const FTool& Tool);
}
