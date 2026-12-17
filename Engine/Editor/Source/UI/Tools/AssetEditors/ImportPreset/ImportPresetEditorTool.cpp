#include "EditorPCH.h"
#include "ImportPresetEditorTool.h"

#include "Tools/Import/ImportPipeline.h"
#include "Tools/Import/ImportPreset.h"
#include "UI/Properties/PropertyTable.h"

namespace Lumina
{
    static const char* PresetWindowName = "Preset";

    FImportPresetEditorTool::FImportPresetEditorTool(IEditorToolContext* Context, CObject* InAsset)
        : FAssetEditorTool(Context, *InAsset->GetName(), InAsset)
    {
    }

    FImportPresetEditorTool::~FImportPresetEditorTool()
    {
        CImporterRegistry::DestroyImporter(Settings);
    }

    void FImportPresetEditorTool::OnInitialize()
    {
        FAssetEditorTool::OnInitialize();

        SettingsTable.SetShowSearchBar(false);
        SettingsTable.SetPostEditCallback([this](const FPropertyChangedEvent&) { WriteSettings(); });

        CreateToolWindow(PresetWindowName, [this](bool /*bFocused*/)
        {
            CImportPreset* Preset = GetAsset<CImportPreset>();
            if (Preset == nullptr)
            {
                return;
            }

            PropertyTable.DrawTree();

            // Covers a changed importer class, an undo and an edit from outside, since each leaves the stored JSON different from ours.
            if (Preset->Importer.Get() != SettingsClass || Preset->Settings != WrittenSettings)
            {
                RebuildSettings();
            }

            ImGui::Separator();
            if (Settings == nullptr)
            {
                ImGui::TextDisabled("Pick an importer to edit its settings.");
                return;
            }
            SettingsTable.DrawTree();
        });
    }

    void FImportPresetEditorTool::RebuildSettings()
    {
        CImportPreset* Preset = GetAsset<CImportPreset>();
        CImporterRegistry::DestroyImporter(Settings);
        Settings      = nullptr;
        SettingsClass = Preset->Importer.Get();
        WrittenSettings = Preset->Settings;
        if (SettingsClass == nullptr)
        {
            return;
        }

        Settings = CImporterRegistry::CreateImporterOfClass(SettingsClass);
        FJsonValue Patch;
        FString Error;
        if (!Preset->Settings.IsEmpty() && (!FJsonValue::Parse(Preset->Settings.View(), Patch) || !ImportPipeline::ApplySettings(Settings, Patch, Error)))
        {
            LOG_WARN("[Import] Preset '{}' holds settings that do not fit {}: {}", Preset->GetName(), SettingsClass->GetName(), Error);
        }
        SettingsTable.SetObject(Settings, SettingsClass, SettingsClass->GetDefaultObject<CImporter>());
    }

    void FImportPresetEditorTool::WriteSettings()
    {
        CImportPreset* Preset = GetAsset<CImportPreset>();
        if (Preset == nullptr || Settings == nullptr)
        {
            return;
        }
        Preset->Settings = ImportPipeline::SettingsFromDefaults(Settings).ToString();
        WrittenSettings  = Preset->Settings;
        NotifyAssetDataChanged();
    }

    void FImportPresetEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& /*InDockspaceSize*/) const
    {
        ImGui::DockBuilderRemoveNodeChildNodes(InDockspaceID);
        ImGui::DockBuilderDockWindow(*GetToolWindowName(PresetWindowName), InDockspaceID);
    }
}
