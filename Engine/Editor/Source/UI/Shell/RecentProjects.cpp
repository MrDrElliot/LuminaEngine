#include "RecentProjects.h"

#include "Config/Config.h"
#include "Config/EngineSettings.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

namespace Lumina::RecentProjects
{
    namespace
    {
        constexpr int32 kMaxRecentProjects = 10;

        // Older settings stored bare project names.
        bool IsProjectFile(const FString& Entry)
        {
            return Entry.Find(".lproject") != Constants::kIndexNone;
        }

        void Store(TVector<FString> Recents)
        {
            GetMutableDefault<CEditorSettings>()->RecentProjects = Move(Recents);
            Global::GConfig->SaveSettings(CEditorSettings::StaticClass());
        }
    }

    void Add(FStringView ProjectFile)
    {
        if (ProjectFile.IsEmpty())
        {
            return;
        }

        TVector<FString> Recents = GetDefault<CEditorSettings>()->RecentProjects;
        Recents.RemoveAll([&](const FString& Entry) { return Entry == ProjectFile || !IsProjectFile(Entry); });
        Recents.Insert(FString(ProjectFile), 0);
        if (Recents.Num() > kMaxRecentProjects)
        {
            Recents.SetNum(kMaxRecentProjects);
        }
        Store(Move(Recents));
    }

    void Remove(const FString& ProjectFile)
    {
        TVector<FString> Recents = GetDefault<CEditorSettings>()->RecentProjects;
        Recents.Remove(ProjectFile);
        Store(Move(Recents));
    }

    TVector<FString> GetExisting()
    {
        TVector<FString> Recents = GetDefault<CEditorSettings>()->RecentProjects;
        const int32 NumStored = Recents.Num();
        Recents.RemoveAll([](const FString& Entry) { return !IsProjectFile(Entry) || !Filesystem::Exists(Entry); });
        if (Recents.Num() != NumStored)
        {
            Store(Recents);
        }
        return Recents;
    }

    FString GetDisplayName(const FString& ProjectFile)
    {
        const int32 Slash = ProjectFile.FindLastOf("/\\");
        const int32 Start = Slash == Constants::kIndexNone ? 0 : Slash + 1;
        const int32 Dot   = ProjectFile.FindLastOf('.');
        const int32 End   = Dot > Start ? Dot : ProjectFile.Len();
        return ProjectFile.Mid(Start, End - Start);
    }
}
