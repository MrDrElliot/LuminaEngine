#include "FooterDrawers.h"

#include <imgui_internal.h>
#include "Containers/Algorithm.h"
#include "Core/Math/Math.h"
#include "Core/UpdateContext.h"
#include "ToolWindowRequests.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/EditorTool.h"

namespace Lumina
{
    namespace
    {
        constexpr const char* kDockedDrawersSettingsName = "LuminaDockedDrawers";

        constexpr float kSlidePerSecond = 8.0f;
        constexpr float kMinHeightFraction = 0.15f;
        constexpr float kMaxHeightFraction = 0.85f;
        constexpr float kMaxDockedHeightFraction = 0.6f;

        // Stands in for a drag source whose drawer has closed, so ImGui does not fall back to its "..." tooltip.
        void DrawOrphanedDragPreview()
        {
            const DragDrop::FPayload* Payload = DragDrop::PeekPayload();
            if (Payload == nullptr || !Payload->bSourceClosed || !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                return;
            }

            const FString EntityName = Payload->EntityName.ToString();
            const FStringView Path = Payload->Kind == DragDrop::EPayloadKind::Asset    ? FStringView(*Payload->AssetPath, Payload->AssetPath.Len())
                                   : Payload->Kind == DragDrop::EPayloadKind::NewEntity ? FStringView(*EntityName, EntityName.Len())
                                   :                                                      FStringView(*Payload->FilePath, Payload->FilePath.Len());
            if (Path.IsEmpty())
            {
                return;
            }

            const int32 Slash = Path.FindLastOf('/');
            const FStringView Name = Slash == Constants::kIndexNone ? Path : Path.Mid(Slash + 1);

            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern))
            {
                ImGui::TextUnformatted(LE_ICON_FILE_MOVE);
                ImGui::SameLine();
                ImGui::TextUnformatted(Name.GetData(), Name.GetData() + Name.Len());
                ImGui::EndDragDropSource();
            }
        }
    }

    void FFooterDrawers::RegisterSettings()
    {
        ImGuiSettingsHandler Handler;
        Handler.TypeName   = kDockedDrawersSettingsName;
        Handler.TypeHash   = ImHashStr(Handler.TypeName);
        Handler.ReadOpenFn = &FFooterDrawers::ReadSettingsOpen;
        Handler.ReadLineFn = &FFooterDrawers::ReadSettingsLine;
        Handler.WriteAllFn = &FFooterDrawers::WriteSettings;
        Handler.UserData   = this;
        ImGui::AddSettingsHandler(&Handler);
    }

    void FFooterDrawers::UnregisterSettings()
    {
        ImGui::RemoveSettingsHandler(kDockedDrawersSettingsName);
    }

    void* FFooterDrawers::ReadSettingsOpen(ImGuiContext*, ImGuiSettingsHandler* Handler, const char*)
    {
        return Handler->UserData;
    }

    void FFooterDrawers::ReadSettingsLine(ImGuiContext*, ImGuiSettingsHandler* Handler, void*, const char* Line)
    {
        constexpr FStringView Prefix = "Docked=";
        const FStringView Text(Line);
        if (!Text.StartsWith(Prefix))
        {
            return;
        }

        FFooterDrawers* Self = static_cast<FFooterDrawers*>(Handler->UserData);
        const FString Label(Text.Mid(Prefix.Len()));
        if (!Self->SavedDockedLabels.Contains(Label))
        {
            Self->SavedDockedLabels.Add(Label);
        }
        for (FDrawer& Drawer : Self->Drawers)
        {
            Drawer.bDocked |= Label == Drawer.Label;
        }
    }

    void FFooterDrawers::WriteSettings(ImGuiContext*, ImGuiSettingsHandler* Handler, ImGuiTextBuffer* Buffer)
    {
        const FFooterDrawers* Self = static_cast<const FFooterDrawers*>(Handler->UserData);
        Buffer->appendf("[%s][State]\n", Handler->TypeName);
        for (const FDrawer& Drawer : Self->Drawers)
        {
            if (Drawer.bDocked)
            {
                Buffer->appendf("Docked=%s\n", Drawer.Label);
            }
        }
        for (const FString& Label : Self->SavedDockedLabels)
        {
            if (!Algo::AnyOf(Self->Drawers, [&](const FDrawer& Drawer) { return Label == Drawer.Label; }))
            {
                Buffer->appendf("Docked=%s\n", *Label);
            }
        }
        Buffer->append("\n");
    }

    void FFooterDrawers::Add(FEditorTool* Tool, const char* Icon, const char* Label, ImGuiKeyChord Shortcut)
    {
        Drawers.Add({ .Tool = Tool, .Icon = Icon, .Label = Label, .Shortcut = Shortcut, .bDocked = SavedDockedLabels.Contains(FString(Label)) });
    }

    void FFooterDrawers::Remove(const FEditorTool* Tool)
    {
        const FDrawer* Drawer = Find(Tool);
        if (Drawer == nullptr)
        {
            return;
        }

        // Kept as it was, for when the plugin that owns it comes back.
        const FString Label(Drawer->Label);
        SavedDockedLabels.Remove(Label);
        if (Drawer->bDocked)
        {
            SavedDockedLabels.Add(Label);
        }

        Close(Tool);
        Drawers.RemoveAll([Tool](const FDrawer& Candidate) { return Candidate.Tool == Tool; });
    }

    const FFooterDrawers::FDrawer* FFooterDrawers::Find(const FEditorTool* Tool) const
    {
        const int32 Index = Drawers.IndexOfByPredicate([Tool](const FDrawer& Drawer) { return Drawer.Tool == Tool; });
        return Index != Constants::kIndexNone ? &Drawers[Index] : nullptr;
    }

    FFooterDrawers::FDrawer* FFooterDrawers::Find(const FEditorTool* Tool)
    {
        return const_cast<FDrawer*>(static_cast<const FFooterDrawers*>(this)->Find(Tool));
    }

    bool FFooterDrawers::IsInFooter(const FEditorTool* Tool) const
    {
        const FDrawer* Drawer = Find(Tool);
        return Drawer != nullptr && !Drawer->bDocked;
    }

    void FFooterDrawers::SetDocked(FDrawer& Drawer, bool bDocked)
    {
        if (Drawer.bDocked != bDocked)
        {
            Drawer.bDocked = bDocked;
            ImGui::MarkIniSettingsDirty();
        }
    }

    bool FFooterDrawers::Undock(const FEditorTool* Tool)
    {
        FDrawer* Drawer = Find(Tool);
        if (Drawer == nullptr)
        {
            return false;
        }
        SetDocked(*Drawer, false);
        return true;
    }

    bool FFooterDrawers::Show(const FEditorTool* Tool)
    {
        FDrawer* Drawer = Find(Tool);
        if (Drawer == nullptr)
        {
            return false;
        }
        Show(*Drawer);
        return true;
    }

    void FFooterDrawers::Show(FDrawer& Drawer)
    {
        if (Drawer.bDocked)
        {
            Windows.Focus(*Drawer.Tool->GetToolName());
            return;
        }

        bShownThisFrame = true;
        if (OpenTool != Drawer.Tool)
        {
            OpenTool = Drawer.Tool;
            OpenAmount = 0.0f;
        }
    }

    void FFooterDrawers::Toggle(FDrawer& Drawer)
    {
        if (IsOpen(Drawer.Tool))
        {
            CloseOpen();
            return;
        }
        Show(Drawer);
    }

    void FFooterDrawers::Close(const FEditorTool* Tool)
    {
        if (IsOpen(Tool))
        {
            CloseOpen();
        }
    }

    void FFooterDrawers::CloseOpen()
    {
        OpenTool = nullptr;
        OpenAmount = 0.0f;
    }

    void FFooterDrawers::HandleShortcuts()
    {
        bShownThisFrame = false;
        if (ImGui::GetIO().WantTextInput)
        {
            return;
        }

        for (FDrawer& Drawer : Drawers)
        {
            if (Drawer.Shortcut != 0 && ImGui::IsKeyChordPressed(Drawer.Shortcut))
            {
                Toggle(Drawer);
            }
        }
    }

    void FFooterDrawers::DrawStatusBar()
    {
        const float Scale = ImGuiX::GetUIScale();
        const float BarHeight = ImGui::GetFrameHeight() + 6.0f * Scale;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f * Scale, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f * Scale, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorColors::TitleBg());
        if (ImGui::BeginViewportSideBar("##EditorStatusBar", ImGui::GetMainViewport(), ImGuiDir_Down, BarHeight,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav))
        {
            const ImVec2 BarMin = ImGui::GetWindowPos();
            ImGui::GetWindowDrawList()->AddLine(BarMin, ImVec2(BarMin.x + ImGui::GetWindowWidth(), BarMin.y), IM_COL32(0, 0, 0, 160));

            for (FDrawer& Drawer : Drawers)
            {
                DrawButton(Drawer, BarHeight);
                ImGui::SameLine();
            }
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(3);
    }

    void FFooterDrawers::DrawButton(FDrawer& Drawer, float BarHeight)
    {
        const float Scale   = ImGuiX::GetUIScale();
        const float PadX    = 12.0f * Scale;
        const float IconGap = 7.0f * Scale;
        const ImVec2 IconSize  = ImGui::CalcTextSize(Drawer.Icon);
        const ImVec2 LabelSize = ImGui::CalcTextSize(Drawer.Label);
        const bool bOpen = IsOpen(Drawer.Tool);

        ImGui::SetCursorPosY(0.0f);
        ImGui::PushID(Drawer.Label);
        // The drawer auto-dismisses on mouse-down, so a release toggle would re-open what the press closed.
        const bool bPressed = ImGui::InvisibleButton("##Drawer", ImVec2(PadX * 2.0f + IconSize.x + IconGap + LabelSize.x, BarHeight),
                                                     ImGuiButtonFlags_PressedOnClick);
        ImGui::PopID();

        const bool bHovered = ImGui::IsItemHovered();
        const ImVec2 Min = ImGui::GetItemRectMin();
        const ImVec2 Max = ImGui::GetItemRectMax();
        const ImU32 AccentColor = EditorColors::U32(EditorColors::Accent());
        ImDrawList* DrawList = ImGui::GetWindowDrawList();

        if (bOpen)
        {
            DrawList->AddRectFilled(Min, Max, EditorColors::U32(EditorColors::WindowBg()));
            DrawList->AddRectFilled(Min, ImVec2(Max.x, Min.y + 2.0f * Scale), AccentColor);
        }
        else if (bHovered)
        {
            const float Lighten = ImGui::IsItemActive() ? 0.09f : 0.05f;
            DrawList->AddRectFilled(Min, Max, EditorColors::U32(EditorColors::Lighten(EditorColors::TitleBg(), Lighten)));
        }

        const bool bBright = bOpen || bHovered || Drawer.bDocked;
        const ImU32 TextColor = EditorColors::U32(bBright ? EditorColors::TextPrimary() : EditorColors::TextDim());
        const float TextY = Min.y + (BarHeight - LabelSize.y) * 0.5f;
        DrawList->AddText(ImVec2(Min.x + PadX, TextY), bOpen ? AccentColor : TextColor, Drawer.Icon);
        DrawList->AddText(ImVec2(Min.x + PadX + IconSize.x + IconGap, TextY), TextColor, Drawer.Label);

        if (bHovered)
        {
            const char* Action = Drawer.bDocked ? "Focus" : (bOpen ? "Close" : "Open");
            if (Drawer.Shortcut != 0)
            {
                ImGui::SetTooltip("%s %s (%s)", Action, Drawer.Label, ImGui::GetKeyChordName(Drawer.Shortcut));
            }
            else
            {
                ImGui::SetTooltip("%s %s", Action, Drawer.Label);
            }
        }

        if (bPressed)
        {
            Toggle(Drawer);
        }
    }

    void FFooterDrawers::DockPending(ImGuiID MainDockspaceID)
    {
        for (FDrawer& Drawer : Drawers)
        {
            if (Drawer.bDockPending)
            {
                Drawer.bDockPending = false;
                Drawer.Tool->RequestDock(GetOrCreateBottomDock(MainDockspaceID, Drawer.HeightFraction));
            }
        }
    }

    ImGuiID FFooterDrawers::GetOrCreateBottomDock(ImGuiID MainDockspaceID, float HeightFraction)
    {
        // Reusing it makes the Content Browser and Output Log tabs in one strip rather than two slices.
        if (BottomDockID != 0 && ImGui::DockBuilderGetNode(BottomDockID) != nullptr)
        {
            return BottomDockID;
        }

        ImGuiDockNode* Root = ImGui::DockBuilderGetNode(MainDockspaceID);
        if (Root == nullptr)
        {
            // Tabbing into the root is wrong, but it keeps the panel reachable instead of dropping it.
            return MainDockspaceID;
        }

        // Only a root Y split whose lower child is the strip is claimed, since a hand-rearranged layout is ambiguous.
        if (Root->IsSplitNode() && Root->SplitAxis == ImGuiAxis_Y && Root->ChildNodes[1] != nullptr)
        {
            BottomDockID = Root->ChildNodes[1]->ID;
            return BottomDockID;
        }

        // DockBuilderSplitNode hands existing windows to the inheritor, which for a Down split is the upper node.
        ImGuiID TopID = 0;
        const float Ratio = Math::Clamp(HeightFraction, kMinHeightFraction, kMaxDockedHeightFraction);
        ImGui::DockBuilderSplitNode(MainDockspaceID, ImGuiDir_Down, Ratio, &BottomDockID, &TopID);
        ImGui::DockBuilderFinish(MainDockspaceID);
        return BottomDockID;
    }

    void FFooterDrawers::DrawOpenDrawer(const FUpdateContext& UpdateContext)
    {
        DrawOrphanedDragPreview();

        FDrawer* Drawer = Find(OpenTool);
        if (Drawer == nullptr)
        {
            DragOrigin = EDragOrigin::None;
            ImGuiX::Notifications::SetBottomInset(0.0f);
            return;
        }

        OpenAmount = Math::Min(1.0f, OpenAmount + static_cast<float>(UpdateContext.GetDeltaTime()) * kSlidePerSecond);
        const float Eased = OpenAmount * OpenAmount * (3.0f - 2.0f * OpenAmount);

        // WorkPos and WorkSize already exclude the title and status bars, which is where the drawer anchors.
        const ImGuiViewport* Viewport = ImGui::GetMainViewport();
        const float Height = Viewport->WorkSize.y * Drawer->HeightFraction * Eased;
        ImGuiX::Notifications::SetBottomInset(Height);

        ImGui::SetNextWindowPos(ImVec2(Viewport->WorkPos.x, Viewport->WorkPos.y + Viewport->WorkSize.y - Height));
        ImGui::SetNextWindowSize(ImVec2(Viewport->WorkSize.x, Height));
        ImGui::SetNextWindowViewport(Viewport->ID);
        ImGui::SetNextWindowBgAlpha(1.0f);
        if (bShownThisFrame)
        {
            ImGui::SetNextWindowFocus();
        }

        constexpr ImGuiWindowFlags Flags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        ImGui::Begin("##EditorFooterDrawer", nullptr, Flags);
        const bool bFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

        // Only once fully open, so the grip does not fight the slide.
        if (OpenAmount >= 1.0f)
        {
            DrawResizeGrip(*Drawer);
        }
        DrawToolbar(*Drawer, UpdateContext);

        if (OpenTool != nullptr)
        {
            OpenTool->DrawDrawerContent(bFocused);
        }

        // The geometric test is not redundant, since a SetWindowFocus elsewhere leaves the drawer unfocused.
        const ImVec2 DrawerMin = ImGui::GetWindowPos();
        const ImVec2 DrawerMax = DrawerMin + ImGui::GetWindowSize();
        ImGui::End();
        ImGui::PopStyleVar();

        CloseWhenLeft(bFocused, ImGui::IsMouseHoveringRect(DrawerMin, DrawerMax, false));
    }

    void FFooterDrawers::DrawResizeGrip(FDrawer& Drawer) const
    {
        ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
        ImGui::InvisibleButton("##DrawerResize", ImVec2(Math::Max(ImGui::GetWindowWidth(), 1.0f), 5.0f * ImGuiX::GetUIScale()));
        const bool bHovered = ImGui::IsItemHovered();
        const bool bActive  = ImGui::IsItemActive();
        if (bHovered || bActive)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        }
        if (bActive)
        {
            const float DragFraction = -ImGui::GetIO().MouseDelta.y / Math::Max(1.0f, ImGui::GetMainViewport()->WorkSize.y);
            Drawer.HeightFraction = Math::Clamp(Drawer.HeightFraction + DragFraction, kMinHeightFraction, kMaxHeightFraction);
        }

        const ImVec2 Min = ImGui::GetWindowPos();
        const ImU32 Color = ImGui::GetColorU32(bActive ? ImGuiCol_SeparatorActive : bHovered ? ImGuiCol_SeparatorHovered : ImGuiCol_Border);
        ImGui::GetWindowDrawList()->AddLine(Min, ImVec2(Min.x + ImGui::GetWindowWidth(), Min.y), Color, 2.0f);
    }

    void FFooterDrawers::DrawToolbar(FDrawer& Drawer, const FUpdateContext& UpdateContext)
    {
        const char* DockLabel = LE_ICON_DOCK_BOTTOM " Dock";
        const ImGuiStyle& Style = ImGui::GetStyle();
        const float ToolbarHeight = ImGui::GetFrameHeight() + Style.FramePadding.y * 2.0f;
        const float DockWidth     = ImGui::CalcTextSize(DockLabel).x + Style.FramePadding.x * 2.0f;
        const float CloseWidth    = ImGui::CalcTextSize(LE_ICON_CLOSE).x + Style.FramePadding.x * 2.0f;
        const float ButtonsWidth  = DockWidth + CloseWidth + Style.ItemSpacing.x * 3.0f;
        const float ToolbarWidth  = Math::Max(ImGui::GetContentRegionAvail().x - ButtonsWidth, 1.0f);

        if (ImGui::BeginChild("##DrawerToolbar", ImVec2(ToolbarWidth, ToolbarHeight), false, ImGuiWindowFlags_MenuBar))
        {
            if (ImGui::BeginMenuBar())
            {
                ImGui::TextUnformatted(Drawer.Icon);
                ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
                Drawer.Tool->DrawMainToolbar(UpdateContext);
                ImGui::EndMenuBar();
            }
        }
        ImGui::EndChild();

        ImGui::SameLine(0.0f, 0.0f);
        if (ImGui::BeginChild("##DrawerToolbarButtons", ImVec2(ButtonsWidth, ToolbarHeight), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));

            if (ImGui::Button(DockLabel))
            {
                SetDocked(Drawer, true);
                Drawer.bDockPending = true;
                Windows.Focus(*Drawer.Tool->GetToolName());
                CloseOpen();
            }
            ImGuiX::TextTooltip("Dock this panel to the bottom of the main layout");

            ImGui::SameLine();
            if (ImGui::Button(LE_ICON_CLOSE))
            {
                CloseOpen();
            }
            ImGuiX::TextTooltip("Close the drawer");

            ImGui::PopStyleColor();
        }
        ImGui::EndChild();
    }

    void FFooterDrawers::CloseWhenLeft(bool bFocused, bool bMouseInside)
    {
        const bool bPopupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
        if (!bFocused && !bMouseInside && !bPopupOpen && !bShownThisFrame && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            CloseOpen();
            return;
        }

        if (DragDrop::PeekPayload() == nullptr)
        {
            DragOrigin = EDragOrigin::None;
        }
        else if (DragOrigin == EDragOrigin::None)
        {
            DragOrigin = bMouseInside ? EDragOrigin::Drawer : EDragOrigin::Elsewhere;
        }
        else if (DragOrigin == EDragOrigin::Drawer && !bMouseInside)
        {
            // Uncovers the drop target underneath.
            CloseOpen();
            DragDrop::MarkSourceClosed();
        }
    }
}
