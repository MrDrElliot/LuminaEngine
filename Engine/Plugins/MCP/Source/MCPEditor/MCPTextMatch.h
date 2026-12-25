#pragma once

#include "Containers/String.h"
#include "Containers/StringView.h"

namespace Lumina::MCP
{
    // An empty needle matches everything, since a filter nobody set should not exclude anything.
    NODISCARD inline bool ContainsText(FStringView Haystack, const FString& Needle)
    {
        return Needle.IsEmpty() || Haystack.Find(FStringView(Needle)) != Constants::kIndexNone;
    }

    NODISCARD inline bool ContainsTextFold(FStringView Haystack, const FString& Needle)
    {
        for (int32 Start = 0; Start + Needle.Len() <= Haystack.Len(); ++Start)
        {
            if (EqualsIgnoreCase(Haystack.Mid(Start, Needle.Len()), FStringView(Needle)))
            {
                return true;
            }
        }

        return Needle.IsEmpty();
    }
}
