#include "AssetCooker.h"
#include "Containers/Algorithm.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Paths/Paths.h"
#include "Assets/AssetManager/AssetManager.h"
#include "Assets/ContentPacks.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/CookRoot.h"
#include "Assets/AssetRegistry/TextAssetSidecar.h"
#include "Config/Config.h"
#include "Config/EngineSettings.h"
#include "Core/Engine/Engine.h"
#include "Core/Windows/Window.h"
#include "Tools/Image/ImageWrite.h"
#include "Core/Json/Json.h"
#include "Core/Object/Object.h"
#include "Core/Object/Package/Package.h"
#include "Core/Plugin/MountRoots.h"
#include "Core/Plugin/Plugin.h"
#include "Core/Plugin/PluginManager.h"
#include "Core/Serialization/Package/PackageSaver.h"
#include "Cooker/Analyzers/CSharpAssetScan.h"
#include "Cooker/Analyzers/RmlUiAssetScan.h"
#include "Cooker/CookCache.h"
#include "Cooker/PackageLog.h"
#include "Cooker/PackageSteps.h"
#include "Cooker/Graph/CookGraph.h"
#include "Assets/AssetTypes/Audio/AudioStream.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/ParticleSystem/ParticleSystem.h"
#include "Particles/ParticleOps.h"
#include "Core/Math/Hash/Hash.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Core/Object/Class.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Platform/Time/PlatformTime.h"
#include "TaskSystem/TaskSystem.h"
#include "Core/Object/Cast.h"
#include "UI/Tools/NodeGraph/Material/MaterialGraphCompile.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Pak/PakWriter.h"
#include "Renderer/ShaderCache.h"
#include "Renderer/ShaderCompiler.h"
#include "Renderer/ShaderPaths.h"
#include "World/Terrain/TerrainStoreRegistry.h"
#include "World/World.h"
#include "World/ExternalEntities/ExternalEntities.h"
#include "Containers/StringFormat.h"

namespace Lumina
{
    // Roots the cooker finds itself land in the one main pak, and only a plugin that names a chunk splits one off.
    static const FName kMainChunkName("Main");

    static TConsoleVar CVarCookVerifyStrip("Cook.VerifyStripPerClass", 0,
        "Cooks this many file-cooked packages of each class through a load and save too, and logs whether the bytes match");

    bool IsDevelopmentOnlyGameFile(FStringView VirtualPath)
    {
        // The cooked AssetRegistry.bin already carries the sidecars' GUID table.
        if (TextAssetSidecar::IsSidecarPath(VirtualPath))
        {
            return true;
        }

        // The cook writes every entity into its world's package, so a game never reads an entity file.
        if (!ExternalEntities::OwningWorldPath(VirtualPath).IsEmpty())
        {
            return true;
        }

        // A terrain saved with its modifiers in its heights plays without the record of them, which only editing needs.
        if (VirtualPath.EndsWith(".lterrain.modifiers"))
        {
            return true;
        }

        constexpr FStringView Folders[] = { "/obj/", "/bin/", "/.idea/", "/.vs/", "/.git/" };
        for (const FStringView Folder : Folders)
        {
            if (VirtualPath.Find(Folder) != Constants::kIndexNone)
            {
                return true;
            }
        }

        // A game loads the script assemblies the packager prebuilt, so ".cs" is a source like any other.
        constexpr FStringView Suffixes[] = { ".cs", ".csproj", ".sln", ".slnx", ".user", ".DotSettings", "/.gitkeep", "/.gitignore", "/.hidden",
                                             "/Config/EditorSession.json", "/Config/EditorProjectSettings.json" };
        for (const FStringView Suffix : Suffixes)
        {
            if (VirtualPath.EndsWith(Suffix))
            {
                return true;
            }
        }
        return false;
    }

    namespace
    {
        bool BundleVfsFile(FPakWriter& Writer, FStringView VirtualPath, FPackageLog& Log)
        {
            if (IsDevelopmentOnlyGameFile(VirtualPath))
            {
                return false;
            }

            TVector<uint8> Bytes;
            if (!VFS::ReadFile(Bytes, VirtualPath))
            {
                Log.Error(Format("{} could not be read, so it was left out", VirtualPath));
                return false;
            }

            const int32 NumBytes = Bytes.Num();
            // Terrain is compressed tile by tile already, and the game maps it out of the pak instead of reading it whole.
            const bool bPrecompressed = VirtualPath.EndsWith(FTerrainStoreRegistry::kDataFileExtension);
            Writer.AddEntry(VirtualPath, Move(Bytes), bPrecompressed);

            Log.Info(Format("  + {} ({} bytes)", VirtualPath, NumBytes));
            return true;
        }

        // Every instance under a master, through instances of instances, since each may select its own permutation.
        void CollectMaterialInstances(const FGuid& Parent, TVector<FAssetDataPtr>& OutInstances, THashSet<FGuid>& Visited)
        {
            for (const FAssetDataPtr& Referencer : FAssetRegistry::Get().GetReferencersOf(Parent))
            {
                if (Referencer == nullptr || Referencer->AssetClass != CMaterialInstance::StaticClass()->GetName()
                    || !Visited.TryAdd(Referencer->AssetGUID))
                {
                    continue;
                }
                OutInstances.Add(Referencer);
                CollectMaterialInstances(Referencer->AssetGUID, OutInstances, Visited);
            }
        }

        // One bad asset falls back to a verbatim copy with a WARN rather than killing the whole cook.
        bool BundleAssetCooked(FPakWriter& Writer, FStringView VirtualPath, FCookCache& Cache, FPackageSteps* Steps, FPackageLog& Log)
        {
            FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(VirtualPath);
            const bool bMaterial = Data != nullptr && Data->AssetClass == CMaterial::StaticClass()->GetName();
            // An emitter asset carries its own simulation shader, which systems sharing it reference rather than embed.
            const bool bParticleSystem = Data != nullptr && (Data->AssetClass == CParticleSystem::StaticClass()->GetName()
                                                          || Data->AssetClass == CParticleEmitter::StaticClass()->GetName());

            // Permutations are baked into the master at cook time, so its instances are inputs to its cooked bytes.
            TVector<FAssetDataPtr> Instances;
            if (bMaterial)
            {
                THashSet<FGuid> Visited;
                CollectMaterialInstances(Data->AssetGUID, Instances, Visited);

                // Registry order is hash order, so sort to keep the cook reproducible.
                Algo::Sort(Instances, [](const FAssetDataPtr& A, const FAssetDataPtr& B) { return A->AssetGUID < B->AssetGUID; });
            }

            // A material's cooked bytes carry shaders built from the templates, so a template edit must miss the cache too.
            uint64 SourceHash = Data ? Data->ContentHash ^ (bMaterial ? CMaterial::GetShaderTemplateHash() : 0) : 0;
            if (bParticleSystem)
            {
                SourceHash ^= CParticleEmitter::GetSimulationTemplateHash();
            }
            // An audio stream's cooked bytes are encoded at cook time, so an encoder change must miss the cache too.
            if (Data != nullptr && Data->AssetClass == CAudioStream::StaticClass()->GetName())
            {
                SourceHash = Hash::GetHash64(&CAudioStream::kCookedEncodingVersion, sizeof(CAudioStream::kCookedEncodingVersion), SourceHash);
            }
            // A world's entity files are written into its cooked bytes, so editing one must miss the cache too.
            TVector<FAssetDataPtr> Inputs = FAssetRegistry::Get().GetEntityFilesOf(VirtualPath);
            Inputs.Append(Instances);
            for (const FAssetDataPtr& Input : Inputs)
            {
                SourceHash = Hash::GetHash64(&Input->ContentHash, sizeof(Input->ContentHash), SourceHash);
            }
            const uint64 Key = FCookCache::MakeKey(SourceHash);

            // Nothing says what a packaging step reads, so what one works on is never taken from the cache or kept in it.
            const bool bHasSteps = Steps != nullptr && Data != nullptr && Steps->Wants(Data->AssetClass);

            TVector<uint8> CookedBytes;
            if (!bHasSteps && Cache.Load(Key, CookedBytes))
            {
                Log.Info(Format("  + {} (unchanged, {} bytes)",
                    VirtualPath,
                    CookedBytes.Num()));
                Writer.AddEntry(VirtualPath, Move(CookedBytes), true);
                return true;
            }

            CPackage* Package = CPackage::LoadPackage(VirtualPath);
            if (Package == nullptr)
            {
                // A verbatim copy only helps when the game can read what the editor could not, never for a damaged file.
                TVector<uint8> Binary;
                FPackageHeader Header;
                if (!CPackage::ReadPackageContainer(VirtualPath, Binary, Header))
                {
                    Log.Error(Format("{} is not a readable package, so it was left out", VirtualPath));
                    return false;
                }
                Log.Warn(Format("failed to load for cook, falling back to verbatim: {}",
                    VirtualPath));
                return BundleVfsFile(Writer, VirtualPath, Log);
            }

            TUniquePtr<FPackageStepEdit> StepEdit;
            if (CObject* const Asset = bHasSteps ? Package->LoadObjectByName(Data->AssetName) : nullptr)
            {
                StepEdit = Steps->CookAsset(*Asset);
            }

            if (bMaterial)
            {
                CMaterial* Material = Cast<CMaterial>(Package->LoadObjectByName(Data->AssetName));
                const bool bStale = Material != nullptr && Material->CompiledTemplateHash != CMaterial::GetShaderTemplateHash();
                FString Error;
                if (!RecompileMaterialIfStale(Material, Error))
                {
                    Log.Error(Format("{} predates the current shader templates and could not be recompiled, since {}",
                        VirtualPath, Error));
                }
                else if (bStale)
                {
                    Log.Info(Format("  recompiled {} against the current shader templates", VirtualPath));
                }

                // Editor assets carry no permutations, so each one an instance selects is pulled from the cache or compiled now.
                if (Material != nullptr && !Material->StaticSwitches.IsEmpty())
                {
                    TVector<uint64> Keys;
                    for (const FAssetDataPtr& InstanceData : Instances)
                    {
                        CPackage* InstancePackage = CPackage::LoadPackage(FStringView(*InstanceData->Path, InstanceData->Path.Len()));
                        const CMaterialInstance* Instance = InstancePackage != nullptr
                            ? Cast<CMaterialInstance>(InstancePackage->LoadObjectByName(InstanceData->AssetName)) : nullptr;
                        if (Instance != nullptr && Instance->GetMaterial() == Material && !Algo::Contains(Keys, Instance->GetStaticSwitchKey()))
                        {
                            Keys.Add(Instance->GetStaticSwitchKey());
                        }
                    }

                    if (const uint32 Failed = EnsureMaterialPermutations(Material, Keys); Failed != 0)
                    {
                        Log.Error(Format("{} of {}'s static switch permutations could not be built; those instances draw with default switches",
                            Failed, VirtualPath));
                    }
                }
            }

            if (bParticleSystem)
            {
                CObject* Loaded = Package->LoadObjectByName(Data->AssetName);
                CParticleEmitter* Standalone = Cast<CParticleEmitter>(Loaded);
                const TStrongObjectPtr<CParticleSystem> System = Standalone != nullptr ? ParticleOps::WrapEmitter(Standalone) : TStrongObjectPtr<CParticleSystem>(Cast<CParticleSystem>(Loaded));
                const int32 NumEmitters = System ? System->Emitters.Num() : 0;
                for (int32 Index = 0; Index < NumEmitters; ++Index)
                {
                    const CParticleEmitter* Emitter = System->Emitters[Index].Get();
                    if (Emitter == nullptr || Emitter->GetPackage() != Package || !Emitter->NeedsShaderCompile())
                    {
                        continue;
                    }

                    // The cache had nothing for the current templates, and a game cannot compile, so the cook builds it now.
                    FParticleEmitterCompileOutput Output;
                    if (ParticleOps::FindStack(System.Get(), Index) == nullptr || !ParticleOps::CompileEmitter(System.Get(), Index, Output))
                    {
                        Log.Error(Format("{} emitter {} has no simulation shader and could not be recompiled, so it will not simulate",
                            VirtualPath, Index));
                    }
                }
            }

            uint32 EditorObjects = 0;
            auto ExcludeEditorObjects = [&EditorObjects](const CObject* Object)
            {
                const bool bEditorOnly = IsEditorOnlyObject(Object);
                EditorObjects += bEditorOnly ? 1u : 0u;
                return bEditorOnly;
            };

            if (!CPackage::SavePackageForCook(Package, CookedBytes, ExcludeEditorObjects))
            {
                Log.Warn(Format("cook-save failed, falling back to verbatim: {}",
                    VirtualPath));
                return BundleVfsFile(Writer, VirtualPath, Log);
            }

            if (!bHasSteps)
            {
                Cache.Store(Key, CookedBytes);
            }

            Log.Info(Format("  + {} (cooked, {} bytes, {} editor object(s) left out)",
                VirtualPath,
                CookedBytes.Num(),
                EditorObjects));
            Writer.AddEntry(VirtualPath, Move(CookedBytes), true);
            return true;
        }

        bool HasEditorOnlyData(const CStruct* Struct, THashMap<const CStruct*, bool>& Memo);

        bool PropertyHasEditorOnlyData(const FProperty* Property, THashMap<const CStruct*, bool>& Memo)
        {
            if (Property->IsEditorOnly())
            {
                return true;
            }
            // Dispatched on the type tag, since some property classes come from modules built without RTTI.
            if (Property->GetType() == EPropertyTypeFlags::Struct)
            {
                const CStruct* Struct = static_cast<const FStructProperty*>(Property)->GetStruct();
                return Struct != nullptr && HasEditorOnlyData(Struct, Memo);
            }
            if (Property->GetType() == EPropertyTypeFlags::Vector)
            {
                const FProperty* Inner = static_cast<const FArrayProperty*>(Property)->GetInternalProperty();
                return Inner != nullptr && PropertyHasEditorOnlyData(Inner, Memo);
            }
            return false;
        }

        bool HasEditorOnlyData(const CStruct* Struct, THashMap<const CStruct*, bool>& Memo)
        {
            if (auto It = Memo.Find(Struct); It != nullptr)
            {
                return (*It);
            }
            // Seeded false so a struct that contains itself through an array ends the walk.
            Memo[Struct] = false;
            bool bEditorOnly = false;
            for (const FProperty* Property : Struct->GetProperties())
            {
                if (PropertyHasEditorOnlyData(Property, Memo))
                {
                    bEditorOnly = true;
                    break;
                }
            }
            Memo[Struct] = bEditorOnly;
            return bEditorOnly;
        }

        // A class whose cooked bytes equal its saved bytes minus the thumbnail, so its packages cook without being loaded.
        bool CooksWithoutLoading(const FAssetData* Data, THashMap<FName, bool>& ClassMemo, THashMap<const CStruct*, bool>& StructMemo)
        {
            // A world's own file lists only its entity files, so it is loaded to write every entity inline.
            if (Data == nullptr || !FAssetRegistry::Get().GetEntityFilesOf(Data->Path).IsEmpty())
            {
                return false;
            }
            if (auto It = ClassMemo.Find(Data->AssetClass); It != nullptr)
            {
                return (*It);
            }

            const CClass* Class = FindObject<CClass>(Data->AssetClass);

            // Materials rebuild stale shaders and strip SPIR-V, textures drop their source, and audio encodes to QOA, all only in a real save.
            const bool bEligible = Class != nullptr
                && !Class->IsChildOf(CMaterialInterface::StaticClass())
                && !Class->IsChildOf(CTexture::StaticClass())
                && !Class->IsChildOf(CAudioStream::StaticClass())
                && !(Class->GetPackage() != nullptr && IsEditorTypePackage(Class->GetPackage()->GetName()))
                && !HasEditorOnlyData(Class, StructMemo);

            ClassMemo[Data->AssetClass] = bEligible;
            return bEligible;
        }

        void VerifyStrippedPackage(FStringView Path, const TVector<uint8>& Stripped, FPackageLog& Log)
        {
            TVector<uint8> Saved;
            CPackage* Package = CPackage::LoadPackage(Path);
            const bool bSaved = Package != nullptr && CPackage::SavePackageForCook(Package, Saved, [](const CObject* Object) { return IsEditorOnlyObject(Object); });
            const bool bMatch = bSaved && Saved == Stripped;
            Log.Info(Format("  [verify] {} {} ({} bytes from the file, {} from a load and save)",
                bMatch ? "matches" : "differs", Path, Stripped.Num(), Saved.Num()));

            // Both versions are kept so a difference can be decoded and compared outside the editor.
            if (!bMatch)
            {
                const FString Dir = FString(*Paths::GetEngineInstallDirectory()) + "/Intermediates/CookVerify/";
                Filesystem::MakeDirectoryTree(Dir);
                const FString Stem = Dir + FString(VFS::FileName(Path));
                Filesystem::AtomicWriteFile(Stem + ".file", TSpan<const uint8>(Stripped.GetData(), Stripped.Num()));
                Filesystem::AtomicWriteFile(Stem + ".saved", TSpan<const uint8>(Saved.GetData(), Saved.Num()));
            }
        }
    }

    TGenerator<int32> BundleChunkAssets(FPakWriter& Writer, TVector<const FCookNode*> Nodes, FCookCache& Cache, FPackageSteps* Steps, FCookResult& Result, FPackageLog& Log)
    {
        struct FStrippedAsset
        {
            TVector<uint8> Bytes;
            bool           bEligible = false;
            bool           bStripped = false;
        };

        // Enough to keep every core busy, and few enough that the editor still draws between batches.
        constexpr int32 kBatchSize = 256;

        const double Start = PlatformTime::Seconds();
        THashMap<FName, bool> ClassMemo;
        THashMap<const CStruct*, bool> StructMemo;
        THashMap<FName, int32> Verified;
        int32 NumStripped = 0;
        int32 NumLoaded = 0;

        for (int32 First = 0; First < Nodes.Num(); First += kBatchSize)
        {
            TVector<FStrippedAsset> Batch;
            Batch.SetNum(Math::Min(kBatchSize, Nodes.Num() - First));
            for (int32 i = 0; i < Batch.Num(); ++i)
            {
                const FCookNode& Node = *Nodes[First + i];
                Batch[i].bEligible = (Steps == nullptr || !Steps->Wants(Node.AssetClass))
                    && CooksWithoutLoading(FAssetRegistry::Get().GetAssetByPath(Node.Path).Get(), ClassMemo, StructMemo);
            }
            Jobs::ParallelFor((uint32)Batch.Num(), [&](uint32 i)
            {
                Batch[i].bStripped = Batch[i].bEligible && CPackage::StripPackageForCook(Nodes[First + i]->Path, Batch[i].Bytes);
            }, 16);

            // Added in graph order whichever path cooked them, so the pak stays deterministic.
            for (int32 i = 0; i < Batch.Num(); ++i)
            {
                const FCookNode& Node = *Nodes[First + i];
                if (Batch[i].bStripped)
                {
                    if (Verified[Node.AssetClass]++ < CVarCookVerifyStrip.GetValue())
                    {
                        VerifyStrippedPackage(Node.Path, Batch[i].Bytes, Log);
                    }
                    Writer.AddEntry(Node.Path, Move(Batch[i].Bytes), true);
                    ++NumStripped;
                    ++Result.NumAssetsCooked;
                    continue;
                }
                if (BundleAssetCooked(Writer, Node.Path, Cache, Steps, Log))
                {
                    ++NumLoaded;
                    ++Result.NumAssetsCooked;
                }
                co_yield First + i + 1;
            }
            co_yield First + Batch.Num();
        }

        Log.Info(Format("  {} asset(s) cooked from their files, {} loaded and saved, in {:.1f} s",
            NumStripped, NumLoaded, PlatformTime::Seconds() - Start));
    }

    void RemoveStalePaks(FStringView Directory, FStringView PakStem, const TVector<FString>& Keep, FPackageLog& Log)
    {
        const FString MainPak = FString(PakStem) + ".pak";
        const FString ChunkPrefix = FString(PakStem) + "-";
        const auto IsOurs = [&](FStringView Pak)
        {
            return Pak == FStringView(MainPak) || (Pak.StartsWith(ChunkPrefix) && Pak.EndsWith(".pak"));
        };

        constexpr FStringView kContentsSuffix = ".contents.txt";
        TVector<FString> Stale;
        Filesystem::IterateDirectory(Directory, [&](const Filesystem::FDirectoryEntry& Entry)
        {
            const FStringView Pak = Entry.Name.EndsWith(kContentsSuffix) ? Entry.Name.LeftChop(kContentsSuffix.Len()) : Entry.Name;
            if (!Entry.IsDirectory() && IsOurs(Pak) && !Keep.Contains(FString(Pak)))
            {
                Stale.Emplace(Entry.FullPath);
            }
        });
        for (const FString& Path : Stale)
        {
            if (Filesystem::RemoveFile(Path))
            {
                Log.Info(Format("  - removed {}, which this package no longer writes", VFS::FileName(Path)));
            }
            else
            {
                Log.Error(Format("{} is left over from an earlier package and could not be deleted, so the game would still read it", Path));
            }
        }
    }

    namespace
    {
        // Every entry of a pak, one per line, so what shipped can be checked without opening the pak.
        void WritePakContents(const FPakWriter& Writer, const FString& PakPath, FPackageLog& Log)
        {
            TVector<FFixedString> Paths;
            Writer.GetEntryPaths(Paths);
            Algo::Sort(Paths);

            FString Text;
            for (const FFixedString& Path : Paths)
            {
                Text.Append(*Path, Path.Len());
                Text.AppendChar('\n');
            }

            const FString ContentsPath = GetCookRecordPath(Global::GEngine->GetProjectPath(), FStringView(*PakPath, PakPath.Len()), ".contents.txt");
            Filesystem::MakeParentDirectoryTree(FStringView(*ContentsPath, ContentsPath.Len()));
            if (Filesystem::AtomicWriteFile(ContentsPath, TSpan<const uint8>(reinterpret_cast<const uint8*>(Text.GetData()), Text.Len())))
            {
                Log.Info(Format("  listed {} entries in {}", Paths.Num(), *ContentsPath));
            }
        }

        // All of /Game, since scripts keep the JSON they read beside them, but of a plugin only the folders a game reads, never its Source or Binaries.
        TVector<FString> GatherLooseRoots()
        {
            TVector<FString> Roots;
            Roots.Emplace("/Game");
            for (const MountRoots::FRoot& Root : MountRoots::Gather())
            {
                if (Root.Kind != MountRoots::EKind::Plugin)
                {
                    continue;
                }
                for (const FStringView Folder : { MountRoots::kContent, MountRoots::kScripts, MountRoots::kShaders })
                {
                    if (Root.bHasContent || Folder != MountRoots::kContent)
                    {
                        Roots.Add(Root.Alias + "/" + FString(Folder));
                    }
                }
            }
            return Roots;
        }

        // Files loaded by name at runtime, which carry no asset-reflected references. Listed first, since the cook cannot pause inside a walk.
        TVector<FString> GatherLooseFiles()
        {
            TVector<FString> Files;
            for (const FString& Root : GatherLooseRoots())
            {
                VFS::RecursiveDirectoryIterator(Root, [&Files](const VFS::FFileInfo& Info)
                {
                    if (!Info.IsDirectory() && !EndsWithIgnoreCase(FStringView(Info.VirtualPath), ".lasset") && !IsDevelopmentOnlyGameFile(Info.VirtualPath))
                    {
                        Files.Emplace(FStringView(Info.VirtualPath));
                    }
                });
            }
            return Files;
        }

        bool WriteLooseFile(FStringView LooseDirectory, FStringView VirtualPath, FPackageLog& Log)
        {
            TVector<uint8> Bytes;
            const FString Path = FString(LooseDirectory) + FString(VirtualPath);
            Filesystem::MakeParentDirectoryTree(Path);
            if (!VFS::ReadFile(Bytes, VirtualPath) || !Filesystem::WriteFile(Path, TSpan<const uint8>(Bytes.GetData(), Bytes.Num())))
            {
                Log.Error(Format("{} could not be copied to {}", VirtualPath, Path));
                return false;
            }
            Log.Info(Format("  + {} ({} bytes, loose)", VirtualPath, Bytes.Num()));
            return true;
        }

        // Writes a pak on a worker. A cook canceled meanwhile waits here for the write, which reads the cook's own writer.
        class FPakWriteTask
        {
        public:
            FPakWriteTask(FPakWriter& InWriter, FString InPath) : Writer(InWriter), Path(Move(InPath))
            {
                Jobs::Spawn(Jobs::EJobPriority::Normal, Done, [](FPakWriteTask* Task) -> Jobs::TTask<void>
                {
                    Task->bWritten = Task->Writer.Finalize(Task->Path);
                    co_return;
                }, this);
            }
            ~FPakWriteTask() { Done.Wait(); }

            LE_NO_COPYMOVE(FPakWriteTask);

            bool IsDone() const { return Done.IsSignaled(); }
            bool Succeeded() const { return bWritten; }

        private:
            FPakWriter&      Writer;
            FString          Path;
            Jobs::FTaskEvent Done;
            bool             bWritten = false;
        };

        bool BundleDiskFile(FPakWriter& Writer, FStringView DiskPath, FStringView VirtualPath, FPackageLog& Log)
        {
            TVector<uint8> Bytes;
            if (!Filesystem::ReadFile(Bytes, DiskPath))
            {
                Log.Error(Format("the extra file {} could not be read", DiskPath));
                return false;
            }
            if (!Writer.AddEntry(VirtualPath, TSpan<const uint8>(Bytes.GetData(), Bytes.Num())))
            {
                Log.Error(Format("{} was not added, since the package already has a {}", DiskPath, VirtualPath));
                return false;
            }
            Log.Info(Format("  + {} ({} bytes, extra)",
                VirtualPath, Bytes.Num()));
            return true;
        }

        int32 BundleExtras(FPakWriter& Writer, const FCookOptions& Options, FPackageLog& Log)
        {
            int32 Count = 0;

            if (Options.Steps != nullptr)
            {
                Options.Steps->ForEachFile([&](const FString& File, const FString& PackagePath)
                {
                    Count += BundleDiskFile(Writer, File, PackagePath, Log) ? 1 : 0;
                });
            }

            for (const FString& File : Options.ExtraFiles)
            {
                if (!Filesystem::IsFile(File))
                {
                    Log.Error(Format("the extra file {} does not exist", File));
                    continue;
                }

                const FStringView Leaf = VFS::FileName(File);

                FString Vp = "/Extras/";
                Vp.Append(Leaf.GetData(), Leaf.Len());

                if (BundleDiskFile(Writer, File, FStringView(*Vp, Vp.Len()), Log))
                {
                    ++Count;
                }
            }

            for (const FString& Dir : Options.ExtraDirectories)
            {
                if (!Filesystem::IsDirectory(Dir))
                {
                    Log.Error(Format("the extra folder {} does not exist", Dir));
                    continue;
                }

                const FStringView RootName = VFS::FileName(Dir);
                const int32 RootLength = Dir.Len();

                Filesystem::IterateDirectoryRecursive(Dir, [&](const Filesystem::FDirectoryEntry& Entry)
                {
                    if (Entry.IsDirectory())
                    {
                        return;
                    }

                    const FStringView Relative = Entry.FullPath.Mid(RootLength);

                    FString Vp = "/Extras/";
                    Vp.Append(RootName.GetData(), RootName.Len());
                    Vp.Append(Relative.GetData(), Relative.Len());

                    if (BundleDiskFile(Writer, Entry.FullPath, FStringView(*Vp, Vp.Len()), Log))
                    {
                        ++Count;
                    }
                });
            }
            return Count;
        }

        bool BundleProjectIcon(FPakWriter& Writer, FStringView PakPath, FPackageLog& Log)
        {
            const FString RecordPath = GetCookRecordPath(Global::GEngine->GetProjectPath(), PakPath, ProjectIconRecordSuffix);
            Filesystem::RemoveFile(FStringView(*RecordPath, RecordPath.Len()));

            const FFixedString IconPath = Global::GEngine->GetProjectIconPath();
            TVector<uint8> Png;
            if (!EncodeProjectIcon(IconPath, Png, Log))
            {
                return false;
            }

            const TSpan<const uint8> Bytes(Png.GetData(), Png.Num());
            Writer.AddEntry(CookedProjectIconPath, Bytes);
            Filesystem::MakeParentDirectoryTree(FStringView(*RecordPath, RecordPath.Len()));
            Filesystem::WriteFile(FStringView(*RecordPath, RecordPath.Len()), Bytes);
            Log.Info(Format("  + {} ({} bytes, from {})", CookedProjectIconPath, Png.Num(), IconPath));
            return true;
        }

        // Inject Project.Name into /Config/GameSettings.json so the cooked runtime can resolve the project DLL.
        bool BundleConfigWithProjectName(FPakWriter& Writer, bool bShipsProjectIcon, FPackageLog& Log)
        {
            FString JsonText;
            if (!VFS::ReadFile(JsonText, "/Config/GameSettings.json"))
            {
                JsonText = "{}";
            }

            FJsonValue Doc;
            if (!FJsonValue::Parse(JsonText.View(), Doc) || !Doc.IsObject())
            {
                Doc = FJsonValue::MakeObject();
            }

            if (!Doc["Project"].IsObject())
            {
                Doc.Set("Project", FJsonValue::MakeObject());
            }
            Doc.FindOrAdd("Project").Set("Name", FStringView(Global::GEngine->GetProjectName().GetData(), Global::GEngine->GetProjectName().Len()));

            // The setting names a file under the project, which a package does not carry.
            const FString Section = FConfig::GetSettingsSection(CProjectSettings::StaticClass());
            Doc.FindOrAdd(FStringView(*Section, Section.Len())).Set("Icon", bShipsProjectIcon ? CookedProjectIconPath : FStringView());

            const FString Out = Doc.ToString(4);
            Writer.AddEntry("/Config/GameSettings.json", Out.View());
            Log.Info(Format("  + /Config/GameSettings.json (cooked, {} bytes)", Out.Len()));
            return true;
        }

        // Bundles the engine content a runtime needs, under /Engine/Resources.
        int32 BundleEngineResources(FPakWriter& Writer, FPackageLog& Log)
        {
            int32 Count = 0;
            VFS::RecursiveDirectoryIterator("/Engine/Resources", [&](const VFS::FFileInfo& Info)
            {
                if (Info.IsDirectory())
                {
                    return;
                }
                
                FStringView Vp(*Info.VirtualPath, Info.VirtualPath.Len());

                if (BundleVfsFile(Writer, Vp, Log))
                {
                    ++Count;
                }
            });
            return Count;
        }

        // Only what a game asks for by name, which is each root's standalone shaders and the ones behind the built-in materials.
        TGenerator<bool> BundleShaders(FPakWriter& Writer, int32& OutCount, FPackageLog& Log)
        {
            TVector<FString> Roots;
            Shaders::GetSearchRoots(Roots);

            TVector<FString> Paths;
            TVector<FShaderCompileOptions> Options;
            for (const FString& Root : Roots)
            {
                Shaders::GatherShaders(Root, Paths, Options);
            }

            // A lookup for each shader still cached, and a compile for any edited or pruned since startup.
            FShaderCompileWaiter Waiter;
            Global::GShaderCompiler->CompileShaderPaths(Paths, Options, [](const FShaderHeader&) {}, Waiter.Track());
            while (!Waiter.IsSettled())
            {
                co_yield true;
            }

            THashSet<uint64> Shipped;
            auto Bundle = [&](uint64 Key, FStringView Name)
            {
                if (!Shipped.TryAdd(Key))
                {
                    return;
                }
                TVector<uint8> Bytes;
                if (!FShaderCache::EncodeForCook(Key, Bytes))
                {
                    Log.Error(Format("the shader {} did not compile", Name));
                    return;
                }
                Log.Info(Format("  + {} ({} bytes)", Name, Bytes.Num()));
                Writer.AddEntry(FShaderCache::GetCookedPath(Key), Move(Bytes));
                ++OutCount;
            };

            for (int32 i = 0; i < Paths.Num(); ++i)
            {
                const FString Variant = Options[i].MacroDefinitions.IsEmpty() ? FString() : Format(" ({})", Options[i].MacroDefinitions[0]);
                Bundle(FShaderCache::MakeFileKey(Paths[i], Options[i].MacroDefinitions, Roots, Options[i].EntryPoint), Paths[i] + Variant);
                co_yield false;
            }
            for (const uint64 Key : CMaterial::GetBuiltinShaderKeys())
            {
                Bundle(Key, "built-in material shader");
                co_yield false;
            }
        }

        // Bundle other /Config/*.json files; GameSettings.json is handled by BundleConfigWithProjectName.
        int32 BundleAuxConfigFiles(FPakWriter& Writer, FPackageLog& Log)
        {
            int32 Count = 0;
            VFS::DirectoryIterator("/Config", [&](const VFS::FFileInfo& Info)
            {
                if (Info.IsDirectory() || Info.GetExt() != ".json")
                {
                    return;
                }
                FStringView Vp(*Info.VirtualPath, Info.VirtualPath.Len());
                if (Vp == FStringView("/Config/GameSettings.json"))
                {
                    return;
                }
                if (BundleVfsFile(Writer, Vp, Log))
                {
                    ++Count;
                }
            });
            return Count;
        }
    }

    namespace
    {
        bool IsPackName(const FName& Name)
        {
            const FString Text = Name.IsNone() ? FString() : Name.ToString();
            return !Text.IsEmpty() && Name != kMainChunkName && !Algo::AnyOf(Text, [](char Character) { return FStringView("<>:\"/\\|?*").Contains(Character); });
        }

        // What a content pack holds, and which of the game's own assets it cannot load without.
        TVector<uint8> MakePackListing(const FCookGraph& Graph, const FName& Pack, const TVector<const FCookNode*>& Nodes, const TFunction<bool(FStringView)>& ShipsTextFile)
        {
            THashSet<FGuid> Shipped;
            TVector<FGuid> Needs;
            for (const FCookNode* Node : Nodes)
            {
                Shipped.Add(Node->AssetGUID);
                const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(Node->AssetGUID);
                for (const FAssetDependency& Dependency : Data != nullptr ? Data->Dependencies : TVector<FAssetDependency>())
                {
                    const bool bNeeded = Dependency.Type == EDependencyType::Hard || Dependency.Type == EDependencyType::Owned;
                    const FCookNode* const Target = bNeeded ? Graph.Find(Dependency.TargetGUID) : nullptr;
                    if (Target != nullptr && Target->Chunk != Pack)
                    {
                        Needs.AddUnique(Dependency.TargetGUID);
                    }
                }
            }
            Algo::Sort(Needs);

            TVector<uint8> Bytes;
            FMemoryWriter Ar(Bytes);
            FContentPackListing::Write(Ar, Move(Needs), Shipped, ShipsTextFile);
            return Bytes;
        }

        // Left alone, since it may be somebody's mod, though it may also be what an earlier package wrote.
        void WarnOfOtherPacks(const FString& PackDirectory, const TVector<FString>& Written, FPackageLog& Log)
        {
            if (Filesystem::IsDirectory(PackDirectory))
            {
                Filesystem::IterateDirectory(PackDirectory, [&](const Filesystem::FDirectoryEntry& Entry)
                {
                    if (!Entry.IsDirectory() && !Written.Contains(FString(Entry.Name)))
                    {
                        Log.Warn(Format("{} is in the package but this project does not make it, so delete it unless it belongs there", Entry.FullPath));
                    }
                });
            }
        }
    }

    FString GetCookRecordPath(FStringView ProjectDirectory, FStringView PakPath, FStringView Suffix)
    {
        FString Path(*Paths::Combine(ProjectDirectory, "Saved/Cook", VFS::FileName(PakPath)));
        Path.Append(Suffix.GetData(), Suffix.Len());
        return Path;
    }

    bool EncodeProjectIcon(FStringView IconPath, TVector<uint8>& OutPng, FPackageLog& Log)
    {
        if (IconPath.IsEmpty())
        {
            return false;
        }

        Windowing::FWindowIcon Icon;
        if (Windowing::LoadWindowIcon(IconPath, Icon) && ImageWrite::EncodePng(OutPng, Icon.Width, Icon.Height, 4, Icon.Pixels.GetData(), Icon.Width * 4))
        {
            return true;
        }
        Log.Warn(Format("project icon {} is missing or not an image, so the package keeps the Lumina icon", IconPath));
        return false;
    }

    TGenerator<FCookStep> FAssetCooker::Cook(FString OutputPakPath, FCookOptions Options, FPackageLog& Log, FCookResult& Result)
    {
        Result = {};
        if (Global::GEngine == nullptr || Global::GEngine->GetProjectName().IsEmpty())
        {
            Log.Error("No project loaded.");
            co_return;
        }

        TVector<FCookRoot> Roots = Global::GEngine->GetCookRoots();
        if (Options.Steps != nullptr)
        {
            Options.Steps->BeforeCook();
            Roots.Append(Options.Steps->GetAssets());
        }
        for (const FCookRoot& Root : Roots)
        {
            if (Root.bOnDemand && !IsPackName(Root.Chunk))
            {
                Log.Error(Format("the content pack '{}' with {} needs a name a file can have, other than {}", Root.Chunk, Root.Asset, kMainChunkName));
            }
        }
        if (Log.HasErrors())
        {
            co_return;
        }
        if (Roots.IsEmpty())
        {
            Log.Error(kNothingToCook);
            co_return;
        }

        Log.Info(Format("Building cook graph from {} root(s), shader templates {:016x}...", Roots.Num(),
            CMaterial::GetShaderTemplateHash()));

        FCookGraph Graph(FAssetRegistry::Get());
        Graph.AddRoots(Roots);

        // FindByPredicate returns hash order, so sort by GUID before adding to keep the graph deterministic.
        {
            TVector<FAssetDataPtr> Grouped = FAssetRegistry::Get().FindByPredicate(
                [](const FAssetData& D) { return !FAssetManager::Get().GetGroupOfClass(D.AssetClass).IsNone(); });
            Algo::Sort(Grouped,
                [](const FAssetDataPtr& A, const FAssetDataPtr& B) { return A->AssetGUID < B->AssetGUID; });
            if (!Grouped.IsEmpty())
            {
                Log.Info(Format("  Grouped assets: {} -> implicit cook roots", Grouped.Num()));
            }
            for (const FAssetDataPtr& Data : Grouped)
            {
                FCookRoot Root;
                Root.Asset = FString(*Data->Path, Data->Path.Len());
                Root.Chunk = kMainChunkName;
                Graph.AddRoot(Root);
            }
        }

        const TVector<FString> ContentRoots = GatherLooseRoots();

        // VFS walk order is OS-dependent, so sort resolved paths before adding to keep the cook reproducible.
        {
            FRmlUiAssetScan::FResult UiScan = FRmlUiAssetScan::ScanRoots(
                ContentRoots, FAssetRegistry::Get(), Log);
            Algo::Sort(UiScan.AssetPaths);
            if (UiScan.FilesScanned > 0)
            {
                Log.Info(Format("  UI scan: {} file(s), {} candidate ref(s), {} resolved -> implicit cook roots",
                    UiScan.FilesScanned, UiScan.RawCandidates, UiScan.ResolvedRefs));
            }
            for (const FString& Path : UiScan.AssetPaths)
            {
                FCookRoot Root;
                Root.Asset = Path;
                Root.Chunk = kMainChunkName;
                Graph.AddRoot(Root);
            }
        }

        {
            FCSharpAssetScan::FResult ScriptScan = FCSharpAssetScan::ScanRoots(ContentRoots, FAssetRegistry::Get(), Log);
            Algo::Sort(ScriptScan.AssetPaths);
            Algo::Sort(ScriptScan.FolderPaths);
            if (ScriptScan.FilesScanned > 0)
            {
                Log.Info(Format("  Script scan: {} file(s), {} asset ref(s), {} folder ref(s) -> implicit cook roots",
                    ScriptScan.FilesScanned, ScriptScan.AssetPaths.Num(), ScriptScan.FolderPaths.Num()));
            }
            for (const FString& Path : ScriptScan.AssetPaths)
            {
                Graph.AddRoot(FCookRoot{ Path, kMainChunkName });
            }
            for (const FString& Folder : ScriptScan.FolderPaths)
            {
                Graph.AddFolderRoot(FStringView(*Folder, Folder.Len()), kMainChunkName);
            }
        }

        Graph.Traverse();

        for (const FCookGraphIssue& Issue : Graph.GetIssues())
        {
            Log.Warn(Format("{}: {}",
                *Issue.Source, *Issue.Detail));
        }

        const auto Reachable = Graph.GetReachableNodesSorted();
        Log.Info(Format("Reachable assets: {}", Reachable.Num()));

        // Sorted-by-GUID input order is preserved per chunk so PAK entry order stays deterministic.
        THashMap<FName, TVector<const FCookNode*>> ByChunk;
        for (const FCookNode* Node : Reachable)
        {
            const FName Chunk = Node->Chunk.IsNone() ? kMainChunkName : Node->Chunk;
            ByChunk[Chunk].Add(Node);
        }

        // Main carries shared content, and a pack may hold nothing but loose files.
        ByChunk.TryAdd(kMainChunkName);
        for (const FName& Pack : Graph.GetPacks())
        {
            ByChunk.TryAdd(Pack);
        }

        // Alphabetical with Main forced first, since Main carries shared content and the verbatim path.
        TVector<FName> ChunkOrder;
        ByChunk.GenerateKeyArray(ChunkOrder);
        Algo::Sort(ChunkOrder,
            [&](const FName& A, const FName& B)
            {
                if (A == kMainChunkName) return true;
                if (B == kMainChunkName) return false;
                return A.ToString() < B.ToString();
            });

        const FString DataDirectory(VFS::Parent(OutputPakPath, true));
        const FString PakStem(VFS::RemoveExtension(VFS::FileName(OutputPakPath)));
        const FString LooseDirectory = DataDirectory + "/" + Paths::LooseContentDirectory;
        Filesystem::RemoveTree(LooseDirectory);

        const FString PackDirectory = DataDirectory + "/" + Paths::ContentPackDirectory;
        auto ChunkPakPath = [&](FName Chunk) -> FString
        {
            return Chunk == kMainChunkName ? OutputPakPath
                : Graph.IsPack(Chunk) ? Format("{}/{}.pak", PackDirectory, Chunk) : Format("{}/{}-{}.pak", DataDirectory, PakStem, Chunk);
        };

        // A file under a pack's folder ships in it, and every other one with the game.
        const auto OwnerOf = [&Roots](FStringView Path)
        {
            const auto Owner = Algo::FindIf(Roots, [Path](const FCookRoot& Root) { return Root.bOnDemand && Paths::IsAtOrUnder(Path, Root.Asset); });
            return Owner != Roots.end() ? Owner->Chunk : kMainChunkName;
        };
        TVector<FString> LooseFiles = GatherLooseFiles();

        FCookStep Step{ .AssetsTotal = Reachable.Num() };
        co_yield Step;

        FCookCache Cache(Global::GEngine->GetDerivedData().GetDirectory());
        for (const FName& Chunk : ChunkOrder)
        {
            FPakWriter Writer;
            const bool bIsMain = (Chunk == kMainChunkName);

            const int32 DoneBefore = Step.AssetsDone;
            for (const int32 Done : BundleChunkAssets(Writer, ByChunk[Chunk], Cache, Options.Steps, Result, Log))
            {
                Step.AssetsDone = DoneBefore + Done;
                co_yield Step;
            }

            int32 ChunkExtras = 0;
            if (bIsMain || Graph.IsPack(Chunk))
            {
                const bool bLoose = bIsMain && Options.bExtractScriptsAsLooseFiles;
                Log.Info(Format("{} loose files for '{}'...", bLoose ? "Copying" : "Bundling", Chunk));
                for (const FString& File : LooseFiles)
                {
                    if (OwnerOf(File) == Chunk)
                    {
                        const bool bShipped = bLoose ? WriteLooseFile(LooseDirectory, File, Log) : BundleVfsFile(Writer, File, Log);
                        ChunkExtras += bShipped ? 1 : 0;
                        co_yield Step;
                    }
                }
            }
            if (Graph.IsPack(Chunk))
            {
                if (ByChunk[Chunk].IsEmpty() && ChunkExtras == 0)
                {
                    Log.Warn(Format("the content pack '{}' has nothing in it", Chunk));
                }
                Writer.AddEntry(FContentPackListing::kPath, MakePackListing(Graph, Chunk, ByChunk[Chunk], [&](FStringView Path) { return OwnerOf(Path) == Chunk; }));
                ++ChunkExtras;
            }
            if (bIsMain)
            {
                const bool bShipsProjectIcon = BundleProjectIcon(Writer, OutputPakPath, Log);
                ChunkExtras += bShipsProjectIcon ? 1 : 0;
                if (BundleConfigWithProjectName(Writer, bShipsProjectIcon, Log)) { ++ChunkExtras; }
                ChunkExtras += BundleAuxConfigFiles(Writer, Log);

                Log.Info("Bundling engine resources...");
                const int32 NumEngine = BundleEngineResources(Writer, Log);
                ChunkExtras += NumEngine;
                Log.Info(Format("  bundled {} engine files", NumEngine));

                Log.Info("Bundling shaders...");
                int32 NumShaders = 0;
                for (const bool bWaiting : BundleShaders(Writer, NumShaders, Log))
                {
                    Step.bWaiting = bWaiting;
                    co_yield Step;
                }
                Step.bWaiting = false;
                ChunkExtras += NumShaders;
                Log.Info(Format("  bundled {} shaders", NumShaders));

                ChunkExtras += BundleExtras(Writer, Options, Log);

                {
                    const FString Stamp = Format("{:016x}", CMaterial::GetShaderTemplateHash());
                    if (Writer.AddEntry(CMaterial::CookedShaderTemplateHashPath,
                        TSpan<const uint8>(reinterpret_cast<const uint8*>(Stamp.GetData()), Stamp.Len())))
                    {
                        ++ChunkExtras;
                        Log.Info(Format("  + {} ({})", CMaterial::CookedShaderTemplateHashPath, Stamp));
                    }
                }

                {
                    THashSet<FGuid> Shipped;
                    for (const FCookNode* Node : Reachable)
                    {
                        // A pack lists its own, so the game only knows of them once it is mounted.
                        if (!Graph.IsPack(Node->Chunk))
                        {
                            Shipped.Add(Node->AssetGUID);
                        }
                    }
                    TVector<uint8> Bytes;
                    FMemoryWriter Ar(Bytes);
                    FAssetRegistry::Get().WriteToArchive(Ar, Shipped, [&](FStringView Path) { return OwnerOf(Path) == kMainChunkName; });
                    if (Writer.AddEntry("/Engine/AssetRegistry.bin",
                        TSpan<const uint8>(Bytes.GetData(), Bytes.Num())))
                    {
                        ++ChunkExtras;
                        Log.Info(Format("  + /Engine/AssetRegistry.bin (cooked, {} bytes, {} assets)", Bytes.Num(), Shipped.Num()));
                    }
                    if (Shipped.IsEmpty())
                    {
                        Log.Error("no cook root names an asset the editor knows, so the game would have nothing to load");
                    }
                }
            }

            const FString OutPath = ChunkPakPath(Chunk);
            Filesystem::MakeParentDirectoryTree(FStringView(*OutPath, OutPath.Len()));
            {
                FPakWriteTask Write(Writer, OutPath);
                for (Step.bWaiting = true; !Write.IsDone();)
                {
                    co_yield Step;
                }
                Step.bWaiting = false;
                if (!Write.Succeeded())
                {
                    Log.Error(Format("{} could not be written", OutPath));
                    co_return;
                }
            }
            WritePakContents(Writer, OutPath, Log);

            const int64 ChunkBytes = Filesystem::FileSize(OutPath);
            FCookChunkResult ChunkResult;
            ChunkResult.Chunk     = Chunk;
            ChunkResult.PakPath   = OutPath;
            ChunkResult.NumAssets = ByChunk[Chunk].Num();
            ChunkResult.NumExtras = ChunkExtras;
            ChunkResult.Bytes     = ChunkBytes;
            Result.Chunks.Add(Move(ChunkResult));

            Result.NumExtraFiles += ChunkExtras;

            Log.Info(Format("Wrote chunk '{}' -> {} ({} entries, {} bytes)",
                *Chunk.ToString(), *OutPath,
                Writer.NumEntries(), ChunkBytes));
        }

        Log.Info(Format("{} loaded asset(s) were unchanged since an earlier cook, {} were cooked", Cache.GetHits(), Cache.GetMisses()));

        TVector<FString> Written;
        for (const FCookChunkResult& Chunk : Result.Chunks)
        {
            Written.Emplace(VFS::FileName(Chunk.PakPath));
        }
        RemoveStalePaks(DataDirectory, PakStem, Written, Log);
        WarnOfOtherPacks(PackDirectory, Written, Log);

        Result.bSuccess = !Log.HasErrors();
    }
}
