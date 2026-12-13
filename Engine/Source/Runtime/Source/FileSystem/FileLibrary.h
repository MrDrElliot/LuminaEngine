#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "FileLibrary.generated.h"

namespace Lumina
{
    /** Reads through the virtual file system, so a /Game path finds loose files in the editor and the pak in a packaged game. */
    namespace FileSystem
    {
        /** True when the virtual path names a file, such as /Game/Data/Items.json. */
        FUNCTION()
        RUNTIME_API bool FileExists(const FString& Path);

        /** The file's bytes, or nothing when it does not exist. */
        FUNCTION()
        RUNTIME_API void ReadFileBytes(const FString& Path, TVector<uint8>& Out);

        /** The file as UTF-8 text, or an empty string when it does not exist. */
        FUNCTION()
        RUNTIME_API FString ReadFileText(const FString& Path);
    }
}
