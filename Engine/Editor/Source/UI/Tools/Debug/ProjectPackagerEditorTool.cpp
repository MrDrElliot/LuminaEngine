#include "ProjectPackagerEditorTool.h"

#include "Assets/AssetRegistry/CookRoot.h"
#include "Config/EngineSettings.h"
#include "Containers/StringFormat.h"
#include "Cooker/PackageJob.h"
#include "Core/Engine/Engine.h"
#include "LuminaEditor.h"
#include "Platform/Process/PlatformProcess.h"
#include "UI/Tools/EditorToolContext.h"

namespace Lumina
{
    namespace
    {
        constexpr ImVec4 kRunningColor(0.95f, 0.75f, 0.25f, 1.0f);
        constexpr ImVec4 kErrorColor(1.00f, 0.40f, 0.40f, 1.0f);
        constexpr ImVec4 kWarningColor(1.00f, 0.78f, 0.35f, 1.0f);
        constexpr ImVec4 kSuccessColor(0.45f, 1.00f, 0.55f, 1.0f);

        ImVec4 ColorOf(const FPackageLine& Line)
        {
            constexpr ImVec4 kPlainColor(0.85f, 0.85f, 0.88f, 1.0f);
            constexpr ImVec4 kCookedColor(0.65f, 0.82f, 0.55f, 1.0f);
            constexpr ImVec4 kToolOutputColor(0.55f, 0.65f, 0.80f, 1.0f);
            switch (Line.Kind)
            {
                case EPackageLineKind::Error:   return kErrorColor;
                case EPackageLineKind::Warning: return kWarningColor;
                case EPackageLineKind::Info:    break;
            }
            const FStringView Text = Line.Text;
            return Text.StartsWith("  +") ? kCookedColor : Text.StartsWith("  |") ? kToolOutputColor : kPlainColor;
        }

        // A list of paths with buttons to pick another and to remove the selected one. A null filter picks folders.
        void DrawPathList(const char* Label, const char* PickerTitle, const char* Filter, const FString& StartIn, TVector<FString>& Paths, int32& Selected)
        {
            ImGui::PushID(Label);
            ImGui::TextDisabled("%s", Label);
            if (ImGui::BeginListBox("##paths", ImVec2(-1, 80)))
            {
                for (int32 i = 0; i < Paths.Num(); ++i)
                {
                    if (ImGui::Selectable(*Paths[i], Selected == i))
                    {
                        Selected = i;
                    }
                }
                ImGui::EndListBox();
            }
            if (ImGui::Button(LE_ICON_PLUS " Add..."))
            {
                FFixedString Picked;
                if (Platform::OpenFileDialogue(Picked, PickerTitle, Filter, *StartIn))
                {
                    Paths.Emplace(*Picked, Picked.Len());
                }
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!Paths.IsValidIndex(Selected));
            if (ImGui::Button(LE_ICON_MINUS " Remove"))
            {
                Paths.RemoveAt(Selected);
                Selected = -1;
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
    }

    void FProjectPackagerEditorTool::OnInitialize()
    {
        CreateToolWindow("Package Project", [this](bool bIsFocused)
        {
            DrawWindow(bIsFocused);
        });
    }

    void FProjectPackagerEditorTool::DrawHelpMenu()
    {
        DrawHelpTextRow("What gets packaged",
            "Everything the cook roots reach (the project's, each enabled plugin's, and every asset in a "
            "REFLECT(Group = ...) class), plus assets named in C# and UI files. Editor-only data is left out.");
        DrawHelpTextRow("Steps",
            "The C++ builds first, so a compile error shows up before the cook. Then the assets are cooked, the files are "
            "put together, and the game is started once to check that it loads its startup map.");
        DrawHelpTextRow("While it runs",
            "A process of its own makes the package from what is saved on disk, so you can keep working here, or close "
            "this window. The build tool makes the same package with LuminaBuild PackageGame.");
        DrawHelpTextRow("Cook Only",
            "Writes just the .pak files, which is quicker when only assets changed since the last full package.");
        DrawHelpTextRow("Chunks",
            "Assets go to the chunk their cook root names, and to Main otherwise. Main is <name>.pak and each other "
            "chunk <name>-<chunk>.pak, all in <name>_Data, where the game mounts every pak it finds.");
        DrawHelpTextRow("Repeat cooks",
            "Cooked assets are kept in the engine's Intermediates/DerivedData, so unchanged ones are not cooked again.");
        DrawHelpTextRow("Configurations",
            "Shipping is optimized and has no debug overhead. Development keeps asserts and the profiler. Debug is unoptimized.");
        DrawHelpTextRow("Extras",
            "Files and folders the game finds under /Extras/, whether or not an asset refers to them.");
    }

    void FProjectPackagerEditorTool::Start(bool bBuildExecutable)
    {
        FPackageBuildOptions Run = Options;
        Run.bBuildExecutable = bBuildExecutable;
        StartError.Reset();
        Global::GEditorEngine->GetPackageJob().Start(Move(Run), StartError);
    }

    void FProjectPackagerEditorTool::DrawWindow(bool bIsFocused)
    {
        if (Global::GEngine == nullptr || Global::GEngine->GetProjectName().IsEmpty())
        {
            ImGui::TextDisabled("No project loaded.");
            return;
        }

        DrawProject();
        ImGui::SeparatorText("Options");
        DrawOptions();
        ImGui::Separator();
        DrawActions();
        DrawChunks();
        DrawLog();
    }

    void FProjectPackagerEditorTool::DrawProject()
    {
        ImGui::Text("Project:    %s", *FString(Global::GEngine->GetProjectName()));

        const TVector<FCookRoot> Roots = Global::GEngine->GetCookRoots();
        ImGui::TextColored(Roots.IsEmpty() ? kWarningColor : ImGui::GetStyleColorVec4(ImGuiCol_Text), "Cook Roots: %d", Roots.Num());
        ImGui::SameLine();
        if (ImGui::SmallButton(LE_ICON_COG " Edit"))
        {
            ToolContext->OpenSettings(CProjectSettings::StaticClass(), "Cook");
        }
        ImGui::SetItemTooltip("Opens Project Settings on the cook roots and cook folders.");

        constexpr int32 kShownRoots = 6;
        for (int32 i = 0; i < Roots.Num() && i < kShownRoots; ++i)
        {
            ImGui::TextDisabled("    [%s]  %s", Roots[i].Chunk.IsNone() ? "Main" : *Roots[i].Chunk.ToString(), *Roots[i].Asset);
        }
        if (Roots.Num() > kShownRoots)
        {
            ImGui::TextDisabled("    ... (+%d more)", Roots.Num() - kShownRoots);
        }
    }

    void FProjectPackagerEditorTool::DrawOptions()
    {
        ImGui::Text("Output Directory");
        ImGui::SetNextItemWidth(-1);
        const FString DefaultOutput = FPackageJob::GetDefaultOutputDirectory(Options.bServer);
        FString Output = Options.OutputDirectory.IsEmpty() ? DefaultOutput : Options.OutputDirectory;
        if (ImGuiX::InputText("##out", Output))
        {
            Options.OutputDirectory = Output == DefaultOutput ? FString() : Output;
        }

        constexpr float kComboWidth = 220.0f;
        ImGui::SetNextItemWidth(kComboWidth);
        if (ImGui::BeginCombo("Build Configuration", *Options.BuildConfiguration))
        {
            for (const FStringView Configuration : kPackageConfigurations)
            {
                if (ImGui::Selectable(Configuration.GetData(), Configuration == Options.BuildConfiguration))
                {
                    Options.BuildConfiguration = FString(Configuration);
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SetNextItemWidth(kComboWidth);
        if (ImGui::BeginCombo("Target Platform", *FString(FPackagePlatformRules::For(Options.Platform).Name)))
        {
            for (const EPackagePlatform Platform : kPackagePlatforms)
            {
                if (ImGui::Selectable(*FString(FPackagePlatformRules::For(Platform).Name), Options.Platform == Platform))
                {
                    Options.Platform = Platform;
                }
            }
            ImGui::EndCombo();
        }

        ImGui::Checkbox("Dedicated server", &Options.bServer);
        ImGui::SetItemTooltip("Builds the headless Server target, which loads the startup map and listens without -server.");

        ImGui::Checkbox("Ship loose files beside the pak", &Options.bExtractScriptsAsLooseFiles);
        ImGui::SetItemTooltip("Copies the .rml, .rcss, JSON and other files a game reads by name to <name>_Data/Loose\n"
                              "instead of the pak, so they can be edited after shipping. Assets and scripts stay cooked.");

        ImGui::Checkbox("Start the finished game to check it", &Options.bCheckStart);
        ImGui::SetItemTooltip("Runs it once with its window hidden, and fails the package if its startup map does not load.");

        if (ImGui::CollapsingHeader("Extras"))
        {
            // Pairs of a name and a pattern, each ended by a null.
            static constexpr char kAnyFile[] = "All Files\0*.*\0";
            const FString ProjectPath = FPackageJob::GetProjectDirectory();
            DrawPathList("Extra Files", "Add Extra File", kAnyFile, ProjectPath, Options.ExtraFiles, SelectedExtraFile);
            DrawPathList("Extra Folders", "Add Extra Folder", nullptr, ProjectPath, Options.ExtraDirectories, SelectedExtraDirectory);
        }
    }

    void FProjectPackagerEditorTool::DrawActions()
    {
        FPackageJob& Job = Global::GEditorEngine->GetPackageJob();
        const FPackageStatus Status = Job.GetStatus();
        constexpr ImVec2 kButtonSize(150, 32);

        if (Job.IsRunning())
        {
            if (ImGui::Button(LE_ICON_CLOSE " Cancel", kButtonSize))
            {
                Job.Cancel();
            }
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            const FString Progress = Status.Stage == EPackageStage::Cooking && Status.AssetsTotal > 0
                ? Format("{} of {} assets", Status.AssetsDone, Status.AssetsTotal) : Format("{:.0f} s", Job.GetElapsedSeconds());
            ImGui::TextColored(kRunningColor, LE_ICON_PROGRESS_CLOCK " %s, %s", LexToString(Status.Stage), *Progress);
            return;
        }

        ImGui::BeginDisabled(Global::GEngine->GetCookRoots().IsEmpty());
        if (ImGui::Button(LE_ICON_PACKAGE_VARIANT " Package", kButtonSize))
        {
            Start(true);
        }
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_FILE_OUTLINE " Cook Only", kButtonSize))
        {
            Start(false);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_CONTENT_SAVE_ALL " Save All", kButtonSize))
        {
            ToolContext->SaveAllDirtyPackages();
        }
        ImGui::SetItemTooltip("A package holds what is saved on disk, so save first to include your latest changes.");

        if (Status.Stage == EPackageStage::Succeeded)
        {
            ImGui::SameLine();
            if (ImGui::Button(LE_ICON_FOLDER_OPEN " Open Output", kButtonSize))
            {
                Platform::LaunchURL(UTF8_TO_TCHAR(*Job.GetOptions().OutputDirectory));
            }
            ImGui::TextColored(kSuccessColor, "Finished in %.0f s.", Job.GetElapsedSeconds());
        }
        else if (Status.Stage == EPackageStage::Failed)
        {
            ImGui::TextColored(kErrorColor, "%s", *Status.Error);
        }
        else if (!StartError.IsEmpty())
        {
            ImGui::TextColored(kErrorColor, "%s", *StartError);
        }
    }

    void FProjectPackagerEditorTool::DrawChunks()
    {
        const TVector<FCookChunkResult> Chunks = Global::GEditorEngine->GetPackageJob().GetStatus().Chunks;
        constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_BordersInner | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX;
        if (Chunks.IsEmpty() || !ImGui::BeginTable("##chunks", 4, kFlags))
        {
            return;
        }
        ImGui::TableSetupColumn("Chunk",  ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableSetupColumn("Assets", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("Size",   ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableSetupColumn("Path",   ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (const FCookChunkResult& Chunk : Chunks)
        {
            ImGui::TableNextColumn(); ImGui::TextUnformatted(*Chunk.Chunk.ToString());
            ImGui::TableNextColumn(); ImGui::Text("%d", Chunk.NumAssets);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(*ImGuiX::FormatSize(Chunk.Bytes));
            ImGui::TableNextColumn(); ImGui::TextUnformatted(*Chunk.PakPath);
        }
        ImGui::EndTable();
    }

    void FProjectPackagerEditorTool::DrawLog()
    {
        ImGui::Checkbox("Auto-scroll log", &bAutoScroll);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.06f, 0.06f, 0.07f, 1.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 2.0f));
        if (ImGui::BeginChild("##log", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar))
        {
            Global::GEditorEngine->GetPackageJob().GetLog().Read([](const TVector<FPackageLine>& Lines)
            {
                ImGuiListClipper Clipper;
                Clipper.Begin(Lines.Num());
                while (Clipper.Step())
                {
                    for (int32 i = Clipper.DisplayStart; i < Clipper.DisplayEnd; ++i)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ColorOf(Lines[i]));
                        ImGui::TextUnformatted(*Lines[i].Text);
                        ImGui::PopStyleColor();
                    }
                }
            });
            if (bAutoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 10.0f)
            {
                ImGui::SetScrollHereY(1.0f);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }
}
