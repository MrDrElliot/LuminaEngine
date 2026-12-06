#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"

// The mounts laid out like a project, with Content, Scripts and Shaders folders beneath one root.
namespace Lumina::MountRoots
{
    enum class EKind : uint8
    {
        Engine,
        Game,
        Plugin,
    };

    struct FRoot
    {
        FString Alias;
        FString Label;
        EKind   Kind = EKind::Game;
        // False for a plugin whose descriptor declares no content, so nothing walks it for assets.
        bool    bHasContent = true;
    };

    inline constexpr FStringView kEngineAlias = "/Engine/Resources";
    inline constexpr FStringView kGameAlias   = "/Game";
    inline constexpr FStringView kContent     = "Content";
    inline constexpr FStringView kScripts     = "Scripts";
    inline constexpr FStringView kShaders     = "Shaders";

    // The engine, the game, then every mounted plugin in load order.
    RUNTIME_API TVector<FRoot> Gather();

    // Each root's folder of this name as a virtual path, whether or not it exists on disk.
    RUNTIME_API TVector<FString> Folders(FStringView Folder);

    // The root a path lies under as a view into it, or empty for a path under none of them.
    RUNTIME_API FStringView RootOf(FStringView VirtualPath);

    // Whether the path is a root's folder of this name or anything beneath it.
    RUNTIME_API bool IsInFolder(FStringView VirtualPath, FStringView Folder);

    // A root and its Content and Scripts folders are what every other path hangs from, so none may be renamed or deleted.
    RUNTIME_API bool IsProtected(FStringView VirtualPath);
}
