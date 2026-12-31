#pragma once

#include <string_view>
#include "Containers/String.h"
#include "Core/Templates/Optional.h"

// Changes to single elements of a page that leave the rest of its text the way somebody wrote it. An element is named by the byte its tag starts at.
namespace Lumina::RmlEditing
{
    // Replaces the bytes from From up to To.
    struct FChange
    {
        size_t  From = 0;
        size_t  To = 0;
        FString Text;
    };

    // The bytes an element takes up, its closing tag included.
    struct FSpan
    {
        size_t From = 0;
        size_t To = 0;
    };

    // Without a value these take it off. Nothing comes back when there is nothing to change.
    EDITOR_API TOptional<FChange> SetAttribute(std::string_view Text, size_t Tag, FStringView Name, TOptional<FStringView> Value);
    EDITOR_API TOptional<FChange> SetStyle(std::string_view Text, size_t Tag, FStringView Property, TOptional<FStringView> Value);
    EDITOR_API TOptional<FChange> SetClass(std::string_view Text, size_t Tag, FStringView Name, bool bOn);

    // These keep to whole lines when the element has its lines to itself.
    EDITOR_API FChange Duplicate(std::string_view Text, FSpan Element);
    EDITOR_API FChange Remove(std::string_view Text, FSpan Element);
    // First has to come before Second.
    EDITOR_API FChange Swap(std::string_view Text, FSpan First, FSpan Second);

    // Where a place in a text went when the text was changed, or nothing when it was in the middle of the change.
    EDITOR_API TOptional<size_t> Follow(std::string_view Before, std::string_view After, size_t Place);
}
