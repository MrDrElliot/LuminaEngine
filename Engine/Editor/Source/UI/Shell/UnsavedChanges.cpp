#include "UnsavedChanges.h"

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Core/Application/Application.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Package/Package.h"
#include "DialogWidgets.h"
#include "FileSystem/FileSystem.h"
#include "LuminaEditor.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/EditorTool.h"
#include "UI/Tools/EditorToolHost.h"
#include "UI/Tools/EditorToolModal.h"

namespace Lumina
{
    namespace
    {
        constexpr float kDirtyRecountSeconds = 0.5f;
        constexpr int32 kQuitDelayFrames = 3;

        void DrawUnsavedItems(const TVector<FString>& Lines)
        {
            if (Lines.IsEmpty())
            {
                return;
            }

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGui::Indent();
            ImGui::TextUnformatted(*Lines[0]);
            for (int32 Index = 1; Index < Lines.Num(); ++Index)
            {
                ImGui::BulletText("%s", *Lines[Index]);
            }
            ImGui::Unindent();
            ImGui::PopStyleColor();
        }

        FString GetTabTitle(const FEditorTool& Tool)
        {
            const FString Name(*Tool.GetToolName());
            const int32 IdStart = Name.Find("###");
            return IdStart == Constants::kIndexNone ? Name : Name.Left(IdStart);
        }
    }

    TVector<FString> FUnsavedChanges::DescribeItems(const TVector<FString>& Labels)
    {
        TVector<FString> Lines;
        if (Labels.IsEmpty())
        {
            return Lines;
        }

        const int32 Count = Labels.Num();
        const int32 Listed = Math::Min(Count, MaxListedItems);
        Lines.Reserve(Listed + 2);
        Lines.Add(Format("{} {} changed", Count, Count == 1 ? "entity" : "entities"));
        for (int32 Index = 0; Index < Listed; ++Index)
        {
            Lines.Add(Labels[Index]);
        }
        if (Count > Listed)
        {
            Lines.Add(Format("+{} more", Count - Listed));
        }
        return Lines;
    }

    bool FUnsavedChanges::SaveBeforeClose(FEditorTool& Tool)
    {
        if (Tool.HasUnsavedFileChanges())
        {
            return Tool.SaveFileChanges();
        }
        Tool.OnSave();
        return !Tool.IsUnsavedDocument();
    }

    void FUnsavedChanges::Tick(float DeltaSeconds)
    {
        SecondsToRecount -= DeltaSeconds;
        if (SecondsToRecount <= 0.0f)
        {
            SecondsToRecount = kDirtyRecountSeconds;
            NumDirtyPackages = FEditorEngine::GatherDirtyPackages().Num();
        }

        TickExit();
    }

    bool FUnsavedChanges::TickExit()
    {
        if (FramesToQuit > 0 && --FramesToQuit == 0)
        {
            FApplication::RequestExit();
        }
        const bool bWasHeld = bExitHeld;
        bExitHeld = HoldExit();
        return bExitHeld && !bWasHeld;
    }

    void FUnsavedChanges::QuitWithoutAsking()
    {
        bQuitWithoutAsking = true;
        FramesToQuit = kQuitDelayFrames;
    }

    bool FUnsavedChanges::HasUnsavedWork() const
    {
        return !Host.GatherUnsavedPackages().IsEmpty()
            || Algo::AnyOf(Host.GetTools(), [](FEditorTool* Tool) { return Tool->HasUnsavedFileChanges(); });
    }

    bool FUnsavedChanges::HoldExit()
    {
        if (!Global::GEngine->IsCloseRequested() || bQuitWithoutAsking || (!bAskedAboutExit && !HasUnsavedWork()))
        {
            return false;
        }

        // Only one dialog shows at a time, so this waits for any other one to be answered.
        if (!bAskedAboutExit && !Modals.HasModal())
        {
            bAskedAboutExit = true;
            AskBeforeExit();
        }
        if (!Modals.HasModal())
        {
            return false;
        }
        Global::GEngine->SetEngineReadyToClose(false);
        return true;
    }

    TVector<FUnsavedChanges::FExitRow> FUnsavedChanges::GatherExitRows() const
    {
        TVector<FExitRow> Rows;
        for (CPackage* Package : Host.GatherUnsavedPackages())
        {
            FExitRow& Row = Rows.AddDefaultedGetRef();
            Row.Package = Package;
            Row.Name = *Package->GetName();
            Row.Path = *Package->GetPackagePath();
            Row.State = VFS::IsReadOnlyOnDisk(Row.Path) ? ESaveState::ReadOnly : ESaveState::Pending;
            if (FEditorTool* Owner = Host.FindToolForPackage(Package))
            {
                Row.Items = DescribeItems(Owner->GetUnsavedItemLabels());
            }
        }
        for (FEditorTool* Tool : Host.GetTools())
        {
            if (Tool->HasUnsavedFileChanges())
            {
                FExitRow& Row = Rows.AddDefaultedGetRef();
                Row.FileTool = Tool;
                Row.Name = GetTabTitle(*Tool);
                Row.Path = *Tool->GetAssetVirtualPath();
            }
        }
        return Rows;
    }

    void FUnsavedChanges::AskBeforeExit()
    {
        Modals.CreateDialogue("Unsaved Changes", ImVec2(560, 380),
            [this, Rows = GatherExitRows()]() mutable { return DrawExitPrompt(Rows); }, /*bBlocking=*/true, /*bCloseable=*/false);
    }

    bool FUnsavedChanges::DrawExitPrompt(TVector<FExitRow>& Rows)
    {
        const uint32 NumRows = (uint32)Rows.Num();
        const uint32 NumSelected = (uint32)Algo::CountIf(Rows, [](const FExitRow& Row) { return Row.bSelected; });

        ImGuiX::Text("{} {} unsaved changes.", NumRows, NumRows == 1 ? "item has" : "items have");
        ImGui::TextColored(EditorColors::TextDim(), "Save them before the editor closes?");
        if (Algo::AnyOf(Rows, [](const FExitRow& Row) { return Row.State == ESaveState::ReadOnly; }))
        {
            ImGui::TextColored(EditorColors::Warning(), LE_ICON_LOCK " Read-only files cannot be saved until they are made writable.");
        }
        ImGui::Spacing();

        DrawExitTable(Rows, NumSelected, ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 2.0f);

        ImGui::Spacing();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%u of %u selected", NumSelected, NumRows);
        ImGui::SameLine();

        // ImGui has no mnemonic escaping, so a doubled ampersand would show as two.
        switch (DialogWidgets::SaveChoiceRow("Save & Exit", NumSelected > 0))
        {
        case DialogWidgets::ESaveChoice::Save:
        {
            // A failure keeps the dialog up with the row marked, so another choice is still open.
            bool bAllSaved = true;
            for (FExitRow& Row : Rows)
            {
                if (Row.bSelected && Row.State != ESaveState::Saved)
                {
                    bAllSaved &= SaveRow(Row);
                }
            }
            return bAllSaved;
        }
        case DialogWidgets::ESaveChoice::Discard:
            return true;
        case DialogWidgets::ESaveChoice::Cancel:
            FApplication::CancelExit();
            bAskedAboutExit = false;
            return true;
        case DialogWidgets::ESaveChoice::None:
            break;
        }
        return false;
    }

    bool FUnsavedChanges::SaveRow(FExitRow& Row) const
    {
        if (Row.State == ESaveState::ReadOnly)
        {
            return false;
        }

        bool bSaved = false;
        if (Row.FileTool != nullptr)
        {
            bSaved = Row.FileTool->SaveFileChanges();
        }
        else if (FEditorTool* Owner = Host.FindToolForPackage(Row.Package))
        {
            bSaved = SaveBeforeClose(*Owner);
        }
        else
        {
            bSaved = CPackage::SavePackage(Row.Package, Row.Package->GetPackagePath());
        }
        Row.State = bSaved ? ESaveState::Saved : ESaveState::Failed;
        return bSaved;
    }

    void FUnsavedChanges::DrawExitTable(TVector<FExitRow>& Rows, uint32 NumSelected, float FooterHeight)
    {
        constexpr ImGuiTableFlags TableFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY;
        if (!ImGui::BeginTable("##UnsavedPackages", 3, TableFlags, ImVec2(0.0f, -FooterHeight)))
        {
            return;
        }

        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("##Select", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, ImGui::GetFrameHeight());
        ImGui::TableSetupColumn("Package",  ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Status",   ImGuiTableColumnFlags_WidthFixed, ImGuiX::ButtonWidth(LE_ICON_LOCK_OPEN_VARIANT " Make Writable"));

        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        ImGui::TableSetColumnIndex(0);
        bool bCheckAll = false;
        if (ImGuiX::SelectAllCheckbox("##SelectAll", NumSelected, (uint32)Rows.Num(), bCheckAll))
        {
            for (FExitRow& Row : Rows)
            {
                Row.bSelected = Row.State == ESaveState::Pending ? bCheckAll : Row.bSelected;
            }
        }
        ImGui::TableSetColumnIndex(1);
        ImGui::TableHeader("Package");
        ImGui::TableSetColumnIndex(2);
        ImGui::TableHeader("Status");

        for (int32 Index = 0; Index < Rows.Num(); ++Index)
        {
            FExitRow& Row = Rows[Index];
            const bool bLocked = Row.State == ESaveState::Saved || Row.State == ESaveState::Failed;

            ImGui::TableNextRow();
            ImGui::PushID(Index);

            // Submitted before the checkbox, since an overlapping item only wins the click when it comes later.
            ImGui::TableSetColumnIndex(1);
            ImGui::AlignTextToFramePadding();
            if (ImGui::Selectable(*Row.Name, false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap) && !bLocked)
            {
                Row.bSelected = !Row.bSelected;
            }
            ImGuiX::TextTooltip("{}", Row.Path);
            ImGui::SameLine();
            ImGui::TextColored(EditorColors::TextMuted(), "%s", *Row.Path);
            DrawUnsavedItems(Row.Items);

            ImGui::TableSetColumnIndex(0);
            ImGui::BeginDisabled(bLocked);
            ImGui::Checkbox("##Select", &Row.bSelected);
            ImGui::EndDisabled();

            ImGui::TableSetColumnIndex(2);
            DrawRowStatus(Row);

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    void FUnsavedChanges::DrawRowStatus(FExitRow& Row)
    {
        switch (Row.State)
        {
        case ESaveState::Saved:
            ImGui::TextColored(EditorColors::Success(), LE_ICON_CHECK " Saved");
            break;
        case ESaveState::Failed:
            ImGui::TextColored(EditorColors::Danger(), LE_ICON_ALERT_CIRCLE_OUTLINE " Failed");
            break;
        case ESaveState::ReadOnly:
            if (ImGui::SmallButton(LE_ICON_LOCK_OPEN_VARIANT " Make Writable") && VFS::MakeWritable(Row.Path))
            {
                Row.State = ESaveState::Pending;
            }
            ImGuiX::TextTooltip("{}", "Read-only on disk, so it cannot be saved. Click to make it writable.");
            break;
        case ESaveState::Pending:
            ImGui::TextColored(EditorColors::TextMuted(), "Modified");
            break;
        }
    }

    void FUnsavedChanges::CloseTools(const TVector<FEditorTool*>& Tools)
    {
        TVector<FClosingTool> Unsaved;
        int32 NumLines = 0;
        for (FEditorTool* Tool : Tools)
        {
            if (!Host.CanCloseTool(Tool))
            {
                continue;
            }
            if (!Tool->IsUnsavedDocument() && !Tool->HasUnsavedFileChanges())
            {
                Host.RequestCloseTool(Tool);
                continue;
            }
            Unsaved.Emplace(Tool, DescribeItems(Tool->GetUnsavedItemLabels()));
            NumLines += 1 + Unsaved.Last().Items.Num();
        }

        if (Unsaved.IsEmpty())
        {
            return;
        }

        const float DialogHeight = Math::Min(150.0f + 22.0f * (float)NumLines, 420.0f);
        Modals.CreateDialogue("Save Changes?", ImVec2(480, DialogHeight), [this, Unsaved = Move(Unsaved)] { return DrawClosePrompt(Unsaved); });
    }

    bool FUnsavedChanges::DrawClosePrompt(const TVector<FClosingTool>& Closing)
    {
        // One can go away on its own while this is up, such as when its asset is deleted.
        const auto ForEachOpen = [&](auto&& Visit)
        {
            for (const FClosingTool& Entry : Closing)
            {
                if (Algo::Contains(Host.GetTools(), Entry.Tool))
                {
                    Visit(Entry);
                }
            }
        };

        ImGui::TextUnformatted(Closing.Num() == 1 ? "This tab has unsaved changes:" : "These tabs have unsaved changes:");
        ImGui::Spacing();
        ForEachOpen([](const FClosingTool& Entry)
        {
            ImGui::BulletText("%s", *GetTabTitle(*Entry.Tool));
            DrawUnsavedItems(Entry.Items);
        });
        ImGui::Spacing();
        DialogWidgets::DimText("Closing without saving discards edits that only exist in the tab.");

        DialogWidgets::AlignToBottom(ImGui::GetFrameHeight());
        switch (DialogWidgets::SaveChoiceRow("Save"))
        {
        case DialogWidgets::ESaveChoice::Save:
            ForEachOpen([this](const FClosingTool& Entry)
            {
                if (SaveBeforeClose(*Entry.Tool))
                {
                    Host.RequestCloseTool(Entry.Tool);
                    return;
                }
                ImGuiX::Notifications::NotifyError("'{0}' could not be saved, so it was left open.", GetTabTitle(*Entry.Tool));
            });
            return true;
        case DialogWidgets::ESaveChoice::Discard:
            ForEachOpen([this](const FClosingTool& Entry)
            {
                Entry.Tool->DiscardUnsavedEdits();
                Host.RequestCloseTool(Entry.Tool);
            });
            return true;
        case DialogWidgets::ESaveChoice::Cancel:
            return true;
        case DialogWidgets::ESaveChoice::None:
            break;
        }
        return false;
    }
}
