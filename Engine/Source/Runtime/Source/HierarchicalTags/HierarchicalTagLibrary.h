#pragma once

#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"
#include "HierarchicalTagLibrary.generated.h"

namespace Lumina
{
    // The process-global tag registry, while tags on an entity live on CWorld.
    namespace HierarchicalTags
    {
        // Interns the name and all of its ancestors, returning zero for an empty name.
        FUNCTION()
        RUNTIME_API uint32 RequestTag(const FString& Name);

        // Empty when the id names nothing.
        FUNCTION()
        RUNTIME_API FString GetTagName(uint32 TagId);

        // A matches B when A is B or a descendant of it.
        FUNCTION()
        RUNTIME_API bool Matches(uint32 A, uint32 B);

        FUNCTION()
        RUNTIME_API bool MatchesExact(uint32 A, uint32 B);

        // Zero at the root.
        FUNCTION()
        RUNTIME_API uint32 GetParent(uint32 TagId);

        FUNCTION()
        RUNTIME_API bool IsValidTag(uint32 TagId);
    }
}
