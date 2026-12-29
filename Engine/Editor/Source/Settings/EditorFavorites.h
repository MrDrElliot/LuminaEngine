#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "ModuleAPI.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    class CStruct;
    class FProperty;
}

// What the user starred. Content is kept per project and properties per user, both in the editor's settings.
namespace Lumina::EditorFavorites
{
    NODISCARD EDITOR_API const TVector<FString>& GetPaths();
    NODISCARD EDITOR_API bool HasPath(FStringView VirtualPath);
    EDITOR_API void TogglePath(FStringView VirtualPath);

    // Follows a file or folder to its new place, along with every favorite inside it.
    EDITOR_API void OnPathMoved(FStringView OldPath, FStringView NewPath);

    // Kept by the type that declares the property, so starring it once covers every type deriving from it.
    NODISCARD EDITOR_API bool HasProperty(const FProperty& Property);
    EDITOR_API void ToggleProperty(const FProperty& Property);

    // Differs once a star is given or taken, so a panel knows when to lay its rows out again.
    NODISCARD EDITOR_API uint64 HashProperties();
}
