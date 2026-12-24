#pragma once

#include <imgui/imgui.h>
#include "Containers/String.h"
#include "Containers/Vector.h"

struct ImGuiSettingsHandler;

namespace Lumina
{
    class FEditorTool;
    class FToolWindowRequests;
    class FUpdateContext;
}

namespace Lumina
{
    // The tools with a button in the status bar, each sliding up over the layout until it is docked into it.
    class EDITOR_API FFooterDrawers
    {
    public:

        explicit FFooterDrawers(FToolWindowRequests& InWindows) : Windows(InWindows) {}
        LE_NO_COPYMOVE(FFooterDrawers);

        // Docked drawers are saved in the layout file beside the dock nodes they sit in, so a layout reset clears both.
        void RegisterSettings();
        void UnregisterSettings();

        void Add(FEditorTool* Tool, const char* Icon, const char* Label, ImGuiKeyChord Shortcut);
        void Remove(const FEditorTool* Tool);

        // Slides Tool's drawer open, or focuses its tab when it is docked. False when Tool is not a drawer.
        bool Show(const FEditorTool* Tool);

        // Does nothing unless Tool's drawer is the open one.
        void Close(const FEditorTool* Tool);

        // Takes a docked drawer out of the layout, which is what closing its tab does. False when Tool is not a drawer.
        bool Undock(const FEditorTool* Tool);

        // True for a drawer that is not docked, whose tool has no window of its own.
        NODISCARD bool IsInFooter(const FEditorTool* Tool) const;
        NODISCARD bool IsOpen(const FEditorTool* Tool) const { return Tool != nullptr && Tool == OpenTool; }

        void HandleShortcuts();

        // Reserves its height from the viewport's work area, so it goes before anything sized from that.
        void DrawStatusBar();

        // Before DockSpace() consumes the node, which is the only time the bottom strip can be split off it.
        void DockPending(ImGuiID MainDockspaceID);

        void DrawOpenDrawer(const FUpdateContext& UpdateContext);

    private:

        struct FDrawer
        {
            FEditorTool*  Tool     = nullptr;
            const char*   Icon     = nullptr;
            const char*   Label    = nullptr;
            ImGuiKeyChord Shortcut = 0;
            bool          bDocked  = false;
            bool          bDockPending = false;

            // Of the work area, and forgotten with the session.
            float         HeightFraction = 0.4f;
        };

        // Where the drag under way began, since one that began in the drawer closes it on the way out.
        enum class EDragOrigin : uint8 { None, Drawer, Elsewhere };

        static void* ReadSettingsOpen(ImGuiContext* Context, ImGuiSettingsHandler* Handler, const char* Name);
        static void ReadSettingsLine(ImGuiContext* Context, ImGuiSettingsHandler* Handler, void* Entry, const char* Line);
        static void WriteSettings(ImGuiContext* Context, ImGuiSettingsHandler* Handler, ImGuiTextBuffer* Buffer);

        NODISCARD FDrawer* Find(const FEditorTool* Tool);
        NODISCARD const FDrawer* Find(const FEditorTool* Tool) const;

        void Show(FDrawer& Drawer);
        void Toggle(FDrawer& Drawer);
        void SetDocked(FDrawer& Drawer, bool bDocked);
        void CloseOpen();

        NODISCARD ImGuiID GetOrCreateBottomDock(ImGuiID MainDockspaceID, float HeightFraction);

        void DrawButton(FDrawer& Drawer, float BarHeight);
        void DrawResizeGrip(FDrawer& Drawer) const;
        void DrawToolbar(FDrawer& Drawer, const FUpdateContext& UpdateContext);
        void CloseWhenLeft(bool bFocused, bool bMouseInside);

        FToolWindowRequests&    Windows;
        TVector<FDrawer>        Drawers;

        // Those the layout file lists as docked, kept for a plugin drawer that registers later or is absent this run.
        TVector<FString>        SavedDockedLabels;

        FEditorTool*            OpenTool = nullptr;
        float                   OpenAmount = 0.0f;
        bool                    bShownThisFrame = false;
        EDragOrigin             DragOrigin = EDragOrigin::None;

        // The strip docked drawers share, split off the main layout on first use.
        ImGuiID                 BottomDockID = 0;
    };
}
