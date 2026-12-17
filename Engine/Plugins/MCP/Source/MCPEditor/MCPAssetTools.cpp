#include "MCPAssetTools.h"

#include "Agent/AgentAssetResolve.h"
#include "Agent/AgentObjectEdit.h"
#include "Agent/AgentPropertyPath.h"
#include "Agent/AgentToolMarshal.h"
#include "Agent/AgentToolRegistry.h"
#include "MCPServer.h"
#include "MCPTextMatch.h"
#include "Asset/AssetOps.h"
#include "Core/Plugin/MountRoots.h"
#include "Assets/AssetEvents.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/Factories/Factory.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Object/Package/Package.h"
#include "FileSystem/FileSystem.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Session/SessionOps.h"
#include "Tools/Import/Importer.h"
#include "Tools/Import/ImportPipeline.h"
#include "UI/Tools/EditorAssetActions.h"

namespace Lumina::MCP
{
    namespace MCPAssetToolsInternal
    {
        constexpr const char* GAssetSaveHint = " Save with assets.save to persist.";
        constexpr const char* GAssetLocationHint = "Assets belong under a Content folder such as /Game/Content, since nothing scans for them elsewhere.";

        SAssetInfo DescribeAssetData(const FAssetData& Data)
        {
            SAssetInfo Info;
            Info.Name       = FString(*Data.AssetName.ToString());
            Info.Path       = FString(*Data.Path);
            Info.AssetClass = FString(*Data.AssetClass.ToString());
            Info.Guid       = FString(*Data.AssetGUID.ToString());
            return Info;
        }

        void CollectAssetReferencers(const FGuid& Guid, TVector<SAssetInfo>& Out)
        {
            for (const FAssetDataPtr& Data : FAssetRegistry::Get().GetReferencersOf(Guid))
            {
                if (Data != nullptr)
                {
                    Out.Add(DescribeAssetData(*Data));
                }
            }
        }

        // Each missing level is created in turn, because CreateDir does not build a chain.
        bool CreateAssetFolderChain(FStringView Path, size_t& OutCreated, FString& OutError)
        {
            TVector<FString> Missing;
            FStringView Walk(Path);

            while (!Walk.IsEmpty() && !VFS::Exists(Walk))
            {
                Missing.Emplace(Walk.GetData(), Walk.Len());

                const FStringView Up = VFS::Parent(Walk, true);

                // Parent hands back an unchanged view at the top, which would spin here forever.
                if (Up.Len() >= Walk.Len())
                {
                    break;
                }

                Walk = Up;
            }

            for (auto It = Missing.rbegin(); It != Missing.rend(); ++It)
            {
                const AssetOps::FPathOpResult Result = AssetOps::CreateFolder(FStringView(*It));
                if (!Result.bSucceeded)
                {
                    OutError = Result.Error;
                    return false;
                }
            }

            OutCreated = Missing.Num();
            return true;
        }

        // The extension names the asset kind, so a rename carries it over rather than taking it retyped.
        FFixedString AssetMoveDestination(const SMoveAssetParams& In)
        {
            const FStringView Source(In.Path);
            const FStringView Folder = In.DestinationFolder.IsEmpty()
                ? VFS::Parent(VFS::RemoveExtension(Source), true)
                : FStringView(In.DestinationFolder);

            if (In.NewName.IsEmpty())
            {
                return Paths::Combine(Folder, VFS::FileName(Source, false));
            }

            const FStringView Extension = VFS::Extension(Source);
            FFixedString Destination = Paths::Combine(Folder, FStringView(In.NewName));
            Destination.Append(Extension.GetData(), Extension.Len());
            return Destination;
        }

        bool ResolvesOn(CImporter* Importer, FStringView Key)
        {
            Agent::FResolvedProperty Target;
            FString Ignored;
            return Agent::ResolvePropertyPath(Importer->GetClass(), Importer, Key, Target, Ignored);
        }

        // A key no importer has is a typo, so it is refused before anything imports.
        bool CheckImporterSettings(const FJsonValue& Settings, FString& OutError)
        {
            for (const FJsonMember& Setting : Settings.Members())
            {
                const bool bKnown = Algo::AnyOf(CImporterRegistry::Get().GetImporters(), [&](CImporter* ImporterCDO)
                {
                    return ResolvesOn(ImporterCDO, Setting.Key.View());
                });
                if (!bKnown)
                {
                    OutError = Lumina::Format("'{}' is not a setting of any importer.", Setting.Key.View());
                    return false;
                }
            }
            return true;
        }

        // Settings names only fields of the importer class, so one call can carry keys for several formats.
        bool ApplyAssetImporterSettings(CImporter* Importer, const FJsonValue& Settings, FString& OutError)
        {
            for (const FJsonMember& Setting : Settings.Members())
            {
                Agent::FResolvedProperty Target;
                FString Ignored;
                if (!Agent::ResolvePropertyPath(Importer->GetClass(), Importer, Setting.Key.View(), Target, Ignored))
                {
                    continue;
                }
                const Agent::FMarshalResult Result = Agent::ReadProperty(Setting.Value, Target.Property, Target.ValuePtr,
                    Setting.Key.View());
                if (!Result.IsValid())
                {
                    OutError = Result.Error;
                    return false;
                }
            }
            return true;
        }

        // Parses, rebuilds and saves, leaving the asset unchanged in memory and on disk when any step fails.
        bool ReimportAndSave(CImporter* Importer, CObject* Asset, const FImportRequest& Request, FString& OutError)
        {
            FString ParseError;
            const bool bReimported = Importer->ParseSource(Request, ParseError, nullptr) && Importer->Reimport(Asset, Request, nullptr);
            Importer->ReleaseSourceData();
            if (!bReimported)
            {
                OutError = "the reimport failed and the asset was left unchanged" + (ParseError.IsEmpty() ? FString() : FString(" (") + ParseError + ")");
                return false;
            }
            CPackage* Package = Asset->GetPackage();
            if (Package == nullptr || !CPackage::SavePackage(Package, Package->GetPackagePath()))
            {
                OutError = "reimported in memory but could not be saved";
                return false;
            }
            FAssetRegistry::Get().AssetSaved(Asset);
            AssetEvents::BroadcastAssetDataChanged(Asset);
            return true;
        }

        void ImportAssetFile(FStringView File, const FString& Folder, const SImportAssetsParams& In,
            const FJsonValue& Settings, CImportPreset* Preset, SImportAssetsResult& Out)
        {
            const FString SourcePath(File);
            const FString FileName(VFS::FileName(File));

            CImporter* ImporterCDO = CImporterRegistry::Get().FindImporterForExtension(VFS::Extension(File));
            if (ImporterCDO == nullptr)
            {
                return;
            }

            // Sanitized as CPackage::CreatePackage names it, so a non-ASCII file is found again on a rerun.
            const FFixedString Destination = SanitizeObjectName(Paths::Combine(FStringView(Folder), VFS::FileName(File, true)));
            FFixedString OnDisk = Destination;
            CPackage::AddPackageExt(OnDisk);
            if (!In.ReplaceExisting && (FindObject<CPackage>(Destination) != nullptr || VFS::Exists(OnDisk)))
            {
                Out.Skipped++;
                return;
            }

            // A directory mixes formats, so a preset for one importer simply does not apply to the others.
            const FImportRequest Request{ FFixedString(*SourcePath), Destination, In.ReplaceExisting };
            ImportPipeline::FImportSetup Setup;
            if (ImportPipeline::PresetAppliesTo(Preset, ImporterCDO->GetClass()))
            {
                Setup.Preset = TStrongObjectPtr<CImportPreset>(Preset);
            }

            FString SettingsError;
            CImporter* Importer = ImportPipeline::CreateImporter(ImporterCDO->GetClass(), Request, Setup, SettingsError);
            if (Importer == nullptr || !ApplyAssetImporterSettings(Importer, Settings, SettingsError))
            {
                CImporterRegistry::DestroyImporter(Importer);
                Out.Failed.Add(FileName + ": " + SettingsError);
                return;
            }

            // Updating in place, as the content browser's reimport does, keeps the GUID and every reference to it.
            if (In.ReplaceExisting)
            {
                const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(FStringView(*Destination, Destination.Len()));
                CObject* Asset = Data != nullptr ? LoadObject<CObject>(Data->AssetGUID) : nullptr;
                if (Asset != nullptr && Importer->CanReimport(Asset->GetClass()))
                {
                    FString Error;
                    if (ReimportAndSave(Importer, Asset, Request, Error))
                    {
                        Out.Imported.Emplace(*Destination);
                    }
                    else
                    {
                        Out.Failed.Add(FileName + ": " + Error);
                    }
                    CImporterRegistry::DestroyImporter(Importer);
                    return;
                }
            }

            // Importers with a settings step read the source here, and building without it produces nothing.
            FImportResult Result;
            FString ParseError;
            if (Importer->ParseSource(Request, ParseError, nullptr))
            {
                Importer->Build(Request, Result, nullptr);
            }
            else
            {
                Result.Error = ParseError.IsEmpty() ? FString("The source could not be read.") : ParseError;
            }
            Importer->ReleaseSourceData();

            // A file holding several meshes names each File_Mesh, so the caller is told the paths that really exist.
            TVector<FString> CreatedPaths;
            for (const TStrongObjectPtr<CObject>& Created : Result.CreatedObjects)
            {
                if (Created.IsValid() && Created->GetPackage() != nullptr)
                {
                    CreatedPaths.Emplace(*Created->GetPackage()->GetPackagePath());
                }
            }

            Result.Finish(Request);
            CImporterRegistry::DestroyImporter(Importer);

            if (Result.Succeeded())
            {
                if (CreatedPaths.IsEmpty())
                {
                    Out.Imported.Emplace(*Destination);
                }
                for (FString& Path : CreatedPaths)
                {
                    Out.Imported.Add(Move(Path));
                }
            }
            else
            {
                Out.Failed.Add(FileName + ": " + Result.Error);
            }
        }

        void ImportAssetDirectory(FStringView Directory, const FString& Folder, const SImportAssetsParams& In,
            const FJsonValue& Settings, CImportPreset* Preset, SImportAssetsResult& Out)
        {
            Filesystem::IterateDirectory(Directory, [&](const Filesystem::FDirectoryEntry& Entry)
            {
                if (!Entry.IsDirectory())
                {
                    ImportAssetFile(Entry.FullPath, Folder, In, Settings, Preset, Out);
                    return;
                }

                if (!In.Recursive)
                {
                    return;
                }

                const FString SubFolder = Folder + "/" + FString(Entry.Name);
                if (!VFS::Exists(FStringView(SubFolder)) && !AssetOps::CreateFolder(FStringView(SubFolder)).bSucceeded)
                {
                    Out.Failed.Add(SubFolder + ": could not create folder");
                    return;
                }

                ImportAssetDirectory(Entry.FullPath, SubFolder, In, Settings, Preset, Out);
            });
        }

        // A class is creatable when a factory claims it or an ancestor of it; there is no abstract flag to ask.
    }
}

namespace Lumina
{
    FString CAssetsToolset::Search(const SSearchAssetsParams& In, SSearchAssetsResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        const int32 Limit = In.Limit > 0 ? In.Limit : 50;
        const int32 Offset = In.Offset > 0 ? In.Offset : 0;

        // Matching runs inside the predicate so a huge project is walked once, not collected twice.
        FAssetRegistry::Get().FindByPredicate([&](const FAssetData& Data)
        {
            const FString Name(*Data.AssetName.ToString());
            const FString Path(*Data.Path);
            const FString Class(*Data.AssetClass.ToString());

            if (!ContainsTextFold(FStringView(Class), In.AssetClass))
            {
                return false;
            }

            if (!ContainsTextFold(FStringView(Name), In.Contains) && !ContainsTextFold(FStringView(Path), In.Contains))
            {
                return false;
            }

            ++Out.Matched;

            if (Out.Matched > Offset && Out.Results.Num() < Limit)
            {
                Out.Results.Add(DescribeAssetData(Data));
            }

            return false;
        });

        if (Out.Matched == 0)
        {
            return {};
        }

        return {};
    }

    FString CAssetsToolset::ListFolders(const SListFoldersParams& In, SListFoldersResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        FString Root = In.Under.IsEmpty() ? FString("/Game/Content") : In.Under;
        const int32 Depth = In.Depth > 0 ? In.Depth : 2;

        FString Error;
        if (!IsWellFormedAssetPath(Root, Error))
        {
            return Error;
        }

        if (Root.Len() > 1 && Root.EndsWith('/'))
        {
            Root.LeftChopInline(1);
        }

        if (!VFS::Exists(Root))
        {
            return Lumina::Format("Nothing exists at {}.", Root);
        }

        const size_t RootDepth = (size_t)Algo::Count(Root, '/');

        THashMap<FString, int32> Counts;

        VFS::RecursiveDirectoryIterator(Root, [&](const VFS::FFileInfo& FileInfo)
        {
            const FStringView Path(FileInfo.VirtualPath.GetData(), FileInfo.VirtualPath.Len());

            // The editor keeps its own bookkeeping in dot folders, which are not content.
            if (Path.Find("/.") != Constants::kIndexNone)
            {
                return;
            }

            const FStringView Folder = FileInfo.IsDirectory() ? Path : VFS::Parent(Path, true);

            const size_t FolderDepth = (size_t)Algo::Count(Folder, '/');
            if (FolderDepth > RootDepth + (size_t)Depth)
            {
                return;
            }

            FString Key(Folder.GetData(), Folder.Len());

            auto It = Counts.Find(Key);
            if (It == nullptr)
            {
                It = &Counts.FindOrAdd(Lumina::Move(Key), 0);
            }

            if (!FileInfo.IsDirectory() && FileInfo.IsLAsset())
            {
                ++(*It);
            }
        });

        for (const auto& [Path, AssetCount] : Counts)
        {
            SFolderInfo Info;
            Info.Path       = Path;
            Info.AssetCount = AssetCount;

            Out.Folders.Add(Lumina::Move(Info));
        }

        Algo::Sort(Out.Folders,
            [](const SFolderInfo& A, const SFolderInfo& B) { return A.Path < B.Path; });

        return {};
    }

    FString CAssetsToolset::CreateFolder(const SAssetPathParams& In, SPathOpResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        FString Error;
        if (!IsWellFormedAssetPath(In.Path, Error))
        {
            return Error;
        }

        if (!MountRoots::IsInFolder(FStringView(In.Path), MountRoots::kContent))
        {
            return "Folders belong under a Content folder such as /Game/Content, since nothing scans for assets elsewhere.";
        }

        size_t Missing = 0;
        if (!CreateAssetFolderChain(FStringView(In.Path), Missing, Error))
        {
            return Error;
        }

        if (Missing == 0)
        {
            return Lumina::Format("{} already exists.", In.Path);
        }

        Out.Path = In.Path;

        return {};
    }

    FString CAssetsToolset::Move(const SMoveAssetParams& In, SPathOpResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        if (In.DestinationFolder.IsEmpty() && In.NewName.IsEmpty())
        {
            return "Set DestinationFolder, NewName or both.";
        }

        FString Error;
        if (!IsWellFormedAssetPath(In.Path, Error))
        {
            return Error;
        }

        if (!MountRoots::IsInFolder(FStringView(In.Path), MountRoots::kContent))
        {
            return GAssetLocationHint;
        }

        if (!In.NewName.IsEmpty() && !AssetOps::IsValidLeafName(FStringView(In.NewName), &Error))
        {
            return Error;
        }

        if (!In.DestinationFolder.IsEmpty())
        {
            if (!IsWellFormedAssetPath(In.DestinationFolder, Error))
            {
                return Error;
            }

            if (!MountRoots::IsInFolder(FStringView(In.DestinationFolder), MountRoots::kContent))
            {
                return GAssetLocationHint;
            }

            if (!VFS::IsDirectory(In.DestinationFolder))
            {
                return Lumina::Format(
                    "{} is not a folder. Use assets.create_folder first.", In.DestinationFolder);
            }
        }

        const FFixedString Destination = AssetMoveDestination(In);
        const FStringView Final(*Destination, Destination.Len());

        const AssetOps::FPathOpResult Result = AssetOps::MovePath(FStringView(In.Path), Final);
        if (!Result.bSucceeded)
        {
            return Result.Error;
        }

        Out.Path      = FString(Final.GetData(), Final.Len());
        Out.Relocated = (int32)Result.AssetsRelocated;

        return {};
    }

    FString CAssetsToolset::Duplicate(const SAssetRefParams& In, SPathOpResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        CObject* Source = nullptr;
        FString Error;
        if (!Agent::ResolveAssetObject(FStringView(In.Asset), Source, Error))
        {
            return Error;
        }

        FFixedString NewPath;
        if (DuplicateAsset(FStringView(*Source->GetPackage()->GetPackagePath()), NewPath) == nullptr)
        {
            return Lumina::Format("Could not duplicate {}.", In.Asset);
        }

        Out.Path = *NewPath;
        return {};
    }

    FString CAssetsToolset::Save(const SAssetRefParams& In, SSaveAssetResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        CObject* Object = nullptr;
        FString Error;
        if (!Agent::ResolveAssetObject(FStringView(In.Asset), Object, Error))
        {
            return Error;
        }

        if (!SessionOps::SaveAsset(Object, Error))
        {
            return Error;
        }

        Out.Path = FString(*Object->GetPackage()->GetPackagePath());

        return {};
    }

    FString CAssetsToolset::Import(const SImportAssetsParams& In, SImportAssetsResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        FString Error;
        if (!IsWellFormedAssetPath(In.DestinationFolder, Error))
        {
            return Error;
        }

        if (!MountRoots::IsInFolder(FStringView(In.DestinationFolder), MountRoots::kContent))
        {
            return GAssetLocationHint;
        }

        const FFixedString Source = Paths::Normalize(FStringView(In.Source));
        if (!Filesystem::Exists(Source))
        {
            return Lumina::Format("{} does not exist.", In.Source);
        }

        FJsonValue Settings = FJsonValue::MakeObject();
        if (!In.Settings.IsEmpty())
        {
            if (!FJsonValue::Parse(In.Settings, Settings) || !Settings.IsObject())
            {
                return "Settings must be a JSON object of importer properties.";
            }
        }
        if (!CheckImporterSettings(Settings, Error))
        {
            return Error;
        }

        CImportPreset* Preset = nullptr;
        if (!In.Preset.IsEmpty())
        {
            CObject* PresetObject = nullptr;
            if (!Agent::ResolveAssetObject(FStringView(In.Preset), PresetObject, Error))
            {
                return Error;
            }
            Preset = Cast<CImportPreset>(PresetObject);
            if (Preset == nullptr)
            {
                return Lumina::Format("{} is not an import preset.", In.Preset);
            }
        }

        size_t Created = 0;
        if (!CreateAssetFolderChain(FStringView(In.DestinationFolder), Created, Error))
        {
            return Error;
        }

        if (Filesystem::IsDirectory(Source))
        {
            ImportAssetDirectory(Source, In.DestinationFolder, In, Settings, Preset, Out);
        }
        else
        {
            ImportAssetFile(Source, In.DestinationFolder, In, Settings, Preset, Out);
        }

        return {};
    }

    FString CAssetsToolset::Reimport(const SReimportAssetParams& In, SPathOpResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        CObject* Object = nullptr;
        FString Error;
        if (!Agent::ResolveAssetObject(FStringView(In.Asset), Object, Error))
        {
            return Error;
        }

        FJsonValue Settings = FJsonValue::MakeObject();
        if (!In.Settings.IsEmpty() && (!FJsonValue::Parse(In.Settings, Settings) || !Settings.IsObject()))
        {
            return "Settings must be a JSON object of importer properties.";
        }

        const FFixedString Source = In.Source.IsEmpty() ? FFixedString() : Paths::Normalize(FStringView(In.Source));
        FImportRequest Request;
        CImporter* Importer = ImportPipeline::CreateReimporter(Cast<CAsset>(Object), FStringView(*Source, Source.Len()), Request, Error);
        if (Importer == nullptr)
        {
            return Error;
        }

        for (const FJsonMember& Setting : Settings.Members())
        {
            if (!ResolvesOn(Importer, Setting.Key.View()))
            {
                CImporterRegistry::DestroyImporter(Importer);
                return Lumina::Format("'{}' is not a setting of {}.", Setting.Key.View(), Importer->GetClass()->GetName());
            }
        }

        const bool bReimported = ApplyAssetImporterSettings(Importer, Settings, Error) && ReimportAndSave(Importer, Object, Request, Error);
        CImporterRegistry::DestroyImporter(Importer);
        if (!bReimported)
        {
            return Error;
        }
        Out.Path = FString(*Object->GetPackage()->GetPackagePath());
        return {};
    }

    FString CAssetsToolset::ImportStatus(const SImportStatusParams& In, SImportStatusResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;

        auto Describe = [&](CAsset* Asset)
        {
            SImportStatusEntry Entry;
            Entry.Path = FString(*Asset->GetPackage()->GetPackagePath());
            const ImportPipeline::EImportStatus Status = ImportPipeline::GetImportStatus(Asset, Entry.Detail);
            if (In.bOnlyOutOfDate && Status != ImportPipeline::EImportStatus::SourceChanged && Status != ImportPipeline::EImportStatus::SettingsChanged)
            {
                return;
            }
            const SImportRecord& Record = Asset->GetImportRecord();
            Entry.Status   = ImportPipeline::ToString(Status);
            Entry.Preset   = Record.Preset;
            Entry.Settings = Record.Settings;
            if (CImporter* Reimporter = CImporterRegistry::Get().FindReimporter(Asset->GetClass()))
            {
                Entry.Source = Reimporter->GetReimportSourcePath(Asset);
            }
            Out.Assets.Add(Lumina::Move(Entry));
        };

        CObject* Object = nullptr;
        FString Error;
        if (Agent::ResolveAssetObject(FStringView(In.Path), Object, Error))
        {
            if (CAsset* Asset = Cast<CAsset>(Object))
            {
                Describe(Asset);
            }
            return {};
        }

        const FStringView Folder(In.Path);
        if (!VFS::IsDirectory(Folder))
        {
            return Error;
        }
        for (const FAssetDataPtr& Data : FAssetRegistry::Get().FindByPredicate([Folder](const FAssetData& Candidate) { return Candidate.Path.View().StartsWith(Folder); }))
        {
            if (CAsset* Asset = Cast<CAsset>(LoadObject<CObject>(Data->AssetGUID)); Asset != nullptr && Asset->GetImportRecord().IsSet())
            {
                Describe(Asset);
            }
        }
        return {};
    }

    FString CAssetsToolset::ListClasses(const SListAssetClassesParams& In, SListAssetClassesResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        auto List = [&In, &Out](CClass* Class, CFactory* Factory)
        {
            SAssetClassInfo Info;
            Info.Name                 = FString(*Class->GetName().ToString());
            Info.Category             = Factory->GetCategory();
            Info.bHasCreationDialogue = Factory->HasCreationDialogue();

            if (ContainsTextFold(FStringView(Info.Name), In.Contains)
                || ContainsTextFold(FStringView(Info.Category), In.Contains))
            {
                Out.Classes.Add(Lumina::Move(Info));
            }
        };

        for (CFactory* Factory : CFactoryRegistry::Get().GetFactories())
        {
            CClass* Class = Factory != nullptr ? Factory->GetAssetClass() : nullptr;
            if (Class == nullptr)
            {
                continue;
            }
            List(Class, Factory);

            // A factory for a base such as CDataAsset also makes every subclass, script ones included.
            for (TObjectIterator<CClass> It; It; ++It)
            {
                if (*It != Class && (*It)->IsChildOf(Class) && CFactoryRegistry::Get().FindFactory(*It) == Factory)
                {
                    List(*It, Factory);
                }
            }
        }

        return {};
    }

    FString CAssetsToolset::Create(const SCreateAssetParams& In, SAssetInfo& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        FString Error;
        CClass* Class = Agent::FindClassByName(FStringView(In.ClassName), nullptr, Error);
        if (Class == nullptr)
        {
            return Error + " Call assets.list_classes.";
        }

        CFactory* Factory = CFactoryRegistry::Get().FindFactory(Class);
        if (Factory == nullptr)
        {
            return Lumina::Format(
                "{} is not a creatable asset class. Call assets.list_classes.", In.ClassName);
        }

        FFixedString Path;
        if (!MakeNewAssetPath(In.Folder, In.Name, Path, Error))
        {
            return Error;
        }

        FString CreateError;
        const TStrongObjectPtr<CObject> Asset = CFactory::CreateAsset(Factory, Class, FStringView(*Path, Path.Len()), CreateError);
        if (!Asset)
        {
            return Lumina::Format("{} at {}: {}.", In.ClassName, Path, CreateError);
        }

        Out.Name       = FString(*Asset->GetName().ToString());
        Out.Path       = FString(*Path);
        Out.AssetClass = In.ClassName;
        Out.Guid       = FString(*Asset->GetGUID().ToString());

        return {};
    }

    FString CAssetsToolset::Describe(const SAssetRefParams& In, SDescribeAssetResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        CObject* Asset = nullptr;
        FString Error;
        if (!Agent::ResolveAssetObject(FStringView(In.Asset), Asset, Error))
        {
            return Error;
        }

        FJsonValue Properties;
        if (const Agent::FMarshalResult Written = Agent::WriteStruct(Asset->GetClass(), Asset, Properties);
            !Written.IsValid())
        {
            return Written.Error;
        }

        Out.Name       = FString(*Asset->GetName().ToString());
        Out.ClassName  = FString(*Asset->GetClass()->GetName().ToString());
        Out.Guid       = FString(*Asset->GetGUID().ToString());
        Out.Properties = Properties.ToString();

        if (CPackage* Package = Asset->GetPackage())
        {
            Out.Path = FString(*Package->GetPackagePath());
        }

        Agent::CollectUnwritableFields(Asset->GetClass(), FStringView(), Out.UnwritableFields);
        CollectAssetReferencers(Asset->GetGUID(), Out.Referencers);

        return {};
    }

    FString CAssetsToolset::SetProperty(const SSetAssetPropertyParams& In, SAssetPropertyResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        CObject* Asset = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.Asset), Asset, Error))
        {
            return Error;
        }

        FJsonValue Value;
        if (!FJsonValue::Parse(In.Value, Value))
        {
            return "Value is not JSON. Strings need quotes, so \"Torch\" rather than Torch.";
        }

        const Agent::FObjectEditResult Edit = Agent::SetObjectProperty(
            Asset->GetClass(), Asset, Asset, FStringView(In.Path), Value, "Set Asset Property (agent)");

        if (!Edit.IsValid())
        {
            return Edit.Error;
        }

        Out.Previous  = Edit.Previous;
        Out.Current   = Edit.Current;
        Out.bUndoable = Edit.bUndoable;

        return {};
    }

    FString CAssetsToolset::Delete(const SDeleteAssetParams& In, SDeleteAssetResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAssetToolsInternal;
        const TOptional<FGuid> Guid = Agent::ParseAssetGuid(FStringView(In.Asset));
        if (!Guid.IsSet())
        {
            return Lumina::Format("'{}' is neither a GUID nor an asset path.", In.Asset);
        }

        // The registry knows the path without loading, which a file about to go should not need.
        const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(*Guid);
        if (Data == nullptr)
        {
            return Lumina::Format("No asset has GUID {}.", In.Asset);
        }

        Out.Path = FString(*Data->Path);
        CollectAssetReferencers(*Guid, Out.Referencers);

        if (!Out.Referencers.IsEmpty() && !In.bForce)
        {
            return {};
        }

        const AssetOps::FDeleteAssetResult Deleted =
            AssetOps::DeleteAsset(FStringView(Out.Path), SessionOps::GetToolContext());
        if (!Deleted.bDeleted)
        {
            return Deleted.Error;
        }

        Out.bDeleted = true;
        return {};
    }
    FString CAssetsToolset::Resave(const SResaveAssetsParams& In, SResaveAssetsResult& Out)
    {
        if (!In.Folder.IsEmpty() && !In.Folder.StartsWith("/"))
        {
            return Lumina::Format("'{}' is not a content folder. Pass one such as /Game/Content/Materials.", In.Folder);
        }

        SessionOps::FResaveReport Report = SessionOps::ResavePackages(FStringView(In.Folder), In.bForce, In.bDryRun);
        Out.Checked = Report.Checked;
        Out.Resaved = Lumina::Move(Report.Resaved);
        Out.Failed = Lumina::Move(Report.Failed);
        if (!Out.Failed.IsEmpty())
        {
            return Lumina::Format("{} of {} packages could not be resaved, first {}. The log names each.", Out.Failed.Num(), Out.Checked, Out.Failed[0]);
        }
        return {};
    }

    FString CAssetsToolset::Validate(const SValidateAssetsParams& In, SValidateAssetsResult& Out)
    {
        if (!In.Folder.IsEmpty() && !In.Folder.StartsWith("/"))
        {
            return Lumina::Format("'{}' is not a content folder. Pass one such as /Game/Content/Materials.", In.Folder);
        }

        TVector<SessionOps::FAssetIssue> Issues = SessionOps::ValidateAssets(FStringView(In.Folder), In.bLoad, Out.Checked);
        Algo::StableSort(Issues, [](const SessionOps::FAssetIssue& A, const SessionOps::FAssetIssue& B) { return A.Severity > B.Severity; });

        for (const SessionOps::FAssetIssue& Issue : Issues)
        {
            const bool bError = Issue.Severity == SessionOps::EAssetIssueSeverity::Error;
            ++(bError ? Out.Errors : Out.Warnings);
            if (Out.Issues.Num() < Math::Max(In.MaxIssues, 0))
            {
                Out.Issues.Add({ Issue.Path, bError ? "Error" : "Warning", Issue.Message });
            }
        }
        Out.bTruncated = Out.Issues.Num() < Issues.Num();

        if (In.bFailOnErrors && Out.Errors > 0)
        {
            FString Summary = Lumina::Format("{} errors in {} packages.", Out.Errors, Out.Checked);
            for (const SAssetIssueInfo& Issue : Out.Issues)
            {
                if (Issue.Severity == "Error")
                {
                    Summary += Lumina::Format("\n{}: {}", Issue.Path, Issue.Message);
                }
            }
            return Summary;
        }
        return {};
    }
}
