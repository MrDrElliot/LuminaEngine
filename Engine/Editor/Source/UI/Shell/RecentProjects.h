#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"

// The .lproject files opened lately, newest first, kept in the editor settings.
namespace Lumina::RecentProjects
{
    void Add(FStringView ProjectFile);
    void Remove(const FString& ProjectFile);

    // Those still on disk, dropping the rest from the settings so every list shows the same ones.
    NODISCARD TVector<FString> GetExisting();

    // The file name without its extension.
    NODISCARD FString GetDisplayName(const FString& ProjectFile);
}
