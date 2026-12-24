#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"

namespace Lumina
{
    // The rows of one scene's outliner left open, by saved entity id and by folder id.
    struct FOutlinerOpenRows
    {
        TVector<FString>    Entities;
        TVector<uint32>     Folders;

        NODISCARD bool IsEmpty() const { return Entities.IsEmpty() && Folders.IsEmpty(); }
    };
}

namespace Lumina::OutlinerState
{
    // Kept beside the project's other local state, or empty when no project is open.
    NODISCARD EDITOR_API FString GetFilePath();

    NODISCARD EDITOR_API FOutlinerOpenRows Load(FStringView FilePath, FStringView Scene);

    // Replaces what the file holds for Scene and leaves every other scene as it was.
    EDITOR_API void Save(FStringView FilePath, FStringView Scene, const FOutlinerOpenRows& Rows);
}
