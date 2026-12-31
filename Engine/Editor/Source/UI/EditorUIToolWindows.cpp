#include "EditorUI.h"

#include "Core/Profiler/Profile.h"
#include "Tools/EditorTool.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/WorldEditorTool.h"
#include "World/Entity/Systems/CameraSystem.h"
#include "World/World.h"
#include <imgui_internal.h>

namespace Lumina
{
    namespace
    {
        constexpr ImVec2 kToolWindowMinSize(128.0f, 128.0f);
        constexpr ImVec2 kNoMaxSize(FLT_MAX, FLT_MAX);

        // Where a window is or was last docked, whether or not it has been drawn this session.
        ImGuiID FindWindowDockID(const FFixedString& WindowName)
        {
            if (const ImGuiWindow* Window = ImGui::FindWindowByName(*WindowName))
            {
                return Window->DockId;
            }
            const ImGuiWindowSettings* Settings = ImGui::FindWindowSettingsByID(ImHashStr(*WindowName));
            return Settings != nullptr ? Settings->DockId : 0;
        }

        bool IsDockedUnder(ImGuiID DockID, ImGuiID DockspaceID)
        {
            ImGuiDockNode* Node = DockID != 0 ? ImGui::DockContextFindNodeByID(ImGui::GetCurrentContext(), DockID) : nullptr;
            return Node != nullptr && ImGui::DockNodeGetRootNode(Node)->ID == DockspaceID;
        }

        // Panels end in their dockspace's id, so a dockspace that is gone takes the saved settings of its panels with it.
        void ForgetPanelSettings(ImGuiID DockspaceID)
        {
            const FFixedString Suffix = FEditorTool::GetToolWindowName("", DockspaceID);
            ImGuiContext& Context = *ImGui::GetCurrentContext();
            for (ImGuiWindowSettings* Settings = Context.SettingsWindows.begin(); Settings != nullptr; Settings = Context.SettingsWindows.next_chunk(Settings))
            {
                if (Settings->ID != 0 && FStringView(Settings->GetName()).EndsWith(Suffix))
                {
                    ImGui::ClearWindowSettings(Settings->GetName());
                }
            }
        }

        // A floating tool that was docked last frame gets a usable size in the middle of the screen.
        void PlaceUndockedWindow()
        {
            constexpr ImVec2 UndockedSize(1177.6f, 883.2f);
            ImGui::SetNextWindowSize(UndockedSize, ImGuiCond_Always);
            ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        }
    }

    bool FEditorUI::SubmitToolMainWindow(FEditorTool& Tool)
    {
        LUMINA_PROFILE_SCOPE();
        ASSERT(MainDockspaceID != 0);

        FToolDocking& Docking = Tool.Docking;
        const FName WindowName = Tool.GetToolName();

        // Top level editors can only be docked with each others
        ImGui::SetNextWindowClass(&EditorWindowClass);
        if (Docking.RequestedDockID != 0)
        {
            ImGui::SetNextWindowDockID(Docking.RequestedDockID);
            Docking.RequestedDockID = 0;
        }
        else if (Tool.GetPlacement() == EToolPlacement::Docked)
        {
            ImGui::SetNextWindowDockID(MainDockspaceID, ImGuiCond_FirstUseEver);
        }
        else if (Tool.GetPlacement() == EToolPlacement::AlwaysFloating && !Docking.bPlacedOnce)
        {
            // Applied once, overriding restored dock state, so the user can still dock it manually afterwards.
            ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
        }
        Docking.bPlacedOnce = true;

        ImGui::SetNextWindowSizeConstraints(kToolWindowMinSize, kNoMaxSize);
        ImGui::SetNextWindowSize(ImVec2(1024, 768), ImGuiCond_FirstUseEver);

        // DockID is last frame's value while the window's own is the upcoming assignment.
        const ImGuiWindow* Window = ImGui::FindWindowByName(*WindowName);
        if (Docking.DockID != 0 && Window != nullptr && Window->DockId == 0)
        {
            PlaceUndockedWindow();
        }

        ImGuiWindowFlags WindowFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_MenuBar;
        if (Tool.IsUnsavedDocument())
        {
            WindowFlags |= ImGuiWindowFlags_UnsavedDocument;
        }

        const bool bFrontTab = Window != nullptr && !Window->Hidden;
        ImGui::PushStyleColor(ImGuiCol_Text, bFrontTab ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f) : ImVec4(0.4f, 0.4f, 0.4f, 1.0f));
        // Read when the window begins, so the toolbar sits flat with a hairline beneath it, left out where it would cross a viewport.
        ImGui::PushStyleColor(ImGuiCol_MenuBarBg, EditorColors::WindowBg());
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, Tool.HasWorld() ? 0.0f : 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.5f);

        bool bStaysOpen = true;
        ImGui::Begin(*WindowName, CanCloseTool(&Tool) ? &bStaysOpen : nullptr, WindowFlags);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);

        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_DockHierarchy))
        {
            LastActiveTool = &Tool;
            if (Tool.HasWorld())
            {
                LastActiveWorldTool = &Tool;
            }
        }

        const ImGuiID ToolID = (ImGuiID)Tool.GetID();
        Docking.PanelClass.ClassId = ToolID;
        Docking.PanelClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoTaskBarIcon | ImGuiViewportFlags_NoDecoration | ImGuiViewportFlags_TopMost;
        Docking.PanelClass.ParentViewportId = ImGui::GetWindowViewport()->ID;
        Docking.PanelClass.DockingAllowUnclassed = true;

        Docking.DockID = ImGui::GetWindowDockID();
        Docking.PrevLocationID = Docking.LocationID;
        Docking.LocationID = Docking.DockID != 0 ? Docking.DockID : ToolID;

        // Hashed so same-type editors in a tab bar share a layout, and reused as a window-title suffix.
        Docking.PrevDockspaceID = Docking.DockspaceID;
        Docking.DockspaceID = Tool.CalculateDockspaceID();
        ASSERT(Docking.DockspaceID != 0);

        DrawToolTabContextMenu(Tool);
        ImGui::End();
        return bStaysOpen;
    }

    void FEditorUI::CloseToolTabs(TVector<FEditorTool*> Tools)
    {
        // Closing a docked drawer sends it back to the footer rather than destroying it.
        Tools.RemoveAll([this](const FEditorTool* Tool) { return Drawers.Undock(Tool); });
        UnsavedChanges.CloseTools(Tools);
    }

    void FEditorUI::DrawToolTabContextMenu(FEditorTool& Tool)
    {
        ImGuiWindow*   Window = ImGui::GetCurrentWindow();
        ImGuiDockNode* Node   = Window->DockNode;

        // A non-selected tab has SkipItems set, and BeginPopupContextItem early-outs on that.
        if (Window->DockIsActive && Node != nullptr && Node->HostWindow != nullptr)
        {
            const ImGuiContext& Context = *ImGui::GetCurrentContext();

            // Gated on HoveredWindow too, or the rect alone fires through a floating window over the tab bar.
            const bool bOverTab = Context.HoveredWindow == Node->HostWindow && Window->DC.DockTabItemRect.Contains(Context.IO.MousePos);
            if (bOverTab && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
            {
                ImGui::OpenPopup("##ToolTabContext");
            }
        }

        if (!ImGui::BeginPopup("##ToolTabContext"))
        {
            return;
        }

        // Node->Windows is explicitly unordered, while TabBar->Tabs is the display order ImGui rewrites.
        TVector<FEditorTool*> Others;
        TVector<FEditorTool*> ToTheRight;
        bool bPassedSelf = false;
        if (Node != nullptr && Node->TabBar != nullptr)
        {
            for (const ImGuiTabItem& Tab : Node->TabBar->Tabs)
            {
                if (Tab.Window == Window)
                {
                    bPassedSelf = true;
                    continue;
                }

                const auto Other = Algo::FindIf(EditorTools, [&Tab](const FEditorTool* Candidate)
                {
                    return Tab.Window != nullptr && Candidate->GetToolName() == Tab.Window->Name;
                });
                if (Other == EditorTools.end() || !CanCloseTool(*Other))
                {
                    continue;
                }
                Others.Add(*Other);
                if (bPassedSelf)
                {
                    ToTheRight.Add(*Other);
                }
            }
        }

        const bool bClosable = CanCloseTool(&Tool);
        if (ImGui::MenuItem(LE_ICON_CLOSE " Close", nullptr, false, bClosable))
        {
            CloseToolTabs({ &Tool });
        }
        if (ImGui::MenuItem("Close Others", nullptr, false, !Others.IsEmpty()))
        {
            CloseToolTabs(Others);
        }
        if (ImGui::MenuItem("Close to the Right", nullptr, false, !ToTheRight.IsEmpty()))
        {
            CloseToolTabs(Move(ToTheRight));
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Close All", nullptr, false, bClosable || !Others.IsEmpty()))
        {
            if (bClosable)
            {
                Others.Add(&Tool);
            }
            CloseToolTabs(Move(Others));
        }
        ImGui::EndPopup();
    }

    void FEditorUI::MoveToolLayout(FEditorTool& Tool)
    {
        LUMINA_PROFILE_SCOPE();

        const ImGuiID From = Tool.Docking.PrevDockspaceID;
        const ImGuiID To   = Tool.Docking.DockspaceID;
        ASSERT(From != 0 && To != 0);

        const auto CountUsers = [this](ImGuiID DockspaceID)
        {
            return Algo::CountIf(EditorTools, [DockspaceID](const FEditorTool* Other) { return Other->Docking.DockspaceID == DockspaceID; });
        };

        // Only fork into an empty destination, since a shared layout would be clobbered by the copy.
        if (CountUsers(To) <= 1 && ImGui::DockContextFindNodeByID(ImGui::GetCurrentContext(), From) != nullptr)
        {
            TVector<FFixedString> Names;
            Names.Reserve(Tool.ToolWindows.Num() * 2);
            for (const TUniquePtr<FEditorTool::FToolWindow>& Window : Tool.ToolWindows)
            {
                Names.Add(FEditorTool::GetToolWindowName(*Window->Name, From));
                Names.Add(FEditorTool::GetToolWindowName(*Window->Name, To));
            }

            // Pairs of old and new names, taken once Names has stopped growing.
            ImVector<const char*> RemapPairs;
            for (const FFixedString& Name : Names)
            {
                RemapPairs.push_back(*Name);
            }
            ImGui::DockBuilderCopyDockSpace(From, To, &RemapPairs);
            ImGui::DockBuilderFinish(To);
        }

        if (CountUsers(From) == 0)
        {
            ImGui::DockBuilderRemoveNode(From);
            ForgetPanelSettings(From);
        }
    }

    bool FEditorUI::HasPanelLayout(const FEditorTool& Tool)
    {
        const ImGuiID DockspaceID = Tool.Docking.DockspaceID;
        if (ImGui::DockBuilderGetNode(DockspaceID) == nullptr)
        {
            return false;
        }
        return Tool.IsSingleWindowTool() || Algo::AnyOf(Tool.ToolWindows, [DockspaceID](const TUniquePtr<FEditorTool::FToolWindow>& Window)
        {
            return IsDockedUnder(FindWindowDockID(FEditorTool::GetToolWindowName(*Window->Name, DockspaceID)), DockspaceID);
        });
    }

    bool FEditorUI::EnsurePanelLayout(FEditorTool& Tool, const ImVec2& DockspaceSize)
    {
        // A layout that was just moved may still be settling. It is lost when no panel is docked under the tool's dockspace.
        if (Tool.Docking.HasMoved() || HasPanelLayout(Tool))
        {
            return true;
        }

        // A hidden or not yet sized window reports a placeholder extent, and splits made at it would be saved that way for every editor of the type.
        constexpr float MinLayoutExtent = 64.0f;
        if (ImGui::GetCurrentWindow()->Hidden || DockspaceSize.x < MinLayoutExtent || DockspaceSize.y < MinLayoutExtent)
        {
            return Tool.IsSingleWindowTool();
        }

        const ImGuiID DockspaceID = Tool.Docking.DockspaceID;
        ImGui::DockBuilderRemoveNode(DockspaceID);
        ImGui::DockBuilderAddNode(DockspaceID, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(DockspaceID, DockspaceSize);
        if (!Tool.IsSingleWindowTool())
        {
            Tool.InitializeDockingLayout(DockspaceID, DockspaceSize);
        }
        ImGui::DockBuilderFinish(DockspaceID);
        return true;
    }

    void FEditorUI::UpdateToolWorld(FEditorTool& Tool, bool bVisible) const
    {
        CWorld* ToolWorld = Tool.GetWorld();
        if (ToolWorld == nullptr)
        {
            return;
        }

        // A suspended server never ticks its transport, so it could never accept the first connection.
        ToolWorld->SetActive(bVisible || ToolWorld->IsNetServer());

        // Measured against the last world tool, so focusing a profiler or console beside a world does not throttle what it watches.
        ToolWorld->SetUpdateInterval(GetToolWorldUpdateInterval(ToolWorld, LastActiveWorldTool == &Tool));

        // The tool's update just flew the camera, and CCameraSystem runs a stage too late for the overlays drawn next.
        CCameraSystem::ResolveActiveCameraView(ToolWorld->GetEntityRegistry());
    }

    void FEditorUI::DrawToolContents(const FUpdateContext& UpdateContext, FEditorTool& Tool)
    {
        LUMINA_PROFILE_SCOPE();

        // The second Begin(), so only the first call's p_open and flags apply.
        ImGui::Begin(*Tool.GetToolName());
        ASSERT(ImGui::GetCurrentWindow()->BeginCount == 2);

        const ImVec2 DockspaceSize = ImGui::GetContentRegionAvail();
        if (Tool.Docking.HasMoved())
        {
            MoveToolLayout(Tool);
        }

        // The tool's panels wait for their layout, or they would float at their smallest size over an empty dockspace.
        const bool bLayoutReady = EnsurePanelLayout(Tool, DockspaceSize);
        const bool bVisible     = !ImGui::GetCurrentWindow()->Hidden;
        const bool bLastFocused = LastActiveTool == &Tool;

        // A modal over the tool has the keyboard, even one that is a plain window and so never takes the tool's focus.
        Tool.bIsActiveTool = bLastFocused && !ModalManager.IsModalFocused() && ImGui::GetTopMostPopupModal() == nullptr;

        // Shift is excluded because Ctrl+Shift+S is Save All, a global shortcut.
        const ImGuiIO& IO = ImGui::GetIO();
        if (Tool.bIsActiveTool && IO.KeyCtrl && !IO.KeyShift && ImGui::IsKeyPressed(ImGuiKey_S, false))
        {
            Tool.OnSave();
        }

        Tool.Update(UpdateContext);
        Tool.ViewportPanel.bFocused = false;
        Tool.ViewportPanel.bHovered = false;
        UpdateToolWorld(Tool, bVisible);

        const bool bDrawContents = bVisible && bLayoutReady;
        if (bDrawContents)
        {
            // Dropdowns open inside this scope, so they inherit the same menu look as the bar.
            ImGuiX::PushMenuWindowStyle();
            ImGuiX::PushMenuItemStyle();
            if (ImGui::BeginMenuBar())
            {
                Tool.DrawMainToolbar(UpdateContext);
                ImGui::EndMenuBar();
            }
            ImGuiX::PopMenuItemStyle();
            ImGuiX::PopMenuWindowStyle();
        }

        if (!Tool.IsSingleWindowTool())
        {
            // Kept alive while hidden, or panels docked into it would come undocked.
            ImGui::DockSpace(Tool.Docking.DockspaceID, DockspaceSize,
                bDrawContents ? ImGuiDockNodeFlags_None : ImGuiDockNodeFlags_KeepAliveOnly, &Tool.Docking.PanelClass);
        }
        else if (bDrawContents)
        {
            ASSERT(Tool.ToolWindows.Num() == 1);
            Tool.ToolWindows[0]->DrawFunction(bLastFocused);
        }
        ImGui::End();

        if (bDrawContents && !Tool.IsSingleWindowTool())
        {
            DrawToolPanels(UpdateContext, Tool, bLastFocused);
        }
    }

    void FEditorUI::DrawToolPanels(const FUpdateContext& UpdateContext, FEditorTool& Tool, bool bToolFocused)
    {
        const ImGuiID DockspaceID = Tool.Docking.DockspaceID;
        for (const TUniquePtr<FEditorTool::FToolWindow>& Panel : Tool.ToolWindows)
        {
            LUMINA_PROFILE_SECTION("Setup and Draw Tool Window");

            // When multiple documents are open, floating panels only appear for the focused one.
            const FFixedString WindowName = FEditorTool::GetToolWindowName(*Panel->Name, DockspaceID);
            const ImGuiWindow* Window = ImGui::FindWindowByName(*WindowName);
            if (!bToolFocused && Window != nullptr && !IsDockedUnder(Window->DockId, DockspaceID))
            {
                continue;
            }

            if (Panel->bViewport)
            {
                DrawToolViewportPanel(UpdateContext, Tool, WindowName);
            }
            else
            {
                DrawToolPanel(Tool, *Panel, WindowName);
            }
        }
    }

    void FEditorUI::DockNewPanel(const FEditorTool& Tool, const FFixedString& WindowName)
    {
        if (ImGui::FindWindowByName(*WindowName) != nullptr || ImGui::FindWindowSettingsByID(ImHashStr(*WindowName)) != nullptr)
        {
            return;
        }

        const auto GetDockID = [&Tool](const FEditorTool::FToolWindow& Panel)
        {
            return FindWindowDockID(FEditorTool::GetToolWindowName(*Panel.Name, Tool.Docking.DockspaceID));
        };

        ImGuiID ViewportDockID = 0;
        for (const TUniquePtr<FEditorTool::FToolWindow>& Panel : Tool.ToolWindows)
        {
            ViewportDockID = Panel->bViewport ? GetDockID(*Panel) : ViewportDockID;
        }

        // A sibling tabbed behind the viewport would hide the new panel there too.
        for (const TUniquePtr<FEditorTool::FToolWindow>& Sibling : Tool.ToolWindows)
        {
            const ImGuiID DockID = Sibling->bViewport ? 0 : GetDockID(*Sibling);
            if (DockID != 0 && DockID != ViewportDockID)
            {
                ImGui::SetNextWindowDockID(DockID, ImGuiCond_FirstUseEver);
                return;
            }
        }
    }

    void FEditorUI::DrawToolPanel(const FEditorTool& Tool, FEditorTool::FToolWindow& Panel, const FFixedString& WindowName)
    {
        LUMINA_PROFILE_SECTION("Draw Tool Window");

        ImGuiWindowFlags Flags = ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoCollapse;
        if (Panel.Options.bDisableScrolling)
        {
            Flags |= ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        }

        const bool bFloats = Panel.Options.FloatBeside.IsSet();
        if (bFloats)
        {
            // On the side with more room, which leaves both in view.
            const ImRect& Beside = *Panel.Options.FloatBeside;
            const bool bOnLeft = Beside.GetCenter().x > ImGui::GetWindowViewport()->GetWorkCenter().x;
            const float Gap = ImGui::GetStyle().ItemSpacing.x;
            ImGui::SetNextWindowPos(ImVec2(bOnLeft ? Beside.Min.x - Gap : Beside.Max.x + Gap, Beside.Min.y), ImGuiCond_FirstUseEver, ImVec2(bOnLeft ? 1.0f : 0.0f, 0.0f));
            ImGui::SetNextWindowSize(Beside.GetSize(), ImGuiCond_FirstUseEver);
        }
        else
        {
            // A panel added after this tool's layout was saved has no settings, so it joins a docked sibling instead of floating.
            DockNewPanel(Tool, WindowName);
        }
        ImGui::SetNextWindowClass(&Tool.Docking.PanelClass);
        // Floor the size so a panel can't be dragged to a degenerate extent (child widgets assert at zero width).
        ImGui::SetNextWindowSizeConstraints(ImVec2(100.0f, 80.0f), kNoMaxSize);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Panel.Options.Padding.Get(ImGui::GetStyle().WindowPadding));
        const bool bVisible = ImGui::Begin(*WindowName, bFloats ? &Panel.bOpen : nullptr, Flags);
        ImGui::PopStyleVar();
        if (bVisible)
        {
            LUMINA_PROFILE_TAG(*Panel.Name);
            Panel.DrawFunction(ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_DockHierarchy));
        }
        ImGui::End();
    }

    void FEditorUI::DrawToolViewportPanel(const FUpdateContext& UpdateContext, FEditorTool& Tool, const FFixedString& WindowName)
    {
        LUMINA_PROFILE_SECTION("Draw Viewport");

        constexpr ImGuiWindowFlags CommonFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
            | ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoNavFocus;

        ImGui::SetNextWindowClass(&Tool.Docking.PanelClass);
        ImGui::SetNextWindowSizeConstraints(kToolWindowMinSize, kNoMaxSize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        const bool bDockedOpen = ImGui::Begin(*WindowName, nullptr, CommonFlags | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::PopStyleVar();

        // The docked window stays submitted but empty while fullscreen, which keeps its place in the layout.
        const bool bFullscreen = Tool.IsViewportFullscreen();
        if (bDockedOpen && !bFullscreen)
        {
            Tool.DrawViewportPanel(UpdateContext);
        }
        ImGui::End();
        if (!bFullscreen)
        {
            return;
        }

        const ImGuiViewport* MainViewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(MainViewport->WorkPos);
        ImGui::SetNextWindowSize(MainViewport->WorkSize);
        ImGui::SetNextWindowViewport(MainViewport->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

        const FFixedString FullscreenName = FormatAs<FFixedString>("{}##Fullscreen_{:08X}", FEditorTool::ViewportWindowName, Tool.Docking.DockspaceID);
        const bool bFullscreenOpen = ImGui::Begin(*FullscreenName, nullptr,
            CommonFlags | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking);
        ImGui::PopStyleVar(3);
        if (bFullscreenOpen)
        {
            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            Tool.DrawViewportPanel(UpdateContext);
        }
        ImGui::End();
    }
}
