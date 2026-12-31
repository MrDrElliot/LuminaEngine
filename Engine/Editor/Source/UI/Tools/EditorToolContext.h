#pragma once

#include "Assets/AssetRegistry/AssetData.h"
#include "imgui.h"
#include "Containers/Function.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "GUID/GUID.h"

namespace Lumina
{
    class FDevConsole;
    class FEditorTool;
    class FUIInspector;
    class CObject;
    class CClass;
    class CPackage;
    class CStruct;
    class FAssetRegistry;
}

namespace Lumina
{
    // Whole-component values, copied in one tool's details panel and pasted in any other's.
    struct FComponentClipboard
    {
        CStruct*       Type = nullptr;
        TVector<uint8> Bytes;
    };

    class IEditorToolContext
    {
    public:

        IEditorToolContext() = default;
        virtual ~IEditorToolContext() = default;
        
        virtual void PushModal(const FString& Title, ImVec2 Size, TMoveOnlyFunction<bool()> DrawFunction) = 0;

        virtual void OpenAssetEditor(const FGuid& AssetGUID) = 0;

        // Opens a non-CObject file by extension, falling back to the platform launcher.
        virtual void OpenFileEditor(FStringView VirtualPath) = 0;

        virtual void OpenScriptEditor(FStringView ScriptPath) = 0;

        // Opens the file in the script editor chosen in the editor settings, at Line when it is above zero.
        virtual void OpenScriptInExternalEditor(FStringView ScriptPath, int32 Line) = 0;
        // The open file editor for VirtualPath, or null.
        virtual FEditorTool* FindFileEditor(FStringView VirtualPath) const = 0;

        /** Reveals a VFS path in the Content Browser: shows the panel, navigates to the containing
         *  folder, then selects and scrolls to the item. */
        virtual void BrowseToAsset(FStringView VirtualPath) = 0;

        /** The asset highlighted in the Content Browser right now, or null when nothing (or something
         *  that isn't an asset) is selected. Backs the "use the selected asset" button on object
         *  reference properties -- the counterpart to BrowseToAsset. */
        virtual FAssetDataPtr GetContentBrowserSelectedAsset() const = 0;

        virtual void OnDestroyAsset(CObject* InAsset) = 0;

        /** Writes every dirty package through its open tool, which is what a standalone launch reads from disk. */
        virtual void SaveAllDirtyPackages() = 0;

        // Saves the dirty ones among Packages the way SaveAllDirtyPackages saves everything.
        virtual void SavePackages(TVector<CPackage*> Packages) = 0;

        // Opens a property matrix over the assets, for viewing and editing their shared properties side by side.
        virtual void OpenPropertyMatrix(TVector<FGuid> Assets) = 0;

        // Opens the Settings panel on one settings class, such as CCodeEditorShortcuts, with its properties filtered by Search.
        virtual void OpenSettings(CClass* Page, FStringView Search = {}) = 0;

        // Asks before touching files that are read-only on disk and runs Then once they are writable. True when none were, so the caller goes ahead now.
        virtual bool ConfirmWritable(TVector<FString> VirtualPaths, TMoveOnlyFunction<void()> Then, bool bThenSaves = true) = 0;

        // The console that drops down over a play viewport, or null in a host with no screen.
        virtual FDevConsole* GetPlayConsole() { return nullptr; }

        // What looks into the pages of the worlds, or null while its tool is closed.
        virtual FUIInspector* GetPageInspector() { return nullptr; }

        NODISCARD FComponentClipboard& GetComponentClipboard() { return ComponentClipboard; }

    private:

        FComponentClipboard ComponentClipboard;
    };
}
