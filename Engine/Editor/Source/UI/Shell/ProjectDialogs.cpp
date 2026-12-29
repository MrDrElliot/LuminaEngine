#include "ProjectDialogs.h"

#include "Core/Application/Application.h"
#include "DialogWidgets.h"
#include "FileSystem/FileSystem.h"
#include "Core/Engine/Engine.h"
#include "Module/BuildTool.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/GenericPlatform.h"
#include "Platform/Process/PlatformProcess.h"
#include "RecentProjects.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/EditorToolModal.h"

namespace Lumina
{
    namespace
    {
        constexpr float kFooterHeight = 52.0f;
        constexpr float kFooterButtonHeight = 30.0f;

        enum class ERowClick : uint8 { None, Row, Close };

        // A card with an icon, a title and a path or description under it, and a button at the end that drops it from the list.
        ERowClick DrawProjectRow(const char* Icon, const char* Title, const char* Subtitle, const ImVec4& Accent, bool bClosable)
        {
            constexpr float Height = 50.0f;
            constexpr float CloseWidth = 28.0f;
            constexpr float TextOffset = 42.0f;

            const ImVec2 Min = ImGui::GetCursorScreenPos();
            const ImVec2 Max(Min.x + ImGui::GetContentRegionAvail().x, Min.y + Height);
            const float RowWidth = Math::Max(Max.x - Min.x - (bClosable ? CloseWidth : 0.0f), 1.0f);
            const float CenteredTextY = Min.y + (Height - ImGui::GetFontSize()) * 0.5f;

            // Two rows can share a title, so the path seeds the ID as well.
            ImGui::PushID(Title);
            ImGui::PushID(Subtitle);

            ERowClick Click = ImGui::InvisibleButton("##Row", ImVec2(RowWidth, Height)) ? ERowClick::Row : ERowClick::None;
            const ImVec4 Background = ImGui::IsItemActive() ? EditorColors::RowBgActive() : ImGui::IsItemHovered() ? EditorColors::RowBgHovered() : EditorColors::RowBg();

            ImDrawList* DrawList = ImGui::GetWindowDrawList();
            DrawList->AddRectFilled(Min, Max, EditorColors::U32(Background), 4.0f);
            DrawList->AddRectFilled(Min, ImVec2(Min.x + 3.0f, Max.y), EditorColors::U32(Accent), 4.0f);
            DrawList->AddText(ImVec2(Min.x + 12.0f, CenteredTextY), EditorColors::U32(Accent), Icon);

            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::SmallBold);
            DrawList->AddText(ImVec2(Min.x + TextOffset, Min.y + 7.0f), EditorColors::U32(EditorColors::TextPrimary()), Title);
            ImGuiX::Font::PopFont();

            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Tiny);
            DrawList->AddText(ImVec2(Min.x + TextOffset, Min.y + 27.0f), EditorColors::U32(EditorColors::TextDim()), Subtitle);
            ImGuiX::Font::PopFont();

            if (bClosable)
            {
                const ImVec2 CloseMin(Max.x - CloseWidth, Min.y);
                ImGui::SetCursorScreenPos(CloseMin);
                if (ImGui::InvisibleButton("##Close", ImVec2(CloseWidth, Height)))
                {
                    Click = ERowClick::Close;
                }
                const bool bHovered = ImGui::IsItemHovered();
                if (bHovered)
                {
                    DrawList->AddRectFilled(CloseMin, Max, EditorColors::U32(EditorColors::Danger()), 4.0f);
                }
                DrawList->AddText(ImVec2(CloseMin.x + 8.0f, CenteredTextY),
                                  EditorColors::U32(bHovered ? EditorColors::TextPrimary() : EditorColors::TextDim()), LE_ICON_CLOSE);
            }

            ImGui::PopID();
            ImGui::PopID();
            ImGui::SetCursorScreenPos(ImVec2(Min.x, Max.y + 6.0f));
            ImGui::Dummy(ImVec2(0.0f, 0.0f));
            return Click;
        }

        void DrawFormField(const char* Id, FString& Text, const char* Hint, float Width)
        {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 8.0f));
            ImGui::SetNextItemWidth(Width);
            ImGuiX::InputText(Id, Text, ImGuiInputTextFlags_None, Hint);
            ImGui::PopStyleVar();
        }

        void DrawErrorBox(const FString& Error)
        {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorColors::WithAlpha(EditorColors::Danger(), 0.15f));
            ImGui::PushStyleColor(ImGuiCol_Border, EditorColors::WithAlpha(EditorColors::Danger(), 0.40f));
            if (ImGui::BeginChild("##Error", ImVec2(-1.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoScrollbar))
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Danger());
                ImGui::TextWrapped(LE_ICON_ALERT_OCTAGON " %s", *Error);
                ImGui::PopStyleColor();
            }
            ImGui::EndChild();
            ImGui::PopStyleColor(2);
        }

        bool DrawCreated(const FString& ProjectFile)
        {
            DialogWidgets::Title(LE_ICON_CHECK_CIRCLE " Project Created", EditorColors::TextPrimary());
            DialogWidgets::DimText("Build it here to open it in the editor, or open its solution to work on the C++ first.");
            ImGui::Spacing();

            ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorColors::RowBg());
            if (ImGui::BeginChild("##ProjectPath", ImVec2(-1.0f, 38.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar))
            {
                ImGui::TextColored(EditorColors::AccentAlt(), LE_ICON_FOLDER);
                ImGui::SameLine();
                ImGui::TextUnformatted(*ProjectFile);
                ImGui::SameLine();
                ImGuiX::AlignRight(ImGuiX::ButtonWidth(LE_ICON_CONTENT_COPY));
                if (ImGui::SmallButton(LE_ICON_CONTENT_COPY))
                {
                    ImGui::SetClipboardText(*ProjectFile);
                    ImGuiX::Notifications::NotifyInfo("Project path copied.");
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();

            const float Gap = ImGui::GetStyle().ItemSpacing.x;
            const ImVec2 ButtonSize((ImGui::GetContentRegionAvail().x - Gap * 2.0f) / 3.0f, DialogWidgets::ConfirmRowHeight());
            DialogWidgets::AlignToBottom(ButtonSize.y);

            if (ImGui::Button(LE_ICON_FOLDER_OPEN "  Reveal in Explorer", ButtonSize))
            {
                Platform::ShowFileInExplorer(UTF8_TO_TCHAR(*ProjectFile));
            }

            const FString SolutionFile = ProjectFile.Left(ProjectFile.FindLastOf('.')) + ".slnx";
            ImGui::SameLine(0.0f, Gap);
            ImGui::BeginDisabled(!Filesystem::Exists(SolutionFile));
            const bool bOpenSolution = ImGui::Button(LE_ICON_OPEN_IN_NEW "  Open Solution", ButtonSize);
            ImGui::EndDisabled();

            ImGui::SameLine(0.0f, Gap);
            const bool bBuild = ImGuiX::ToneButton(LE_ICON_PLAY "  Build and Open", ImGuiX::EButtonTone::Primary, ButtonSize);

            if (bOpenSolution)
            {
                Platform::LaunchURL(UTF8_TO_TCHAR(*SolutionFile));
                FApplication::RequestExit();
                return true;
            }
            return bBuild && FEngine::BuildAndReopen(ProjectFile);
        }
    }

    void FProjectDialogs::ShowOpen()
    {
        Modals.CreateDialogue("Open Project", ImVec2(720, 560), [this] { return DrawOpen(); }, /*bBlocking=*/true, /*bCloseable=*/false);
    }

    void FProjectDialogs::ShowNew()
    {
        NewError.Reset();
        Modals.CreateDialogue("New Project", ImVec2(720, 600), [this] { return DrawNew(); });
    }

    void FProjectDialogs::ShowCreated(FString ProjectFile)
    {
        Modals.CreateDialogue("Project Created", ImVec2(640, 260), [ProjectFile = Move(ProjectFile)] { return DrawCreated(ProjectFile); });
    }

    bool FProjectDialogs::DrawOpen()
    {
        DialogWidgets::Title(LE_ICON_FOLDER_OPEN " Open Project", EditorColors::TextPrimary());

        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f, 12.0f));
        const bool bCreateNew = ImGuiX::ToneButton(LE_ICON_FOLDER_PLUS "  Create New Project", ImGuiX::EButtonTone::Primary, ImVec2(-1.0f, 0.0f));
        ImGui::PopStyleVar();
        if (bCreateNew)
        {
            Modals.RunWhenFree([this] { ShowNew(); });
            return true;
        }

        FString Chosen;
        FString Forgotten;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        if (ImGui::BeginChild("##ProjectList", ImVec2(0.0f, -kFooterHeight)))
        {
            DialogWidgets::SectionHeader("RECENT PROJECTS");

            const TVector<FString> Recents = RecentProjects::GetExisting();
            for (const FString& ProjectFile : Recents)
            {
                switch (DrawProjectRow(LE_ICON_FOLDER, *RecentProjects::GetDisplayName(ProjectFile), *ProjectFile, EditorColors::AccentAlt(), true))
                {
                case ERowClick::Row:   Chosen = ProjectFile; break;
                case ERowClick::Close: Forgotten = ProjectFile; break;
                case ERowClick::None:  break;
                }
            }

            if (Recents.IsEmpty())
            {
                ImGui::TextColored(EditorColors::TextMuted(), "  No recent projects yet.");
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button(LE_ICON_FOLDER_OPEN "  Browse for project file...", ImVec2(260.0f, kFooterButtonHeight)))
        {
            FFixedString Picked;
            if (Platform::OpenFileDialogue(Picked, "Open Project", "Lumina Project (*.lproject)\0*.lproject\0All Files (*.*)\0*.*\0", nullptr))
            {
                Chosen = *Picked;
            }
        }

        constexpr float CancelWidth = 120.0f;
        ImGui::SameLine();
        ImGuiX::AlignRight(CancelWidth);
        const bool bCancel = ImGui::Button("Cancel", ImVec2(CancelWidth, kFooterButtonHeight));

        if (!Forgotten.IsEmpty())
        {
            RecentProjects::Remove(Forgotten);
        }
        if (!Chosen.IsEmpty())
        {
            LoadProject(Chosen);
            return true;
        }
        return bCancel;
    }

    bool FProjectDialogs::DrawNew()
    {
        const bool bCreating = !CreatingFile.IsEmpty();
        if (bCreating && !BuildTool.IsRunning())
        {
            NewError = BuildTool.GetProblem();
            if (NewError.IsEmpty())
            {
                FinishCreating();
                return true;
            }
            CreatingFile.Reset();
        }
        ImGui::BeginDisabled(bCreating);

        DialogWidgets::Title(LE_ICON_FOLDER_PLUS " Create New Project", EditorColors::TextPrimary());

        // Scrolls on its own, so the footer stays put.
        if (ImGui::BeginChild("##NewProject", ImVec2(0.0f, -kFooterHeight)))
        {
            const bool bInstalled = Paths::IsInstalledBuild();
            DialogWidgets::SectionHeader("TEMPLATE");
            (void)DrawProjectRow(LE_ICON_CUBE, bInstalled ? "Blank Project" : "Blank Project (C++)",
                bInstalled ? "C# scripts and content. Opens straight away, with nothing to build."
                           : "Empty C++ module + C# scripting. F5 in the generated .slnx launches the editor with the project loaded.",
                EditorColors::Accent(), false);

            DialogWidgets::SectionHeader("PROJECT NAME");
            DrawFormField("##ProjectName", NewName, "Project name", -1.0f);

            DialogWidgets::SectionHeader("LOCATION");
            DrawFormField("##ProjectFolder", NewFolder, "Folder the project is created in", -120.0f);
            ImGui::SameLine();
            if (ImGui::Button(LE_ICON_FOLDER " Browse", ImVec2(110.0f, 0.0f)))
            {
                // Without a filter this picks a folder.
                FFixedString Picked;
                if (Platform::OpenFileDialogue(Picked, "Select project location"))
                {
                    NewFolder = *Picked;
                }
            }

            if (!NewError.IsEmpty())
            {
                DrawErrorBox(NewError);
            }
        }
        ImGui::EndChild();

        ImGui::Separator();
        ImGui::Spacing();

        const bool bBack = ImGui::Button(LE_ICON_ARROW_LEFT "  Back", ImVec2(110.0f, kFooterButtonHeight));

        constexpr float CreateWidth = 160.0f;
        ImGui::SameLine();
        ImGuiX::AlignRight(CreateWidth);
        ImGui::BeginDisabled(NewName.IsEmpty() || NewFolder.IsEmpty());
        const bool bCreate = ImGuiX::ToneButton(bCreating ? LE_ICON_CLOCK_OUTLINE "  Creating..." : LE_ICON_CHECK "  Create Project", ImGuiX::EButtonTone::Primary, ImVec2(CreateWidth, kFooterButtonHeight));
        ImGui::EndDisabled();
        ImGui::EndDisabled();

        if (bBack)
        {
            Modals.RunWhenFree([this] { ShowOpen(); });
            return true;
        }
        if (bCreate)
        {
            StartCreating();
        }
        return false;
    }

    void FProjectDialogs::StartCreating()
    {
        // Explorer puts quotes around a path it copies.
        const FString Folder = NewFolder.Replace("\"", "").Replace("\\", "/");
        CreatingFile = FString(*Paths::Combine(Folder, NewName, NewName + ".lproject"));
        NewError.Reset();
        BuildTool.Start("Creating the project", Format("CreateProject {} -Location={}", FBuildTool::Quote(NewName), FBuildTool::Quote(Folder)));
    }

    void FProjectDialogs::FinishCreating()
    {
        RecentProjects::Add(CreatingFile);

        // An installed engine's projects carry no C++, so there is nothing to build first.
        if (Paths::IsInstalledBuild())
        {
            LoadProject(CreatingFile);
        }
        else
        {
            Modals.RunWhenFree([this, Created = CreatingFile]() mutable { ShowCreated(Move(Created)); });
        }
        CreatingFile.Reset();
    }
}
