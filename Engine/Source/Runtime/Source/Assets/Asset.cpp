#include "RuntimePCH.h"
#include "Asset.h"
#include "Core/Object/Package/Package.h"

namespace Lumina
{
    FString CAsset::GetAssetPath() const
    {
        const CPackage* const Package = GetPackage();
        return Package != nullptr && !Package->IsTransientPackage() ? FString(*Package->GetPackagePath()) : FString();
    }

    FInstancedStruct* CAsset::FindExtension(const CStruct* Type)
    {
        return const_cast<FInstancedStruct*>(std::as_const(*this).FindExtension(Type));
    }

    const FInstancedStruct* CAsset::FindExtension(const CStruct* Type) const
    {
        for (const TInstancedStruct<SAssetExtension>& Extension : Extensions)
        {
            const CStruct* Stored = Extension.GetScriptStruct();
            if (Stored != nullptr && Stored->IsChildOf(Type))
            {
                return &Extension;
            }
        }
        return nullptr;
    }

    FInstancedStruct& CAsset::FindOrAddExtension(CStruct* Type)
    {
        for (TInstancedStruct<SAssetExtension>& Extension : Extensions)
        {
            if (Extension.GetScriptStruct() == Type)
            {
                return Extension;
            }
        }
        TInstancedStruct<SAssetExtension>& Added = Extensions.AddDefaultedGetRef();
        Added.InitializeAs(Type);
        MarkExtensionsChanged();
        return Added;
    }

    int32 CAsset::RemoveExtensions(const CStruct* Type)
    {
        const int32 Removed = Extensions.RemoveAll([Type](const TInstancedStruct<SAssetExtension>& Extension)
        {
            const CStruct* Stored = Extension.GetScriptStruct();
            return Stored != nullptr && Stored->IsChildOf(Type);
        });
        if (Removed > 0)
        {
            MarkExtensionsChanged();
        }
        return Removed;
    }

    void* CAsset::GetExtensionAt(int32 Index)
    {
        return Extensions.IsValidIndex(Index) ? static_cast<FInstancedStruct*>(&Extensions[Index]) : nullptr;
    }

    void* CAsset::FindOrAddExtensionNamed(const FName& TypeName)
    {
        CStruct* Type = ResolveInstancedStructType(SAssetExtension::StaticStruct(), TypeName);
        return Type != nullptr ? &FindOrAddExtension(Type) : nullptr;
    }

    void CAsset::RemoveExtensionAt(int32 Index)
    {
        if (Extensions.IsValidIndex(Index))
        {
            Extensions.RemoveAt(Index);
            MarkExtensionsChanged();
        }
    }

    void CAsset::MarkExtensionsChanged()
    {
        MarkPackageDirty();
    }
}
