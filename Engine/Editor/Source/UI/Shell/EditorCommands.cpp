#include "EditorCommands.h"

#include "imgui.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    void FEditorCommands::Menu(const char* Name)
    {
        Current = FEditorCommand();
        Current.Menu = Name;
    }

    void FEditorCommands::Group(const char* Heading)
    {
        ++Current.Group;
        Current.Heading = Heading;
        Current.Submenu = "";
    }

    FEditorCommand& FEditorCommands::Add(FString Label, TFunction<void()> Run, FString Shortcut, FString ToolTip)
    {
        FEditorCommand& Added = Commands.AddGetRef(Current);
        Added.Label = Move(Label);
        Added.Run = Move(Run);
        Added.Shortcut = Move(Shortcut);
        Added.ToolTip = Move(ToolTip);
        return Added;
    }

    void FEditorCommands::DrawMenu(FStringView Name) const
    {
        const FEditorCommand* Previous = nullptr;
        const char* OpenSubmenu = "";
        bool bSubmenuVisible = true;
        const auto EndSubmenu = [&]
        {
            if (*OpenSubmenu != '\0' && bSubmenuVisible)
            {
                ImGui::EndMenu();
            }
        };

        for (const FEditorCommand& Command : Commands)
        {
            if (Name != Command.Menu)
            {
                continue;
            }

            const bool bNewGroup = Previous == nullptr || Previous->Group != Command.Group;
            if (bNewGroup || FStringView(OpenSubmenu) != Command.Submenu)
            {
                EndSubmenu();
                if (bNewGroup && *Command.Heading != '\0')
                {
                    ImGui::Spacing();
                    ImGui::TextColored(EditorColors::TextDim(), "%s", Command.Heading);
                    ImGui::Separator();
                }
                else if (bNewGroup && Previous != nullptr)
                {
                    ImGui::Separator();
                }
                OpenSubmenu = Command.Submenu;
                bSubmenuVisible = *OpenSubmenu == '\0' || ImGui::BeginMenu(OpenSubmenu);
            }
            Previous = &Command;

            if (!bSubmenuVisible)
            {
                continue;
            }
            if (ImGui::MenuItem(*Command.Label, Command.Shortcut.IsEmpty() ? nullptr : *Command.Shortcut, Command.bChecked, Command.bEnabled))
            {
                Command.Run();
            }
            if (!Command.ToolTip.IsEmpty() && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("%s", *Command.ToolTip);
            }
        }
        EndSubmenu();
    }
}
