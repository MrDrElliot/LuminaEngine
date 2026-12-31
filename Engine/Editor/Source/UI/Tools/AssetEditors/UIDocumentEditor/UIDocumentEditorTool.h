#pragma once

#include <string>
#include "RmlBindingAnalysis.h"
#include "RmlEditing.h"
#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/InstancedStruct.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Threading/Atomic.h"
#include "Platform/Filesystem/DirectoryWatcher.h"
#include "Renderer/RHITexture.h"
#include "Tools/UI/DevUI/UIInspector.h"
#include "UI/Core/UIStyleSheet.h"
#include "UI/UIDesignModel.h"
#include "UI/CodeEditor/CodeEditor.h"
#include "UI/CodeEditor/Languages/RmlLanguage.h"
#include "UI/Tools/AssetEditors/AssetEditorTool.h"

namespace Lumina
{
    class FUIStructModel;
    class FUIPreview;

    // Edits raw .rml and .rcss text rather than a package, so documents can include each other without a binary layer.
    class FUIDocumentEditorTool : public FAssetEditorTool
    {
    public:

        LUMINA_EDITOR_TOOL(FUIDocumentEditorTool)

        FUIDocumentEditorTool(IEditorToolContext* Context, FStringView VirtualPath);

        void OnInitialize() override;
        void OnDeinitialize(const FUpdateContext& UpdateContext) override;
        void Update(const FUpdateContext& UpdateContext) override;
        void OnSave() override;
        void OnScriptsReloaded(const Scripting::FScriptReload& Reload) override;
        void DrawHelpMenu() override;
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;
        bool IsSingleWindowTool() const override { return false; }
        void JumpToLine(int32 Line) override;
        const char* GetTitlebarIcon() const override { return LE_ICON_FILE_CODE; }
        bool IsUnsavedDocument() override { return bBufferDirty; }
        bool HasUnsavedFileChanges() override { return bBufferDirty; }

        // The text is bulk data, so a whole snapshot per edit would cost more than the undo is worth.
        bool WantsAutomaticAssetUndo() override { return false; }
        FCodeEditor* GetEditedText() override { return &CodeEditor; }

    private:

        enum class EBgMode : uint8 { Checker, Solid, Transparent };

        // An element, by where it was written, since the elements themselves are made again with every change.
        struct FPlace
        {
            FName Path;
            int32 From = -1;
            // Which of the elements written there it is, when a loop repeats them.
            int32 Repeat = 0;
        };

        // Made once nothing looks at the preview any more, since that is loaded again for it.
        struct FNextChange
        {
            RmlEditing::FChange Change;
            // Where the element to choose afterwards starts.
            size_t              ChosenAfter = 0;
        };

        struct FUnwrittenEdit
        {
            size_t           Tag = 0;
            FUIInspectorEdit Edit;
        };

        void LoadFromDisk();
        void WriteBufferToDisk();

        // A deliberate action passes bAlwaysReport, so acting on the file always answers; the debounced auto reload does not.
        void ReloadDocument(bool bAlwaysReport = false);
        void ReportReload(bool bLoaded) const;
        void NoteProblem(FUIDiagnostic Problem);
        // Pages next to a sheet that link it, which show it better than a sample can.
        void FindPagesUsingSheet();

        // Width and Height are the visible canvas in screen pixels, and the texture is padded up from them.
        void EnsurePreviewTarget(uint32 Width, uint32 Height);
        void TearDownPreview();
        void StartWatching();

        // Takes the persisted CUIDocumentEditorSettings, at construction and whenever they are saved.
        void PullSettings();

        void DrawPreviewToolbar();
        void DrawPreviewViewPopup();
        void DrawPreviewCanvas();
        void DrawEditorToolbar();
        void DrawEditorStatusBar();
        void DrawSnippetsPopup();
        void DrawFormatPopup();
        void DrawHelpPopup();
        void DrawGotoLinePopup();
        void DrawProblemsPanel();
        void HandleEditorShortcuts();
        void InsertSnippet(const char* Snippet);

        // The code and the preview each follow what is chosen in the other.
        void FollowSelection();
        void RestoreSelection(const std::string& TextBefore);
        void Choose(const FPlace& Place);
        // Changes from the details panel wait here until the field they were typed in is done.
        void WriteEdits();
        void ApplyChange(const RmlEditing::FChange& Change);
        void DrawElementMenu(const FUIElement& Element);
        void ShowInCode(const FUIElement& Element);
        // Whether the preview shows the text as it is now, so that places in one are places in the other.
        bool IsInSync() const { return CodeEditor.GetVersion() == ShownVersion; }
        // A page this file is not, when a sheet is shown on one.
        FStringView GetShownPath() const { return ShownPage.IsEmpty() ? VirtualPath.View() : ShownPage.View(); }

        // Rebuilds the preview's stand-in data models from the C# types the document names, before it reloads.
        void RefreshDesignModels(const std::string& Body);

        // Unbinds and drops the preview's class instances, which the page would keep reading.
        void ReleaseDesignStructs();

        void MarkProblems();
        void ConfigureAutoComplete();
        void GatherBindingCompletions(const FCodeCompletionRequest& Request, TVector<FCodeCompletionItem>& Out);
        void DrawDataPanel();
        void DrawModelSection(int32 ModelIndex);
        // Switches on whatever a condition waits for and names every empty text.
        void FillInDesignValues();
        void LoadDesignValues();
        void SaveDesignValues();
        void PollDesignActivity();

        FString                             VirtualPath;
        FString                             ParentDir;
        bool                                bIsStylesheet = false;

        FRmlLanguage                        Language;
        FCodeEditor                         CodeEditor;

        // Matches disk and the last preview reload.
        std::string                         LastSyncedText;
        bool                                bBufferDirty = false;
        bool                                bDiskChangedWhileDirty = false;
        bool                                bAutoReload = true;
        int32                               GotoLineBuffer = 1;
        bool                                bRequestOpenGoto = false;

        FDirectoryWatcher                   FileWatcher;
        TAtomic<bool>                       bExternalChangePending{false};
        // Another page in the folder, which this one may take its frame from.
        TAtomic<bool>                       bNeighborChanged{false};
        FDelegateHandle                     FileRenamedHandle;
        FDelegateHandle                     SettingsSavedHandle;
        FDelegateHandle                     ScriptsWillReloadHandle;
        bool                                bScriptsReloaded = false;

        FUIInspector                        Inspector;
        // Clicks on the preview choose elements instead of pressing them.
        bool                                bSelecting = true;
        FPlace                              Chosen;
        uint64                              SeenElement = 0;
        FCodePosition                       SeenCaret;
        uint64                              ShownVersion = 0;
        // What the preview was last given, which every place on it counts from.
        std::string                         ShownText;
        TVector<FUnwrittenEdit>             UnwrittenEdits;
        TOptional<FNextChange>              NextChange;
        TVector<FUIDiagnostic>              Problems;

        // For a sheet, the page it is shown on, or nothing for a sample of common elements.
        FString                             ShownPage;
        TVector<FString>                    PagesUsingSheet;

        RmlBinding::FDocumentBindings       Bindings;
        TVector<FUIDesignModel>             DesignModels;
        TVector<bool>                       DesignDescribed;

        // Per design model, a component of its type and the model showing it, both empty when inferred.
        TVector<FInstancedStruct>           DesignStructs;
        TVector<TSharedPtr<FUIStructModel>> DesignStructModels;
        TVector<FUIModelInfo>               AvailableModels;

        // Values typed into the Data panel, keyed "Model.Member", which the project keeps for the next time.
        THashMap<FString, FString>          DesignOverrides;
        THashMap<FString, int32>            DesignRowCounts;
        bool                                bDesignReloadPending = false;
        bool                                bDesignValuesUnsaved = false;
        char                                DesignFilter[64] = {};

        // Commands the preview fired, newest last, since an editor preview has no script to run them.
        TVector<FString>                    FiredCommands;

        TUniquePtr<FUIPreview>              PagePreview;
        RHI::FManagedTexture                PreviewTarget;

        // The visible canvas in screen pixels, one page pixel to one screen pixel, so text is as sharp as it can be.
        uint32                              PreviewWidth = 0;
        uint32                              PreviewHeight = 0;

        // Padded up to a block so a resize or zoom drag reuses one allocation; only the visible corner is sampled.
        uint32                              PreviewRTWidth = 0;
        uint32                              PreviewRTHeight = 0;

        // The user's canvas resolution, decoupled from the pane, where 0 by 0 fits the pane.
        uint32                              CanvasWidth = 0;
        uint32                              CanvasHeight = 0;
        int32                               ResolutionPreset = 0;

        // Tracks the engine's dp convention, canvas height over 1080, so dp-authored UI previews at its in-game size.
        bool                                bAutoDpi = true;
        float                               PreviewDpiScale = 1.5f;
        float                               ViewZoom = 1.0f;
        ImVec2                              ViewPan{0.0f, 0.0f};
        bool                                bPreviewHovered = false;

        EBgMode                             BgMode = EBgMode::Checker;
        ImVec4                              BgColor{0.10f, 0.10f, 0.12f, 1.0f};
        bool                                bShowGrid = false;
        float                               GridSize = 32.0f;
        ImVec4                              GridColor{1.0f, 1.0f, 1.0f, 0.10f};
        bool                                bShowSafeZones = false;
        float                               SafeZoneAction = 0.95f;
        float                               SafeZoneTitle = 0.90f;
        ImVec4                              SafeZoneColor{1.0f, 0.85f, 0.30f, 0.65f};
        bool                                bShowRulers = false;
    };
}
