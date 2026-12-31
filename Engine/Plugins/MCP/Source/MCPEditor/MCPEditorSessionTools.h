#pragma once

#include "Agent/AgentToolset.h"
#include "Agent/AgentTool.h"
#include "Containers/ConcurrentQueue.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Delegates/Delegate.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Windows/WindowInput.h"
#include "Events/KeyCodes.h"
#include "Input/Gamepad.h"

#include "MCPEditorSessionTools.generated.h"

namespace Lumina
{
    REFLECT()
    enum class EEditorHistoryAction : uint8
    {
        Undo,
        Redo,
    };

    REFLECT()
    struct MCPEDITOR_API SEditorHistoryParams
    {
        GENERATED_BODY()

        PROPERTY()
        EEditorHistoryAction Action = EEditorHistoryAction::Undo;

        // How many steps to take. Stops early when the stack runs out.
        PROPERTY()
        int32 Steps = 1;

        // Any open tab, such as a material or animation graph editor. Empty uses the scene target.
        PROPERTY()
        FString Tab;
    };

    REFLECT()
    struct MCPEDITOR_API SEditorHistoryResult
    {
        GENERATED_BODY()

        PROPERTY()
        int32 Applied = 0;

        // Label of the step Undo would take next, or empty.
        PROPERTY()
        FString NextUndo;

        // Label of the step Redo would take next, or empty.
        PROPERTY()
        FString NextRedo;
    };

    REFLECT()
    enum class EEditorPlayAction : uint8
    {
        Start,
        Stop,
        Pause,
        Resume,
        State,
        // Joins one more client to a running listen-server or client session, in its own window.
        AddPlayer,
        // Runs a paused game for one frame, or pauses a running one.
        Step,
    };

    REFLECT()
    struct MCPEDITOR_API SEditorPlayParams
    {
        GENERATED_BODY()

        PROPERTY()
        EEditorPlayAction Action = EEditorPlayAction::Start;

        // Start only. 0 keeps the current setting. Players past the first join player one as clients.
        PROPERTY()
        int32 Players = 0;

        // Start only. standalone, listen, or client behind a hidden dedicated server. Empty with Players set is listen, or standalone in a project with no networking.
        PROPERTY()
        FString NetMode;
    };

    REFLECT()
    struct MCPEDITOR_API SPlayState
    {
        GENERATED_BODY()

        // True while a play or simulate session runs.
        PROPERTY()
        bool bPlaying = false;

        PROPERTY()
        bool bPaused = false;

        // Path of the world the editor has open.
        PROPERTY()
        FString World;

        // Detached to the editor's free camera with F8 while the game keeps running.
        PROPERTY()
        bool bEjected = false;

        // False after Shift+F1 hands input back to the editor.
        PROPERTY()
        bool bGameInputFocused = false;

        // Normal, Hidden or Captured.
        PROPERTY()
        FString MouseMode;

        // The active viewport's input mode: Game, UI or GameAndUI.
        PROPERTY()
        FString InputMode;
    };

    REFLECT()
    struct MCPEDITOR_API SSaveAllParams
    {
        GENERATED_BODY()
    };

    REFLECT()
    struct MCPEDITOR_API SSaveAllResult
    {
        GENERATED_BODY()

        PROPERTY()
        int32 Saved = 0;

        // Package paths that refused to save and are still dirty.
        PROPERTY()
        TVector<FString> Failed;

        // True when the open level is a transient world with no package, which no save reaches.
        PROPERTY()
        bool bWorldUnsaved = false;
    };

    REFLECT()
    struct MCPEDITOR_API SQuitParams
    {
        GENERATED_BODY()

        // Save every dirty package first, and stay open if any of them fails.
        PROPERTY()
        bool bSaveFirst = false;

        // Quit even with unsaved changes, which are then lost.
        PROPERTY()
        bool bDiscardUnsaved = false;
    };

    REFLECT()
    struct MCPEDITOR_API SQuitResult
    {
        GENERATED_BODY()

        PROPERTY()
        bool bQuitting = false;

        // What kept the editor open, when it refused.
        PROPERTY()
        TVector<FString> Unsaved;
    };

    REFLECT()
    enum class EEditorTabsAction : uint8
    {
        List,
        Focus,
        Close,
        Float,
        Target,
    };

    REFLECT()
    struct MCPEDITOR_API SEditorTabsParams
    {
        GENERATED_BODY()

        PROPERTY()
        EEditorTabsAction Action = EEditorTabsAction::List;

        // Tab id from List, or a unique part of its name. Target with an empty Tab restores the world editor.
        PROPERTY()
        FString Tab;

        // Close only. Close even with unsaved changes, which are then lost.
        PROPERTY()
        bool bDiscardUnsaved = false;

        // Float only. Screen position of the floating window's top-left corner.
        PROPERTY()
        int32 X = 100;

        PROPERTY()
        int32 Y = 100;

        // Float only.
        PROPERTY()
        int32 Width = 800;

        PROPERTY()
        int32 Height = 600;
    };

    REFLECT()
    struct MCPEDITOR_API STabInfo
    {
        GENERATED_BODY()

        // Full window name, icon glyph included.
        PROPERTY()
        FString Name;

        // Short id to pass as Tab.
        PROPERTY()
        FString Id;

        // GUID of the asset the tab edits, or empty for a panel such as the content browser.
        PROPERTY()
        FString AssetGuid;

        PROPERTY()
        bool bUnsaved = false;

        PROPERTY()
        bool bFocused = false;

        // False for the world editor, which never closes.
        PROPERTY()
        bool bClosable = false;
    };

    REFLECT()
    struct MCPEDITOR_API SEditorTabsResult
    {
        GENERATED_BODY()

        // List only.
        PROPERTY()
        TVector<STabInfo> Tabs;

        // True once Focus, Close, Float or Target was applied or queued.
        PROPERTY()
        bool bDone = false;
    };

    REFLECT()
    enum class EEditorToolsAction : uint8
    {
        List,
        Open,
        Close,
    };

    REFLECT()
    struct MCPEDITOR_API SEditorToolsParams
    {
        GENERATED_BODY()

        PROPERTY()
        EEditorToolsAction Action = EEditorToolsAction::List;

        // Open and Close only. A tool name from List, such as Profiler, or a unique part of one.
        PROPERTY()
        FString Name;
    };

    REFLECT()
    struct MCPEDITOR_API SEditorToolInfo
    {
        GENERATED_BODY()

        // The menu label after its icon.
        PROPERTY()
        FString Name;

        PROPERTY()
        bool bOpen = false;
    };

    REFLECT()
    struct MCPEDITOR_API SEditorToolsResult
    {
        GENERATED_BODY()

        // Every tool window, with whether it is open now.
        PROPERTY()
        TVector<SEditorToolInfo> Tools;

        // True once Open or Close was applied or queued.
        PROPERTY()
        bool bDone = false;
    };

    REFLECT()
    struct MCPEDITOR_API SEditorModeParams
    {
        GENERATED_BODY()

        // Display name of the viewport mode to switch to, such as Terrain, and empty only lists them.
        PROPERTY()
        FString Mode;
    };

    REFLECT()
    struct MCPEDITOR_API SEditorModeResult
    {
        GENERATED_BODY()

        // Every viewport mode in the order the mode picker lists them.
        PROPERTY()
        TVector<FString> Modes;

        PROPERTY()
        FString Active;
    };

    REFLECT()
    struct MCPEDITOR_API SEditorOpenParams
    {
        GENERATED_BODY()

        // Asset GUID or path to open in its editor tab. A world replaces what the world editor shows.
        PROPERTY()
        FString Asset;

        // Virtual path of a text file with an editor of its own, such as an .rml or .rcss.
        PROPERTY()
        FString File;

        // World path to travel the running game to, such as /Game/Content/Maps/Venezuela, with ?listen or ?port=N. With nothing playing it opens for editing.
        PROPERTY()
        FString Level;

        // Drop the shown world's unsaved edits when another world replaces it, which is otherwise refused. Opening the shown world again reloads it from its file.
        PROPERTY()
        bool bDiscardUnsaved = false;
    };

    REFLECT()
    struct MCPEDITOR_API SEditorOpenResult
    {
        GENERATED_BODY()

        // Id of the tab now showing Asset, File, or a Level opened for editing.
        PROPERTY()
        FString Tab;

        // The map Level is traveling to or was opened for editing.
        PROPERTY()
        FString Map;
    };

    REFLECT()
    enum class EEditorInputKind : uint8
    {
        Text,
        Mouse,
        Key,
        Gamepad,
    };

    REFLECT()
    struct MCPEDITOR_API SEditorInputParams
    {
        GENERATED_BODY()

        PROPERTY()
        EEditorInputKind Kind = EEditorInputKind::Text;

        // Text only. Sent as character input, the way a keyboard layout delivers typed text to a focused field.
        PROPERTY()
        FString Text;

        // Key only. EKey name such as I, Escape, F1 or Space.
        PROPERTY()
        EKey Key = EKey::Space;

        // Tap presses and releases across two frames. Press or Release sends one half. Move is Mouse only, and Axis and Unplug are Gamepad only.
        PROPERTY()
        FString Action = "Tap";

        // Mouse only. A pixel of the game view as editor.screenshot saves it, wherever the viewport is docked.
        PROPERTY()
        float X = 0.0f;

        PROPERTY()
        float Y = 0.0f;

        // Mouse only. 0 is left, 1 is right, 2 is middle.
        PROPERTY()
        int32 Button = 0;

        // Key only.
        PROPERTY()
        bool bCtrl = false;

        PROPERTY()
        bool bShift = false;

        PROPERTY()
        bool bAlt = false;

        // How long a Tap stays down so a polling game sees it. Zero uses 40 for Mouse and 100 for Key and Gamepad. Rejected above 5000.
        PROPERTY()
        int32 HoldMilliseconds = 0;

        // Gamepad only. The pad is a pretend one that stays plugged in until Unplug.
        PROPERTY()
        EGamepadButton PadButton = EGamepadButton::FaceBottom;

        // Gamepad with Action Axis only, which leaves PadAxis at Value from -1 to 1 until it is set again.
        PROPERTY()
        EGamepadAxis PadAxis = EGamepadAxis::LeftX;

        PROPERTY()
        float Value = 0.0f;
    };

    REFLECT()
    struct MCPEDITOR_API SEditorInputResult
    {
        GENERATED_BODY()

        // Whether the game viewport had input focus once the input went in.
        PROPERTY()
        bool bGameInputFocused = false;

        // Mouse only. Where the cursor was left, in viewport pixels.
        PROPERTY()
        float X = 0.0f;

        PROPERTY()
        float Y = 0.0f;
    };

    REFLECT()
    enum class EEditorGraphAction : uint8
    {
        View,
        Frame,
        Arrange,
        Copy,
        Paste,
    };

    REFLECT()
    struct MCPEDITOR_API SEditorGraphParams
    {
        GENERATED_BODY()

        PROPERTY()
        EEditorGraphAction Action = EEditorGraphAction::View;

        // Graph editor tab id from editor.tabs, or a unique part of its name.
        PROPERTY()
        FString Tab;

        // Frame selects and frames these, Copy copies them, and empty means every node for Frame and the selection for Copy.
        PROPERTY()
        TVector<int64> Nodes;

        // Copy and Paste only. Node ids leading into a nested canvas, as the animgraph tools take them. Empty is the canvas the tab shows.
        PROPERTY()
        TVector<int64> GraphPath;

        // Paste only. Text a Copy returned, or empty for whatever the system clipboard holds.
        PROPERTY()
        FString Text;

        // Paste only. The canvas point the copied set centers on.
        PROPERTY()
        float X = 0.0f;

        PROPERTY()
        float Y = 0.0f;
    };

    REFLECT()
    struct MCPEDITOR_API SEditorGraphResult
    {
        GENERATED_BODY()

        // Frame and Arrange: queued for the tab's next frame.
        PROPERTY()
        bool bDone = false;

        // View only, as are the fields below. False until the canvas has been drawn once.
        PROPERTY()
        bool bDrawn = false;

        PROPERTY()
        float MinX = 0.0f;

        PROPERTY()
        float MinY = 0.0f;

        PROPERTY()
        float MaxX = 0.0f;

        PROPERTY()
        float MaxY = 0.0f;

        PROPERTY()
        float Zoom = 1.0f;

        PROPERTY()
        int32 NodeCount = 0;

        PROPERTY()
        TVector<int64> Offscreen;

        // Copy only. The text it put on the system clipboard, which Paste or Ctrl+V in any graph tab accepts.
        PROPERTY()
        FString Text;

        // Paste only. The new nodes' ids.
        PROPERTY()
        TVector<int64> Pasted;
    };

    REFLECT()
    struct MCPEDITOR_API SBrowseFolderParams
    {
        GENERATED_BODY()

        // Content folder to show, such as /Game/Content/Items.
        PROPERTY()
        FString Folder;

        // Typed into the search box. Empty clears it.
        PROPERTY()
        FString Search;
    };

    REFLECT()
    struct MCPEDITOR_API SBrowseFolderResult
    {
        GENERATED_BODY()

        PROPERTY()
        bool bDone = false;
    };

    REFLECT()
    struct MCPEDITOR_API SScriptReloadParams
    {
        GENERATED_BODY()

        // Seconds to wait for the reload to land. Zero queues it and returns. Rejected above 300 or non-finite.
        PROPERTY()
        float TimeoutSeconds = 30.0f;
    };

    REFLECT()
    struct MCPEDITOR_API SScriptReloadResult
    {
        GENERATED_BODY()

        // False when the wait ran out with the reload still queued.
        PROPERTY()
        bool bReloaded = false;

        PROPERTY()
        int32 PreviousGeneration = 0;

        // Advances once per completed reload.
        PROPERTY()
        int32 Generation = 0;

        // Collectible script contexts still loaded. More than one means an old one has not unloaded.
        PROPERTY()
        int32 AliveContexts = 0;

        // Entity script types the new generation registered, zero when compilation failed.
        PROPERTY()
        int32 LoadedTypes = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SScreenshotParams
    {
        GENERATED_BODY()

        // FinalLDR (tonemapped PNG), SceneHDR (Radiance .hdr) or EditorUI (PNG of the whole editor window).
        PROPERTY()
        FString Source = "FinalLDR";

        // Empty picks a timestamped name under Saved/Screenshots.
        PROPERTY()
        FString OutputPath;

        // Capture this tab's own world, such as an asset editor's preview, instead of the active one.
        PROPERTY()
        FString Tab;

        // Render at exactly this size, such as 3840 by 2160, instead of the viewport's; 0 keeps the viewport's. A Tab named with it has to be in front.
        PROPERTY()
        int32 Width = 0;

        PROPERTY()
        int32 Height = 0;

        // Frames rendered at the new size before the one kept, so temporal passes and exposure settle.
        PROPERTY()
        int32 WarmupFrames = 30;
    };

    REFLECT()
    struct MCPEDITOR_API SScreenshotResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Path;

        PROPERTY()
        int32 Width = 0;

        PROPERTY()
        int32 Height = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SLogTailParams
    {
        GENERATED_BODY()

        // How many of the newest lines to return.
        PROPERTY()
        int32 Count = 50;

        // Only lines containing this, case-insensitive.
        PROPERTY()
        FString Contains;

        // Trace, Debug, Info, Warn, Error or Critical.
        PROPERTY()
        FString MinLevel = "Info";
    };

    REFLECT()
    struct MCPEDITOR_API SLogLine
    {
        GENERATED_BODY()

        PROPERTY()
        FString Time;

        PROPERTY()
        FString Logger;

        PROPERTY()
        FString Level;

        PROPERTY()
        FString Message;
    };

    REFLECT()
    struct MCPEDITOR_API SLogTailResult
    {
        GENERATED_BODY()

        // Oldest first.
        PROPERTY()
        TVector<SLogLine> Lines;

        // How many buffered lines the filter and Count left out.
        PROPERTY()
        int32 Dropped = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SConsoleExecParams
    {
        GENERATED_BODY()

        // A command name, a variable name to read it, or "name value" to set it.
        PROPERTY()
        FString Line;
    };

    REFLECT()
    struct MCPEDITOR_API SConsoleExecResult
    {
        GENERATED_BODY()

        // The variable's value after the call, or "executed" for a command.
        PROPERTY()
        FString Output;
    };

    REFLECT()
    struct MCPEDITOR_API SWindowParams
    {
        GENERATED_BODY()

        // Query, Resize, Move, Minimize, Restore or Maximize.
        PROPERTY()
        FString Action = "Query";

        // Client size in pixels, for Resize.
        PROPERTY()
        int32 Width = 0;

        PROPERTY()
        int32 Height = 0;

        // Screen position of the top-left corner, for Move.
        PROPERTY()
        int32 X = 0;

        PROPERTY()
        int32 Y = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SWindowState
    {
        GENERATED_BODY()

        PROPERTY()
        int32 Width = 0;

        PROPERTY()
        int32 Height = 0;

        PROPERTY()
        int32 X = 0;

        PROPERTY()
        int32 Y = 0;

        PROPERTY()
        bool bMinimized = false;

        PROPERTY()
        bool bMaximized = false;
    };

    namespace MCP
    {
        // Drained at the event pump so a key takes a real key's path and frame; anything later is already Held.
        struct FEditorInputState
        {
            TConcurrentQueue<FKeyInput> Keys;
            TConcurrentQueue<uint32> Characters;
            TConcurrentQueue<FMouseButtonInput> Buttons;
            TConcurrentQueue<FMouseMoveInput> Moves;
            FDelegateHandle PumpedHandle;
            float LastMoveX = 0.0f;
            float LastMoveY = 0.0f;
            bool bHasLastMove = false;

            void Forward();
        };

        // editor.input forwards through the input pump, whose delegate outlives this DLL, so the server binds and unbinds it.
        MCPEDITOR_API void BindEditorInputPump();
        MCPEDITOR_API void UnbindEditorInputPump();

        // editor.screenshot's viewport capture; call on the game thread.
        FString CaptureEditorScene(const SScreenshotParams& In, SScreenshotResult& Out);
    }

    // Editor control, from tabs, modes, play sessions and input to screenshots, the log and the console.
    REFLECT(NoCSharp)
    class MCPEDITOR_API CEditorToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // Undo or Redo steps in the scene target, or in Tab when given, which is any open tab such as a material or animation graph editor.
        FUNCTION()
        static FString History(const SEditorHistoryParams& Params, SEditorHistoryResult& Result);

        // Start, Stop, Pause, Resume or Step (one frame) play-in-editor on the open world, or report its State. Start can run a networked session with several players, and AddPlayer joins one more mid-session.
        FUNCTION()
        static FString Play(const SEditorPlayParams& Params, SPlayState& Result);

        // List open editor tabs, Focus or Close one, Float it to a screen rect, or Target it so the scene, entity and undo tools act on it, such as a prefab editor. Targeting a player's window while playing sends reads, input and console lines to that player. Changes land on the next frames. editor.tools opens tool windows.
        FUNCTION()
        static FString Tabs(const SEditorTabsParams& Params, SEditorTabsResult& Result);

        // List the editor's tool windows from the Tools and File menus, such as Profiler, Memory, Settings, Terminal, Code and plugin tools, with which are open. Open shows one by Name, focusing it if open; Close hides it.
        FUNCTION()
        static FString Tools(const SEditorToolsParams& Params, SEditorToolsResult& Result);

        // List the world editor's viewport modes, such as Select, Terrain and Foliage, or switch to one by its Mode name.
        FUNCTION()
        static FString Mode(const SEditorModeParams& Params, SEditorModeResult& Result);

        // Open an Asset in its editor tab, a text File in its own editor, or travel the running game to a Level at the start of the next frame. With no game running, a Level opens in the world editor instead. Set exactly one.
        FUNCTION()
        static FString Open(const SEditorOpenParams& Params, SEditorOpenResult& Result);

        // Send Text, Mouse or Key input to the game viewport as a real device would, giving it input focus first. Mouse moves to a viewport pixel and optionally clicks.
        FUNCTION(AnyThread)
        static FString Input(const SEditorInputParams& Params, SEditorInputResult& Result);

        // For any node graph tab. View reports the visible canvas rect and offscreen nodes, Frame pans to Nodes, Arrange lays the canvas out by its links as one undo step. Copy puts Nodes (or the selection) on the clipboard as JSON text and returns it, and Paste builds Text (or the clipboard) at X, Y as Ctrl+V does.
        FUNCTION()
        static FString Graph(const SEditorGraphParams& Params, SEditorGraphResult& Result);

        // Show a folder in the content browser, optionally with text in its search box. The tiles build on the next frame.
        FUNCTION(ReadOnly)
        static FString ContentBrowser(const SBrowseFolderParams& Params, SBrowseFolderResult& Result);

        // Recompile and reload the project's C# scripts and wait for the new generation. LoadedTypes of zero means compilation failed; editor.log_tail has the errors.
        FUNCTION(AnyThread)
        static FString ReloadScripts(const SScriptReloadParams& Params, SScriptReloadResult& Result);

        // Save every package with unsaved changes, as File > Save All does. Open asset editors do their own save work.
        FUNCTION()
        static FString SaveAll(const SSaveAllParams& Params, SSaveAllResult& Result);

        // Close the editor without any prompt. Refuses while packages are unsaved unless bSaveFirst or bDiscardUnsaved. Play is stopped first and the exit lands a few frames later.
        FUNCTION()
        static FString Quit(const SQuitParams& Params, SQuitResult& Result);

        // Query, Resize, Move, Minimize, Restore or Maximize the editor's main window. The OS window changes at once; the swapchain and viewports follow on the next frames.
        FUNCTION()
        static FString Window(const SWindowParams& Params, SWindowState& Result);

        // Capture the active viewport, at its own size or at Width by Height, or with Source EditorUI the whole editor window, to an image file and report where it landed.
        FUNCTION(ReadOnly, AnyThread)
        static FString Screenshot(const SScreenshotParams& Params, SScreenshotResult& Result);

        // Return the newest lines from the editor log, filtered by level and text.
        FUNCTION(ReadOnly)
        static FString LogTail(const SLogTailParams& Params, SLogTailResult& Result);

        // Run a console command, or read or set a console variable, as the console panel would.
        FUNCTION()
        static FString ConsoleExec(const SConsoleExecParams& Params, SConsoleExecResult& Result);
    };
}
