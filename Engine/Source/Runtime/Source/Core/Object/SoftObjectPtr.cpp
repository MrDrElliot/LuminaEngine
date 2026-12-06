#include "RuntimePCH.h"
#include "SoftObjectPtr.h"

#include "Assets/AssetManager/AssetManager.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/Archiver.h"
#include "FileSystem/FileSystem.h"



namespace Lumina
{
    FString FSoftObjectPath::GetPath() const
    {
        const FAssetDataPtr Data = GUID.IsValid() ? FAssetRegistry::Get().GetAssetByGUID(GUID) : nullptr;
        if (Data == nullptr)
        {
            return Path;
        }

        // The authored spelling wins while it names the same file, so a path written without its extension reads back as written.
        const FStringView Current(*Data->Path, Data->Path.Len());
        if (VFS::RemoveExtension(FStringView(*Path, Path.Len())) == VFS::RemoveExtension(Current))
        {
            return Path;
        }
        return FString(Current.GetData(), Current.Len());
    }

    FGuid FSoftObjectPath::GetGUID() const
    {
        FAssetRegistry& Registry = FAssetRegistry::Get();
        if (GUID.IsValid() && Registry.GetAssetByGUID(GUID) != nullptr)
        {
            return GUID;
        }

        // An asset deleted and made again at the same path has a new GUID, so the authored path finds it.
        if (const FAssetDataPtr Data = Path.IsEmpty() ? nullptr : Registry.GetAssetByPath(FStringView(*Path, Path.Len())))
        {
            return Data->AssetGUID;
        }
        return GUID;
    }

    void FSoftObjectPath::SetPath(FStringView InPath)
    {
        Path = InPath;
        const FAssetDataPtr Data = InPath.IsEmpty() ? nullptr : FAssetRegistry::Get().GetAssetByPath(InPath);
        GUID = Data != nullptr ? Data->AssetGUID : FGuid();
    }

    void FSoftObjectPath::Set(const CObject* Object)
    {
        Reset();
        if (Object == nullptr)
        {
            return;
        }

        GUID = Object->GetGUID();
        if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(GUID))
        {
            Path = Data->Path;
        }
    }

    bool FSoftObjectPath::operator==(const FSoftObjectPath& Other) const
    {
        if (GUID == Other.GUID && Path == Other.Path)
        {
            return true;
        }

        const FGuid Mine = GetGUID();
        const FGuid Theirs = Other.GetGUID();
        if (Mine.IsValid() && Theirs.IsValid())
        {
            return Mine == Theirs;
        }

        const FString MinePath = GetPath();
        const FString TheirPath = Other.GetPath();
        return VFS::RemoveExtension(FStringView(*MinePath, MinePath.Len())) == VFS::RemoveExtension(FStringView(*TheirPath, TheirPath.Len()));
    }

    uint64 FSoftObjectPath::Hash() const
    {
        const FString Current = GetPath();
        return GetTypeHash(VFS::RemoveExtension(FStringView(*Current, Current.Len())));
    }

    CObject* FSoftObjectPath::Get(const CClass* Class) const
    {
        const FGuid Target = GetGUID();
        if (!Target.IsValid())
        {
            return nullptr;
        }

        CObject* Object = FindObjectImpl(Target, Class);
        return Object != nullptr && Object->IsFullyLoaded() ? Object : nullptr;
    }

    CObject* FSoftObjectPath::LoadSynchronous(const CClass* Class) const
    {
        const FGuid Target = GetGUID();
        return Target.IsValid() ? StaticLoadObject(Target, Class) : nullptr;
    }

    FAssetHandle FSoftObjectPath::Load() const
    {
        const FGuid Target = GetGUID();
        return Target.IsValid() ? FAssetManager::Get().Load(Target) : FAssetHandle();
    }

    void FSoftObjectPath::LoadAsync(const TFunction<void(CObject*)>& Callback, const CClass* Class) const
    {
        LUMINA_PROFILE_SCOPE();
        const FAssetHandle Handle = Load();
        if (!Callback)
        {
            return;
        }
        if (!Handle.IsValid())
        {
            Callback(nullptr);
            return;
        }
        Handle.OnReady([Callback, Class](const FAssetHandle& Loaded)
        {
            CObject* Object = Loaded.Get();
            Callback(Object != nullptr && (Class == nullptr || Object->IsA(Class)) ? Object : nullptr);
        });
    }

    FArchive& operator<<(FArchive& Ar, FSoftObjectPath& Self)
    {
        // Written resolved, so the file carries the current path and the saver folds the GUID in as a Soft edge for the cook graph.
        if (Ar.IsWriting())
        {
            FString Path = Self.GetPath();
            FGuid GUID = Self.GetGUID();
            Ar << Path;
            Ar << GUID;
            if (GUID.IsValid())
            {
                Ar.RegisterSoftAssetReference(GUID);
            }
            return Ar;
        }

        Ar << Self.Path;
        Ar << Self.GUID;
        return Ar;
    }
}
