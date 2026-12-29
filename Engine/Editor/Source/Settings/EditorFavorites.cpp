#include "EditorFavorites.h"

#include "Config/Config.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Object/Class.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Paths/Paths.h"
#include "Settings/EditorSettings.h"

namespace Lumina::EditorFavorites
{
    namespace
    {
        void Save(CClass* SettingsClass)
        {
            if (Global::GConfig != nullptr)
            {
                Global::GConfig->SaveSettings(SettingsClass);
            }
        }

        void Toggle(TVector<FString>& Entries, FString Entry)
        {
            if (Entries.Remove(Entry) == 0)
            {
                Entries.Add(Move(Entry));
            }
        }

        FString MakePropertyKey(const FProperty& Property)
        {
            const CStruct* Owner = Property.GetOwnerStruct();
            FString Key = Owner != nullptr ? Owner->GetName().ToString() : FString();
            Key += ".";
            Key += Property.GetPropertyName().ToString();
            return Key;
        }
    }

    const TVector<FString>& GetPaths()
    {
        return GetDefault<CEditorSessionSettings>()->FavoritePaths;
    }

    bool HasPath(FStringView VirtualPath)
    {
        return GetPaths().Contains(FString(VirtualPath));
    }

    void TogglePath(FStringView VirtualPath)
    {
        Toggle(GetMutableDefault<CEditorSessionSettings>()->FavoritePaths, FString(VirtualPath));
        Save(CEditorSessionSettings::StaticClass());
    }

    void OnPathMoved(FStringView OldPath, FStringView NewPath)
    {
        bool bChanged = false;
        for (FString& Path : GetMutableDefault<CEditorSessionSettings>()->FavoritePaths)
        {
            if (Paths::IsAtOrUnder(Path, OldPath))
            {
                Path = FString(NewPath) + Path.Mid(OldPath.Len());
                bChanged = true;
            }
        }
        if (bChanged)
        {
            Save(CEditorSessionSettings::StaticClass());
        }
    }

    bool HasProperty(const FProperty& Property)
    {
        const TVector<FString>& Favorites = GetDefault<CDetailsPanelSettings>()->FavoriteProperties;
        return !Favorites.IsEmpty() && Favorites.Contains(MakePropertyKey(Property));
    }

    void ToggleProperty(const FProperty& Property)
    {
        Toggle(GetMutableDefault<CDetailsPanelSettings>()->FavoriteProperties, MakePropertyKey(Property));
        Save(CDetailsPanelSettings::StaticClass());
    }

    uint64 HashProperties()
    {
        uint64 Result = 0;
        for (const FString& Entry : GetDefault<CDetailsPanelSettings>()->FavoriteProperties)
        {
            Result = Hash::GetHash64(Entry, Result + 1);
        }
        return Result;
    }
}
