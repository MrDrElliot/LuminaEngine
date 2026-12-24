#include "EditorSessionTabs.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Config/Config.h"
#include "Containers/Algorithm.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Settings/EditorSettings.h"
#include "UI/EditorUI.h"
#include "UI/Tools/CodeWorkspace/CodeWorkspaceTool.h"

namespace Lumina
{
    namespace
    {
        constexpr FStringView kAssetKeyPrefix = "asset:";
        constexpr FStringView kFileKeyPrefix = "file:";
        constexpr FStringView kCodeWorkspaceKey = "tool:code";

        void StoreOpenTabs(TVector<FString> OpenTabs)
        {
            GetMutableDefault<CEditorSessionSettings>()->OpenTabs = Move(OpenTabs);
            Global::GConfig->SaveSettings(CEditorSessionSettings::StaticClass());
        }
    }

    void FEditorSessionTabs::RecordAsset(FEditorTool* Tool, const FGuid& AssetGUID)
    {
        Record(Tool, FString(kAssetKeyPrefix) + AssetGUID.ToString());
    }

    void FEditorSessionTabs::RecordFile(FEditorTool* Tool, FStringView VirtualPath)
    {
        Record(Tool, FString(kFileKeyPrefix) + FString(VirtualPath));
    }

    void FEditorSessionTabs::RecordCodeWorkspace(FEditorTool* Tool)
    {
        Record(Tool, FString(kCodeWorkspaceKey));
    }

    void FEditorSessionTabs::Record(FEditorTool* Tool, FString Key)
    {
        if (Tool == nullptr)
        {
            return;
        }

        // Tracked even when already listed, so closing a restored tab still finds its key.
        ToolKeys.Add(Tool, Key);

        TVector<FString> OpenTabs = GetDefault<CEditorSessionSettings>()->OpenTabs;
        if (!OpenTabs.Contains(Key))
        {
            OpenTabs.Add(Move(Key));
            StoreOpenTabs(Move(OpenTabs));
        }
    }

    void FEditorSessionTabs::Forget(FEditorTool* Tool)
    {
        const FString* Found = ToolKeys.Find(Tool);
        if (!bTracking || Found == nullptr)
        {
            return;
        }

        const FString Key = *Found;
        ToolKeys.Remove(Tool);

        TVector<FString> OpenTabs = GetDefault<CEditorSessionSettings>()->OpenTabs;
        if (OpenTabs.Remove(Key) > 0)
        {
            StoreOpenTabs(Move(OpenTabs));
        }
    }

    void FEditorSessionTabs::RequestRestore()
    {
        bRestoreRequested = true;
        RestoredKeys.Reset();
    }

    void FEditorSessionTabs::Tick()
    {
        if (bRestoreRequested)
        {
            bRestoreRequested = false;
            Restore();
        }
    }

    void FEditorSessionTabs::StopTracking()
    {
        bTracking = false;
        SetRetryOnScan(false);
    }

    void FEditorSessionTabs::SetRetryOnScan(bool bRetry)
    {
        if (bRetry == ScanHandle.IsValid())
        {
            return;
        }

        auto& OnUpdated = FAssetRegistry::Get().GetOnAssetRegistryUpdated();
        if (bRetry)
        {
            ScanHandle = OnUpdated.AddLambda([this] { Restore(); });
            return;
        }
        OnUpdated.Remove(ScanHandle);
        ScanHandle = {};
    }

    void FEditorSessionTabs::Restore()
    {
        const CEditorSessionSettings* Settings = GetDefault<CEditorSessionSettings>();
        if (!Settings->bRestoreOpenTabs || Settings->OpenTabs.IsEmpty())
        {
            return;
        }

        // A copy, since opening a tab writes back into the live list.
        const TVector<FString> Tabs = Settings->OpenTabs;
        TVector<FString> Gone;
        bool bAwaitingScan = false;

        for (const FString& Tab : Tabs)
        {
            const ERestoreResult Result = RestoredKeys.Contains(Tab) ? ERestoreResult::Opened : RestoreTab(Tab);
            bAwaitingScan |= Result == ERestoreResult::NotScannedYet;
            if (Result == ERestoreResult::Gone)
            {
                Gone.Add(Tab);
            }
        }

        if (!Gone.IsEmpty())
        {
            LOG_INFO("Editor session: dropped {} tab(s) that no longer resolve.", Gone.Num());

            // Taken off the live list, which opening a file in the code workspace has added to.
            TVector<FString> Remaining = GetDefault<CEditorSessionSettings>()->OpenTabs;
            Remaining.RemoveAll([&Gone](const FString& Tab) { return Gone.Contains(Tab); });
            StoreOpenTabs(Move(Remaining));
        }
        SetRetryOnScan(bAwaitingScan);
    }

    FEditorSessionTabs::ERestoreResult FEditorSessionTabs::RestoreTab(const FString& Key)
    {
        const FStringView View(*Key, Key.Len());
        if (View == kCodeWorkspaceKey)
        {
            RestoredKeys.Add(Key);
            EditorUI.OpenCodeWorkspace();
            return ERestoreResult::Opened;
        }

        if (View.StartsWith(kAssetKeyPrefix))
        {
            const TOptional<FGuid> Guid = FGuid::TryParse(View.Mid(kAssetKeyPrefix.Len()));
            if (!Guid.IsSet())
            {
                return ERestoreResult::Gone;
            }

            const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(*Guid);
            if (Data == nullptr)
            {
                return ERestoreResult::NotScannedYet;
            }
            if (Data->IsClassMissing())
            {
                return ERestoreResult::Gone;
            }

            RestoredKeys.Add(Key);
            EditorUI.OpenAssetEditor(*Guid);
            return ERestoreResult::Opened;
        }

        const FStringView Path = View.StartsWith(kFileKeyPrefix) ? View.Mid(kFileKeyPrefix.Len()) : FStringView();
        if (Path.IsEmpty() || !VFS::Exists(Path))
        {
            return ERestoreResult::Gone;
        }

        // The workspace keeps its own list of files, so this tab becomes one of them.
        if (FCodeWorkspaceTool::Handles(Path))
        {
            EditorUI.OpenFileEditor(Path);
            return ERestoreResult::Gone;
        }

        RestoredKeys.Add(Key);
        EditorUI.OpenFileEditor(Path);
        return ERestoreResult::Opened;
    }
}
