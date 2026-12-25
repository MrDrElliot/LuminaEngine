#include "RuntimePCH.h"
#include "ShaderCache.h"
#include "SpirvStrip.h"
#include "RenderResource.h"
#include "Core/Engine/Engine.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "FileSystem/FileSystem.h"
#include "Memory/MemoryTracking.h"
#include "Paths/Paths.h"
#include "slang-tag-version.h"

namespace Lumina::FShaderCache
{
    namespace
    {
        FArchive& SerializeBinding(FArchive& Ar, FShaderBinding& B)
        {
            Ar << B.Name;
            Ar << B.Set;
            Ar << B.Binding;
            Ar << B.Size;
            uint8 TypeRaw = (uint8)B.Type;
            Ar << TypeRaw;
            B.Type = (ERHIBindingResourceType)TypeRaw;
            return Ar;
        }

        FArchive& SerializeReflection(FArchive& Ar, FShaderReflection& R)
        {
            uint8 StageRaw = (uint8)R.ShaderType;
            Ar << StageRaw;
            R.ShaderType = (ERHIShaderType)StageRaw;

            size_t Count = Ar.IsReading() ? 0 : R.Bindings.Num();
            Ar << Count;
            if (Ar.IsReading())
            {
                R.Bindings.Reset();
                if (!Ar.CanHoldCount(Count))
                {
                    Ar.SetHasError(true);
                    return Ar;
                }
                R.Bindings.SetNum(IntCastChecked<int32>(Count));
            }
            for (int32 i = 0, Limit = IntCastChecked<int32>(Count); i < Limit && !Ar.HasError(); ++i)
            {
                SerializeBinding(Ar, R.Bindings[i]);
            }
            return Ar;
        }

        FArchive& SerializeDescription(FArchive& Ar, FShaderHeader& H)
        {
            Ar << H.DebugName;
            Ar << H.Defines;
            Ar << H.Hash;
            SerializeReflection(Ar, H.Reflection);
            return Ar;
        }

        FString JoinSortedDefines(const TVector<FString>& Defines)
        {
            TVector<FString> Sorted(Defines.begin(), Defines.end());
            Algo::Sort(Sorted);
            FString Joined;
            for (const FString& D : Sorted)
            {
                Joined += D;
                Joined += '\n';
            }
            return Joined;
        }

        FString ResolveInclude(FStringView Token, bool bIsImport, FStringView IncludingDir, const TVector<FString>& SearchRoots)
        {
            FString Candidate;
            if (bIsImport)
            {
                // import path uses dots; map to slashes + .slang.
                Candidate = FStringView(Token.GetData(), Token.Len());
                for (char& C : Candidate)
                {
                    if (C == '.')
                    {
                        C = '/';
                    }
                }
                Candidate += ".slang";
            }
            else
            {
                Candidate = FStringView(Token.GetData(), Token.Len());
            }
            
            if (!IncludingDir.IsEmpty())
            {
                FString Sibling(IncludingDir.GetData(), IncludingDir.Len());
                if (!Sibling.IsEmpty() && Sibling.Last() != '/')
                {
                    Sibling += '/';
                }
                Sibling += Candidate;
                if (VFS::Exists(Sibling))
                {
                    return Sibling;
                }
            }

            for (const FString& SearchRoot : SearchRoots)
            {
                FString Root = SearchRoot;
                if (!Root.IsEmpty() && Root.Last() != '/')
                {
                    Root += '/';
                }
                Root += Candidate;
                if (VFS::Exists(Root))
                {
                    return Root;
                }
            }
            return {};
        }

        FStringView ParentDir(FStringView Path)
        {
            int32 Slash = Path.FindLastOf('/');
            if (Slash == Constants::kIndexNone)
            {
                return {};
            }
            return Path.Mid(0, Slash);
        }

        bool GatherSourceHash(FStringView VirtualPath, const TVector<FString>& SearchRoots, THashSet<FString>& Visited, uint64& Hash);

        void GatherIncludeHashes(const FString& Source, FStringView Dir, const TVector<FString>& SearchRoots, THashSet<FString>& Visited, uint64& Hash)
        {
            // Walk lines; cheap enough for shader sizes and keeps us off a regex dep.
            int32 Pos = 0;
            while (Pos < Source.Len())
            {
                int32 LineEnd = Source.Find('\n', Pos);
                if (LineEnd == Constants::kIndexNone) LineEnd = Source.Len();
                FStringView Line(Source.GetData() + Pos, LineEnd - Pos);
                Pos = LineEnd + 1;

                // Skip leading whitespace.
                int32 i = 0;
                while (i < Line.Len() && (Line[i] == ' ' || Line[i] == '\t')) ++i;
                if (i >= Line.Len()) continue;

                FStringView Trim = Line.Mid(i);

                if (Trim.Len() > 7 && Trim.Mid(0, 7) == "import ")
                {
                    // The import statement form, a keyword followed by a dotted module name.
                    int32 j = 7;
                    while (j < Trim.Len() && (Trim[j] == ' ' || Trim[j] == '\t')) ++j;
                    int32 Start = j;
                    while (j < Trim.Len() && Trim[j] != ';' && Trim[j] != ' ' && Trim[j] != '\t' && Trim[j] != '\r') ++j;
                    if (j > Start)
                    {
                        FStringView Name = Trim.Mid(Start, j - Start);
                        FString Resolved = ResolveInclude(Name, true, Dir, SearchRoots);
                        if (!Resolved.IsEmpty())
                        {
                            GatherSourceHash(Resolved, SearchRoots, Visited, Hash);
                        }
                    }
                }
                else if (Trim.Len() > 9 && Trim.Mid(0, 8) == "#include")
                {
                    int32 Quote = Trim.Find('"', 8);
                    if (Quote != Constants::kIndexNone)
                    {
                        int32 Close = Trim.Find('"', Quote + 1);
                        if (Close != Constants::kIndexNone)
                        {
                            FStringView Name = Trim.Mid(Quote + 1, Close - Quote - 1);
                            FString Resolved = ResolveInclude(Name, false, Dir, SearchRoots);
                            if (!Resolved.IsEmpty())
                            {
                                GatherSourceHash(Resolved, SearchRoots, Visited, Hash);
                            }
                        }
                    }
                }
            }

        }

        // False when the file could not be read, and the caller turns that into do-not-cache.
        bool GatherSourceHash(FStringView VirtualPath, const TVector<FString>& SearchRoots, THashSet<FString>& Visited, uint64& Hash)
        {
            FString PathStr(VirtualPath.GetData(), VirtualPath.Len());
            if (Visited.Contains(PathStr))
            {
                return true;
            }
            Visited.Add(PathStr);

            FString Source;
            if (!VFS::ReadFile(Source, VirtualPath))
            {
                return false;
            }

            Hash = Containers::CombineHash(Hash, Hash::GetHash64(Source));

            // An unresolved include is not fatal, since Slang may still find it and only the root matters.
            GatherIncludeHashes(Source, ParentDir(VirtualPath), SearchRoots, Visited, Hash);
            return true;
        }
    }

    uint64 GetCompilerSeed()
    {
        uint64 Seed = (uint64)kShaderCacheVersion;
        Seed = Containers::CombineHash(Seed, Hash::GetHash64(SLANG_TAG_VERSION));
        return Seed;
    }

    uint64 MakeFileKey(FStringView ShaderVirtualPath, const TVector<FString>& Defines, const TVector<FString>& SearchRoots, FStringView EntryPoint)
    {
        uint64 Key = GetCompilerSeed();
        Key = Containers::CombineHash(Key, Hash::GetHash64(ShaderVirtualPath));
        Key = Containers::CombineHash(Key, Hash::GetHash64(JoinSortedDefines(Defines)));
        Key = Containers::CombineHash(Key, Hash::GetHash64(EntryPoint));

        THashSet<FString> Visited;
        return GatherSourceHash(ShaderVirtualPath, SearchRoots, Visited, Key) ? Math::Max<uint64>(Key, 1) : 0;
    }

    uint64 MakeSourceKey(FStringView Source, const TVector<FString>& Defines, const TVector<FString>& SearchRoots, FStringView TemplateVirtualPath, FStringView EntryPoint)
    {
        // Without the template a relative include cannot resolve, so an edited header would not invalidate.
        if (TemplateVirtualPath.IsEmpty())
        {
            return 0;
        }

        const FString SourceText(Source);
        uint64 Key = GetCompilerSeed();
        Key = Containers::CombineHash(Key, Hash::GetHash64(JoinSortedDefines(Defines)));
        Key = Containers::CombineHash(Key, Hash::GetHash64(SourceText));
        Key = Containers::CombineHash(Key, Hash::GetHash64(EntryPoint));

        THashSet<FString> Visited;
        GatherIncludeHashes(SourceText, ParentDir(TemplateVirtualPath), SearchRoots, Visited, Key);
        return Math::Max<uint64>(Key, 1);
    }

    FString GetCookedPath(uint64 Key)
    {
        return Format("/Engine/ShaderCache/{:016x}.lsc", Key);
    }

    bool Load(uint64 Key, FShaderHeader& OutHeader)
    {
        LUMINA_MEMORY_SCOPE("Shaders");
        if (Key == 0)
        {
            return false;
        }

        OutHeader.CacheKey = Key;
        if (Paths::IsPackagedGame())
        {
            TVector<uint8> Bytes;
            const FString Path = GetCookedPath(Key);
            if (!VFS::Exists(Path) || !VFS::ReadFile(Bytes, Path))
            {
                return false;
            }
            FMemoryReader Reader(Bytes);
            SerializeDescription(Reader, OutHeader);
            Reader << OutHeader.Binaries;
            return !Reader.HasError();
        }

        // A test host runs without an engine, and it simply compiles every time.
        FDerivedShaders Stored;
        if (Global::GEngine == nullptr || !Global::GEngine->GetDerivedData().Load(Key, Stored) || Stored.Modules.Num() != 1)
        {
            return false;
        }
        FMemoryReader Reader(Stored.Meta);
        SerializeDescription(Reader, OutHeader);
        OutHeader.Binaries = Move(Stored.Modules[0]);
        return !Reader.HasError();
    }

    void Save(const FShaderHeader& Header)
    {
        LUMINA_MEMORY_SCOPE("Shaders");
        if (Header.CacheKey == 0 || Global::GEngine == nullptr)
        {
            return;
        }

        FDerivedShaders Shaders;
        FMemoryWriter Writer(Shaders.Meta);
        SerializeDescription(Writer, const_cast<FShaderHeader&>(Header));
        Shaders.Modules.Add(Header.Binaries);
        Global::GEngine->GetDerivedData().Store(Header.CacheKey, Shaders);
    }

    bool EncodeForCook(uint64 Key, TVector<uint8>& OutBytes)
    {
        FShaderHeader Header;
        if (!Load(Key, Header))
        {
            return false;
        }

        Spirv::StripDebugInfo(Header.Binaries);
        FMemoryWriter Writer(OutBytes);
        SerializeDescription(Writer, Header);
        Writer << Header.Binaries;
        return !Writer.HasError();
    }
}
