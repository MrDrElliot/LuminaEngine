#pragma once

#include "Containers/Function.h"
#include "Containers/String.h"
#include "Containers/StringView.h"
#include "Containers/Vector.h"

namespace Lumina
{
    class CPrefab;
    class IEditorToolContext;
}

namespace Lumina::AssetOps
{
    struct FDeleteAssetResult
    {
        bool    bDeleted = false;
        FString Error;
    };

    struct FPathOpResult
    {
        bool    bSucceeded = false;
        FString Error;

        // More than one only for a folder, which relocates every asset identity beneath it.
        uint32  AssetsRelocated = 0;

        NODISCARD static FPathOpResult Ok(uint32 Relocated = 0)
        {
            FPathOpResult Result;
            Result.bSucceeded     = true;
            Result.AssetsRelocated = Relocated;
            return Result;
        }

        NODISCARD static FPathOpResult Fail(FString InError)
        {
            FPathOpResult Result;
            Result.Error = Move(InError);
            return Result;
        }
    };


    // Every file at or under VirtualPath that is read-only on disk, which move, rename and delete leave alone.
    NODISCARD EDITOR_API TVector<FString> FindReadOnlyFiles(FStringView VirtualPath);

    // A single path segment every platform accepts, with no separator that would turn a rename into a move into a folder.
    NODISCARD EDITOR_API bool IsValidLeafName(FStringView Name, FString* OutReason = nullptr);

    // The prefabs that are variants of the prefab at AssetPath or nest it, comma separated, or empty when nothing does.
    NODISCARD EDITOR_API FString FindDependentPrefabs(FStringView AssetPath);

    // Why Prefab cannot be written from outside its own editor right now, or empty when it can.
    NODISCARD EDITOR_API FString FindPrefabEditRefusal(CPrefab& Prefab);

    // Runs Edit over Prefab's data, saves it and brings its placed copies and variants along. The edit stays in memory when the save fails.
    EDITOR_API bool EditPrefab(CPrefab& Prefab, const TFunction<void()>& Edit, FString& OutError);

    // Rename and move are one operation, since both only change the full path, and a world's entity files follow it.
    NODISCARD EDITOR_API FPathOpResult MovePath(FStringView OldPath, FStringView NewPath);

    NODISCARD EDITOR_API FPathOpResult CreateFolder(FStringView VirtualPath);

    NODISCARD EDITOR_API bool IsAnyWorldPlayingOrSimulating();

    NODISCARD EDITOR_API bool IsLoadedWorldAsset(FStringView AssetPath);

    // Destroys one .lasset after its prefab instances and editor, taking a world's entity files with it. Not undoable.
    NODISCARD EDITOR_API FDeleteAssetResult DeleteAsset(FStringView AssetPath, IEditorToolContext* Context);
}
