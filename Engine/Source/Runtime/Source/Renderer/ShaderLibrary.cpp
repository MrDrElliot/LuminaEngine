#include "RuntimePCH.h"
#include "Containers/Algorithm.h"
#include "ShaderLibrary.h"
#include "ShaderCompiler.h"
#include "ShaderPaths.h"
#include "SpirvStrip.h"
#include "Core/CommandLine/CommandLine.h"
#include "FileSystem/FileSystem.h"
#include "Memory/Memcpy.h"
#include "Memory/Memory.h"
#include "Memory/MemoryTracking.h"

namespace Lumina
{
    static uint64 EntryHash(const FName& Path, TSpan<const FString> Defines)
    {
        uint64 Hash = Path.Hash();
        for (const FString& Define : Defines)
        {
            Hash::HashCombine(Hash, Define);
        }
        return Hash;
    }

    // Salted so a content hash cannot land on the small integers named shaders produce.
    static uint64 SpirvContentHash(ERHIShaderType Type, TSpan<const uint32> Spirv)
    {
        uint64 Hash = 0x9E3779B97F4A7C15ull ^ (uint64)Type;
        for (uint32 Word : Spirv)
        {
            Hash ^= (uint64)Word;
            Hash *= 0x100000001B3ull;
        }
        return Hash;
    }

    FShaderLibrary::FShaderLibrary()
        : bKeepRawDebugInfo(Global::GCommandLine != nullptr && Global::GCommandLine->Has("shaderdebuginfo"))
    {
    }

    FShaderLibrary::~FShaderLibrary() = default;

    FShaderH FShaderLibrary::FindOrCreate(uint64 Hash)
    {
        auto It = HandlesByHash.Find(Hash);
        if (It != nullptr)
        {
            if (Entries.IsLive(*It))
            {
                return (*It);
            }
            // The slot was released since this hash was interned, so mint a fresh entry.
            HandlesByHash.Remove(Hash);
        }

        const FShaderH Handle = Entries.Emplace();
        FShaderEntry& Entry   = Entries[Handle];
        Entry.ID       = NextID++;
        Entry.MapHash  = Hash;
        HandlesByHash.TryAdd(Hash, Handle);
        return Handle;
    }

    const FShaderEntry* FShaderLibrary::Resolve(FShaderH Handle)
    {
        FShaderLibrary* Library = Global::GShaderLibrary;
        if (Library == nullptr)
        {
            return nullptr;
        }
        return Library->Entries.TryGet(Handle);
    }

    FShaderH FShaderLibrary::FindByContent(uint64 ContentHash)
    {
        FShaderLibrary* Library = Global::GShaderLibrary;
        if (Library == nullptr)
        {
            return FShaderH();
        }

        FScopeLock Lock(Library->Mutex);
        const FShaderH* Handle = Library->HandlesByContent.Find(ContentHash);
        const FShaderEntry* Entry = Handle != nullptr ? Library->Entries.TryGet(*Handle) : nullptr;
        return Entry != nullptr && Entry->IsValid() && Entry->ContentHash == ContentHash ? *Handle : FShaderH();
    }

    void FShaderLibrary::IndexContent(FShaderH Handle, FShaderEntry& Entry, uint64 ContentHash)
    {
        if (const FShaderH* Old = HandlesByContent.Find(Entry.ContentHash); Old != nullptr && *Old == Handle)
        {
            HandlesByContent.Remove(Entry.ContentHash);
        }
        Entry.ContentHash = ContentHash;
        // The first entry to ship this bytecode keeps it, since two defines can compile to identical code.
        HandlesByContent.TryAdd(ContentHash, Handle);
    }

    void FShaderLibrary::AddRef(FShaderH Handle)
    {
        FShaderLibrary* Library = Global::GShaderLibrary;
        if (Library == nullptr)
        {
            return;
        }

        FScopeLock Lock(Library->Mutex);
        if (FShaderEntry* Entry = Library->Entries.TryGet(Handle))
        {
            ++Entry->RefCount;
        }
    }

    void FShaderLibrary::Release(FShaderH Handle)
    {
        FShaderLibrary* Library = Global::GShaderLibrary;
        if (Library == nullptr)
        {
            return;
        }

        FScopeLock Lock(Library->Mutex);
        FShaderEntry* Entry = Library->Entries.TryGet(Handle);
        if (Entry == nullptr || Entry->RefCount == 0)
        {
            return;
        }

        if (--Entry->RefCount == 0)
        {
            // Queued rather than freed, since handles are dereferenced lock-free off the render thread.
            Library->PendingRelease.Add(Handle);
        }
    }

    void FShaderLibrary::FlushPendingReleases()
    {
        FShaderLibrary* Library = Global::GShaderLibrary;
        if (Library == nullptr)
        {
            return;
        }

        static thread_local TVector<FShaderH> Ready;
        Ready.Reset();
        {
            FScopeLock Lock(Library->Mutex);

            // Swapping a cleared buffer in keeps the pending list's capacity instead of dropping it.
            swap(Ready, Library->PendingRelease);
        }

        for (FShaderH Handle : Ready)
        {
            uint64 MapHash = 0;
            uint64 ContentHash = 0;
            {
                FScopeLock Lock(Library->Mutex);
                FShaderEntry* Entry = Library->Entries.TryGet(Handle);

                // Re-acquired between Release and here by an identical recompile, so it is live again.
                if (Entry == nullptr || Entry->RefCount != 0)
                {
                    continue;
                }
                MapHash = Entry->MapHash;
                ContentHash = Entry->ContentHash;
            }

            {
                FScopeLock Lock(Library->Mutex);
                auto It = Library->HandlesByHash.Find(MapHash);
                if (It != nullptr && It->Handle == Handle.Handle)
                {
                    Library->HandlesByHash.Remove(MapHash);
                }
                auto ContentIt = Library->HandlesByContent.Find(ContentHash);
                if (ContentIt != nullptr && ContentIt->Handle == Handle.Handle)
                {
                    Library->HandlesByContent.Remove(ContentHash);
                }
            }

            // Bumps the slot generation, which is what makes every outstanding weak handle resolve to null.
            Library->Entries.Erase(Handle);
        }
    }

    FName FShaderLibrary::CanonicalPath(const FName& NameOrPath)
    {
        const char* Str = *NameOrPath;
        if (Str == nullptr || Str[0] == '\0' || Str[0] == '/')
        {
            // Already a full virtual path (or nothing to resolve).
            return NameOrPath;
        }

        // A packaged build strips the source tree, so the name index is its only mapping.
        if (FShaderLibrary* Library = Global::GShaderLibrary)
        {
            FScopeLock Lock(Library->Mutex);
            auto It = Library->PathsByName.Find(NameOrPath);
            if (It != nullptr)
            {
                return (*It);
            }
        }

        const FString Resolved = Shaders::Resolve(FStringView(Str));

        // Slang still resolves a bare module name, so this degrades to a compile attempt.
        return Resolved.IsEmpty() ? NameOrPath : FName(Resolved);
    }

    void FShaderLibrary::IndexShaderName(const FName& Path)
    {
        const FStringView FullPath(*Path);
        const FStringView File = VFS::FileName(FullPath);
        if (File.IsEmpty() || File.Len() == FullPath.Len())
        {
            return;   // not a path, so there is nothing to index it under
        }

        const FName Name(File);
        auto It = PathsByName.Find(Name);
        if (It == nullptr)
        {
            PathsByName.TryAdd(Name, Path);
            return;
        }

        if ((*It) != Path)
        {
            LOG_WARN("Two shader roots ship '{}' ('{}' and '{}'). The first wins by name; request the "
                     "other by its full virtual path.", Name, (*It), Path);
        }
    }

    FShaderH FShaderLibrary::Get(const FName& NameOrPath, TSpan<const FString> Defines)
    {
        LUMINA_MEMORY_SCOPE("Shaders");
        FShaderLibrary* Library = Global::GShaderLibrary;

        // Two roots shipping the same file name stay distinct rather than overwriting each other.
        const FName Path  = CanonicalPath(NameOrPath);
        const uint64 Hash = EntryHash(Path, Defines);

        {
            FScopeLock Lock(Library->Mutex);
            const FShaderH Handle = Library->FindOrCreate(Hash);
            FShaderEntry& Entry   = Library->Entries[Handle];
            if (Entry.IsValid())
            {
                // Engine shaders are process-lifetime, which keeps them out of the release queue entirely.
                ++Entry.RefCount;
                return Handle;
            }
            if (Entry.Path.IsNone())
            {
                Entry.Path = Path;
                Entry.Defines = TVector<FString>(Defines.begin(), Defines.end());
            }
        }

#if USING(WITH_EDITOR)
        const TVector<FString> Requested(Defines.begin(), Defines.end());
        if (!Requested.IsEmpty() && !Algo::Contains(Shaders::GetVariants(*Path), Requested))
        {
            LOG_ERROR("Shader '{}' was requested with the define '{}', but its //@variants line does not list that, so a cook would leave it out.", Path, Requested[0]);
        }
#endif

        FShaderCompileOptions Options;
        Options.bGenerateReflectionData = true;
        Options.MacroDefinitions = TVector<FString>(Defines.begin(), Defines.end());
        FShaderCompileWaiter Waiter;
        Global::GShaderCompiler->CompileShaderPath(FString(*Path), Options, [](const FShaderHeader& Header)
        {
            Commit(Header);
        }, Waiter.Track());
        Waiter.Wait();

        FScopeLock Lock(Library->Mutex);
        const FShaderH Handle = Library->FindOrCreate(Hash);
        ++Library->Entries[Handle].RefCount;
        return Handle;
    }

#if USING(WITH_EDITOR)
    static void ScanSpirvLocalArrays(TSpan<const uint32> Spirv, uint32& OutCount, uint32& OutScalars)
    {
        OutCount   = 0;
        OutScalars = 0;

        // Magic + 4 header words. Anything shorter is not a module we can walk.
        constexpr uint32 kSpirvMagic = 0x07230203u;
        if (Spirv.Num() < 5 || Spirv[0] != kSpirvMagic)
        {
            return;
        }

        constexpr uint32 kOpTypeInt     = 21;
        constexpr uint32 kOpTypeFloat   = 22;
        constexpr uint32 kOpTypeVector  = 23;
        constexpr uint32 kOpTypeMatrix  = 24;
        constexpr uint32 kOpTypeArray   = 28;
        constexpr uint32 kOpTypePointer = 32;
        constexpr uint32 kOpConstant    = 43;
        constexpr uint32 kOpVariable    = 59;
        constexpr uint32 kStorageFunction = 7;

        // Result-id keyed side tables. Ids are dense and bounded by the header's id bound (word 3).
        const uint32 IdBound = Spirv[3];
        if (IdBound == 0 || IdBound > (1u << 22))
        {
            return;   // implausible bound; refuse rather than allocate wildly
        }

        TVector<uint32> ScalarsOfType(IdBound, 0);   // scalar slots a type occupies (0 = unknown/not counted)
        TVector<uint32> ConstantValue(IdBound, 0);
        TVector<uint8>  IsArrayType(IdBound, 0);
        TVector<uint32> PointeeOfPointer(IdBound, 0);
        TVector<uint8>  PointerIsFunction(IdBound, 0);

        for (int32 Word = 5; Word < Spirv.Num(); )
        {
            const uint32 Instruction = Spirv[Word];
            const uint32 WordCount   = Instruction >> 16;
            const uint32 Opcode      = Instruction & 0xFFFFu;

            // A zero word count would loop forever; a run past the end means the module is truncated.
            if (WordCount == 0 || Word + WordCount > static_cast<unsigned int>(Spirv.Num()))
            {
                break;
            }

            auto Arg = [&](uint32 N) -> uint32 { return (N < WordCount) ? Spirv[Word + N] : 0u; };
            auto InBounds = [&](uint32 Id) { return Id != 0 && Id < IdBound; };

            switch (Opcode)
            {
                case kOpTypeInt:
                case kOpTypeFloat:
                    if (InBounds(Arg(1))) { ScalarsOfType[Arg(1)] = 1; }
                    break;

                case kOpTypeVector:
                    // result, component type, count
                    if (InBounds(Arg(1))) { ScalarsOfType[Arg(1)] = Arg(3); }
                    break;

                case kOpTypeMatrix:
                    // result, column type, column count
                    if (InBounds(Arg(1)) && InBounds(Arg(2))) { ScalarsOfType[Arg(1)] = ScalarsOfType[Arg(2)] * Arg(3); }
                    break;

                case kOpConstant:
                    // result type, result, literal (only single-word literals matter for array lengths)
                    if (InBounds(Arg(2)) && WordCount >= 4) { ConstantValue[Arg(2)] = Arg(3); }
                    break;

                case kOpTypeArray:
                    // result, element type, length (an id referring to a constant)
                    if (InBounds(Arg(1)))
                    {
                        IsArrayType[Arg(1)] = 1;
                        const uint32 ElementScalars = InBounds(Arg(2)) ? ScalarsOfType[Arg(2)] : 0u;
                        const uint32 Length         = InBounds(Arg(3)) ? ConstantValue[Arg(3)]  : 0u;
                        ScalarsOfType[Arg(1)]       = ElementScalars * Length;
                    }
                    break;

                case kOpTypePointer:
                    // result, storage class, pointee type
                    if (InBounds(Arg(1)))
                    {
                        PointerIsFunction[Arg(1)] = (Arg(2) == kStorageFunction) ? 1u : 0u;
                        PointeeOfPointer[Arg(1)]  = Arg(3);
                    }
                    break;

                case kOpVariable:
                {
                    // result type (a pointer), result, storage class
                    const uint32 PointerType = Arg(1);
                    if (Arg(3) == kStorageFunction && InBounds(PointerType) && PointerIsFunction[PointerType])
                    {
                        const uint32 Pointee = PointeeOfPointer[PointerType];
                        if (InBounds(Pointee) && IsArrayType[Pointee])
                        {
                            OutCount   += 1;
                            OutScalars += ScalarsOfType[Pointee];
                        }
                    }
                    break;
                }

                default:
                    break;
            }

            Word += WordCount;
        }
    }

    FShaderEntry::FGPUStats FShaderLibrary::GetGPUStats(FShaderH Handle)
    {
        FScopeLock Lock(Global::GShaderLibrary->Mutex);
        const FShaderEntry* Entry = Global::GShaderLibrary->Entries.TryGet(Handle);
        return Entry != nullptr ? Entry->GPUStats : FShaderEntry::FGPUStats{};
    }

    bool FShaderLibrary::HasPipelineStats(FShaderH Handle)
    {
        FScopeLock Lock(Global::GShaderLibrary->Mutex);
        const FShaderEntry* Entry = Global::GShaderLibrary->Entries.TryGet(Handle);
        // Nothing to publish against; treat as done so callers skip the query.
        return Entry == nullptr || !Entry->GPUStats.Pipeline.IsEmpty();
    }

    void FShaderLibrary::PublishPipelineStats(FShaderH Handle, TVector<RHI::FPipelineStat>&& Stats)
    {
        if (Stats.IsEmpty())
        {
            return;
        }
        FScopeLock Lock(Global::GShaderLibrary->Mutex);
        if (FShaderEntry* Entry = Global::GShaderLibrary->Entries.TryGet(Handle))
        {
            Entry->GPUStats.Pipeline = Move(Stats);
        }
    }
#endif

    FShaderH FShaderLibrary::Commit(const FName& Key, ERHIShaderType Type, TSpan<const uint32> Spirv)
    {
        LUMINA_MEMORY_SCOPE("Shaders");
        FShaderLibrary* Library = Global::GShaderLibrary;

        // A headless process never built one, and materials still post-load there.
        if (Library == nullptr)
        {
            return FShaderH();
        }

        // Only a shader debugger reads the line tables, and they are a third of every material binary.
        TVector<uint32> Stripped;
        if (!Library->bKeepRawDebugInfo)
        {
            Stripped.Append(Spirv.begin(), Spirv.end());
            Lumina::Spirv::StripDebugInfo(Stripped);
            Spirv = TSpan<const uint32>(Stripped.GetData(), Stripped.Num());
        }

        FScopeLock Lock(Library->Mutex);

        // Content keying collapses identical geometry stages and stays safe across a recompile.
        const uint64 ContentHash = SpirvContentHash(Type, Spirv);

        uint64 Slot = ContentHash;
        if (auto It = Library->HandlesByHash.Find(ContentHash); It != nullptr)
        {
            if (const FShaderEntry* Existing = Library->Entries.TryGet(*It))
            {
                const bool bIdentical = Existing->Type == Type
                                     && Existing->Spirv.Num() == Spirv.Num()
                                     && Memory::Memcmp(Existing->Spirv.GetData(), Spirv.GetData(),
                                                       Spirv.Num() * sizeof(uint32)) == 0;
                if (bIdentical)
                {
                    // The bytecode is unchanged, so every pipeline built from this entry stays valid.
                    const FShaderH Handle = (*It);
                    ++Library->Entries[Handle].RefCount;
                    return Handle;
                }

                // A 64-bit collision. Fall back to the caller's name so the two can never alias.
                Slot = EntryHash(Key, {});
            }
        }

        const FShaderH Handle = Library->FindOrCreate(Slot);
        FShaderEntry& Entry   = Library->Entries[Handle];
        Entry.Path = Key;
        Entry.Type = Type;
        Entry.Spirv.Reset();
        Entry.Spirv.Append(Spirv.begin(), Spirv.end());
        Entry.Generation++;
        Library->IndexContent(Handle, Entry, ContentHash);
        ++Entry.RefCount;
#if USING(WITH_EDITOR)
        Entry.GPUStats.Pipeline.Reset();
        ScanSpirvLocalArrays(Spirv, Entry.GPUStats.LocalArrayCount, Entry.GPUStats.LocalArrayScalars);
#endif
        return Handle;
    }

    void FShaderLibrary::Commit(const FShaderHeader& Header)
    {
        LUMINA_MEMORY_SCOPE("Shaders");
        FShaderLibrary* Library = Global::GShaderLibrary;

        // Everything that walks the bytecode runs ahead of the lock, so shaders committing from many threads queue only for the table update.
        const FName Path(*Header.DebugName);
        const ERHIShaderType Type = Header.Reflection.ShaderType;
        const TSpan<const uint32> Words(Header.Binaries.GetData(), Header.Binaries.Num());
        const uint64 SlotHash    = EntryHash(Path, TSpan<const FString>(Header.Defines.GetData(), Header.Defines.Num()));
        const uint64 ContentHash = SpirvContentHash(Type, Words);
        TVector<uint32> Spirv = Header.Binaries;
#if USING(WITH_EDITOR)
        uint32 LocalArrayCount = 0;
        uint32 LocalArrayScalars = 0;
        ScanSpirvLocalArrays(Words, LocalArrayCount, LocalArrayScalars);
#endif

        FScopeLock Lock(Library->Mutex);

        const FShaderH Handle = Library->FindOrCreate(SlotHash);
        FShaderEntry& Entry   = Library->Entries[Handle];
        Entry.Path    = Path;
        Entry.Defines = Header.Defines;
        Entry.Type    = Type;
        Entry.Spirv   = Move(Spirv);
        Entry.Generation++;

        Library->IndexShaderName(Path);
        Library->IndexContent(Handle, Entry, ContentHash);
#if USING(WITH_EDITOR)
        Entry.GPUStats.Pipeline.Reset();
        Entry.GPUStats.LocalArrayCount   = LocalArrayCount;
        Entry.GPUStats.LocalArrayScalars = LocalArrayScalars;
#endif
    }
}
