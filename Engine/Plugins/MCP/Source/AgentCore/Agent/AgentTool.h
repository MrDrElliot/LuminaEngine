#pragma once

#include "Containers/String.h"
#include "Core/Object/Class.h"

namespace Lumina::Agent
{
    enum class EToolEffect : uint8
    {
        // Reads editor state and changes nothing, so it is safe to run without a transaction.
        ReadOnly,

        // Changes editor state, so the caller wraps it in a transaction and a read-only mode can refuse it.
        Mutating,
    };

    enum class EToolThread : uint8
    {
        // Touches the world, the renderer or CObjects, so it has to run where those are safe.
        GameThread,

        // Reaches nothing the game thread owns, so it can answer straight from the calling thread.
        Any,
    };

    // One static function of a CAgentToolset, as the registry found it.
    struct FTool
    {
        FString Owner;
        FString Name;
        FString Description;

        const FFunction* Function = nullptr;

        // Set only when one struct parameter carries every argument, whose fields are then the arguments.
        CStruct* ParamsType = nullptr;

        // Set only when one struct out parameter is the whole result.
        CStruct* ResultType = nullptr;

        EToolEffect Effect = EToolEffect::ReadOnly;
        EToolThread Thread = EToolThread::GameThread;
    };
}
