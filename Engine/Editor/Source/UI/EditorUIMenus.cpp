#include "EditorUI.h"

#include "Assets/AssetTypes/Material/Material.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Core/Application/Application.h"
#include "FileSystem/FileSystem.h"
#include "Lumina.h"
#include "LuminaEditor.h"
#include "Paths/Paths.h"
#include "Platform/GenericPlatform.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Settings/EditorSettings.h"
#include "Shell/AssetSearchDialog.h"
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
#include "Tools/Debug/UIInspectorEditorTool.h"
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
#include "UI/Widgets/CategorizedPicker.h"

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
            MakePanel<FUIInspectorEditorTool>(LE_ICON_MAGNIFY " UI Inspector"),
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

        // The menu label after its icon glyph and before its ImGui id, which is what a caller can type.
        FStringView GetNameInLabel(FStringView Label)
        {
            Label = Label.Mid(0, static_cast<int32>(ImGui::FindRenderedTextEnd(Label.GetData(), Label.GetData() + Label.Len()) - Label.GetData()));

            // A glyph is outside ASCII, so a label that starts with a letter has none.
            const int32 Space = Label.Find(" ");
            return Space == Constants::kIndexNone || static_cast<uint8>(Label[0]) < 0x80 ? Label : Label.Mid(Space + 1);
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

        for (const char* Menu : { "File", "Project", "Tools", "Help" })
        {
            ImGui::SetNextWindowSizeConstraints(ImVec2(200.0f * Scale, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
            if (ImGui::BeginMenu(Menu))
            {
                GatherCommands().DrawMenu(Menu);
                ImGui::EndMenu();
            }
        }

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

    FEditorCommand& FEditorUI::AddPanelCommand(FEditorCommands& Commands, const FEditorToolPanel& Panel)
    {
        FEditorTool* Existing = FindToolByTypeID(Panel.TypeID);
        FEditorCommand& Command = Commands.Add(Panel.Label, [this, &Panel]
        {
            if (FEditorTool* Open = FindToolByTypeID(Panel.TypeID))
            {
                CloseToolTabs({ Open });
            }
            else
            {
                Panel.Create(*this);
            }
        });
        Command.bChecked = Existing != nullptr;
        if (Existing != nullptr)
        {
            Command.Reveal = [this, &Panel]
            {
                if (const FEditorTool* Open = FindToolByTypeID(Panel.TypeID))
                {
                    FocusTool(*Open);
                }
            };
        }
        return Command;
    }

    FEditorCommands FEditorUI::GatherCommands()
    {
        FEditorCommands Commands;
        AddFileCommands(Commands);

        Commands.Menu("Project");
        Commands.Add(LE_ICON_FOLDER_PLUS " New Project...", [this] { ProjectDialogs.ShowNew(); });
        Commands.Group();
        FEditorCommand& Package = AddPanelCommand(Commands, kPackagerPanel);

        // Packaging compiles the game target, which an installed build has no sources or toolchain for.
        if (Paths::IsInstalledBuild())
        {
            Package.bEnabled = false;
            Package.ToolTip = "Packaging a game needs a source build of the engine.";
        }

        AddToolsCommands(Commands);

        const auto AddLink = [&Commands](const char* Label, const TCHAR* URL) { Commands.Add(Label, [URL] { Platform::LaunchURL(URL); }); };
        Commands.Menu("Help");
        AddLink(LE_ICON_GROUP " Discord", TEXT("https://discord.gg/UhTmzB8UdY"));
        AddLink(LE_ICON_BOOK " Documentation", TEXT("https://luminagameengine.com/"));
        Commands.Group();
        AddLink(LE_ICON_GITHUB " GitHub Repository", TEXT("https://github.com/MrDrElliot/LuminaEngine"));
        AddLink(LE_ICON_BUG " Report Issue", TEXT("https://github.com/MrDrElliot/LuminaEngine/issues"));
        Commands.Group();
        AddLink(LE_ICON_PATREON " Support Lumina on Patreon", TEXT("https://www.patreon.com/c/DrElliot"));
        Commands.Group();
        AddPanelCommand(Commands, kAboutPanel);
        return Commands;
    }

    void FEditorUI::AddFileCommands(FEditorCommands& Commands)
    {
        Commands.Menu("File");
        Commands.Add(LE_ICON_FILE_SEARCH " Open Asset...", [this] { ShowAssetSearch(*this); }, "Ctrl+P");
        Commands.Add(LE_ICON_CONSOLE_LINE " Command Palette...", [this] { ShowCommandPalette(); }, "Ctrl+Shift+P");

        Commands.Group();

        // Mirrors the Ctrl+S the focused tool handles, so the menu and shortcut do the same thing.
        Commands.Add(LE_ICON_ZIP_DISK " Save", [this]
        {
            if (LastActiveTool != nullptr)
            {
                LastActiveTool->OnSave();
            }
        }, "Ctrl+S").bEnabled = LastActiveTool != nullptr;
        Commands.Add(LE_ICON_ZIP_DISK " Save All", [this] { SaveAllDirtyPackages(); }, "Ctrl+Shift+S");
        Commands.Add(LE_ICON_ZIP_DISK " Resave All Assets", [this] { ResaveAllAssets(); }, {},
                     "Saves every asset an older engine wrote in the current format, so a future engine can still read it.");
        Commands.Add(LE_ICON_CHECK_CIRCLE " Validate Assets", [this] { ValidateAllAssets(); }, {},
                     "Loads every asset and lists what is wrong with it, including what the project's own validators find.");

        // Read from the binding rather than written out, so rebinding the chord relabels the menu with it.
        Commands.Group();
        Commands.Add(LE_ICON_LANGUAGE_CSHARP " Recompile C# Assemblies", [] { DotNet::RequestScriptReload(); },
                     GetDefault<CEditorSettings>()->ReloadScriptsHotkey.GetDisplayName());

        Commands.Group();
        AddPanelCommand(Commands, kSettingsPanel);

        Commands.Submenu(LE_ICON_ROTATE_LEFT " Recent");
        const TVector<FString> Recents = RecentProjects::GetExisting();
        for (const FString& ProjectFile : Recents)
        {
            Commands.Add(RecentProjects::GetDisplayName(ProjectFile), [this, ProjectFile] { LoadProject(ProjectFile); }, ProjectFile);
        }
        if (Recents.IsEmpty())
        {
            Commands.Add("(none)", {}).bEnabled = false;
        }

        Commands.Group();
        Commands.Submenu(LE_ICON_HAMMER " Shaders");
        Commands.Add(LE_ICON_MATERIAL_DESIGN " Recompile Default Material", [] { CMaterial::CreateDefaultMaterial(); }, "F5");
        Commands.Add(LE_ICON_FOLDER " Open Shaders Directory", [] { Platform::LaunchURL(UTF8_TO_TCHAR(*Paths::GetEngineShadersDirectory())); });

        Commands.Group();
        Commands.Add(LE_ICON_DOOR_OPEN " Exit", [] { FApplication::RequestExit(); }, "Alt+F4");
    }

    void FEditorUI::AddToolsCommands(FEditorCommands& Commands)
    {
        Commands.Menu("Tools");
        Commands.Group("Workspace");
        AddPanelCommand(Commands, kTerminalPanel);
        AddPanelCommand(Commands, kCodePanel);

        Commands.Group("Debug Windows");
        for (const FEditorToolPanel& Panel : kDebugPanels)
        {
            AddPanelCommand(Commands, Panel);
        }

        Commands.Group("Plugins");
        for (const FToolsMenuEntry& Entry : FToolsMenuRegistry::Get().GetEntries())
        {
            if (Entry.OnToggle)
            {
                Commands.Add(Entry.Label, Entry.OnToggle).bChecked = Entry.IsActive && Entry.IsActive();
            }
        }

        const auto AddFlag = [&Commands](const char* Label, bool& bFlag) { Commands.Add(Label, [&bFlag] { bFlag = !bFlag; }).bChecked = bFlag; };
        Commands.Group("ImGui Tools");
        AddFlag(LE_ICON_WINDOW_OPEN " ImGui Style Editor", ImGuiWindows.bStyleEditor);
        AddFlag(LE_ICON_WINDOW_OPEN " ImGui Demo", ImGuiWindows.bDemo);
        AddFlag(LE_ICON_CHART_BAR " ImPlot Demo", ImGuiWindows.bPlotDemo);

        Commands.Group("External Tools");
        Commands.Add(LE_ICON_WATCH " Tracy Profiler", [] { LaunchTracyProfiler(); }, "F7");

        Commands.Submenu(LE_ICON_CAMERA " Screenshot");
        Commands.Add("Save PNG (Tonemapped)", [] { Screenshot::CaptureActiveWorld(Screenshot::ECaptureSource::FinalLDR); }, "F9");
        Commands.Add("Save HDR (Linear)", [] { Screenshot::CaptureActiveWorld(Screenshot::ECaptureSource::SceneHDR); }, "Shift+F9");
        Commands.Add(LE_ICON_FOLDER " Open Screenshots Folder", []
        {
            const FString Folder = Screenshot::GetScreenshotDirectory();
            Paths::CreateDirectories(Folder);
            Platform::LaunchURL(UTF8_TO_TCHAR(*Folder));
        });
    }

    void FEditorUI::ShowCommandPalette()
    {
        TVector<FPickerItem> Items;
        TVector<TFunction<void()>> Actions;
        const auto Add = [&](FStringView Label, FString Category, const FString& Shortcut, const FString& ToolTip, TFunction<void()> Run)
        {
            Items.Add(FPickerItem{ .Name = FString(GetNameInLabel(Label)), .Key = Format("{}", Actions.Num()), .Category = Move(Category),
                                   .Tooltip = ToolTip, .Detail = Shortcut });
            Actions.Add(Move(Run));
        };

        if (LastActiveTool != nullptr)
        {
            const FString ToolName(GetNameInLabel(*LastActiveTool->GetToolName()));
            LastActiveTool->ForEachAction([&](const FEditorAction& Action)
            {
                if (Action.Callback)
                {
                    Add(Action.Name, Format("{}/{}", ToolName, Action.Category), Action.DefaultChord.ToDisplayString(), Action.Description, Action.Callback);
                }
            });
        }

        for (const FEditorCommand& Command : GatherCommands().GetAll())
        {
            if (Command.bEnabled)
            {
                const FStringView Submenu = GetNameInLabel(Command.Submenu);
                Add(Command.Label, Submenu.IsEmpty() ? FString(Command.Menu) : Format("{}/{}", Command.Menu, Submenu), Command.Shortcut, Command.ToolTip,
                    Command.Reveal ? Command.Reveal : Command.Run);
            }
        }

        FCategorizedPicker Picker;
        Picker.SearchHint = "Run a command...";
        Picker.ItemNoun = "commands";
        Picker.Width = 620.0f;

        // Run once the palette is gone, since a command may open a dialog of its own.
        ModalManager.CreateDialogue("Command Palette", ImVec2(0.0f, 0.0f),
            [this, Tool = LastActiveTool, Items = Move(Items), Actions = Move(Actions), Picker = Move(Picker)]() mutable
        {
            const FPickerItem* Picked = Picker.DrawContents([&Items](TVector<FPickerItem>& Out) { Out = Items; });
            if (Picked == nullptr)
            {
                return false;
            }
            ModalManager.RunWhenFree([this, Tool, Run = Move(Actions[std::atoi(*Picked->Key)])]
            {
                // The action may belong to a tool that closed since.
                if (Tool == nullptr || Algo::Contains(GetTools(), Tool))
                {
                    Run();
                }
            });
            return true;
        });
    }
}
