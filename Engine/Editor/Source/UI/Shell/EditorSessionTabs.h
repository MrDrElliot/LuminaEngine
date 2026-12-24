#pragma once

#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Core/Delegates/Delegate.h"
#include "GUID/GUID.h"

namespace Lumina
{
    class FEditorTool;
    class FEditorUI;
}

namespace Lumina
{
    // Remembers which tabs were open in the project's own settings, and opens them again with it.
    class FEditorSessionTabs
    {
    public:

        explicit FEditorSessionTabs(FEditorUI& InEditorUI) : EditorUI(InEditorUI) {}
        LE_NO_COPYMOVE(FEditorSessionTabs);

        void RecordAsset(FEditorTool* Tool, const FGuid& AssetGUID);
        void RecordFile(FEditorTool* Tool, FStringView VirtualPath);
        void RecordCodeWorkspace(FEditorTool* Tool);

        // Does nothing for a tool that was never recorded.
        void Forget(FEditorTool* Tool);

        // Waits for the next Tick, since the list is unreadable until the project mounts and focus wants a live frame.
        void RequestRestore();
        void Tick();

        // From here on closing a tool is the editor going away, so the list keeps every tab.
        void StopTracking();

    private:

        enum class ERestoreResult : uint8 { Opened, NotScannedYet, Gone };

        void Record(FEditorTool* Tool, FString Key);
        void Restore();
        ERestoreResult RestoreTab(const FString& Key);
        void SetRetryOnScan(bool bRetry);

        FEditorUI&                      EditorUI;
        THashMap<FEditorTool*, FString> ToolKeys;

        // Already opened by an earlier pass, since opening an open tab again takes the focus.
        THashSet<FString>               RestoredKeys;
        FDelegateHandle                 ScanHandle;
        bool                            bRestoreRequested = false;
        bool                            bTracking = true;
    };
}
