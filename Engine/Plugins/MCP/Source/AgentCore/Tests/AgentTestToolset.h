#pragma once

#include <stdexcept>

#include "Agent/AgentToolset.h"
#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"

#include "AgentTestToolset.generated.h"

namespace Lumina
{
    REFLECT()
    struct SAgentTestParams
    {
        GENERATED_BODY()

        PROPERTY()
        int32 Count = 3;

        PROPERTY(RawJson)
        FString Payload;
    };

    REFLECT()
    struct SAgentTestResult
    {
        GENERATED_BODY()

        PROPERTY()
        int32 Doubled = 0;

        PROPERTY()
        FString Payload;
    };

    // Tools the registry tests call.
    REFLECT(NoCSharp)
    class CAgentTestToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // Doubles Count and hands Payload back.
        FUNCTION(ReadOnly)
        static FString DoubleCount(const SAgentTestParams& Params, SAgentTestResult& Result)
        {
            Result.Doubled = Params.Count * 2;
            Result.Payload = Params.Payload;
            return {};
        }

        // Repeats Text Times times.
        FUNCTION(ReadOnly, AnyThread)
        static FString Repeat(const FString& Text, FString& Repeated, int32& Length, int32 Times = 2)
        {
            for (int32 Index = 0; Index < Times; ++Index)
            {
                Repeated += Text;
            }
            Length = Repeated.Len();
            return {};
        }

        // Fails with Reason.
        FUNCTION(AnyThread)
        static FString Fail(const FString& Reason)
        {
            return Reason;
        }

        // Throws.
        FUNCTION(AnyThread)
        static FString Throw()
        {
            throw std::runtime_error("kaboom");
        }

        // Refused, since a tool has to name its failure.
        FUNCTION()
        static void ReturnsNothing() {}

        // Refused, since a tool has no object to run on.
        FUNCTION()
        FString NotStatic() const { return {}; }
    };

    // Tools named without a prefix.
    REFLECT(NoCSharp, TopLevel)
    class CAgentTopLevelTestToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // Answers.
        FUNCTION(ReadOnly, AnyThread)
        static FString Ping(bool& bPong)
        {
            bPong = true;
            return {};
        }
    };
}
