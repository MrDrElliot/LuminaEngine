#include "EditorUI.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetValidator.h"
#include "Core/CoreEditorDelegates.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Package/Package.h"
#include "FileSystem/FileSystem.h"
#include "LuminaEditor.h"
#include "Platform/GenericPlatform.h"
#include "Session/SessionOps.h"
#include "Settings/EditorSettings.h"
#include "Shell/DialogWidgets.h"
#include "TaskSystem/ThreadedCallback.h"
#include "Tools/CodeWorkspace/CodeWorkspaceTool.h"
#include "Tools/ContentBrowserEditorTool.h"
#include "Tools/Debug/SettingsEditorTool.h"
#include "Tools/EditorToolRegistry.h"
#include "Tools/PropertyMatrixTool.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/WorldEditorTool.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        void LogAssetIssues(const TVector<FAssetIssue>& Issues)
        {
            for (const FAssetIssue& Issue : Issues)
            {
                if (Issue.Severity == EAssetIssueSeverity::Error)
                {
                    LOG_ERROR("{}: {}", Issue.Path, Issue.Message);
                }
                else
                {
                    LOG_WARN("{}: {}", Issue.Path, Issue.Message);
                }
            }
        }
    }

    void FEditorUI::PushModal(const FString& Title, ImVec2 Size, TMoveOnlyFunction<bool()> DrawFunction)
    {
        ModalManager.CreateDialogue(Title, Size, Move(DrawFunction));
    }

    void FEditorUI::FocusTool(const FEditorTool& Tool)
    {
        if (!Drawers.Show(&Tool))
        {
            Windows.Focus(*Tool.GetToolName());
        }
    }

    bool FEditorUI::FocusTab(FStringView Name, FString& OutError)
    {
        const FEditorTool* Tool = FindTab(Name, OutError);
        if (Tool != nullptr)
        {
            FocusTool(*Tool);
        }
        return Tool != nullptr;
    }

    bool FEditorUI::FloatTab(FStringView Name, const FVector2& ScreenPosition, const FVector2& Size, FString& OutError)
    {
        const FEditorTool* Tool = FindTab(Name, OutError);
        if (Tool != nullptr)
        {
            Windows.Float(*Tool->GetToolName(), ScreenPosition, Size);
        }
        return Tool != nullptr;
    }

    void FEditorUI::RequestCloseTool(FEditorTool* Tool)
    {
        if (Drawers.Undock(Tool))
        {
            Drawers.Close(Tool);
            return;
        }
        FEditorToolHost::RequestCloseTool(Tool);
    }

    void FEditorUI::OpenAssetEditor(const FGuid& AssetGUID)
    {
        if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(AssetGUID); Data != nullptr && Data->IsClassMissing())
        {
            ImGuiX::Notifications::NotifyWarning("'{0}' cannot be opened because its type '{1}' no longer exists.", *Data->AssetName, *Data->AssetClass);
            return;
        }

        // Fans the whole Hard and Owned closure across workers instead of an inline depth-first walk.
        CObject* Asset = CPackage::LoadAssetGraph(AssetGUID);

        if (Asset == nullptr)
        {
            return;
        }

        if (FEditorTool* const* Existing = ActiveAssetTools.Find(Asset))
        {
            FocusTool(**Existing);
            return;
        }

        // GetWorld() is the transient PIE duplicate, so comparing it would never match the asset on disk.
        CWorld* PIESourceWorld = WorldEditorTool->GetPIESourceWorld();
        const CWorld* EditedWorld = PIESourceWorld != nullptr ? PIESourceWorld : WorldEditorTool->GetWorld();
        if (EditedWorld == Asset)
        {
            FocusTool(*WorldEditorTool);
            return;
        }

        // Worlds retarget the singleton WorldEditorTool, which is why they stay outside the registry.
        if (Asset->IsA<CWorld>())
        {
            // Switching worlds mid-session kills PIE, which is destructive enough to confirm first.
            if (WorldEditorTool->HasSimulatingWorld())
            {
                PromptOpenWorldDuringPlay(AssetGUID, Asset->GetName().ToString());
                return;
            }

            if (WorldEditorTool->IsUnsavedDocument())
            {
                PromptSaveBeforeOpeningWorld(AssetGUID, Asset->GetName().ToString());
                return;
            }

            WorldEditorTool->OpenWorld(Cast<CWorld>(Asset));
            return;
        }

        // FinalizeNewTool puts it into EditorTools, which is what DestroyTool later frees.
        FEditorToolPtr CreatedTool = FEditorToolRegistry::Get().CreateAssetEditor(this, Asset);

        if (FEditorTool* NewTool = FinalizeNewTool(CreatedTool.Release()))
        {
            ActiveAssetTools.Add(Asset, NewTool);
            SessionTabs.RecordAsset(NewTool, AssetGUID);
        }
    }

    void FEditorUI::PromptOpenWorldDuringPlay(const FGuid& AssetGUID, const FString& WorldName)
    {
        // The tool's own world is the transient PIE duplicate, whose dirty flag says nothing about edits.
        const CWorld* SourceWorld = WorldEditorTool->GetPIESourceWorld();
        const bool bUnsaved = SourceWorld != nullptr && SourceWorld->GetPackage() != nullptr && SourceWorld->GetPackage()->IsDirty();
        const FString CurrentName = SourceWorld != nullptr ? SourceWorld->GetName().ToString() : FString("the current world");

        ModalManager.CreateDialogue("Stop Play In Editor?", ImVec2(560, 280), [this, AssetGUID, WorldName, CurrentName, bUnsaved]
        {
            DialogWidgets::Title(LE_ICON_ALERT_CIRCLE_OUTLINE "  Stop Play In Editor?", EditorColors::AccentAlt());
            DialogWidgets::DimText(*Format("A play session is running in '{}'. Opening '{}' will stop it.", CurrentName, WorldName));

            if (bUnsaved)
            {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Danger());
                ImGui::TextWrapped(LE_ICON_ALERT "  '%s' has unsaved changes. Cancel and save it first if you want to keep them.", *CurrentName);
                ImGui::PopStyleColor();
            }

            const DialogWidgets::EConfirm Answer = DialogWidgets::ConfirmRow(LE_ICON_STOP "  Stop & Open", ImGuiX::EButtonTone::Danger);
            if (Answer == DialogWidgets::EConfirm::Confirm)
            {
                OpenWorldDeferred(AssetGUID);
            }
            return Answer != DialogWidgets::EConfirm::None;
        });
    }

    void FEditorUI::PromptSaveBeforeOpeningWorld(const FGuid& AssetGUID, const FString& WorldName)
    {
        const FString CurrentName = WorldEditorTool->GetWorld()->GetName().ToString();

        ModalManager.CreateDialogue("Save Changes?", ImVec2(480, 170), [this, AssetGUID, WorldName, CurrentName]
        {
            ImGui::TextWrapped("'%s' has unsaved changes. Save them before opening '%s'?", *CurrentName, *WorldName);

            DialogWidgets::AlignToBottom(ImGui::GetFrameHeight());
            const DialogWidgets::ESaveChoice Choice = DialogWidgets::SaveChoiceRow("Save");
            const bool bSaveFailed = Choice == DialogWidgets::ESaveChoice::Save && !FUnsavedChanges::SaveBeforeClose(*WorldEditorTool);
            if (bSaveFailed)
            {
                ImGuiX::Notifications::NotifyError("'{0}' could not be saved, so it stays open.", *CurrentName);
            }
            else if (Choice == DialogWidgets::ESaveChoice::Save || Choice == DialogWidgets::ESaveChoice::Discard)
            {
                OpenWorldDeferred(AssetGUID);
            }
            return Choice != DialogWidgets::ESaveChoice::None;
        });
    }

    void FEditorUI::OpenWorldDeferred(const FGuid& AssetGUID)
    {
        MainThread::Enqueue([this, AssetGUID]()
        {
            CWorld* NewWorld = Cast<CWorld>(CPackage::LoadAssetGraph(AssetGUID));
            if (NewWorld == nullptr)
            {
                ImGuiX::Notifications::NotifyError("Failed to load world.");
                return;
            }

            WorldEditorTool->StopAllSimulations();
            WorldEditorTool->OpenWorld(NewWorld);
        });
    }

    void FEditorUI::OpenFileEditor(FStringView VirtualPath)
    {
        if (VirtualPath.IsEmpty())
        {
            return;
        }

        if (FCodeWorkspaceTool::Handles(VirtualPath))
        {
            OpenCodeWorkspace()->OpenDocument(VirtualPath);
            return;
        }

        if (const FEditorTool* Existing = FindFileEditor(VirtualPath))
        {
            FocusTool(*Existing);
            return;
        }

        FString Path(VirtualPath);
        FEditorTool* NewTool = FinalizeNewTool(FEditorToolRegistry::Get().CreateFileEditor(this, VirtualPath).Release());
        if (NewTool == nullptr)
        {
            // No registered editor for this extension; fall back to OS default.
            Platform::LaunchURL(UTF8_TO_TCHAR(*Path));
            return;
        }

        SessionTabs.RecordFile(NewTool, VirtualPath);
        ActiveFileTools.Add(Move(Path), NewTool);
    }

    FEditorTool* FEditorUI::FindFileEditor(FStringView VirtualPath) const
    {
        const auto Found = ActiveFileTools.Find(FString(VirtualPath));
        return Found != nullptr ? (*Found) : nullptr;
    }

    void FEditorUI::OpenScriptEditor(FStringView ScriptPath)
    {
        const CScriptEditorSettings* Settings = GetDefault<CScriptEditorSettings>();
        if (Settings->ScriptEditor == EScriptEditor::BuiltIn && Settings->CustomEditorPath.IsEmpty())
        {
            const FFixedString VirtualPath = VFS::ResolveToVirtualPath(ScriptPath);
            if (!VirtualPath.IsEmpty())
            {
                OpenFileEditor(FStringView(*VirtualPath, VirtualPath.Len()));
                return;
            }
        }
        OpenScriptInExternalEditor(ScriptPath, 0);
    }

    FCodeWorkspaceTool* FEditorUI::OpenCodeWorkspace()
    {
        if (FCodeWorkspaceTool* Existing = FindTool<FCodeWorkspaceTool>())
        {
            FocusTool(*Existing);
            return Existing;
        }
        FCodeWorkspaceTool* Workspace = CreateTool<FCodeWorkspaceTool>(this);
        SessionTabs.RecordCodeWorkspace(Workspace);
        return Workspace;
    }

    void FEditorUI::OpenPropertyMatrix(TVector<FGuid> Assets)
    {
        CreateTool<FPropertyMatrixTool>(this, Move(Assets));
    }

    void FEditorUI::OpenSettings(CClass* Page, FStringView Search)
    {
        FSettingsEditorTool* Settings = FindTool<FSettingsEditorTool>();
        if (Settings == nullptr)
        {
            Settings = CreateTool<FSettingsEditorTool>(this);
        }
        Settings->Select(Page, Search);
        FocusTool(*Settings);
    }

    void FEditorUI::BrowseToAsset(FStringView VirtualPath)
    {
        if (ContentBrowser != nullptr && !VirtualPath.IsEmpty())
        {
            FocusTool(*ContentBrowser);
            ContentBrowser->BrowseToAsset(VirtualPath);
        }
    }

    bool FEditorUI::BrowseToFolder(FStringView Folder, FStringView Search)
    {
        if (ContentBrowser == nullptr || Folder.IsEmpty())
        {
            return false;
        }
        FocusTool(*ContentBrowser);
        ContentBrowser->BrowseToFolder(Folder, Search);
        return true;
    }

    FAssetDataPtr FEditorUI::GetContentBrowserSelectedAsset() const
    {
        return ContentBrowser != nullptr ? ContentBrowser->GetSelectedAsset() : nullptr;
    }

    FFixedString FEditorUI::GetContentBrowserSelectedFilePath() const
    {
        return ContentBrowser != nullptr ? ContentBrowser->GetSelectedFilePath() : FFixedString();
    }

    void FEditorUI::OnAssetDeleted(FStringView AssetPath)
    {
        for (FEditorTool* Tool : EditorTools)
        {
            const FFixedString ToolPath = Tool->GetAssetVirtualPath();
            if (!ToolPath.IsEmpty() && FStringView(*ToolPath, ToolPath.Len()) == AssetPath)
            {
                ToolsPendingDestroy.Enqueue(Tool);
            }
        }
    }

    void FEditorUI::ResaveAllAssets()
    {
        (void)SessionOps::ResavePackages(FStringView(), false, false);
    }

    void FEditorUI::ValidateAllAssets()
    {
        int32 Checked = 0;
        const TVector<FAssetIssue> Issues = SessionOps::ValidateAssets(FStringView(), true, Checked);
        LogAssetIssues(Issues);
        if (Issues.IsEmpty())
        {
            ImGuiX::Notifications::NotifySuccess("Checked {0} assets and found nothing wrong.", Checked);
            return;
        }
        ImGuiX::Notifications::NotifyWarning("Found {0} issue(s) in {1} assets. The console lists each one.", Issues.Num(), Checked);
    }

    void FEditorUI::OnAssetSaved(CObject* Asset)
    {
        if (Asset == nullptr)
        {
            return;
        }

        // The save stands either way, since refusing it would lose work over something the author may be about to fix.
        const TVector<FAssetIssue> Issues = FAssetValidatorSet().Check(*Asset);
        LogAssetIssues(Issues);
        if (!Issues.IsEmpty())
        {
            const FString More = Issues.Num() > 1 ? Lumina::Format(" The console lists {} more.", Issues.Num() - 1) : FString();
            ImGuiX::Notifications::NotifyWarning("Saved {0}, but it needs a look. {1}{2}", Asset->GetName().ToString(), Issues[0].Message, More);
        }
    }

    void FEditorUI::SaveAllDirtyPackages()
    {
        Global::GEditorEngine->GetMaterialCompiles().FinishPendingRecompiles();
        SavePackages(GatherUnsavedPackages());
    }

    void FEditorUI::SavePackages(TVector<CPackage*> Packages)
    {
        Packages.RemoveAll([this](CPackage* Package) { return !IsPackageUnsaved(Package); });

        if (Packages.IsEmpty())
        {
            ImGuiX::Notifications::NotifySuccess("Nothing to save; everything is up to date.");
            return;
        }

        TVector<FString> Paths;
        Paths.Reserve(Packages.Num());
        for (CPackage* Package : Packages)
        {
            Paths.Emplace(*Package->GetPackagePath());
        }
        if (!ConfirmWritable(Move(Paths), [this, Packages] { SavePackages(Packages); }))
        {
            return;
        }

        uint32 Saved  = 0;
        uint32 Failed = 0;
        for (CPackage* Package : Packages)
        {
            // A tool's OnSave carries thumbnail capture and registry notification a raw package write skips.
            if (FEditorTool* Tool = FindToolForPackage(Package))
            {
                Tool->OnSave();
                continue;
            }

            const FFixedString Path = Package->GetPackagePath();
            if (CPackage::SavePackage(Package, Path))
            {
                ++Saved;
                if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(FStringView(*Path, Path.Len())))
                {
                    FCoreEditorDelegates::OnAssetSaved.Broadcast(FindObject<CObject>(Data->AssetGUID));
                }
            }
            else
            {
                ++Failed;
            }
        }

        if (Failed > 0)
        {
            ImGuiX::Notifications::NotifyError("Saved {0} package(s), {1} failed.", Saved, Failed);
        }
        else if (Saved > 0)
        {
            ImGuiX::Notifications::NotifySuccess("Saved {0} package(s).", Saved);
        }
        // Zero saved with no failures means every dirty package belonged to a tool that reported itself.
    }

    bool FEditorUI::ConfirmWritable(TVector<FString> VirtualPaths, TMoveOnlyFunction<void()> Then, bool bThenSaves)
    {
        VirtualPaths.RemoveAll([](const FString& Path) { return !VFS::IsReadOnlyOnDisk(Path); });
        if (VirtualPaths.IsEmpty())
        {
            return true;
        }

        ModalManager.CreateDialogue("Read-Only Files", ImVec2(620, 340),
            [ReadOnly = Move(VirtualPaths), Then = Move(Then), bThenSaves]() mutable
        {
            DialogWidgets::Title(LE_ICON_LOCK "  Read-only on disk", EditorColors::AccentAlt());
            DialogWidgets::DimText(bThenSaves
                ? "These files are read-only on disk, so they cannot be saved. Make them writable to save, or cancel to leave them as they are."
                : "These files are read-only on disk, so they cannot be changed, renamed, moved or deleted. Make them writable first, or cancel to leave them as they are.");
            ImGui::Spacing();

            const float ListHeight = ImGui::GetContentRegionAvail().y - DialogWidgets::ConfirmRowHeight() - ImGui::GetStyle().ItemSpacing.y * 2.0f;
            if (ImGui::BeginChild("##ReadOnlyFiles", ImVec2(0.0f, Math::Max(ListHeight, 40.0f)), ImGuiChildFlags_Borders))
            {
                for (const FString& Path : ReadOnly)
                {
                    ImGui::TextUnformatted(*Path);
                }
            }
            ImGui::EndChild();

            const char* ActionLabel = bThenSaves ? LE_ICON_LOCK_OPEN_VARIANT "  Make Writable and Save" : LE_ICON_LOCK_OPEN_VARIANT "  Make Writable";
            const DialogWidgets::EConfirm Answer = DialogWidgets::ConfirmRow(ActionLabel, ImGuiX::EButtonTone::Danger);
            if (Answer == DialogWidgets::EConfirm::Confirm)
            {
                for (const FString& Path : ReadOnly)
                {
                    if (!VFS::MakeWritable(Path))
                    {
                        ImGuiX::Notifications::NotifyError("Could not make \"{0}\" writable.", *Path);
                    }
                }
                // Saving can open tools and modals of its own, which must not happen inside this popup.
                if (Then)
                {
                    MainThread::Enqueue(Move(Then));
                }
            }
            return Answer != DialogWidgets::EConfirm::None;
        });
        return false;
    }
}
