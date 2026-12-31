#pragma once

#include "Containers/FunctionRef.h"
#include "Containers/Optional.h"
#include <imgui/imgui.h>
#include "Events/EventProcessor.h"
#include "Play/StandaloneLauncher.h"
#include "Shell/EditorCommands.h"
#include "Shell/EditorSessionTabs.h"
#include "Shell/ExternalCodeEditor.h"
#include "Shell/FooterDrawers.h"
#include "Shell/ProjectDialogs.h"
#include "Shell/TitleBarStats.h"
#include "Shell/ToolWindowRequests.h"
#include "Shell/UnsavedChanges.h"
#include "Tools/EditorTool.h"
#include "Tools/EditorToolHost.h"
#include "Tools/EditorToolModal.h"
#include "Tools/Impostor/ImpostorBaker.h"
#include "Tools/UI/DevelopmentToolUI.h"
#include "Tools/UI/DevUI/DevConsole.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    class CWorld;
    class FCodeWorkspaceTool;
    class FConsoleLogEditorTool;
    class FContentBrowserEditorTool;
    class FGamePreviewTool;
    struct FEditorToolPanel;
}


namespace Lumina
{
    // EDITOR_API: exported so editor plugins can create/toggle tools via CreateTool/ToggleTool.
    class EDITOR_API FEditorUI : public IDevelopmentToolUI, public FEditorToolHost
    {
    public:

        FEditorUI();
        ~FEditorUI() override = default;
        LE_NO_COPYMOVE(FEditorUI);

        // Null when the editor runs without a window.
        static FEditorUI* Get();

        // Begin IEventHandler
        bool OnEvent(FEvent& Event) override;
        //~ End IEventHandler

        // Chords that must work while a game owns the keyboard, so they run before any viewport sees the key.
        bool OnShortcutEvent(FEvent& Event);

        void Initialize(const FUpdateContext& UpdateContext) override;
        void Deinitialize(const FUpdateContext& UpdateContext) override;

        void OnStartFrame(const FUpdateContext& UpdateContext) override;
        void OnMinimizedFrame(const FUpdateContext& UpdateContext) override;
        void OnEndFrame(const FUpdateContext& UpdateContext) override;

        /**
         * Per-frame interval for one tool's preview world: 0 for the tool being worked in, 1/MaxBackgroundFPS
         * for a visible-but-unfocused one. Six open material editors are six full scene renders a frame; five
         * of them are being glanced at, and glancing does not need 165Hz.
         */
        double GetToolWorldUpdateInterval(const CWorld* ToolWorld, bool bFocused) const;

        void PushModal(const FString& Title, ImVec2 Size, TMoveOnlyFunction<bool()> DrawFunction) override;

        void OpenScriptEditor(FStringView ScriptPath) override;
        void OpenScriptInExternalEditor(FStringView ScriptPath, int32 Line) override { CodeEditor.Open(ScriptPath, Line); }

        void OpenAssetEditor(const FGuid& AssetGUID) override;
        void OpenFileEditor(FStringView VirtualPath) override;
        FEditorTool* FindFileEditor(FStringView VirtualPath) const override;

        // The code workspace, opened and recorded in the session when it is not already up.
        FCodeWorkspaceTool* OpenCodeWorkspace();
        void BrowseToAsset(FStringView VirtualPath) override;
        bool BrowseToFolder(FStringView Folder, FStringView Search);
        FAssetDataPtr GetContentBrowserSelectedAsset() const override;

        // The one file selected in the Content Browser, asset or not, for slots that take loose files.
        NODISCARD FFixedString GetContentBrowserSelectedFilePath() const;

        // A tool that lives in the footer bar and docks like the console, which is also how a plugin adds one.
        template<typename T, typename... Args>
        requires std::is_base_of_v<FEditorTool, T> && std::is_constructible_v<T, Args...>
        T* CreateDrawerTool(const char* Icon, const char* Label, ImGuiKeyChord Shortcut, Args&&... args);

        // Focus lands on the next frame, since a caller outside the tool cannot be inside an ImGui frame.
        bool FocusTab(FStringView Name, FString& OutError);

        // Undocks the tab and places it at a screen rect, which outside the main window gives it its own OS window.
        bool FloatTab(FStringView Name, const FVector2& ScreenPosition, const FVector2& Size, FString& OutError);

        // Returns true if a tool of type T is currently alive (not pending destroy).
        template<typename T>
        requires std::is_base_of_v<FEditorTool, T>
        bool IsToolActive() const { return FindTool<T>() != nullptr; }

        // Toggle a singleton-style debug tool, creating it with the given args or scheduling the live one for destruction.
        template<typename T, typename... Args>
        requires std::is_base_of_v<FEditorTool, T> && std::is_constructible_v<T, Args...>
        void ToggleTool(Args&&... args);

        // Every window the Tools and File menus toggle, named by its label after the icon.
        void ForEachToolPanel(TFunctionRef<void(FStringView, bool)> Visit) const;

        // By exact name or a unique part of one, focusing a window that is already open.
        bool OpenToolPanel(FStringView Name, FString& OutError);

        // Closing a window that is not open succeeds and does nothing.
        bool CloseToolPanel(FStringView Name, FString& OutError);

        // Queues an impostor bake for every mesh the open world's forests and painted foliage scatter.
        void BakeFoliageImpostors();
        void BakeSceneImpostors();

        // Saves each package an older engine wrote, since loading migrates it only in memory.
        void ResaveAllAssets();

        // Loads every asset and reports what is wrong with it, including what the project's own validators find.
        void ValidateAllAssets();

        FImpostorBaker& GetImpostorBaker() { return ImpostorBaker; }

        // File > Save All, routed through each open editor tool so type-specific save work still runs.
        void SaveAllDirtyPackages() override;
        void SavePackages(TVector<CPackage*> Packages) override;
        void OpenPropertyMatrix(TVector<FGuid> Assets) override;
        void OpenSettings(CClass* Page, FStringView Search = {}) override;
        bool ConfirmWritable(TVector<FString> VirtualPaths, TMoveOnlyFunction<void()> Then, bool bThenSaves = true) override;
        FDevConsole* GetPlayConsole() override { return &PlayConsole; }
        FUIInspector* GetPageInspector() override;

        // Closes a tool exactly as its tab's X does, so batch and manual closes cannot drift.
        void RequestCloseTool(FEditorTool* Tool) override;

        // Exits a few frames from now past the unsaved-changes prompt and any other modal, so an agent's reply goes out first.
        void QuitWithoutPrompt() { UnsavedChanges.QuitWithoutAsking(); }

        FStandaloneLauncher& GetStandaloneLauncher() { return StandaloneLauncher; }

    private:

        struct FShortcutLayer final : IEventHandler
        {
            FEditorUI* Owner = nullptr;
            bool OnEvent(FEvent& Event) override { return Owner->OnShortcutEvent(Event); }
        };

        // The windows of ImGui's own that the Tools menu can open.
        struct FImGuiWindows
        {
            bool bDemo = false;
            bool bStyleEditor = false;
            bool bPlotDemo = false;
        };

        NODISCARD bool IsToolFocused(const FEditorTool* Tool) const override { return Tool == LastActiveTool; }
        void OnToolDestroyed(FEditorTool* Tool) override;
        void OnAssetDeleted(FStringView AssetPath);
        void OnAssetSaved(CObject* Asset);

        // Registers the built-in asset and file editors with FEditorToolRegistry, which plugins also use.
        static void RegisterBuiltinEditorTools();
        static void RegisterConsoleCommands();
        void RegisterPropertyCustomizations();

        void LoadProject(FStringView ProjectFile);
        void LoadStartupProject();
        void OnProjectLoaded();

        void WarnAboutDebugBuild();
        void HandleConsoleKey();
        void HandleGlobalShortcuts();
        void DrawMainDockspace();
        void DrawImGuiWindows();
        void DrawTools(const FUpdateContext& UpdateContext);
        void DestroyClosedTools(const FUpdateContext& UpdateContext);

        // Slides its drawer open or selects its tab, on the next frame when none is under way.
        void FocusTool(const FEditorTool& Tool);

        // Returns false if the tool wants to close.
        bool SubmitToolMainWindow(FEditorTool& Tool);
        void DrawToolContents(const FUpdateContext& UpdateContext, FEditorTool& Tool);
        void UpdateToolWorld(FEditorTool& Tool, bool bVisible) const;

        void DrawToolPanels(const FUpdateContext& UpdateContext, FEditorTool& Tool, bool bToolFocused);
        static void DrawToolPanel(const FEditorTool& Tool, FEditorTool::FToolWindow& Panel, const FFixedString& WindowName);
        static void DrawToolViewportPanel(const FUpdateContext& UpdateContext, FEditorTool& Tool, const FFixedString& WindowName);
        static void DockNewPanel(const FEditorTool& Tool, const FFixedString& WindowName);

        // Carries the panel layout over to the place the tool's tab was dragged to.
        void MoveToolLayout(FEditorTool& Tool);

        // Builds the tool's default layout when it has none. False while its window is too small or hidden to split sensibly.
        static bool EnsurePanelLayout(FEditorTool& Tool, const ImVec2& DockspaceSize);
        NODISCARD static bool HasPanelLayout(const FEditorTool& Tool);

        // Right-click menu on a tool's dock tab, called between the tool's Begin() and End() where the last item is its tab.
        void DrawToolTabContextMenu(FEditorTool& Tool);

        // What the X of each tab does, asking once about everything unsaved among them.
        void CloseToolTabs(TVector<FEditorTool*> Tools);

        // Multiplayer PIE spawns and destroys the extra-player Game Preview tools (players 2..N).
        void StartGamePreviews();
        void AddGamePreviewPlayer();
        bool StartGamePreviewPlayer(CWorld* Source, int32 PlayerIndex);
        void StopGamePreviews();

        void DrawTitleBarMenu();

        // Everything the title bar menus offer right now, in menu order.
        NODISCARD FEditorCommands GatherCommands();
        void AddFileCommands(FEditorCommands& Commands);
        void AddToolsCommands(FEditorCommands& Commands);

        // Checked while the window is open, and closes it then.
        FEditorCommand& AddPanelCommand(FEditorCommands& Commands, const FEditorToolPanel& Panel);

        // Searches the menus' commands and those of the tool in focus, and runs the one picked.
        void ShowCommandPalette();

        // Confirms opening another world during PIE, taking a GUID since nothing roots the asset across frames.
        void PromptOpenWorldDuringPlay(const FGuid& AssetGUID, const FString& WorldName);

        // Asks to save the shown world's edits before another world replaces it.
        void PromptSaveBeforeOpeningWorld(const FGuid& AssetGUID, const FString& WorldName);

        // Swaps the world editor to the world on the next frame, since tearing tools down inside the modal that asked frees live windows.
        void OpenWorldDeferred(const FGuid& AssetGUID);

        FEditorModalManager                 ModalManager;
        FToolWindowRequests                 Windows;
        FFooterDrawers                      Drawers{ Windows };
        FEditorSessionTabs                  SessionTabs{ *this };
        FProjectDialogs                     ProjectDialogs;
        FUnsavedChanges                     UnsavedChanges{ *this, ModalManager };
        FExternalCodeEditor                 CodeEditor;
        FImpostorBaker                      ImpostorBaker;
        FStandaloneLauncher                 StandaloneLauncher;

        ImGuiX::FApplicationTitleBar        TitleBar;
        FTitleBarStats                      TitleStats;
        TOptional<ImTextureRef>             LuminaIcon;
        ImGuiWindowClass                    EditorWindowClass;
        ImGuiID                             MainDockspaceID = 0;
        FImGuiWindows                       ImGuiWindows;
        bool                                bWarnedAboutDebugBuild = false;

        FShortcutLayer                      ShortcutLayer;
        FDevConsole                         PlayConsole;
        // ImGui spends an Escape on a popup or drag-and-drop in NewFrame without locking it, so this frame locks it on ImGui's behalf.
        bool                                bImGuiTakesNextEscape = false;

        FContentBrowserEditorTool*          ContentBrowser = nullptr;
        FConsoleLogEditorTool*              ConsoleLogTool = nullptr;
        TVector<FGamePreviewTool*>          GamePreviews;
        THashMap<FString, FEditorTool*>     ActiveFileTools;
        FEditorTool*                        LastActiveTool = nullptr;
        // The last focused tool that has a world, which keeps full rate while a worldless tool such as the Profiler has focus.
        FEditorTool*                        LastActiveWorldTool = nullptr;

        FDelegateHandle                     AssetDeletedHandle;
        FDelegateHandle                     AssetSavedHandle;
        // Lives here rather than in the material editor because a material with a closed editor still renders stale.
        FDelegateHandle                     AssetDataChangedHandle;
    };

    template <typename T, typename ... Args>
    requires std::is_base_of_v<FEditorTool, T> && std::is_constructible_v<T, Args...>
    T* FEditorUI::CreateDrawerTool(const char* Icon, const char* Label, ImGuiKeyChord Shortcut, Args&&... args)
    {
        T* Tool = CreateTool<T>(std::forward<Args>(args)...);
        Drawers.Add(Tool, Icon, Label, Shortcut);
        return Tool;
    }

    template <typename T, typename... Args>
    requires std::is_base_of_v<FEditorTool, T> && std::is_constructible_v<T, Args...>
    void FEditorUI::ToggleTool(Args&&... args)
    {
        if (FEditorTool* Existing = FindToolByTypeID(T::s_toolTypeID))
        {
            ToolsPendingDestroy.Enqueue(Existing);
            return;
        }
        CreateTool<T>(std::forward<Args>(args)...);
    }
}
