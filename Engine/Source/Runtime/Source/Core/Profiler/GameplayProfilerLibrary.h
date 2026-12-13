#pragma once

#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"
#include "GameplayProfilerLibrary.generated.h"

namespace Lumina
{
    /** Named CPU scopes for gameplay work, aggregated per name in the editor's profiler tool. */
    namespace GameplayProfiler
    {
        FUNCTION()
        RUNTIME_API void BeginScope(const FString& Name);

        // Interns a scope name once, so a hot sample opens by id without sending or copying its text.
        FUNCTION()
        RUNTIME_API int32 RegisterScope(const FString& Name);

        FUNCTION()
        RUNTIME_API void BeginRegisteredScope(int32 ScopeId);

        FUNCTION()
        RUNTIME_API void EndScope();

        /** False when nobody is recording, which is when a scope costs almost nothing. */
        FUNCTION()
        RUNTIME_API bool IsProfilerEnabled();
    }
}
