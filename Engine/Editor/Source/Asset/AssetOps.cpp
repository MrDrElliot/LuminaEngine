#include "EditorPCH.h"
#include "Asset/AssetOps.h"
#include "Core/Plugin/MountRoots.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetRegistry/TextAssetTypes.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Containers/StringFormat.h"
#include "Core/CoreEditorDelegates.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "FileSystem/FileSystem.h"
#include "LuminaEditor.h"
#include "Paths/Paths.h"
#include "Settings/EditorFavorites.h"
#include "UI/Tools/EditorTool.h"
#include "UI/Tools/EditorToolContext.h"
#include "UI/Tools/EditorToolHost.h"
#include "World/ExternalEntities/ExternalEntities.h"
#include "World/World.h"
#include "World/WorldManager.h"

namespace Lumina::AssetOps
{
    namespace
    {
        FPathOpResult MoveFolder(FStringView OldFolder, FStringView NewFolder)
        {
            struct FFolderEntry
            {
                FFixedString OldPath;
                FFixedString NewPath;
            };

            // Snapshotted before the filesystem moves, since the walk cannot find them afterwards.
            TVector<FFolderEntry> Entries;

            VFS::RecursiveDirectoryIterator(OldFolder, [&](const VFS::FFileInfo& FileInfo)
            {
                if (FileInfo.IsDirectory() || !FileInfo.IsLAsset())
                {
                    return;
                }

                FStringView Old(FileInfo.VirtualPath.GetData(), FileInfo.VirtualPath.Len());
                if (!Old.StartsWith(OldFolder))
                {
                    return;
                }

                FFixedString NewPath(NewFolder.GetData(), NewFolder.Len());
                NewPath.Append(Old.GetData() + OldFolder.Len(), Old.Len() - OldFolder.Len());

                Entries.Emplace(FFixedString(Old.GetData(), Old.Len()), Move(NewPath));
            });

            if (!VFS::Rename(OldFolder, NewFolder))
            {
                return FPathOpResult::Fail(Lumina::Format("Could not move the folder at {}.", OldFolder));
            }

            // Only the directory portion changed, so no package content needs rewriting.
            for (const FFolderEntry& Entry : Entries)
            {
                CPackage::OnPackageMovedExternally(Entry.OldPath, Entry.NewPath);
                FAssetRegistry::Get().AssetRenamed(Entry.OldPath, Entry.NewPath);
                FCoreEditorDelegates::OnAssetRenamed.Broadcast(Entry.OldPath, Entry.NewPath);
            }

            FAssetRegistry::Get().TextAssetFolderRenamed(OldFolder, NewFolder);

            return FPathOpResult::Ok((uint32)Entries.Num());
        }

        FPathOpResult MoveAssetPackage(FStringView OldPath, FStringView NewPath)
        {
            // A world renamed below rereads its entity files from beside its new path, so they move first.
            const FFixedString OldEntities = ExternalEntities::EntitiesDirectory(OldPath);
            const FFixedString NewEntities = ExternalEntities::EntitiesDirectory(NewPath);
            const bool bHasEntities = VFS::IsDirectory(OldEntities);
            if (bHasEntities)
            {
                if (VFS::Exists(NewEntities))
                {
                    return FPathOpResult::Fail(Lumina::Format("{} already exists.", NewEntities));
                }
                VFS::CreateDir(VFS::Parent(NewEntities, true));
                if (FPathOpResult Moved = MoveFolder(OldEntities, NewEntities); !Moved.bSucceeded)
                {
                    return Moved;
                }
            }

            // RenamePackage owns the disk move plus the in-memory rename, so the registry follows it.
            if (!CPackage::RenamePackage(OldPath, NewPath))
            {
                if (bHasEntities && !MoveFolder(NewEntities, OldEntities).bSucceeded)
                {
                    return FPathOpResult::Fail(Lumina::Format("Could not move the package at {}, and its entity files are left at {}.", OldPath, NewEntities));
                }
                return FPathOpResult::Fail(Lumina::Format("Could not move the package at {}.", OldPath));
            }

            FAssetRegistry::Get().AssetRenamed(OldPath, NewPath);
            FCoreEditorDelegates::OnAssetRenamed.Broadcast(OldPath, NewPath);

            return FPathOpResult::Ok(1);
        }

        FPathOpResult MoveLooseFile(FStringView OldPath, FStringView NewPath)
        {
            if (!VFS::Rename(OldPath, NewPath))
            {
                return FPathOpResult::Fail(Lumina::Format("Could not move the file at {}.", OldPath));
            }

            // The sidecar carries a text asset's identity, so references survive only if it comes along.
            if (TextAsset::IsTextAssetPath(OldPath) || TextAsset::IsTextAssetPath(NewPath))
            {
                FAssetRegistry::Get().TextAssetRenamed(OldPath, NewPath);
                FCoreEditorDelegates::OnAssetRenamed.Broadcast(OldPath, NewPath);
                return FPathOpResult::Ok(1);
            }

            return FPathOpResult::Ok();
        }
    }

    TVector<FString> FindReadOnlyFiles(FStringView VirtualPath)
    {
        TVector<FString> ReadOnly;
        if (!VFS::IsDirectory(VirtualPath))
        {
            if (VFS::IsReadOnlyOnDisk(VirtualPath))
            {
                ReadOnly.Emplace(VirtualPath.GetData(), VirtualPath.Len());
            }

            // A world's entity files move and go with it.
            if (const FFixedString Entities = ExternalEntities::EntitiesDirectory(VirtualPath); VFS::IsDirectory(Entities))
            {
                ReadOnly.Append(FindReadOnlyFiles(Entities));
            }
            return ReadOnly;
        }

        VFS::RecursiveDirectoryIterator(VirtualPath, [&ReadOnly](const VFS::FFileInfo& Info)
        {
            if (!Info.IsDirectory() && Info.IsReadOnly())
            {
                ReadOnly.Emplace(*Info.VirtualPath, Info.VirtualPath.Len());
            }
        });
        return ReadOnly;
    }

    namespace
    {
        FString DescribeReadOnly(const TVector<FString>& ReadOnly, const char* Verb)
        {
            return ReadOnly.Num() == 1
                ? Lumina::Format("{} is read-only, so it was not {}. Make it writable first.", ReadOnly[0], Verb)
                : Lumina::Format("{} files are read-only, including {}, so nothing was {}. Make them writable first.", ReadOnly.Num(), ReadOnly[0], Verb);
        }
    }

    bool IsValidLeafName(FStringView Name, FString* OutReason)
    {
        const auto Fail = [OutReason](const char* Reason)
        {
            if (OutReason != nullptr)
            {
                *OutReason = Reason;
            }
            return false;
        };

        if (Name.IsEmpty())
        {
            return Fail("A name cannot be empty.");
        }

        if (Name == "." || Name == "..")
        {
            return Fail("A name cannot be '.' or '..'.");
        }

        for (const char Character : Name)
        {
            if (static_cast<unsigned char>(Character) < 0x20 || FStringView("<>:\"/\\|?*").Find(Character) != Constants::kIndexNone)
            {
                return Fail("A name cannot contain a path separator or any of < > : \" | ? *.");
            }
        }

        if (Name.Last() == '.' || Name.Last() == ' ' || Name[0] == ' ')
        {
            return Fail("A name cannot start with a space or end with a space or a dot.");
        }

        return true;
    }

    FPathOpResult MovePath(FStringView OldPath, FStringView NewPath)
    {
        if (OldPath.IsEmpty() || NewPath.IsEmpty())
        {
            return FPathOpResult::Fail("A move needs both a source and a destination.");
        }

        // A file whose stem is empty registers under no name, which is how a rename to 'Folder/' left an orphaned '.lasset'.
        const FStringView Leaf = VFS::FileName(NewPath);
        FString LeafReason;
        if (!IsValidLeafName(Leaf, &LeafReason))
        {
            return FPathOpResult::Fail(Lumina::Format("'{}' is not a valid name. {}", Leaf, LeafReason));
        }
        if (!VFS::IsDirectory(OldPath) && VFS::AssetName(NewPath).IsEmpty())
        {
            return FPathOpResult::Fail("A file needs a name before its extension.");
        }

        if (OldPath == NewPath)
        {
            return FPathOpResult::Fail("The source and the destination are the same path.");
        }

        if (!VFS::Exists(OldPath))
        {
            return FPathOpResult::Fail(Lumina::Format("Nothing exists at {}.", OldPath));
        }

        if (MountRoots::IsProtected(OldPath))
        {
            return FPathOpResult::Fail(Lumina::Format("{} is a mount root and cannot be moved.", OldPath));
        }

        if (const TVector<FString> ReadOnly = FindReadOnlyFiles(OldPath); !ReadOnly.IsEmpty())
        {
            return FPathOpResult::Fail(DescribeReadOnly(ReadOnly, "moved"));
        }

        if (VFS::Exists(NewPath))
        {
            return FPathOpResult::Fail(Lumina::Format("{} already exists.", NewPath));
        }

        // Moving a folder into itself would recurse forever, and the walk below cannot detect it after the fact.
        if (VFS::IsDirectory(OldPath) && Paths::IsAtOrUnder(NewPath, OldPath))
        {
            return FPathOpResult::Fail("A folder cannot be moved inside itself.");
        }

        const FStringView Parent = VFS::Parent(NewPath, true);
        if (!Parent.IsEmpty() && !VFS::Exists(Parent))
        {
            return FPathOpResult::Fail(Lumina::Format("{} does not exist, so nothing can be moved into it.", Parent));
        }

        // A folder may have a dot in its name, so what it is on disk decides rather than an extension.
        const FPathOpResult Result = VFS::IsDirectory(OldPath)  ? MoveFolder(OldPath, NewPath)
            : VFS::Extension(OldPath) == ".lasset"              ? MoveAssetPackage(OldPath, NewPath)
                                                                : MoveLooseFile(OldPath, NewPath);
        if (Result.bSucceeded)
        {
            EditorFavorites::OnPathMoved(OldPath, NewPath);
        }
        return Result;
    }

    FPathOpResult CreateFolder(FStringView VirtualPath)
    {
        if (VirtualPath.IsEmpty())
        {
            return FPathOpResult::Fail("A folder needs a path.");
        }

        if (VFS::Exists(VirtualPath))
        {
            return FPathOpResult::Fail(Lumina::Format("{} already exists.", VirtualPath));
        }

        const FStringView Parent = VFS::Parent(VirtualPath, true);
        if (!Parent.IsEmpty() && !VFS::Exists(Parent))
        {
            return FPathOpResult::Fail(Lumina::Format("{} does not exist, so nothing can be created in it.", Parent));
        }

        if (!VFS::CreateDir(VirtualPath))
        {
            return FPathOpResult::Fail(Lumina::Format("Could not create {}.", VirtualPath));
        }

        return FPathOpResult::Ok();
    }

    bool IsAnyWorldPlayingOrSimulating()
    {
        if (Global::GWorldManager == nullptr)
        {
            return false;
        }

        for (const TUniquePtr<FWorldContext>& Context : Global::GWorldManager->GetContexts())
        {
            if (Context && (Context->Type == EWorldType::Game || Context->Type == EWorldType::Simulation))
            {
                return true;
            }
        }

        return false;
    }

    bool IsLoadedWorldAsset(FStringView AssetPath)
    {
        if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(AssetPath))
        {
            if (CObject* Object = FindObject<CObject>(Data->AssetGUID))
            {
                return Object->IsA<CWorld>();
            }
        }

        return false;
    }

    FString FindDependentPrefabs(FStringView AssetPath)
    {
        const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(AssetPath);
        CClass* AssetClass = Data != nullptr ? FindObject<CClass>(Data->AssetClass) : nullptr;
        if (AssetClass == nullptr || !AssetClass->IsChildOf(CPrefab::StaticClass()))
        {
            return FString();
        }

        CPrefab* Prefab = LoadObject<CPrefab>(Data->AssetGUID);
        if (Prefab == nullptr)
        {
            return FString();
        }

        // FindDirectDependents walks loaded objects, so a prefab nobody opened has to be brought in first.
        for (const FAssetDataPtr& Referencer : FAssetRegistry::Get().GetReferencersOf(Data->AssetGUID))
        {
            CClass* ReferencerClass = Referencer != nullptr ? FindObject<CClass>(Referencer->AssetClass) : nullptr;
            if (ReferencerClass != nullptr && ReferencerClass->IsChildOf(CPrefab::StaticClass()))
            {
                LoadObject<CPrefab>(Referencer->AssetGUID);
            }
        }

        FString Dependents;
        for (const CPrefab* Dependent : Prefab->FindDirectDependents())
        {
            if (!Dependents.IsEmpty())
            {
                Dependents += ", ";
            }
            Dependents += *Dependent->GetName();
        }
        return Dependents;
    }

    FString FindPrefabEditRefusal(CPrefab& Prefab)
    {
        const CPackage* Package = Prefab.GetPackage();
        if (Package == nullptr)
        {
            return Lumina::Format("'{}' has no file to save to.", Prefab.GetName());
        }
        if (Prefab.IsUnresolvedVariant())
        {
            return Lumina::Format("'{}' is a variant whose parent could not be loaded.", Prefab.GetName());
        }

        const FFixedString Path = Package->GetPackagePath();
        if (const TVector<FString> ReadOnly = FindReadOnlyFiles(Path); !ReadOnly.IsEmpty())
        {
            return DescribeReadOnly(ReadOnly, "changed");
        }

        // Its editor saves the copy it opened with, which would undo anything written underneath it.
        const FEditorToolHost* Host = Global::GEditorEngine != nullptr ? Global::GEditorEngine->GetToolHost() : nullptr;
        FEditorTool* Editor = Host != nullptr ? Host->FindAssetEditor(&Prefab) : nullptr;
        if (Editor != nullptr && Editor->IsUnsavedDocument())
        {
            return Lumina::Format("'{}' is open with unsaved changes. Save or close it first.", Prefab.GetName());
        }
        return FString();
    }

    bool EditPrefab(CPrefab& Prefab, const TFunction<void()>& Edit, FString& OutError)
    {
        Prefab.CapturePreCommitState();
        Edit();

        // A variant saves only its delta, so without this the edit would be thrown away on save.
        if (Prefab.IsVariant())
        {
            Prefab.CaptureVariantDelta();
        }

        const FFixedString Path = Prefab.GetPackage()->GetPackagePath();
        const bool bSaved = CPackage::SavePackage(Prefab.GetPackage(), Path);
        if (bSaved)
        {
            FAssetRegistry::Get().AssetSaved(&Prefab);
            FCoreEditorDelegates::OnAssetSaved.Broadcast(&Prefab);
        }
        else
        {
            OutError = Lumina::Format("Could not save {}. The change is kept until you close the editor.", Path);
        }

        Prefab.PropagateEdit();
        return bSaved;
    }

    FDeleteAssetResult DeleteAsset(FStringView AssetPath, IEditorToolContext* Context)
    {
        FDeleteAssetResult Result;

        if (IsAnyWorldPlayingOrSimulating())
        {
            Result.Error = "Cannot delete while a world is playing or simulating.";
            return Result;
        }

        if (const TVector<FString> ReadOnly = FindReadOnlyFiles(AssetPath); !ReadOnly.IsEmpty())
        {
            Result.Error = DescribeReadOnly(ReadOnly, "deleted");
            return Result;
        }

        if (IsLoadedWorldAsset(AssetPath))
        {
            Result.Error = Lumina::Format("{} is the loaded world; open another world first.", AssetPath);
            return Result;
        }

        // Refused rather than cascaded, since a variant resolves to nothing without its parent and a nested copy loses its link.
        if (const FString Dependents = FindDependentPrefabs(AssetPath); !Dependents.IsEmpty())
        {
            Result.Error = Lumina::Format("{} is the parent of, or placed inside, {}. Change or delete those first.", AssetPath, Dependents);
            return Result;
        }

        CObject* AliveObject = nullptr;
        if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(AssetPath))
        {
            AliveObject = FindObject<CObject>(Data->AssetGUID);
        }

        // Pinned first, since dropping the instances' strong refs could free the prefab out from under us.
        TStrongObjectPtr<CObject> KeepAlive = AliveObject;
        if (AliveObject != nullptr && AliveObject->IsA<CPrefab>())
        {
            static_cast<CPrefab*>(AliveObject)->DestroyAllInstancesInLoadedWorlds();
        }

        if (AliveObject != nullptr && Context != nullptr)
        {
            Context->OnDestroyAsset(AliveObject);
        }

        if (!CPackage::DestroyPackage(AssetPath))
        {
            Result.Error = Lumina::Format("Could not destroy the package at {}.", AssetPath);
            return Result;
        }

        FCoreEditorDelegates::OnAssetDeleted.Broadcast(AssetPath);

        Result.bDeleted = true;
        if (!ExternalEntities::DeleteEntityFiles(AssetPath))
        {
            Result.Error = Lumina::Format("{} was deleted, but some of its entity files remain in {}.", AssetPath, ExternalEntities::EntitiesDirectory(AssetPath));
        }
        return Result;
    }
}
