#include "EditorUI.h"

#include "Assets/AssetTypes/Material/Material.h"
#include "Containers/StringFormat.h"
#include "Core/Application/Application.h"
#include "FileSystem/FileSystem.h"
#include "Lumina.h"
#include "LuminaEditor.h"
#include "Paths/Paths.h"
#include "Platform/GenericPlatform.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Settings/EditorSettings.h"
#include "Shell/RecentProjects.h"
#include "Shell/TracyLauncher.h"
#include "Tools/CodeWorkspace/CodeWorkspaceTool.h"
#include "Tools/Debug/AboutEditorTool.h"
#include "Tools/Debug/AssetRegistryEditorTool.h"
#include "Tools/Debug/ConsoleVariableEditorTool.h"
#include "Tools/Debug/MemoryProfilerEditorTool.h"
#include "Tools/Debug/ScriptDiagnosticsEditorTool.h"
#include "Tools/Debug/TextureHeapEditorTool.h"
#include "Tools/Debug/TextureStreamingEditorTool.h"
#include "Tools/Debug/ObjectBrowserEditorTool.h"
#include "Tools/Debug/ProjectPackagerEditorTool.h"
#include "Tools/Debug/SettingsEditorTool.h"
#include "Tools/PluginBrowserEditorTool.h"
#include "Tools/ProfilerEditorTool.h"
#include "Tools/Screenshot/ScreenshotCapture.h"
#include "Tools/ShadowAtlasEditorTool.h"
#include "Tools/Terminal/TerminalEditorTool.h"
#include "Tools/ToolsMenuRegistry.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "UI/CodeEditor/CodeDocument.h"

namespace Lumina
{
    // A tool of which one at most is open, which a menu item opens and closes.
    struct FEditorToolPanel
    {
        const char*  Label  = nullptr;
        uint32       TypeID = 0;
        FEditorTool* (*Create)(FEditorUI&) = nullptr;
    };

    namespace
    {
        template <typename T>
        constexpr FEditorToolPanel MakePanel(const char* Label)
        {
            return { Label, T::s_toolTypeID, [](FEditorUI& UI) -> FEditorTool* { return UI.CreateTool<T>(&UI); } };
        }

        constexpr FEditorToolPanel kDebugPanels[] =
        {
            MakePanel<FAssetRegistryEditorTool>(LE_ICON_DATABASE " Asset Registry"),
            MakePanel<FProfilerEditorTool>(LE_ICON_CHART_BAR " Profiler"),
            MakePanel<FShadowAtlasEditorTool>(LE_ICON_GRID " Shadow Atlas"),
            MakePanel<FTextureHeapEditorTool>(LE_ICON_IMAGE_ALBUM " Texture Heap"),
            MakePanel<FTextureStreamingEditorTool>(LE_ICON_SWAP_VERTICAL " Texture Streaming"),
            MakePanel<FMemoryProfilerEditorTool>(LE_ICON_MEMORY " Memory"),
            MakePanel<FScriptDiagnosticsEditorTool>(LE_ICON_LANGUAGE_CSHARP " C# Diagnostics"),
            MakePanel<FObjectBrowserEditorTool>(LE_ICON_LIST_BOX " Object Browser"),
            MakePanel<FConsoleVariableEditorTool>(LE_ICON_TUNE " Console Variables"),
            MakePanel<FPluginBrowserEditorTool>(LE_ICON_PUZZLE " Plugin Browser"),
        };

        constexpr FEditorToolPanel kSettingsPanel = MakePanel<FSettingsEditorTool>(LE_ICON_COG " Settings");
        constexpr FEditorToolPanel kPackagerPanel = MakePanel<FProjectPackagerEditorTool>(LE_ICON_PACKAGE_VARIANT " Package Project...");
        constexpr FEditorToolPanel kTerminalPanel = MakePanel<FTerminalEditorTool>(LE_ICON_CONSOLE_LINE " Terminal");
        constexpr FEditorToolPanel kAboutPanel    = MakePanel<FAboutEditorTool>(LE_ICON_CIRCLE " About Lumina");
        constexpr FEditorToolPanel kCodePanel     = { LE_ICON_CODE_BRACES " Code", FCodeWorkspaceTool::s_toolTypeID,
                                                      [](FEditorUI& UI) -> FEditorTool* { return UI.OpenCodeWorkspace(); } };

        constexpr const FEditorToolPanel* kMenuPanels[] = { &kSettingsPanel, &kPackagerPanel, &kTerminalPanel, &kAboutPanel, &kCodePanel };

        // One window the menus can toggle, either built in or added by a plugin.
        struct FToolChoice
        {
            FStringView             Name;
            const FEditorToolPanel* Panel = nullptr;
            const FToolsMenuEntry*  Entry = nullptr;

            NODISCARD bool IsOpen(const FEditorUI& UI) const
            {
                return Panel != nullptr ? UI.FindToolByTypeID(Panel->TypeID) != nullptr : Entry->IsActive && Entry->IsActive();
            }
        };

        // The menu label after its icon glyph, which is what a caller can type.
        FStringView GetNameInLabel(FStringView Label)
        {
            const int32 Space = Label.Find(" ");
            return Space == Constants::kIndexNone ? Label : Label.Mid(Space + 1);
        }

        TVector<FToolChoice> GatherToolChoices()
        {
            TVector<FToolChoice> Choices;
            for (const FEditorToolPanel* Panel : kMenuPanels)
            {
                Choices.Add({ .Name = GetNameInLabel(Panel->Label), .Panel = Panel });
            }
            for (const FEditorToolPanel& Panel : kDebugPanels)
            {
                Choices.Add({ .Name = GetNameInLabel(Panel.Label), .Panel = &Panel });
            }
            for (const FToolsMenuEntry& Entry : FToolsMenuRegistry::Get().GetEntries())
            {
                Choices.Add({ .Name = GetNameInLabel(Entry.Label), .Entry = &Entry });
            }
            return Choices;
        }

        // An exact name wins, else the one window whose name contains it.
        TOptional<FToolChoice> FindToolChoice(FStringView Name, FString& OutError)
        {
            const TVector<FToolChoice> Choices = GatherToolChoices();
            TOptional<FToolChoice> Partial;
            int32 NumPartial = 0;
            for (const FToolChoice& Choice : Choices)
            {
                if (EqualsIgnoreCase(Choice.Name, Name))
                {
                    return Choice;
                }
                if (CodeText::FindIgnoreCase(Choice.Name, Name, 0) >= 0)
                {
                    Partial = Choice;
                    ++NumPartial;
                }
            }
            if (NumPartial == 1)
            {
                return Partial;
            }

            FString Names;
            for (const FToolChoice& Choice : Choices)
            {
                Names.Append(Format("{}{}", Names.IsEmpty() ? "" : ", ", Choice.Name));
            }
            OutError = Format("{} '{}'. Tools are {}.", NumPartial == 0 ? "No tool is named" : "Several tools match", Name, Names);
            return {};
        }

        void DrawMenuHeading(const char* Label)
        {
            ImGui::Spacing();
            ImGui::TextColored(EditorColors::TextDim(), "%s", Label);
            ImGui::Separator();
        }
    }

    void FEditorUI::ForEachToolPanel(TFunctionRef<void(FStringView, bool)> Visit) const
    {
        for (const FToolChoice& Choice : GatherToolChoices())
        {
            Visit(Choice.Name, Choice.IsOpen(*this));
        }
    }

    bool FEditorUI::OpenToolPanel(FStringView Name, FString& OutError)
    {
        const TOptional<FToolChoice> Choice = FindToolChoice(Name, OutError);
        if (!Choice.IsSet())
        {
            return false;
        }

        if (Choice->Entry != nullptr)
        {
            if (!Choice->IsOpen(*this) && Choice->Entry->OnToggle)
            {
                Choice->Entry->OnToggle();
            }
            return true;
        }

        if (Choice->Panel == &kPackagerPanel && Paths::IsInstalledBuild())
        {
            OutError = "Packaging a game needs a source build of the engine.";
            return false;
        }

        const FEditorTool* Tool = FindToolByTypeID(Choice->Panel->TypeID);
        FocusTool(Tool != nullptr ? *Tool : *Choice->Panel->Create(*this));
        return true;
    }

    bool FEditorUI::CloseToolPanel(FStringView Name, FString& OutError)
    {
        const TOptional<FToolChoice> Choice = FindToolChoice(Name, OutError);
        if (!Choice.IsSet())
        {
            return false;
        }

        if (Choice->Panel != nullptr)
        {
            CloseToolTabs({ FindToolByTypeID(Choice->Panel->TypeID) });
        }
        else if (Choice->IsOpen(*this) && Choice->Entry->OnToggle)
        {
            Choice->Entry->OnToggle();
        }
        return true;
    }

    void FEditorUI::DrawToolMenuItem(const FEditorToolPanel& Panel)
    {
        FEditorTool* Existing = FindToolByTypeID(Panel.TypeID);
        if (!ImGui::MenuItem(Panel.Label, nullptr, Existing != nullptr))
        {
            return;
        }

        if (Existing != nullptr)
        {
            CloseToolTabs({ Existing });
        }
        else
        {
            Panel.Create(*this);
        }
    }

    void FEditorUI::DrawTitleBarMenu()
    {
        const float Scale     = ImGuiX::GetUIScale();
        const float RowHeight = ImGuiX::FApplicationTitleBar::GetContentRowHeight();
        const float BarHeight = ImGui::GetWindowHeight();
        const float IconSize  = ImFloor(RowHeight * 1.5f);

        if (!LuminaIcon.IsSet())
        {
            LuminaIcon = ImGuiX::ToImTextureRef(Paths::GetEngineResourceDirectory() + "/Textures/Lumina.png");
        }
        const float RowY = ImGui::GetCursorPosY();
        ImGui::SetCursorPosY(ImFloor((BarHeight - IconSize) * 0.5f));
        ImGui::Image(*LuminaIcon, ImVec2(IconSize, IconSize));
        ImGui::SetCursorPosY(RowY);

        ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Small);
        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::WithAlpha(EditorColors::TextDim(), 0.6f));
        ImGuiX::Text("v{}", LUMINA_VERSION);
        ImGui::PopStyleColor();
        ImGuiX::Font::PopFont();
        ImGuiX::TextTooltip("Lumina {}, {} build", LUMINA_VERSION, LUMINA_CONFIGURATION_NAME);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImFloor(ImVec2(12.0f * Scale, 10.0f * Scale)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImFloor(ImVec2(8.0f * Scale, 8.0f * Scale)));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * Scale);

        ImGui::PushStyleColor(ImGuiCol_PopupBg, EditorColors::Lighten(EditorColors::TitleBg(), 0.02f));
        ImGui::PushStyleColor(ImGuiCol_Border, EditorColors::WithAlpha(EditorColors::Border(), 0.35f));
        ImGui::PushStyleColor(ImGuiCol_Separator, EditorColors::WithAlpha(EditorColors::Border(), 0.3f));
        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextPrimary());
        ImGui::PushStyleColor(ImGuiCol_Header, EditorColors::WithAlpha(EditorColors::Accent(), 0.22f));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorColors::WithAlpha(EditorColors::Accent(), 0.32f));

        const auto DrawMenu = [this, Scale](const char* Label, void (FEditorUI::*DrawContents)())
        {
            ImGui::SetNextWindowSizeConstraints(ImVec2(200.0f * Scale, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
            if (ImGui::BeginMenu(Label))
            {
                (this->*DrawContents)();
                ImGui::EndMenu();
            }
        };
        DrawMenu("File", &FEditorUI::DrawFileMenu);
        DrawMenu("Project", &FEditorUI::DrawProjectMenu);
        DrawMenu("Tools", &FEditorUI::DrawToolsMenu);
        DrawMenu("Help", &FEditorUI::DrawHelpMenu);

        ImGui::PopStyleColor(6);
        ImGui::PopStyleVar(3);

        // Sized from what is left over, so a long name clips only when it genuinely runs out of window.
        if (Global::GEditorEngine->HasLoadedProject())
        {
            const float DividerX   = ImFloor(ImGui::GetCursorScreenPos().x);
            const float DividerTop = ImGui::GetWindowPos().y + ImFloor((BarHeight - RowHeight) * 0.5f);
            ImGui::GetWindowDrawList()->AddLine(ImVec2(DividerX, DividerTop), ImVec2(DividerX, DividerTop + RowHeight),
                                                EditorColors::U32(EditorColors::WithAlpha(EditorColors::Border(), 0.45f)));
            ImGui::Dummy(ImVec2(1.0f, RowHeight));

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGuiX::Text("{}", Global::GEditorEngine->GetProjectName());
            ImGui::PopStyleColor();

            const int32 NumUnsaved = UnsavedChanges.GetNumDirtyPackages();
            if (NumUnsaved > 0)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Warning());
                ImGuiX::Text(LE_ICON_CIRCLE_MEDIUM "{} unsaved", NumUnsaved);
                ImGui::PopStyleColor();
                ImGuiX::TextTooltip("{} package(s) with unsaved changes. Ctrl+Shift+S saves all of them.", NumUnsaved);
            }
        }
    }

    void FEditorUI::DrawFileMenu()
    {
        // Mirrors the Ctrl+S the focused tool handles, so the menu and shortcut do the same thing.
        if (ImGui::MenuItem(LE_ICON_ZIP_DISK " Save", "Ctrl+S", false, LastActiveTool != nullptr))
        {
            LastActiveTool->OnSave();
        }

        if (ImGui::MenuItem(LE_ICON_ZIP_DISK " Save All", "Ctrl+Shift+S"))
        {
            SaveAllDirtyPackages();
        }
        if (ImGui::MenuItem(LE_ICON_ZIP_DISK " Resave All Assets"))
        {
            ResaveAllAssets();
        }
        ImGui::SetItemTooltip("Saves every asset an older engine wrote in the current format, so a future engine can still read it.");
        if (ImGui::MenuItem(LE_ICON_CHECK_CIRCLE " Validate Assets"))
        {
            ValidateAllAssets();
        }
        ImGui::SetItemTooltip("Loads every asset and lists what is wrong with it, including what the project's own validators find.");

        ImGui::Separator();

        // Read from the binding rather than written out, so rebinding the chord relabels the menu with it.
        const FString ReloadChord = GetDefault<CEditorSettings>()->ReloadScriptsHotkey.GetDisplayName();
        if (ImGui::MenuItem(LE_ICON_LANGUAGE_CSHARP " Recompile C# Assemblies", *ReloadChord))
        {
            DotNet::RequestScriptReload();
        }

        ImGui::Separator();

        DrawToolMenuItem(kSettingsPanel);

        if (ImGui::BeginMenu(LE_ICON_ROTATE_LEFT " Recent"))
        {
            const TVector<FString> Recents = RecentProjects::GetExisting();
            for (const FString& ProjectFile : Recents)
            {
                if (ImGui::MenuItem(*RecentProjects::GetDisplayName(ProjectFile), *ProjectFile))
                {
                    LoadProject(ProjectFile);
                }
            }
            if (Recents.IsEmpty())
            {
                ImGui::TextColored(EditorColors::TextMuted(), "(none)");
            }
            ImGui::EndMenu();
        }

        ImGui::Separator();

        if (ImGui::BeginMenu(LE_ICON_HAMMER " Shaders"))
        {
            if (ImGui::MenuItem(LE_ICON_MATERIAL_DESIGN " Recompile Default Material", "F5"))
            {
                CMaterial::CreateDefaultMaterial();
            }

            if (ImGui::MenuItem(LE_ICON_FOLDER " Open Shaders Directory"))
            {
                Platform::LaunchURL(UTF8_TO_TCHAR(*Paths::GetEngineShadersDirectory()));
            }

            ImGui::EndMenu();
        }

        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_DOOR_OPEN " Exit", "Alt+F4"))
        {
            FApplication::RequestExit();
        }
    }

    void FEditorUI::DrawProjectMenu()
    {
        if (ImGui::MenuItem(LE_ICON_FOLDER_PLUS " New Project..."))
        {
            ProjectDialogs.ShowNew();
        }

        ImGui::Separator();

        // Packaging compiles the game target, which an installed build has no sources or toolchain for.
        if (Paths::IsInstalledBuild())
        {
            ImGui::MenuItem(kPackagerPanel.Label, nullptr, false, false);
            ImGui::SetItemTooltip("Packaging a game needs a source build of the engine.");
        }
        else
        {
            DrawToolMenuItem(kPackagerPanel);
        }
    }

    void FEditorUI::DrawToolsMenu()
    {
        DrawMenuHeading("Workspace");

        DrawToolMenuItem(kTerminalPanel);
        DrawToolMenuItem(kCodePanel);

        DrawMenuHeading("Debug Windows");

        for (const FEditorToolPanel& Panel : kDebugPanels)
        {
            DrawToolMenuItem(Panel);
        }

        if (!FToolsMenuRegistry::Get().IsEmpty())
        {
            DrawMenuHeading("Plugins");

            for (const FToolsMenuEntry& Entry : FToolsMenuRegistry::Get().GetEntries())
            {
                const bool bActive = Entry.IsActive && Entry.IsActive();
                if (ImGui::MenuItem(*Entry.Label, nullptr, bActive) && Entry.OnToggle)
                {
                    Entry.OnToggle();
                }
            }
        }

        DrawMenuHeading("ImGui Tools");

        ImGui::MenuItem(LE_ICON_WINDOW_OPEN " ImGui Style Editor", nullptr, &ImGuiWindows.bStyleEditor);
        ImGui::MenuItem(LE_ICON_WINDOW_OPEN " ImGui Demo", nullptr, &ImGuiWindows.bDemo);
        ImGui::MenuItem(LE_ICON_CHART_BAR " ImPlot Demo", nullptr, &ImGuiWindows.bPlotDemo);

        DrawMenuHeading("External Tools");

        if (ImGui::MenuItem(LE_ICON_WATCH " Tracy Profiler", "F7"))
        {
            LaunchTracyProfiler();
        }

        if (ImGui::BeginMenu(LE_ICON_CAMERA " Screenshot"))
        {
            if (ImGui::MenuItem("Save PNG (Tonemapped)", "F9"))
            {
                Screenshot::CaptureActiveWorld(Screenshot::ECaptureSource::FinalLDR);
            }
            if (ImGui::MenuItem("Save HDR (Linear)", "Shift+F9"))
            {
                Screenshot::CaptureActiveWorld(Screenshot::ECaptureSource::SceneHDR);
            }
            ImGui::Separator();
            if (ImGui::MenuItem(LE_ICON_FOLDER " Open Screenshots Folder"))
            {
                const FString Folder = Screenshot::GetScreenshotDirectory();
                Paths::CreateDirectories(Folder);
                Platform::LaunchURL(UTF8_TO_TCHAR(*Folder));
            }
            ImGui::EndMenu();
        }
    }

    void FEditorUI::DrawHelpMenu()
    {
        if (ImGui::MenuItem(LE_ICON_GROUP " Discord"))
        {
            Platform::LaunchURL(TEXT("https://discord.gg/UhTmzB8UdY"));
        }

        if (ImGui::BeginMenu(LE_ICON_BOOK " Documentation"))
        {
            if (ImGui::MenuItem(LE_ICON_GROUP " Lumina"))
            {
                Platform::LaunchURL(TEXT("https://luminagameengine.com/"));
            }

            ImGui::EndMenu();
        }

        if (ImGui::MenuItem(LE_ICON_ACCOUNT_QUESTION " Tutorials"))
        {
            Platform::LaunchURL(TEXT("https://luminagameengine.com"));
        }

        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_GITHUB " GitHub Repository"))
        {
            Platform::LaunchURL(TEXT("https://github.com/MrDrElliot/LuminaEngine"));
        }

        if (ImGui::MenuItem(LE_ICON_BUG " Report Issue"))
        {
            Platform::LaunchURL(TEXT("https://github.com/MrDrElliot/LuminaEngine/issues"));
        }

        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_PATREON " Support Lumina on Patreon"))
        {
            Platform::LaunchURL(TEXT("https://www.patreon.com/c/DrElliot"));
        }

        ImGui::Separator();

        DrawToolMenuItem(kAboutPanel);
    }
}
