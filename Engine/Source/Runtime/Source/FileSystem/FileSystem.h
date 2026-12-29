#pragma once

#include "FileInfo.h"
#include "IFileSystem.h"
#include "MemoryFileSystem.h"
#include "NativeFileSystem.h"
#include "Containers/Function.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Memory/SmartPtr.h"

namespace Lumina::VFS
{
    namespace Detail
    {
        RUNTIME_API void AddFileSystemImpl(const FFixedString& Alias, TSharedPtr<IFileSystem> System);
    }

    // Safe while other threads read, which carry on with what was mounted when they started.
    template<typename T, typename... TArgs>
    requires std::derived_from<T, IFileSystem> && std::constructible_from<T, FFixedString, TArgs...>
    T& Mount(const FFixedString& Alias, TArgs&&... Args)
    {
        const TSharedPtr<T> System = MakeShared<T>(Alias, Forward<TArgs>(Args)...);
        Detail::AddFileSystemImpl(Alias, System);
        return *System;
    }

    // Use before re-mounting a project-scoped alias, since the mount list is append-only and duplicates would stack.
    RUNTIME_API void Unmount(FStringView Alias);

    // Takes away one mount and leaves the others at its alias.
    RUNTIME_API void Unmount(const IFileSystem& System);

    // The info is the walk's own copy, so a callback that keeps it may move from it.
    RUNTIME_API void DirectoryIterator(FStringView Path, const TFunction<void(FFileInfo&)>& Callback);
    RUNTIME_API void RecursiveDirectoryIterator(FStringView Path, const TFunction<void(FFileInfo&)>& Callback);

    RUNTIME_API bool IsEmpty(FStringView Directory);
    RUNTIME_API FStringView RemoveExtension(FStringView Path);
    RUNTIME_API bool Rename(FStringView Old, FStringView New);
    RUNTIME_API FFixedString MakeUniqueFilePath(FStringView BasePath);
    RUNTIME_API FStringView Extension(FStringView Path);
    RUNTIME_API FStringView FileName(FStringView Path, bool bRemoveExtension = false);

    // The asset a package path names, which drops only .lasset because a dot inside an asset name is part of it.
    RUNTIME_API FStringView AssetName(FStringView PackagePath);
    RUNTIME_API bool Remove(FStringView Path);
    RUNTIME_API int64 Size(FStringView Path);
    RUNTIME_API bool RemoveAll(FStringView Path);
    RUNTIME_API FPathString ResolvePath(FStringView Path);
    RUNTIME_API bool DoesAliasExists(const FName& Alias);
    RUNTIME_API bool CreateDir(FStringView Path);
    RUNTIME_API bool IsUnderDirectory(FStringView Parent, FStringView Path);
    RUNTIME_API bool IsDirectory(FStringView Path);
    RUNTIME_API FStringView Parent(FStringView Path, bool bRemoveTrailingSlash = false);

    RUNTIME_API bool ReadFile(TVector<uint8>& Result, FStringView Path);
    RUNTIME_API bool ReadFile(TVector64<uint8>& Result, FStringView Path);
    RUNTIME_API bool ReadFile(FString& OutString, FStringView Path);

    /** Read [Offset, Offset + Size) of Path; clamped at EOF, so Result can be shorter than Size.
     *  False only when no mount could supply the file at all. */
    RUNTIME_API bool ReadFileRange(TVector<uint8>& Result, FStringView Path, int64 Offset, int64 Size);
    // The file's bytes without a copy, from disk or straight out of a pak. Not valid when it is missing or compressed in its pak.
    RUNTIME_API Filesystem::FMappedFile MapFile(FStringView Path);
    RUNTIME_API bool WriteFile(FStringView Path, FStringView Data);
    RUNTIME_API bool WriteFile(FStringView Path, TSpan<const uint8> Data);
    RUNTIME_API bool AtomicWriteFile(FStringView Path, TSpan<const uint8> Data);

    /** Crash-safe write of Prefix + [SrcSize bytes copied from SrcPath at SrcOffset] + Suffix, with the
     *  middle streamed in chunks rather than buffered. False means the backend cannot do it or the copy
     *  failed, and nothing was written -- callers must have a path that does not depend on it. */
    RUNTIME_API bool AtomicWriteFileSpliced(FStringView Path, TSpan<const uint8> Prefix,
                                            FStringView SrcPath, int64 SrcOffset, int64 SrcSize,
                                            TSpan<const uint8> Suffix);

    RUNTIME_API bool Exists(FStringView Path);

    // Whether the file is marked read-only on disk, which saving, renaming, moving and deleting refuse until it is made writable.
    RUNTIME_API bool IsReadOnlyOnDisk(FStringView Path);
    RUNTIME_API bool MakeWritable(FStringView Path);

    RUNTIME_API bool HasExtension(FStringView Path, FStringView Ext);

    // Slash-prefixed inputs are normalized as-is, otherwise matched against each native mount's BasePath, and no match returns the input.
    RUNTIME_API FFixedString ResolveToVirtualPath(FStringView InputPath);
}
