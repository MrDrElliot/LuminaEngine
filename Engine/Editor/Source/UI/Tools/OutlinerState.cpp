#include "OutlinerState.h"
#include "Core/Engine/Engine.h"
#include "Core/Json/Json.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

namespace Lumina::OutlinerState
{
    namespace
    {
        FJsonValue ReadScenes(FStringView FilePath)
        {
            FString Text;
            FJsonValue Scenes;
            if (!Filesystem::Exists(FilePath) || !Filesystem::ReadFile(Text, FilePath)
                || !FJsonValue::Parse(Text.View(), Scenes) || !Scenes.IsObject())
            {
                return FJsonValue::MakeObject();
            }
            return Scenes;
        }
    }

    FString GetFilePath()
    {
        if (Global::GEngine == nullptr || Global::GEngine->GetProjectPath().IsEmpty())
        {
            return FString();
        }
        const FFixedString Path = Paths::Combine(Global::GEngine->GetProjectPath(), "Saved", "Editor", "SceneGraph.json");
        return FString(*Path, Path.Len());
    }

    FOutlinerOpenRows Load(FStringView FilePath, FStringView Scene)
    {
        FOutlinerOpenRows Rows;
        const FJsonValue Scenes = ReadScenes(FilePath);
        const FJsonValue& Saved = Scenes[Scene];
        for (const FJsonValue& Entity : Saved["OpenEntities"].AsArray())
        {
            if (Entity.IsString())
            {
                Rows.Entities.Add(FString(Entity.AsString()));
            }
        }
        for (const FJsonValue& Folder : Saved["OpenFolders"].AsArray())
        {
            Rows.Folders.Add(Folder.AsUInt32());
        }
        return Rows;
    }

    void Save(FStringView FilePath, FStringView Scene, const FOutlinerOpenRows& Rows)
    {
        FJsonValue Scenes = ReadScenes(FilePath);
        if (Rows.IsEmpty())
        {
            if (!Scenes.Remove(Scene))
            {
                return;
            }
        }
        else
        {
            FJsonValue Entities = FJsonValue::MakeArray(Rows.Entities.Num());
            for (const FString& Entity : Rows.Entities)
            {
                Entities.Add(FJsonValue(Entity.View()));
            }
            FJsonValue Folders = FJsonValue::MakeArray(Rows.Folders.Num());
            for (uint32 Folder : Rows.Folders)
            {
                Folders.Add(FJsonValue(Folder));
            }

            FJsonValue Saved = FJsonValue::MakeObject();
            Saved.Set("OpenEntities", Move(Entities));
            Saved.Set("OpenFolders", Move(Folders));
            Scenes.Set(Scene, Move(Saved));
        }

        const FString Text = Scenes.ToString(4);
        const TSpan<const uint8> Bytes(reinterpret_cast<const uint8*>(Text.GetData()), Text.Len());
        if (!Filesystem::MakeParentDirectoryTree(FilePath) || !Filesystem::WriteFile(FilePath, Bytes))
        {
            LOG_WARN("The open rows of the Scene Graph could not be written to {}.", FilePath);
        }
    }
}
