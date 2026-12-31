#include "UIDocumentEditorTool.h"

#include <string>
#include <string_view>
#include "Config/Config.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/ObjectCore.h"
#include "Settings/EditorSettings.h"
#include "UI/CodeEditor/CodeDrop.h"
#include "UI/Tools/EditorToolContext.h"
#include "FileSystem/FileSystem.h"
#include "Input/InputMode.h"
#include "Log/Log.h"
#include "Renderer/RenderManager.h"
#include "Renderer/RHITexture.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiRenderer.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "UI/Core/UIStyleSheet.h"
#include "UI/UIManager.h"
#include "UI/UIPreview.h"
#include "UI/Core/UIElement.h"
#include "UI/CodeEditor/CodeEditorPreferences.h"
#include "UI/CodeEditor/Languages/RmlKnowledge.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include "Containers/StringFormat.h"
#include "Tools/UI/ImGui/EditorColors.h"

namespace Lumina
{
    namespace UIDocumentEditorInternal
    {
        static ImGuiMouseCursor ToImGuiCursor(EMouseCursor Cursor)
        {
            switch (Cursor)
            {
            case EMouseCursor::None:            return ImGuiMouseCursor_None;
            case EMouseCursor::TextEditBeam:    return ImGuiMouseCursor_TextInput;
            case EMouseCursor::ResizeLeftRight: return ImGuiMouseCursor_ResizeEW;
            case EMouseCursor::ResizeUpDown:    return ImGuiMouseCursor_ResizeNS;
            case EMouseCursor::ResizeSouthEast: return ImGuiMouseCursor_ResizeNWSE;
            case EMouseCursor::ResizeSouthWest: return ImGuiMouseCursor_ResizeNESW;
            case EMouseCursor::CardinalCross:   return ImGuiMouseCursor_ResizeAll;
            case EMouseCursor::Hand:
            case EMouseCursor::GrabHand:
            case EMouseCursor::GrabHandClosed:  return ImGuiMouseCursor_Hand;
            case EMouseCursor::SlashedCircle:   return ImGuiMouseCursor_NotAllowed;
            default:                            return ImGuiMouseCursor_Arrow;
            }
        }

        constexpr const char* kCodeWindow     = "Code";
        constexpr const char* kPreviewWindow  = "Page Preview";
        constexpr const char* kElementsWindow = "Elements";
        constexpr const char* kDetailsWindow  = "Details";
        constexpr const char* kDataWindow     = "Data";
        constexpr const char* kProblemsWindow = "Problems";

        FString DisplayNameFromPath(FStringView Path)
        {
            const FStringView Name = VFS::FileName(Path);
            return FString(Name.GetData(), Name.Len());
        }

        // Standard 16 by 9 game-UI resolutions plus 4K, with index 0 meaning fit to pane.
        struct FResolutionPreset
        {
            const char* Label;
            uint32      Width;
            uint32      Height;
        };
        const FResolutionPreset ResolutionPresets[] =
        {
            { "Fit to pane",   0u,    0u    },
            { "1280x720",      1280u, 720u  },
            { "1920x1080",     1920u, 1080u },
            { "2560x1440",     2560u, 1440u },
            { "3840x2160",     3840u, 2160u },
            { "Custom",        0u,    0u    },
        };
        constexpr int CustomPresetIndex = (int)(sizeof(ResolutionPresets) / sizeof(ResolutionPresets[0])) - 1;


        // SourceUrl stays the .rcss path, so relative references resolve from its own folder.
        std::string BuildStylesheetSpecimen(const std::string& Rcss)
        {
            std::string Doc;
            Doc.reserve(Rcss.size() + 2400);
            Doc += "<rml><head>\n<style>\n";
            Doc += Rcss;
            Doc +=
                "\n</style>\n<style>\n"
                // The context root already carries the default family, and naming an unregistered one logs per frame.
                "body { padding: 22dp; }\n"
                ".spec-label { display:block; font-size:11dp; color:#6c7086; text-transform:uppercase; letter-spacing:1dp; margin-top:16dp; margin-bottom:6dp; }\n"
                ".spec-row { display:flex; flex-direction:row; align-items:center; }\n"
                ".spec-row > * { margin-right:8dp; }\n"
                "</style>\n</head>\n<body>\n"
                "<div class=\"h1\">Heading One</div>\n"
                "<div class=\"h2\">Heading Two</div>\n"
                "<p>The quick brown fox jumps. "
                "<span class=\"text-primary\">primary</span> "
                "<span class=\"text-success\">success</span> "
                "<span class=\"text-warning\">warning</span> "
                "<span class=\"text-danger\">danger</span> "
                "<span class=\"text-muted\">muted</span></p>\n"
                "<div class=\"spec-label\">Buttons</div>\n"
                "<div class=\"spec-row\">"
                "<button class=\"btn\">Default</button>"
                "<button class=\"btn btn-primary\">Primary</button>"
                "<button class=\"btn btn-danger\">Danger</button>"
                "<button class=\"btn btn-ghost\">Ghost</button></div>\n"
                "<div class=\"spec-label\">Badges</div>\n"
                "<div class=\"spec-row\">"
                "<span class=\"badge\">default</span>"
                "<span class=\"badge badge-primary\">primary</span>"
                "<span class=\"badge badge-success\">success</span>"
                "<span class=\"badge badge-warning\">warning</span>"
                "<span class=\"badge badge-danger\">danger</span></div>\n"
                "<div class=\"spec-label\">Panel + bars</div>\n"
                "<div class=\"panel\">"
                "<div class=\"hud-title\">Panel Title</div>"
                "<div class=\"bar hp\" style=\"margin-top:10dp;\"><div class=\"fill\" style=\"width:72%;\"/></div>"
                "<div class=\"bar\" style=\"margin-top:8dp;\"><div class=\"fill\" style=\"width:48%;\"/></div>"
                "<div class=\"bar mana\" style=\"margin-top:8dp;\"><div class=\"fill\" style=\"width:90%;\"/></div></div>\n"
                "<div class=\"spec-label\">Keys</div>\n"
                "<div class=\"spec-row\"><span class=\"kbd\">Ctrl</span><span class=\"kbd\">S</span></div>\n"
                "</body></rml>\n";
            return Doc;
        }
    }

    FUIDocumentEditorTool::FUIDocumentEditorTool(IEditorToolContext* Context, FStringView InVirtualPath)
        : FAssetEditorTool(Context, UIDocumentEditorInternal::DisplayNameFromPath(InVirtualPath))
        , VirtualPath(InVirtualPath.GetData(), InVirtualPath.Len())
        , Language(InVirtualPath.EndsWith(".rcss"))
    {
        const FStringView ParentView = VFS::Parent(InVirtualPath, true);
        ParentDir = FString(ParentView.GetData(), ParentView.Len());

        bIsStylesheet = (VirtualPath.Len() >= 5) &&
            (FStringView(*VirtualPath, VirtualPath.Len()).Mid(VirtualPath.Len() - 5) == FStringView(".rcss"));

        PullSettings();
    }

    void FUIDocumentEditorTool::PullSettings()
    {
        bAutoReload = GetDefault<CUIDocumentEditorSettings>()->bAutoReload;
    }

    void FUIDocumentEditorTool::OnInitialize()
    {
        FAssetEditorTool::OnInitialize();

        CodeEditor.SetLanguage(&Language);
        CodeEditor.SetDropHandler([this](const DragDrop::FPayload& Payload, bool bDeclare)
        {
            return CodeDrop::MakeText(VirtualPath, Payload, bDeclare);
        });
        ConfigureAutoComplete();
        LoadFromDisk();

        // Retarget our path when the file is renamed/moved so a later save hits the new file.
        FileRenamedHandle = FCoreDelegates::OnContentFileRenamed.AddLambda([this](FStringView Old, FStringView New)
        {
            if (Old != FStringView(*VirtualPath, VirtualPath.Len()))
            {
                return;
            }
            VirtualPath = FStringView(New.GetData(), New.Len());
            const FStringView ParentView = VFS::Parent(New, true);
            ParentDir = FStringView(ParentView.GetData(), ParentView.Len());
            FileWatcher.Stop();
            StartWatching();
        });

        // The preview instances belong to classes the reload is about to replace, and the next frame rebuilds them.
        ScriptsWillReloadHandle = FCoreDelegates::OnScriptsWillReload.AddLambda([this]
        {
            ReleaseDesignStructs();
        });

        SettingsSavedHandle = FCoreDelegates::OnSettingsSaved.AddLambda([this](CClass* Class)
        {
            if (Class == CUIDocumentEditorSettings::StaticClass())
            {
                PullSettings();
            }
        });

        PagePreview = MakeUnique<FUIPreview>();
        PagePreview->SetScale(PreviewDpiScale);

        Inspector.Focus.OpenSource = [this](FStringView Path, int32 Line)
        {
            if (Path == VirtualPath.View())
            {
                JumpToLine(Line);
                return;
            }
            ToolContext->OpenFileEditor(Path);
            if (FEditorTool* Editor = ToolContext->FindFileEditor(Path))
            {
                Editor->JumpToLine(Line);
            }
        };
        Inspector.Focus.Keep = [this](const FUIElement& Element, const FUIInspectorEdit& Edit)
        {
            const size_t Tag = size_t(Element.Written.From);
            FUnwrittenEdit* Same = Algo::FindIf(UnwrittenEdits, [&](const FUnwrittenEdit& Each) { return Each.Tag == Tag && Each.Edit.Kind == Edit.Kind && Each.Edit.Name == Edit.Name; });
            (Same != UnwrittenEdits.end() ? *Same : UnwrittenEdits.AddDefaultedGetRef()) = { Tag, Edit };
        };
        Inspector.Focus.DrawMenu = [this](const FUIElement& Element) { DrawElementMenu(Element); };

        if (bIsStylesheet)
        {
            FindPagesUsingSheet();
            ShownPage = PagesUsingSheet.IsEmpty() ? FString() : PagesUsingSheet[0];
        }
        LoadDesignValues();
        ReloadDocument();
        StartWatching();

        // Kept long enough that typing a path does not reload mid-word, and ignores programmatic SetText.
        CodeEditor.SetChangeCallback([this]
        {
            const FString Current = CodeEditor.GetText();
            if (Current.View() == FStringView(LastSyncedText.data(), IntCastChecked<int32>(LastSyncedText.size())))
            {
                return;
            }
            bBufferDirty = true;
            if (bAutoReload)
            {
                ReloadDocument();
            }
        }, 0.9f);

        CreateToolWindow(UIDocumentEditorInternal::kCodeWindow, [this](bool bFocused)
        {
            DrawEditorToolbar();
            ImGui::Separator();

            const ImVec2 Avail = ImGui::GetContentRegionAvail();
            const float StatusBarHeight = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
            const ImVec2 EditorSize(Avail.x, Math::Max(32.0f, Avail.y - StatusBarHeight));

            CodeEditor.Render("##rml_text", EditorSize);

            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
            {
                HandleEditorShortcuts();
            }

            DrawEditorStatusBar();
        });

        CreateToolWindow(UIDocumentEditorInternal::kPreviewWindow, [this](bool bFocused)
        {
            DrawPreviewToolbar();
            ImGui::Separator();
            DrawPreviewCanvas();
        });

        CreateToolWindow(UIDocumentEditorInternal::kElementsWindow, [this](bool) { Inspector.DrawPanel(EUIInspectorPanel::Elements); });
        CreateToolWindow(UIDocumentEditorInternal::kDetailsWindow, [this](bool) { Inspector.DrawPanel(EUIInspectorPanel::Details); });
        CreateToolWindow(UIDocumentEditorInternal::kDataWindow, [this](bool) { DrawDataPanel(); });
        CreateToolWindow(UIDocumentEditorInternal::kProblemsWindow, [this](bool) { DrawProblemsPanel(); });
    }

    void FUIDocumentEditorTool::OnScriptsReloaded(const Scripting::FScriptReload& Reload)
    {
        FAssetEditorTool::OnScriptsReloaded(Reload);

        // A reload can add or rename model members, so the preview picks the new model up on its next poll.
        bScriptsReloaded = true;
    }

    void FUIDocumentEditorTool::OnDeinitialize(const FUpdateContext& UpdateContext)
    {
        FCoreDelegates::OnContentFileRenamed.Remove(FileRenamedHandle);
        FCoreDelegates::OnSettingsSaved.Remove(SettingsSavedHandle);
        FCoreDelegates::OnScriptsWillReload.Remove(ScriptsWillReloadHandle);
        FileWatcher.Stop();
        SaveDesignValues();
        Inspector.End();
        TearDownPreview();
    }

    void FUIDocumentEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        FAssetEditorTool::Update(UpdateContext);

        if (bExternalChangePending.exchange(false, Atomic::MemoryOrderAcquire))
        {
            if (!bBufferDirty)
            {
                // Someone saved the file in another editor, which is as deliberate an act as saving here.
                bDiskChangedWhileDirty = false;
                LoadFromDisk();
                ReloadDocument(/*bAlwaysReport*/ true);
            }
            else if (!bDiskChangedWhileDirty)
            {
                bDiskChangedWhileDirty = true;
                ImGuiX::Notifications::NotifyWarning("'{0}' changed on disk while it has unsaved edits here. Saving will ask before overwriting.", *VirtualPath);
            }
        }

        if (bNeighborChanged.exchange(false, Atomic::MemoryOrderAcquire))
        {
            ReloadDocument();
        }

        Inspector.Focus.KeptFile = bIsStylesheet || CodeEditor.GetSettings().bReadOnly ? FName() : FName(*VirtualPath);
        Inspector.Begin(*PagePreview);
        FollowSelection();
        WriteEdits();
        if (!ImGui::IsAnyItemActive())
        {
            SaveDesignValues();
        }
        PollDesignActivity();
    }

    void FUIDocumentEditorTool::DrawHelpMenu()
    {
        DrawHelpTextRow("Pages",
            "User interface is written in markup much like HTML and CSS. Documents live as plain .rml files "
            "alongside their .rcss stylesheets, no asset packaging.");
        DrawHelpTextRow("Live preview",
            "The preview follows what you type, before it is saved. A stylesheet is shown on a page that uses it.");
        DrawHelpTextRow("Elements and details",
            "Click something in the preview to find it in the code, or move through the code to find it in the preview. "
            "Classes, styles and attributes changed in Details are written into the code, and undone there with Ctrl+Z.");
        DrawHelpTextRow("Data",
            "Stands in for the game. Fill in shows every part of a page at once, and values typed here are kept with the project.");
        DrawHelpTextRow("Decorators",
            "Backgrounds can be images, sprites, nine-slices, materials and gradients (linear, radial and conic), "
            "several at a time.");
        DrawHelpTextRow("Resolution / Safe Zones",
            "Use the toolbar to lock canvas size to a target resolution. Safe zone overlays help align "
            "controls on TVs / consoles where overscan trims the edges.");
    }

    void FUIDocumentEditorTool::OnSave()
    {
        if (!ToolContext->ConfirmWritable({ FString(*VirtualPath) }, [this] { OnSave(); }))
        {
            return;
        }

        if (!bDiskChangedWhileDirty)
        {
            WriteBufferToDisk();
            return;
        }

        ToolContext->PushModal("File Changed On Disk", ImVec2(520.0f, 0.0f), [this]() -> bool
        {
            ImGui::TextWrapped("'%s' was changed by another program after you started editing it here.", *VirtualPath);
            ImGui::Spacing();
            if (ImGui::Button("Overwrite"))
            {
                bDiskChangedWhileDirty = false;
                WriteBufferToDisk();
                return true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Reload From Disk"))
            {
                bDiskChangedWhileDirty = false;
                LoadFromDisk();
                ReloadDocument(true);
                return true;
            }
            ImGui::SameLine();
            return ImGui::Button("Cancel");
        });
    }

    void FUIDocumentEditorTool::WriteBufferToDisk()
    {
        if (GetDefault<CCodeEditorSettings>()->bTrimTrailingWhitespaceOnSave)
        {
            CodeEditor.TrimTrailingWhitespace();
        }

        const FString Body = CodeEditor.GetText();
        const FStringView View = Body.View();

        if (!VFS::WriteFile(FStringView(*VirtualPath, VirtualPath.Len()), View))
        {
            ImGuiX::Notifications::NotifyError("Failed to save '{0}'.", *VirtualPath);
            return;
        }

        LastSyncedText.assign(*Body, Body.Len());
        bBufferDirty = false;
        ImGuiX::Notifications::NotifySuccess("Saved '{0}'.", *VirtualPath);

        ReloadDocument(/*bAlwaysReport*/ true);
    }

    void FUIDocumentEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const
    {
        ImGui::DockBuilderRemoveNodeChildNodes(InDockspaceID);

        ImGuiID Code = 0;
        ImGuiID Rest = 0;
        ImGui::DockBuilderSplitNode(InDockspaceID, ImGuiDir_Left, 0.38f, &Code, &Rest);
        ImGuiID Side = 0;
        ImGuiID Preview = 0;
        ImGui::DockBuilderSplitNode(Rest, ImGuiDir_Right, 0.36f, &Side, &Preview);
        ImGuiID Lower = 0;
        ImGuiID Upper = 0;
        ImGui::DockBuilderSplitNode(Side, ImGuiDir_Down, 0.55f, &Lower, &Upper);

        const auto Place = [this](FName Window, ImGuiID Node) { ImGui::DockBuilderDockWindow(*GetToolWindowName(*Window), Node); };
        Place(UIDocumentEditorInternal::kCodeWindow, Code);
        Place(UIDocumentEditorInternal::kPreviewWindow, Preview);
        Place(UIDocumentEditorInternal::kElementsWindow, Upper);
        Place(UIDocumentEditorInternal::kDetailsWindow, Lower);
        Place(UIDocumentEditorInternal::kDataWindow, Lower);
        Place(UIDocumentEditorInternal::kProblemsWindow, Lower);
    }

    void FUIDocumentEditorTool::DrawEditorToolbar()
    {
        const CCodeEditorShortcuts& Keys = *GetDefault<CCodeEditorShortcuts>();
        const auto Tool = [](const char* Icon, const char* Meaning)
        {
            const bool bPressed = ImGui::Button(Icon);
            ImGui::SetItemTooltip("%s", Meaning);
            ImGui::SameLine();
            return bPressed;
        };
        const auto Gap = []
        {
            ImGui::TextDisabled("|");
            ImGui::SameLine();
        };
        if (Tool(LE_ICON_FILE_UNDO, "Throw away what is not saved and read the file again"))
        {
            LoadFromDisk();
            ReloadDocument(/*bAlwaysReport*/ true);
        }
        Gap();
        if (Tool(LE_ICON_MAGNIFY, *Format("Find ({}), or find and replace ({})", Keys.Find.GetLabel(), Keys.Replace.GetLabel())))
        {
            CodeEditor.OpenFind(false);
        }
        if (Tool(LE_ICON_FORMAT_LINE_SPACING, *Format("Go to a line ({})", Keys.GoToLine.GetLabel())))
        {
            bRequestOpenGoto = true;
        }
        if (ImGui::Button(LE_ICON_CODE_BRACES " Insert"))
        {
            ImGui::OpenPopup("##rml_snippets");
        }
        ImGuiX::TextTooltip("Put a tag or a rule in at the cursor.");
        DrawSnippetsPopup();

        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_AUTO_FIX))
        {
            ImGui::OpenPopup("##rml_format");
        }
        ImGuiX::TextTooltip("Whitespace and case transforms.");
        DrawFormatPopup();

        ImGui::SameLine();
        Gap();
        if (ImGui::Button(LE_ICON_HELP_CIRCLE))
        {
            ImGui::OpenPopup("##rml_help");
        }
        ImGuiX::TextTooltip("Quick RML / RCSS reference.");
        DrawHelpPopup();

        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_COG))
        {
            ImGui::OpenPopup("##rml_editor_settings");
        }
        ImGui::SetItemTooltip("Settings of the code editor");

        if (ImGui::BeginPopup("##rml_editor_settings"))
        {
            CodeEditorPreferences::DrawQuickSettings(ToolContext);
            ImGui::Separator();
            ImGui::Checkbox("Read-only", &CodeEditor.GetSettings().bReadOnly);
            ImGui::EndPopup();
        }

        if (bRequestOpenGoto)
        {
            ImGui::OpenPopup("##rml_goto_line");
            bRequestOpenGoto = false;
            GotoLineBuffer = CodeEditor.GetCursor().Line + 1;
        }
        DrawGotoLinePopup();
    }

    void FUIDocumentEditorTool::DrawSnippetsPopup()
    {
        if (!ImGui::BeginPopup("##rml_snippets"))
        {
            return;
        }

        auto DrawSection = [this](const char* Title, TSpan<const RmlKnowledge::FRmlNamed> Snippets)
        {
            ImGui::TextDisabled("%s", Title);
            ImGui::Separator();
            for (const RmlKnowledge::FRmlNamed& Snippet : Snippets)
            {
                if (ImGui::MenuItem(Snippet.Name))
                {
                    InsertSnippet(Snippet.Insert);
                }
                ImGui::SetItemTooltip("%s", Snippet.Documentation);
            }
        };
        DrawSection("RML elements", RmlKnowledge::DocumentSnippets());
        ImGui::Spacing();
        DrawSection("RCSS rules", RmlKnowledge::StyleSnippets());

        ImGui::EndPopup();
    }

    void FUIDocumentEditorTool::InsertSnippet(const char* Snippet)
    {
        if (Snippet == nullptr || *Snippet == '\0')
        {
            return;
        }
        CodeEditor.InsertSnippet(Snippet);
    }

    void FUIDocumentEditorTool::DrawFormatPopup()
    {
        if (!ImGui::BeginPopup("##rml_format"))
        {
            return;
        }

        ImGui::TextDisabled("Document");
        ImGui::Separator();
        if (ImGui::MenuItem("Strip trailing whitespace")) CodeEditor.TrimTrailingWhitespace();
        if (ImGui::MenuItem("Tabs to spaces"))            CodeEditor.ConvertIndentation(true);
        if (ImGui::MenuItem("Spaces to tabs"))            CodeEditor.ConvertIndentation(false);

        ImGui::Spacing();
        ImGui::TextDisabled("Lines");
        ImGui::Separator();
        const CCodeEditorShortcuts& Keys = *GetDefault<CCodeEditorShortcuts>();
        if (ImGui::MenuItem("Indent",          *Keys.Indent.GetLabel()))             CodeEditor.Indent();
        if (ImGui::MenuItem("Outdent",         *Keys.Outdent.GetLabel()))            CodeEditor.Outdent();
        if (ImGui::MenuItem("Move up",         *Keys.MoveLinesUp.GetLabel()))        CodeEditor.MoveLines(-1);
        if (ImGui::MenuItem("Move down",       *Keys.MoveLinesDown.GetLabel()))      CodeEditor.MoveLines(1);
        if (ImGui::MenuItem("Duplicate",       *Keys.DuplicateLinesDown.GetLabel())) CodeEditor.DuplicateLines(1);
        if (ImGui::MenuItem("Toggle comment",  *Keys.ToggleLineComment.GetLabel()))  CodeEditor.ToggleLineComment();

        ImGui::Spacing();
        ImGui::TextDisabled("Selection");
        ImGui::Separator();
        ImGui::BeginDisabled(!CodeEditor.HasSelection());
        if (ImGui::MenuItem("To upper case")) CodeEditor.ChangeCase(true);
        if (ImGui::MenuItem("To lower case")) CodeEditor.ChangeCase(false);
        ImGui::EndDisabled();

        ImGui::EndPopup();
    }

    void FUIDocumentEditorTool::DrawGotoLinePopup()
    {
        if (!ImGui::BeginPopup("##rml_goto_line"))
        {
            return;
        }

        ImGui::TextDisabled("Goto line (1 - %d)", CodeEditor.GetLineCount());
        ImGui::Separator();
        ImGui::SetNextItemWidth(160.0f);
        ImGui::SetKeyboardFocusHere();
        const bool bSubmit = ImGui::InputInt("##rml_goto_input", &GotoLineBuffer, 1, 10, ImGuiInputTextFlags_EnterReturnsTrue);

        ImGui::SameLine();
        const bool bGo = ImGui::Button("Go");

        if (bSubmit || bGo)
        {
            const int32 Target = Math::Clamp(GotoLineBuffer, 1, CodeEditor.GetLineCount()) - 1;
            CodeEditor.SetCursor({ Target, 0 });
            CodeEditor.Focus();
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
    }

    void FUIDocumentEditorTool::DrawHelpPopup()
    {
        if (!ImGui::BeginPopup("##rml_help"))
        {
            return;
        }

        ImGui::TextColored(ImVec4(0.6f, 0.85f, 1.0f, 1.0f), "RML / RCSS Quick Reference");
        ImGui::Separator();

        if (ImGui::CollapsingHeader("Editor shortcuts", ImGuiTreeNodeFlags_DefaultOpen))
        {
            if (ImGui::BeginTable("##rml_help_keys", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
            {
                auto Row = [&](const char* Key, const char* Desc)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn(); ImGui::TextColored(ImVec4(0.95f, 0.85f, 0.45f, 1.0f), "%s", Key);
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(Desc);
                };
                Row("Ctrl+S",               "Save");
                Row("Alt+Click",            "Add a cursor");
                Row("Ctrl+Click a color",   "Open the color picker");
                Row("Ctrl+Wheel",           "Zoom the font");
                ImGui::EndTable();
            }
            CodeEditorPreferences::DrawShortcutReference();
        }
        if (ImGui::CollapsingHeader("Preview shortcuts"))
        {
            if (ImGui::BeginTable("##rml_help_preview", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
            {
                auto Row = [&](const char* Key, const char* Desc)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn(); ImGui::TextColored(ImVec4(0.95f, 0.85f, 0.45f, 1.0f), "%s", Key);
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(Desc);
                };
                Row("Ctrl+Wheel",  "Zoom canvas (centered on mouse)");
                Row("Middle-drag", "Pan");
                Row("Double-click","Reset view");
                ImGui::EndTable();
            }
        }
        if (ImGui::CollapsingHeader("RML basics"))
        {
            ImGui::TextWrapped(
                "<rml> is the document root.\n"
                "<head> holds <title>, <style>, <link>; <body> holds visible elements.\n"
                "Inline RCSS goes inside a <style> block; external sheets via:\n"
                "    <link rel=\"stylesheet\" type=\"text/rcss\" href=\"...\"/>\n"
                "Use id=\"\" / class=\"\" to target with selectors. data-model / data-bind\n"
                "drive Rml's data binding system.");
        }
        if (ImGui::CollapsingHeader("RCSS units"))
        {
            ImGui::TextWrapped(
                "px - raw pixels\n"
                "dp - density-independent (scales with DPI slider)\n"
                "%%  - percentage of parent\n"
                "em - relative to current font size\n"
                "vw / vh - viewport width / height percent");
        }
        if (ImGui::CollapsingHeader("Layout, flex"))
        {
            ImGui::TextWrapped(
                "display: flex;\n"
                "flex-direction: row | column;\n"
                "justify-content: flex-start | center | space-between | ...\n"
                "align-items: stretch | center | flex-start | ...\n"
                "gap: 8dp;\n"
                "Children: flex: 1; flex-grow / flex-shrink / flex-basis.");
        }
        if (ImGui::CollapsingHeader("Decorators & font effects"))
        {
            ImGui::TextWrapped(
                "decorator: image( url );\n"
                "decorator: gradient( vertical #1f2a36 #0e1620 );\n"
                "decorator: tiled-box( ... );\n"
                "font-effect: outline(1dp #000);\n"
                "font-effect: shadow(0dp 1dp #000a);\n"
                "font-effect: glow(2dp 0dp 0dp #4af);");
        }
        if (ImGui::CollapsingHeader("Pseudo-classes"))
        {
            ImGui::TextWrapped(
                ":hover :active :focus :checked :disabled\n"
                ":nth-child(n) :first-child :last-child\n"
                "Combine: button:hover.primary { ... }");
        }
        if (ImGui::CollapsingHeader("Color literals"))
        {
            ImGui::TextWrapped(
                "#rgb / #rgba / #rrggbb / #rrggbbaa hex literals, rgba() and named colors.\n"
                "Each shows its color under it. Ctrl+Click one to open the color picker.");
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextDisabled("The preview reloads shortly after you stop typing.");
        ImGui::EndPopup();
    }

    void FUIDocumentEditorTool::HandleEditorShortcuts()
    {
        if (GetDefault<CCodeEditorShortcuts>()->GoToLine.IsPressed(0, ImGuiInputFlags_RouteAlways))
        {
            bRequestOpenGoto = true;
        }
    }

    void FUIDocumentEditorTool::DrawEditorStatusBar()
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(20, 20, 25, 200));
        if (ImGui::BeginChild("##rml_editor_status", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding))
        {
            const FCodeEditorSettings& Editor = CodeEditor.GetSettings();
            const FCodePosition Pos = CodeEditor.GetCursor();
            const int32 Column = CodeText::VisualColumn(CodeEditor.GetDocument().GetLineView(Pos.Line), Pos.Column, Editor.TabSize);
            const int LineCount = CodeEditor.GetLineCount();
            const size_t Bytes = CodeEditor.GetDocument().GetByteSize();

            const int32 Errors = int32(Algo::CountIf(Problems, [](const FUIDiagnostic& Problem) { return Problem.bError; }));
            const int32 Warnings = Problems.Num() - Errors;
            if (!Problems.IsEmpty())
            {
                const ImVec4 Color = Errors > 0 ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.95f, 0.8f, 0.4f, 1.0f);
                ImGui::TextColored(Color, "%s %d  %s %d", LE_ICON_CLOSE_CIRCLE_OUTLINE, Errors, LE_ICON_ALERT_OUTLINE, Warnings);
                ImGui::SetItemTooltip("Errors and warnings. Click to see them.");
                if (ImGui::IsItemClicked())
                {
                    ImGui::SetWindowFocus(*GetToolWindowName(*FName(UIDocumentEditorInternal::kProblemsWindow)));
                }
                ImGui::SameLine(0, 20);
            }

            ImGui::Text("Ln %d, Col %d", Pos.Line + 1, Column + 1);

            if (CodeEditor.HasSelection())
            {
                const FCodeRange Selection = CodeEditor.GetSelection();
                const int32 SelectionLines = Selection.End.Line - Selection.Start.Line + 1;
                ImGui::SameLine(0, 12);
                ImGui::TextColored(ImVec4(0.85f, 0.75f, 0.45f, 1.0f), "(sel %d chars / %d lines)", CodeEditor.GetSelectedText().Len(), SelectionLines);
            }
            if (CodeEditor.GetCursorCount() > 1)
            {
                ImGui::SameLine(0, 12);
                ImGui::TextColored(ImVec4(0.85f, 0.75f, 0.45f, 1.0f), "%d cursors", CodeEditor.GetCursorCount());
            }

            ImGui::SameLine(0, 20);
            ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.65f, 1.0f), "%d lines", LineCount);
            ImGui::SameLine(0, 20);
            ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.65f, 1.0f), "%s", *ImGuiX::FormatSize(Bytes));

            ImGui::SameLine(0, 20);
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.55f, 1.0f), "%s", *FString(Language.GetName()));

            ImGui::SameLine(0, 20);
            ImGui::TextColored(ImVec4(0.55f, 0.65f, 0.85f, 1.0f), "%s : %d",
                Editor.bInsertSpaces ? "Spaces" : "Tabs", Editor.TabSize);
            ImGuiX::TextTooltip("Indent mode and tab size. Toggle in Settings.");

            if (Editor.bReadOnly)
            {
                ImGui::SameLine(0, 20);
                ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.25f, 1.0f), "READ-ONLY");
            }

            if (bBufferDirty)
            {
                ImGui::SameLine(0, 20);
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "not saved");
            }
            ImGui::SameLine(0, 20);
            ImGui::TextDisabled("%s", *VirtualPath);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }


    void FUIDocumentEditorTool::DrawPreviewToolbar()
    {
        const float LetterWidth = ImGui::GetFontSize() * 0.55f;
        const auto Next = [](float Width)
        {
            ImGui::SameLine();
            if (ImGui::GetContentRegionAvail().x < Width)
            {
                ImGui::NewLine();
            }
        };
        if (ImGui::RadioButton("Select", bSelecting))
        {
            bSelecting = true;
        }
        ImGui::SetItemTooltip("A click finds the element in the code, a double click goes there. Clicking the same place again takes what is behind it.");
        ImGui::SameLine();
        if (ImGui::RadioButton("Use", !bSelecting))
        {
            bSelecting = false;
        }
        ImGui::SetItemTooltip("Clicks press the buttons of the page, the way they would in the game.");

        if (bIsStylesheet)
        {
            Next(LetterWidth * 22.0f);
            ImGui::SetNextItemWidth(LetterWidth * 22.0f);
            if (ImGui::BeginCombo("##ShownOn", ShownPage.IsEmpty() ? "Sample" : VFS::FileName(ShownPage).GetData()))
            {
                const auto Choice = [this](const char* Label, const FString& Page)
                {
                    if (ImGui::Selectable(Label, Page == ShownPage))
                    {
                        SaveDesignValues();
                        ShownPage = Page;
                        LoadDesignValues();
                        ReloadDocument();
                    }
                };
                for (const FString& Page : PagesUsingSheet)
                {
                    Choice(VFS::FileName(Page).GetData(), Page);
                }
                Choice("Sample", FString());
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("What the sheet is shown on. Pages next to it that link it are listed.");
        }

        Next(LetterWidth * 18.0f);
        ImGui::SetNextItemWidth(LetterWidth * 18.0f);
        const char* Items[IM_ARRAYSIZE(UIDocumentEditorInternal::ResolutionPresets)];
        for (int i = 0; i < IM_ARRAYSIZE(UIDocumentEditorInternal::ResolutionPresets); ++i) Items[i] = UIDocumentEditorInternal::ResolutionPresets[i].Label;

        if (ImGui::Combo("##rml_resolution", &ResolutionPreset, Items, IM_ARRAYSIZE(Items)))
        {
            if (ResolutionPreset != UIDocumentEditorInternal::CustomPresetIndex)
            {
                CanvasWidth = UIDocumentEditorInternal::ResolutionPresets[ResolutionPreset].Width;
                CanvasHeight = UIDocumentEditorInternal::ResolutionPresets[ResolutionPreset].Height;
            }
        }
        ImGuiX::TextTooltip("Render canvas resolution. The preview pane scales the canvas to fit; use View Zoom for 1:1 inspection.");

        if (ResolutionPreset == UIDocumentEditorInternal::CustomPresetIndex)
        {
            ImGui::SameLine();
            int W = (int)CanvasWidth, H = (int)CanvasHeight;
            ImGui::SetNextItemWidth(70.0f);
            if (ImGuiX::DragInt("##rml_w", &W, 4.0f, 16, 7680, "W %d")) CanvasWidth  = (uint32)Math::Max(16, W);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70.0f);
            if (ImGuiX::DragInt("##rml_h", &H, 4.0f, 16, 4320, "H %d")) CanvasHeight = (uint32)Math::Max(16, H);
        }

        // Only meaningful when both dimensions are set.
        if (CanvasWidth > 0 && CanvasHeight > 0)
        {
            ImGui::SameLine();
            if (ImGui::SmallButton(LE_ICON_PHONE_ROTATE_PORTRAIT "##rml_swap"))
            {
                Memory::Swap(CanvasWidth, CanvasHeight);
                ResolutionPreset = UIDocumentEditorInternal::CustomPresetIndex;
            }
            ImGuiX::TextTooltip("Swap width and height (portrait/landscape).");
        }

        Next(LetterWidth * 14.0f);
        ImGui::SetNextItemWidth(LetterWidth * 12.0f);
        ImGuiX::SliderFloat("##rml_view", &ViewZoom, 0.1f, 4.0f, "%.2fx");
        ImGuiX::TextTooltip("Zoom. Ctrl+wheel does the same, and dragging with the middle button moves the view.");
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_FIT_TO_PAGE_OUTLINE))
        {
            ViewZoom = 1.0f;
            ViewPan = ImVec2(0, 0);
        }
        ImGui::SetItemTooltip("Fit the page into the pane");

        Next(LetterWidth * 22.0f);
        if (ImGui::Button(LE_ICON_REFRESH))
        {
            ReloadDocument(/*bAlwaysReport*/ true);
        }
        ImGui::SetItemTooltip("Load the page again");
        ImGui::SameLine();
        ImGui::Checkbox("Auto", &bAutoReload);
        ImGui::SetItemTooltip("Loads the page again shortly after you stop typing.");
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_EYE_SETTINGS))
        {
            ImGui::OpenPopup("##rml_view_popup");
        }
        ImGui::SetItemTooltip("What is drawn around and over the page");
        DrawPreviewViewPopup();
    }

    void FUIDocumentEditorTool::DrawPreviewViewPopup()
    {
        if (!ImGui::BeginPopup("##rml_view_popup"))
        {
            return;
        }
        Inspector.DrawMarkSwitches();
        ImGui::Separator();
        int Mode = (int)BgMode;
        const char* Modes[] = { "Checker", "Solid", "Transparent" };
        if (ImGui::Combo("Background", &Mode, Modes, IM_ARRAYSIZE(Modes)))
        {
            BgMode = (EBgMode)Mode;
        }
        if (BgMode == EBgMode::Solid)
        {
            ImGui::ColorEdit4("Color", &BgColor.x, ImGuiColorEditFlags_NoInputs);
        }
        ImGui::Checkbox("Grid", &bShowGrid);
        if (bShowGrid)
        {
            ImGuiX::DragFloat("Grid size", &GridSize, 1.0f, 4.0f, 512.0f, "%.0fpx");
            ImGui::ColorEdit4("Grid color", &GridColor.x, ImGuiColorEditFlags_NoInputs);
        }
        ImGui::Checkbox("Safe zones", &bShowSafeZones);
        ImGui::SetItemTooltip("The inner one is for text, the outer one for anything to press. Televisions may cut off the rest.");
        if (bShowSafeZones)
        {
            ImGuiX::SliderFloat("Outer", &SafeZoneAction, 0.50f, 1.0f, "%.2f");
            ImGuiX::SliderFloat("Inner", &SafeZoneTitle, 0.50f, 1.0f, "%.2f");
            ImGui::ColorEdit4("Zone color", &SafeZoneColor.x, ImGuiColorEditFlags_NoInputs);
        }
        ImGui::Checkbox("Rulers", &bShowRulers);
        ImGui::Separator();
        ImGui::Checkbox("Scale like the game", &bAutoDpi);
        ImGui::SetItemTooltip("Makes a dp as large as it is in the game, the height of the page through 1080.");
        ImGui::BeginDisabled(bAutoDpi);
        if (ImGuiX::SliderFloat("Pixels per dp", &PreviewDpiScale, 0.25f, 4.0f, "%.2f"))
        {
            PagePreview->SetScale(PreviewDpiScale);
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }

    void FUIDocumentEditorTool::DrawPreviewCanvas()
    {
        const ImVec2 Pane = ImGui::GetContentRegionAvail();
        if (Pane.x < 16.0f || Pane.y < 16.0f)
        {
            return;
        }

        // Scrollable / pan child for the canvas.
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(18, 18, 22, 255));
        ImGui::BeginChild("##rml_canvas_view", ImVec2(0, 0), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollWithMouse);

        const ImVec2 PaneMin = ImGui::GetWindowPos();
        const ImVec2 PaneSize = ImGui::GetWindowSize();
        ImDrawList* DL = ImGui::GetWindowDrawList();

        if (ImGui::IsWindowHovered())
        {
            ImGuiIO& Io = ImGui::GetIO();
            if (Io.KeyCtrl && Io.MouseWheel != 0.0f)
            {
                const float Old = ViewZoom;
                ViewZoom = Math::Clamp(ViewZoom * (1.0f + Io.MouseWheel * 0.1f), 0.1f, 8.0f);
                // Pan-correct so zoom is centered on the mouse cursor.
                const ImVec2 Mouse = Io.MousePos;
                const ImVec2 Center(PaneMin.x + PaneSize.x * 0.5f, PaneMin.y + PaneSize.y * 0.5f);
                ViewPan.x = (ViewPan.x - (Mouse.x - Center.x)) * (ViewZoom / Old) + (Mouse.x - Center.x);
                ViewPan.y = (ViewPan.y - (Mouse.y - Center.y)) * (ViewZoom / Old) + (Mouse.y - Center.y);
            }
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
            {
                const ImVec2 D = Io.MouseDelta;
                ViewPan.x += D.x;
                ViewPan.y += D.y;
            }
        }

        // Zero by zero means fit to pane, which adopts the pane's own aspect and never letterboxes.
        const uint32 EffW = (CanvasWidth  != 0 && CanvasHeight != 0) ? CanvasWidth  : (uint32)Math::Max(16.0f, PaneSize.x);
        const uint32 EffH = (CanvasWidth  != 0 && CanvasHeight != 0) ? CanvasHeight : (uint32)Math::Max(16.0f, PaneSize.y);

        // Fit the canvas inside the pane at View=1.0, then scale by ViewZoom.
        const float CanvasAspect = float(EffW) / float(EffH);
        const float PaneAspect   = PaneSize.x / Math::Max(1.0f, PaneSize.y);
        ImVec2 FitSize;
        if (CanvasAspect > PaneAspect)
        {
            FitSize.x = PaneSize.x;
            FitSize.y = PaneSize.x / CanvasAspect;
        }
        else
        {
            FitSize.y = PaneSize.y;
            FitSize.x = PaneSize.y * CanvasAspect;
        }

        // Rasterize at the size we DISPLAY at, so one context pixel is one screen pixel and never resamples.
        const float WantW = Math::Max(16.0f, std::floor(FitSize.x * ViewZoom));
        const float WantH = Math::Max(16.0f, std::floor(FitSize.y * ViewZoom));

        // Applied as ONE factor so the aspect is preserved, since clamping axes apart would stretch.
        const float MaxRasterW = Math::Min(4096.0f, Math::Max(PaneSize.x * 2.0f, 512.0f));
        const float MaxRasterH = Math::Min(4096.0f, Math::Max(PaneSize.y * 2.0f, 512.0f));
        const float Shrink     = Math::Min(1.0f, Math::Min(MaxRasterW / WantW, MaxRasterH / WantH));

        const int CanvasPxW = (int)Math::Max(16.0f, std::floor(WantW * Shrink));
        const int CanvasPxH = (int)Math::Max(16.0f, std::floor(WantH * Shrink));

        EnsurePreviewTarget((uint32)CanvasPxW, (uint32)CanvasPxH);

        // Keyed off the DISPLAYED height, which is what makes dp content occupy the right fraction.
        if (bAutoDpi && PreviewHeight > 0)
        {
            const float AutoDpi = Math::Clamp(float(PreviewHeight) / 1080.0f, 0.25f, 4.0f);
            if (std::abs(AutoDpi - PreviewDpiScale) > 0.001f)
            {
                PreviewDpiScale = AutoDpi;
                PagePreview->SetScale(PreviewDpiScale);
            }
        }

        if (!PreviewTarget.IsValid())
        {
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::TextDisabled("Preview unavailable.");
            return;
        }

        PagePreview->SetTarget(PreviewTarget.Texture, FUIntVector2(PreviewWidth, PreviewHeight));

        // Unclamped the display rect IS the raster, and clamped the smaller raster scales up into it.
        const ImVec2 CanvasSize = (Shrink >= 1.0f)
            ? ImVec2((float)CanvasPxW, (float)CanvasPxH)
            : ImVec2(WantW, WantH);
        const ImVec2 PaneCenter(PaneMin.x + PaneSize.x * 0.5f, PaneMin.y + PaneSize.y * 0.5f);
        // Texel centers must land on pixel centers, or a half-pixel offset blurs text just as badly.
        const ImVec2 CanvasMin(
            std::floor(PaneCenter.x - CanvasSize.x * 0.5f + ViewPan.x),
            std::floor(PaneCenter.y - CanvasSize.y * 0.5f + ViewPan.y));
        const ImVec2 CanvasMax(CanvasMin.x + CanvasSize.x, CanvasMin.y + CanvasSize.y);

        if (BgMode == EBgMode::Checker)
        {
            const float Cell = 12.0f;
            const ImU32 A = IM_COL32(48, 48, 52, 255);
            const ImU32 B = IM_COL32(36, 36, 40, 255);
            // Clip to canvas rect.
            DL->PushClipRect(CanvasMin, CanvasMax, true);
            for (float y = CanvasMin.y; y < CanvasMax.y; y += Cell)
            {
                for (float x = CanvasMin.x; x < CanvasMax.x; x += Cell)
                {
                    const bool Even = (int((x - CanvasMin.x) / Cell) + int((y - CanvasMin.y) / Cell)) & 1;
                    DL->AddRectFilled(ImVec2(x, y), ImVec2(x + Cell, y + Cell), Even ? A : B);
                }
            }
            DL->PopClipRect();
        }
        else if (BgMode == EBgMode::Solid)
        {
            DL->AddRectFilled(CanvasMin, CanvasMax, EditorColors::U32(BgColor));
        }
        // Transparent, draw nothing, the pane background shows through.

        // The texture is padded up to a block so a resize drag reuses one allocation.
        const ImTextureID Tex = (ImTextureID)(uint64)PreviewTarget.SampledSlot;
        const ImVec2 Uv1(
            float(PreviewWidth)  / float(Math::Max(1u, PreviewRTWidth)),
            float(PreviewHeight) / float(Math::Max(1u, PreviewRTHeight)));
        DL->AddImage(Tex, CanvasMin, CanvasMax, ImVec2(0.0f, 0.0f), Uv1);
        DL->AddRect(CanvasMin, CanvasMax, IM_COL32(80, 80, 95, 255), 0.0f, 1.0f, 0);

        // The preview is only a texture, so scrollbars and hover states are dead until input is forwarded.
        {
            ImGuiIO& InputIo = ImGui::GetIO();
            const bool bOverCanvas = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)
                && ImGui::IsMouseHoveringRect(CanvasMin, CanvasMax);

            if (bOverCanvas && !InputIo.KeyCtrl)
            {
                const float CanvasScale = (CanvasSize.x > 0.0f) ? (float(PreviewWidth) / CanvasSize.x) : 1.0f;
                const FVector2 Local(
                    (InputIo.MousePos.x - CanvasMin.x) * CanvasScale,
                    (InputIo.MousePos.y - CanvasMin.y) * CanvasScale);

                const bool bLeft  = !bSelecting && ImGui::IsMouseDown(ImGuiMouseButton_Left);
                const bool bRight = !bSelecting && ImGui::IsMouseDown(ImGuiMouseButton_Right);

                PagePreview->MoveMouse(Local, InputIo.MouseWheel, bLeft, bRight);
                ImGui::SetMouseCursor(UIDocumentEditorInternal::ToImGuiCursor(Global::GEngine->GetUserInterface()->GetCursor(*PagePreview)));
                bPreviewHovered = true;

                // Consumed here, or the pane scrolls behind the document.
                InputIo.MouseWheel = 0.0f;
            }
            else if (bPreviewHovered)
            {
                PagePreview->LeaveMouse();
                bPreviewHovered = false;
            }
        }

        // 1.0 by construction, but kept computed so the overlay math holds if the two ever diverge.
        const float ScalePx = CanvasSize.x / float(Math::Max(1u, PreviewWidth));

        if (bShowGrid && GridSize > 0.0f)
        {
            const ImU32 GridU = EditorColors::U32(GridColor);
            const float Step = GridSize * ScalePx;
            DL->PushClipRect(CanvasMin, CanvasMax, true);
            for (float x = CanvasMin.x + Step; x < CanvasMax.x; x += Step)
            {
                DL->AddLine(ImVec2(x, CanvasMin.y), ImVec2(x, CanvasMax.y), GridU);
            }
            for (float y = CanvasMin.y + Step; y < CanvasMax.y; y += Step)
            {
                DL->AddLine(ImVec2(CanvasMin.x, y), ImVec2(CanvasMax.x, y), GridU);
            }
            DL->PopClipRect();
        }

        if (bShowSafeZones)
        {
            const ImU32 SafeU = EditorColors::U32(SafeZoneColor);
            auto DrawSafe = [&](float Frac)
            {
                const ImVec2 Sz(CanvasSize.x * Frac, CanvasSize.y * Frac);
                const ImVec2 A(CanvasMin.x + (CanvasSize.x - Sz.x) * 0.5f,
                               CanvasMin.y + (CanvasSize.y - Sz.y) * 0.5f);
                const ImVec2 B(A.x + Sz.x, A.y + Sz.y);
                DL->AddRect(A, B, SafeU, 0.0f, 1.5f, 0);
            };
            DrawSafe(SafeZoneAction);
            DrawSafe(SafeZoneTitle);
        }

        if (bShowRulers)
        {
            // Tick marks every 100 canvas px along top + left edges.
            const ImU32 RU = IM_COL32(180, 180, 200, 200);
            DL->PushClipRect(PaneMin, ImVec2(PaneMin.x + PaneSize.x, PaneMin.y + PaneSize.y), true);
            const float TickStep = 100.0f * ScalePx;
            for (float x = CanvasMin.x; x <= CanvasMax.x; x += TickStep)
            {
                DL->AddLine(ImVec2(x, CanvasMin.y - 6.0f), ImVec2(x, CanvasMin.y), RU);
            }
            for (float y = CanvasMin.y; y <= CanvasMax.y; y += TickStep)
            {
                DL->AddLine(ImVec2(CanvasMin.x - 6.0f, y), ImVec2(CanvasMin.x, y), RU);
            }
            DL->PopClipRect();
        }

        const bool bPointing = bSelecting && !ImGui::GetIO().KeyCtrl && ImGui::IsWindowHovered();
        Inspector.SetPicking(bPointing);
        Inspector.DrawMarks(*DL, nullptr, FVector2(CanvasMin.x, CanvasMin.y), FVector2(CanvasSize.x, CanvasSize.y), bPointing && ImGui::IsMouseHoveringRect(CanvasMin, CanvasMax));
        if (bPointing && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            CodeEditor.Focus();
        }

        // On the right, since the name of a marked element goes to the lower left.
        const FString Sizes = Format("{} x {}, drawn at {} x {}, 1dp is {:.2f}px", EffW, EffH, PreviewWidth, PreviewHeight, PreviewDpiScale);
        DL->AddText(ImVec2(PaneMin.x + PaneSize.x - ImGui::CalcTextSize(*Sizes).x - 8.0f, PaneMin.y + PaneSize.y - ImGui::GetTextLineHeightWithSpacing()), IM_COL32(170, 170, 190, 220), *Sizes);

        ImGui::EndChild();
        ImGui::PopStyleColor();
    }


    void FUIDocumentEditorTool::LoadFromDisk()
    {
        FString Body;
        if (!VFS::ReadFile(Body, FStringView(*VirtualPath, VirtualPath.Len())))
        {
            LOG_WARN("[UIDocumentEditor] Could not read '{}'.", *VirtualPath);
            CodeEditor.SetText("");
            LastSyncedText.clear();
            bBufferDirty = false;
            return;
        }

        // Skipping SetText when disk matches preserves cursor, selection, scroll and undo.
        if (static_cast<size_t>(Body.Len()) == LastSyncedText.size()
            && Memory::Memcmp(Body.GetData(), LastSyncedText.data(), Body.Len()) == 0)
        {
            bBufferDirty = false;
            return;
        }

        CodeEditor.SetText(Body.View());
        LastSyncedText.assign(*Body, Body.Len());
        bBufferDirty = false;
    }

    void FUIDocumentEditorTool::ReloadDocument(bool bAlwaysReport)
    {
        const FString Text = CodeEditor.GetText();
        LastSyncedText.assign(*Text, Text.Len());
        ShownVersion = CodeEditor.GetVersion();
        Problems.Reset();

        if (LastSyncedText.empty())
        {
            PagePreview->ClearPage();
            MarkProblems();
            return;
        }

        // A sheet has nothing to show by itself.
        FString Page;
        if (!ShownPage.IsEmpty() && !VFS::ReadFile(Page, ShownPage))
        {
            ShownPage.Reset();
        }
        std::string Body = !bIsStylesheet ? LastSyncedText : ShownPage.IsEmpty() ? UIDocumentEditorInternal::BuildStylesheetSpecimen(LastSyncedText) : std::string(*Page, Page.Len());

        // The stand-in models have to exist before the page, which looks for them while it loads.
        RefreshDesignModels(Body);

        TVector<FUIDiagnostic> Found;
        const FUIUnsavedSheet Sheet{ VirtualPath, Text };
        const bool bOnPage = !ShownPage.IsEmpty();
        const bool bLoaded = PagePreview->ShowPage(FStringView(Body.data(), IntCastChecked<int32>(Body.size())), GetShownPath(), Found, TSpan<const FUIUnsavedSheet>(&Sheet, bOnPage ? 1 : 0));
        for (FUIDiagnostic& Problem : Found)
        {
            NoteProblem(Move(Problem));
        }
        MarkProblems();
        RestoreSelection(std::exchange(ShownText, Move(Body)));
        if (bAlwaysReport || !bLoaded)
        {
            ReportReload(bLoaded);
        }
    }

    void FUIDocumentEditorTool::NoteProblem(FUIDiagnostic Problem)
    {
        // The sample around a sheet starts a line above it.
        if (bIsStylesheet && ShownPage.IsEmpty() && Problem.Line > 0)
        {
            constexpr int32 kLinesBefore = 2;
            Problem.Line = Math::Max(1, Problem.Line - kLinesBefore);
        }
        // The list says where it is already.
        for (const char* Between : { " on ", " at " })
        {
            const FString Place = Format("{}{}:", Between, Problem.Path);
            if (const int32 At = Problem.Message.Find(Place.View()); At > 0)
            {
                Problem.Message = Problem.Message.Left(At);
            }
        }
        const bool bKnown = Algo::AnyOf(Problems, [&](const FUIDiagnostic& Each) { return Each.Line == Problem.Line && Each.Path == Problem.Path && Each.Message == Problem.Message; });
        if (!bKnown)
        {
            Problems.Add(Move(Problem));
        }
    }

    void FUIDocumentEditorTool::ReportReload(bool bLoaded) const
    {
        const FStringView Name = VFS::FileName(VirtualPath);
        const int32 Errors = int32(Algo::CountIf(Problems, [](const FUIDiagnostic& Problem) { return Problem.bError; }));
        if (!bLoaded)
        {
            ImGuiX::Notifications::NotifyError("{} cannot be shown. {}", Name, Problems.IsEmpty() ? FStringView() : Problems[0].Message.View());
        }
        else if (Errors > 0)
        {
            ImGuiX::Notifications::NotifyError("{} has {} {}, listed under Problems.", Name, Errors, Errors == 1 ? "error" : "errors");
        }
        else if (!Problems.IsEmpty())
        {
            ImGuiX::Notifications::NotifyWarning("{} has {} {}, listed under Problems.", Name, Problems.Num(), Problems.Num() == 1 ? "warning" : "warnings");
        }
        else
        {
            ImGuiX::Notifications::NotifySuccess("{} has no problems.", Name);
        }
    }

    void FUIDocumentEditorTool::FindPagesUsingSheet()
    {
        PagesUsingSheet.Reset();
        const FStringView Name = VFS::FileName(VirtualPath);
        VFS::RecursiveDirectoryIterator(ParentDir, [&](const VFS::FFileInfo& Info)
        {
            const FStringView Path(*Info.VirtualPath, Info.VirtualPath.Len());
            FString Text;
            if (Path.EndsWith(".rml") && VFS::ReadFile(Text, Path) && Text.Contains(Name))
            {
                PagesUsingSheet.Add(FString(Path));
            }
        });
        Algo::Sort(PagesUsingSheet);
    }

    void FUIDocumentEditorTool::EnsurePreviewTarget(uint32 Width, uint32 Height)
    {
        if (Width == 0 || Height == 0)
        {
            return;
        }

        // Only the texture is quantized, so a resize or zoom drag still reuses one allocation.
        PreviewWidth  = Width;
        PreviewHeight = Height;

        constexpr uint32 Block = 64u;
        const uint32 RTWidth  = ((Width  + Block - 1) / Block) * Block;
        const uint32 RTHeight = ((Height + Block - 1) / Block) * Block;

        if (PreviewTarget.IsValid() && PreviewRTWidth == RTWidth && PreviewRTHeight == RTHeight)
        {
            return;
        }

        if (PreviewTarget.IsValid())
        {
            RHI::Textures::Release(PreviewTarget);
        }

        PreviewTarget = RHI::Textures::Create(RHI::FManagedTextureDesc
        {
            .Width  = RTWidth,
            .Height = RTHeight,
            .Format = EFormat::RGBA8_UNORM,
            .bRenderTarget = true,
            .DebugName = "UI.Preview",
        });
        PreviewRTWidth  = RTWidth;
        PreviewRTHeight = RTHeight;

        // The content is unchanged on a resize, and the context reflows to the new size automatically.
    }

    void FUIDocumentEditorTool::TearDownPreview()
    {
        PagePreview.Reset();
        DesignStructModels.Reset();
        DesignStructs.Reset();

        if (PreviewTarget.IsValid())
        {
            RHI::Textures::Release(PreviewTarget);
        }
        PreviewWidth = 0;
        PreviewHeight = 0;
        PreviewRTWidth = 0;
        PreviewRTHeight = 0;
    }

    void FUIDocumentEditorTool::StartWatching()
    {
        if (ParentDir.IsEmpty())
        {
            return;
        }

        FFixedString DiskParentDir;
        const FStringView TargetVirtual(*VirtualPath, VirtualPath.Len());
        VFS::DirectoryIterator(FStringView(*ParentDir, ParentDir.Len()),
            [&](const VFS::FFileInfo& Info)
            {
                if (!DiskParentDir.IsEmpty())
                {
                    return;
                }
                if (FStringView(*Info.VirtualPath, Info.VirtualPath.Len()) != TargetVirtual)
                {
                    return;
                }
                FStringView Source(*Info.PathSource, Info.PathSource.Len());
                const int32 Slash = Source.FindLastOf('/');
                const int32 BackSlash = Source.FindLastOf('\\');
                int32 Cut = Constants::kIndexNone;
                if (Slash != Constants::kIndexNone)
                {
                    Cut = Slash;
                }
                if (BackSlash != Constants::kIndexNone && (Cut == Constants::kIndexNone || BackSlash > Cut))
                {
                    Cut = BackSlash;
                }
                if (Cut == Constants::kIndexNone)
                {
                    return;
                }
                DiskParentDir = FStringView(Source.GetData(), Cut);
            });

        if (DiskParentDir.IsEmpty())
        {
            return;
        }

        const FStringView FileNameView = VFS::FileName(TargetVirtual);
        const FString FileName(FileNameView.GetData(), FileNameView.Len());

        FileWatcher.Watch(DiskParentDir, [this, FileName](const FFileEvent& Event)
        {
            if (Event.Action != EFileAction::Modified && Event.Action != EFileAction::Added)
            {
                return;
            }

            const FStringView EventPath(*Event.Path, Event.Path.Len());
            if (EventPath.EndsWith(FileName.View()))
            {
                bExternalChangePending.store(true, Atomic::MemoryOrderRelease);
            }
            else if (EventPath.EndsWith(".rml"))
            {
                bNeighborChanged.store(true, Atomic::MemoryOrderRelease);
            }
        }, false);
    }
}
