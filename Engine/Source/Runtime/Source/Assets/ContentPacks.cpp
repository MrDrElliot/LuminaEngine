#include "RuntimePCH.h"
#include "ContentPacks.h"

#include "Assets/AssetRegistry/CookRoot.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Containers/Algorithm.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/ObjectArray.h"
#include "Core/Object/ObjectIteration.h"
#include "Core/Object/Package/Package.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Threading/Thread.h"
#include "Core/Versioning/CoreVersion.h"
#include "FileSystem/FileSystem.h"
#include "FileSystem/PakFileSystem.h"
#include "Pak/PakArchive.h"
#include "Paths/Paths.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina
{
    namespace
    {
        constexpr uint32 kPackTag = 0x314B4350;
        constexpr FStringView kPakExtension = ".pak";

        FString PackFile(const FString& Name)
        {
            return Name.EndsWith(kPakExtension) ? Name : Format("{}/{}/{}{}", Paths::GetGameDataDirectory(), Paths::ContentPackDirectory, Name, kPakExtension);
        }

        // The folders a project puts in a pack, which an editor already has as loose files.
        TVector<FString> ProjectFolders(const FString& Name)
        {
            TVector<FString> Folders;
            for (const FCookRoot& Root : Global::GEngine->GetCookRoots())
            {
                if (Root.bOnDemand && Root.Chunk == FName(Name))
                {
                    Folders.Add(Root.Asset);
                }
            }
            return Folders;
        }

        // Frees what nothing refers to, over and over, since freeing one asset can let go of the last use of another.
        CObjectBase* FreeUnused(const THashSet<const CPackage*>& Packages)
        {
            while (true)
            {
                Object::Internal::FlushPendingDestroys([&Packages](const CObjectBase* Object) { return Packages.Contains(Object->GetPackage()); });

                CObjectBase* InUse = nullptr;
                TVector<CObjectBase*> Unused;
                ForEachObject([&](CObjectBase* Object, int32)
                {
                    if (Packages.Contains(Object->GetPackage()))
                    {
                        if (Object->GetStrongRefCount() == 0)
                        {
                            Unused.Add(Object);
                        }
                        else
                        {
                            InUse = Object;
                        }
                    }
                });
                if (Unused.IsEmpty())
                {
                    return InUse;
                }
                for (CObjectBase* Object : Unused)
                {
                    Object->DestroyIfUnreferenced();
                }
            }
        }

        // Forgets every one of these assets that was loaded, from here or from where the game had it, so the next load reads the file mounted by then. False, naming one, when any is in use.
        bool Unload(const TVector<FAssetDataPtr>& Assets, FString& OutInUse)
        {
            const auto GatherLoaded = [&Assets]
            {
                THashSet<const CPackage*> Loaded;
                for (const FAssetDataPtr& Asset : Assets)
                {
                    const FAssetDataPtr Listed = FAssetRegistry::Get().GetAssetByGUID(Asset->AssetGUID);
                    for (const FAssetDataPtr& Data : { Asset, Listed != nullptr ? Listed : Asset })
                    {
                        if (const CPackage* Package = CPackage::FindPackageByPath(Data->Path))
                        {
                            Loaded.Add(Package);
                        }
                    }
                }
                return Loaded;
            };
            if (GatherLoaded().IsEmpty())
            {
                return true;
            }

            // A load on another thread holds objects nothing refers to yet.
            Jobs::WaitForSpawned();

            const THashSet<const CPackage*> Loaded = GatherLoaded();
            if (const auto Edited = Algo::FindIf(Loaded, [](const CPackage* Package) { return Package->IsDirty(); }); Edited != Loaded.end())
            {
                OutInUse = FString(*(*Edited)->GetPackagePath());
                return false;
            }
            const CObjectBase* InUse = FreeUnused(Loaded);
            if (InUse != nullptr)
            {
                DotNet::CollectGarbage();
                InUse = FreeUnused(Loaded);
            }
            if (InUse != nullptr)
            {
                OutInUse = FString(*InUse->GetPackage()->GetPackagePath());
                return false;
            }
            for (const CPackage* Package : Loaded)
            {
                const_cast<CPackage*>(Package)->Unload();
            }
            return true;
        }

        bool Overlaps(const FAssetListing& A, const FAssetListing& B)
        {
            return Algo::AnyOf(A.Assets, [&B](const FAssetDataPtr& Data) { return Algo::Contains(B.Assets, Data); })
                || Algo::AnyOf(A.TextAssets, [&B](const FTextAssetDataPtr& Data) { return Algo::Contains(B.TextAssets, Data); });
        }
    }

    void FContentPackListing::Write(FArchive& Ar, TVector<FGuid> Needs, const THashSet<FGuid>& Shipped, const TFunction<bool(FStringView)>& ShipsTextFile)
    {
        uint32 Tag         = kPackTag;
        int32  FileVersion = Global::GPackageFileLuminaVersion.FileVersion;
        uint64 Shaders     = CMaterial::GetShaderTemplateHash();
        Ar << Tag << FileVersion << Shaders << Needs;
        FAssetRegistry::Get().WriteToArchive(Ar, Shipped, ShipsTextFile);
    }

    bool FContentPackListing::Read(FArchive& Ar)
    {
        uint32 Tag = 0;
        Ar << Tag;
        if (Tag != kPackTag)
        {
            return false;
        }
        Ar << FileVersion << ShaderTemplateHash << Needs;
        return !Ar.HasError() && FAssetRegistry::ReadListing(Ar, Contents);
    }

    const FContentPacks::FPack* FContentPacks::Find(const FString& Name) const
    {
        const auto Found = Algo::FindIf(Packs, [&Name](const FPack& Pack) { return Paths::PathsEqual(Pack.Name, Name); });
        return Found != Packs.end() ? &*Found : nullptr;
    }

    bool FContentPacks::Mount(const FString& Name)
    {
        if (IsMounted(Name))
        {
            return true;
        }

        FPack Pack{ .Name = Name };
        if (!Paths::IsPackagedGame())
        {
            if (const TVector<FString> Folders = ProjectFolders(Name); !Folders.IsEmpty())
            {
                Pack.Contents.Assets = FAssetRegistry::Get().FindByPredicate([&Folders](const FAssetData& Data)
                {
                    return Algo::AnyOf(Folders, [&Data](const FString& Folder) { return Paths::IsAtOrUnder(Data.Path, Folder); });
                });
                Packs.Add(Move(Pack));
                return true;
            }
        }

        const FString File = PackFile(Name);
        const TSharedPtr<FPakArchive> Archive = FPakArchive::Open(File);
        TVector<uint8> Bytes;
        if (Archive == nullptr || !Archive->ReadEntry(FContentPackListing::kPath, Bytes))
        {
            LOG_ERROR("The content pack '{}' was not mounted, since {} is {}.", Name, File, Archive == nullptr ? "missing or damaged" : "a pak but not a content pack");
            return false;
        }

        FContentPackListing Listing;
        FMemoryReader Reader(Bytes);
        if (!Listing.Read(Reader))
        {
            LOG_ERROR("The content pack '{}' was not mounted, since its list of assets is damaged.", Name);
            return false;
        }
        if (Listing.FileVersion > Global::GPackageFileLuminaVersion.FileVersion || Listing.ShaderTemplateHash != CMaterial::GetShaderTemplateHash())
        {
            LOG_ERROR("The content pack '{}' was not mounted, since it was cooked for another version of this game. Package it again with the engine this game was built with.", Name);
            return false;
        }
        if (const auto Missing = Algo::FindIf(Listing.Needs, [](const FGuid& Asset) { return FAssetRegistry::Get().GetAssetByGUID(Asset) == nullptr; }); Missing != Listing.Needs.end())
        {
            LOG_ERROR("The content pack '{}' was not mounted, since it uses the asset {}, which this game does not have. Package both from the same project.", Name, *Missing);
            return false;
        }
        if (FString InUse; !Unload(Listing.Contents.Assets, InUse))
        {
            LOG_ERROR("The content pack '{}' was not mounted, since it replaces {}, which is in use. Mount it before that loads.", Name, InUse);
            return false;
        }

        Pack.Contents = Move(Listing.Contents);
        for (const FString& Alias : Archive->GetTopLevelAliases())
        {
            if (!FContentPackListing::kPath.StartsWith(Alias))
            {
                Pack.Systems.Add(&VFS::Mount<VFS::FPakFileSystem>(FFixedString(Alias), Archive));
            }
        }
        Pack.Replaced = FAssetRegistry::Get().AddListing(Pack.Contents);
        LOG_DISPLAY("Mounted the content pack '{}' with {} asset(s), {} of them replacing the game's.", Name, Pack.Contents.Assets.Num(), Pack.Replaced.Assets.Num());
        Packs.Add(Move(Pack));
        return true;
    }

    bool FContentPacks::Unmount(const FString& Name)
    {
        const FPack* const Pack = Find(Name);
        if (Pack == nullptr)
        {
            LOG_WARN("The content pack '{}' is not mounted.", Name);
            return false;
        }

        // One mounted since may have replaced this one's assets, and puts them back when it goes.
        const int32 Index = static_cast<int32>(Pack - Packs.GetData());
        for (int32 Later = Index + 1; Later < Packs.Num(); ++Later)
        {
            if (Overlaps(Packs[Later].Replaced, Pack->Contents))
            {
                LOG_ERROR("The content pack '{}' was not unmounted, since '{}' replaces some of its assets. Unmount that one first.", Name, Packs[Later].Name);
                return false;
            }
        }

        if (!Pack->Systems.IsEmpty())
        {
            if (FString InUse; !Unload(Pack->Contents.Assets, InUse))
            {
                LOG_ERROR("The content pack '{}' was not unmounted, since {} is in use.", Name, InUse);
                return false;
            }
            FAssetRegistry::Get().RemoveListing(Pack->Contents, Pack->Replaced);
            for (const VFS::IFileSystem* System : Pack->Systems)
            {
                VFS::Unmount(*System);
            }
        }
        Packs.RemoveAt(Index);
        LOG_DISPLAY("Unmounted the content pack '{}'.", Name);
        return true;
    }

    TVector<FString> FContentPacks::GetMounted() const
    {
        TVector<FString> Names;
        for (const FPack& Pack : Packs)
        {
            Names.Add(Pack.Name);
        }
        return Names;
    }

    TVector<FString> FContentPacks::GetAvailable() const
    {
        TVector<FString> Names;
        if (!Paths::IsPackagedGame())
        {
            for (const FCookRoot& Root : Global::GEngine->GetCookRoots())
            {
                if (Root.bOnDemand)
                {
                    Names.AddUnique(Root.Chunk.ToString());
                }
            }
            return Names;
        }

        const FString Directory = Format("{}/{}", Paths::GetGameDataDirectory(), Paths::ContentPackDirectory);
        if (Filesystem::IsDirectory(Directory))
        {
            Filesystem::IterateDirectory(Directory, [&Names](const Filesystem::FDirectoryEntry& Entry)
            {
                if (!Entry.IsDirectory() && Entry.GetExtension() == kPakExtension)
                {
                    Names.Emplace(VFS::FileName(Entry.Name, true));
                }
            });
        }
        Algo::Sort(Names);
        return Names;
    }

    TVector<FString> FContentPacks::GetAssets(const FString& Name) const
    {
        TVector<FString> Paths;
        if (const FPack* const Pack = Find(Name))
        {
            for (const FAssetDataPtr& Asset : Pack->Contents.Assets)
            {
                Paths.Emplace(FStringView(Asset->Path));
            }
        }
        Algo::Sort(Paths);
        return Paths;
    }

    namespace
    {
        FContentPacks* PacksOnMainThread()
        {
            if (Global::GEngine == nullptr || !Threading::IsMainThread())
            {
                LOG_ERROR("Content packs can only be used from the main thread of a running game.");
                return nullptr;
            }
            return &Global::GEngine->GetContentPacks();
        }
    }

    bool ContentPacks::Mount(const FString& Name)
    {
        FContentPacks* const Packs = PacksOnMainThread();
        return Packs != nullptr && Packs->Mount(Name);
    }

    bool ContentPacks::Unmount(const FString& Name)
    {
        FContentPacks* const Packs = PacksOnMainThread();
        return Packs != nullptr && Packs->Unmount(Name);
    }

    bool ContentPacks::IsMounted(const FString& Name)
    {
        const FContentPacks* const Packs = PacksOnMainThread();
        return Packs != nullptr && Packs->IsMounted(Name);
    }

    TVector<FString> ContentPacks::GetMounted()
    {
        const FContentPacks* const Packs = PacksOnMainThread();
        return Packs != nullptr ? Packs->GetMounted() : TVector<FString>();
    }

    TVector<FString> ContentPacks::GetAvailable()
    {
        const FContentPacks* const Packs = PacksOnMainThread();
        return Packs != nullptr ? Packs->GetAvailable() : TVector<FString>();
    }

    TVector<FString> ContentPacks::GetAssets(const FString& Name)
    {
        const FContentPacks* const Packs = PacksOnMainThread();
        return Packs != nullptr ? Packs->GetAssets(Name) : TVector<FString>();
    }
}
