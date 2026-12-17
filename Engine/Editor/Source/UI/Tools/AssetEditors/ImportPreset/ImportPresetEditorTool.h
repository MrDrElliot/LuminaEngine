#pragma once

#include "UI/Tools/AssetEditors/AssetEditorTool.h"
#include "imgui.h"

namespace Lumina
{
    class CImporter;

    // The preset's importer class, then that importer's settings, written back to the preset as changes from its defaults.
    class FImportPresetEditorTool : public FAssetEditorTool
    {
    public:

        LUMINA_EDITOR_TOOL(FImportPresetEditorTool)

        FImportPresetEditorTool(IEditorToolContext* Context, CObject* InAsset);
        ~FImportPresetEditorTool() override;

        bool IsSingleWindowTool() const override { return false; }
        bool ShouldGenerateThumbnailOnSave() const override { return false; }
        const char* GetTitlebarIcon() const override { return LE_ICON_TUNE; }

        void OnInitialize() override;
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;

    private:

        void RebuildSettings();
        void WriteSettings();

        // A scratch importer holding the settings, since the preset stores them only as JSON.
        CImporter*     Settings = nullptr;
        CClass*        SettingsClass = nullptr;
        FString        WrittenSettings;
        FPropertyTable SettingsTable;
    };
}
