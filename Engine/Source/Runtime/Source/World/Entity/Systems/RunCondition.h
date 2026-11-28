#pragma once

#include "Containers/Function.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    namespace ECS
    {
        class FRegistry;
    }

    // What a run condition reads, the world's registry and the tick its system last finished at, as Bevy's conditions read last_run.
    struct FRunConditionContext
    {
        const ECS::FRegistry& Registry;
        uint32 LastRun = 0;
    };

    using FRunCondition = TFunction<bool(const FRunConditionContext&)>;

    // Bevy's not, and and or for run conditions.
    namespace RunConditions
    {
        inline FRunCondition Not(FRunCondition Inner)
        {
            return [Inner = Move(Inner)](const FRunConditionContext& Context) { return !Inner(Context); };
        }

        inline FRunCondition And(FRunCondition A, FRunCondition B)
        {
            return [A = Move(A), B = Move(B)](const FRunConditionContext& Context) { return A(Context) && B(Context); };
        }

        inline FRunCondition Or(FRunCondition A, FRunCondition B)
        {
            return [A = Move(A), B = Move(B)](const FRunConditionContext& Context) { return A(Context) || B(Context); };
        }
    }
}
