#include <gtest/gtest.h>

#include "Core/Plugin/PluginDescriptor.h"
#include "Core/Threading/Thread.h"
#include "Module/BuildTool.h"
#include "Paths/Paths.h"
#include "ImGuiTestHarness.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "ScopedTempMountTestUtil.h"
#include "UI/Shell/ProjectDialogs.h"
#include "UI/Tools/EditorToolModal.h"
#include "imgui_internal.h"

using namespace Lumina;

namespace
{
    FString RunBuildToolCommand(FString Arguments)
    {
        Paths::InitializePaths();
        FBuildTool Tool;
        Tool.Start("Running a test command", Move(Arguments));
        while (Tool.IsRunning())
        {
            Threading::Sleep(20);
        }
        return Tool.GetProblem();
    }

    // The New Project dialog as the editor shows it, driven by what its controls are called.
    struct FNewProjectRig
    {
        FImGuiTestHarness   Harness;
        FEditorModalManager Modals;
        FBuildTool          Tool;
        FProjectDialogs     Dialogs{ Modals, Tool, [](FStringView) {} };

        void Draw()
        {
            FImGuiTestHarness::BeginFrame();
            Modals.DrawDialogue();
            FImGuiTestHarness::EndFrame();
        }

        static ImGuiWindow* FindWindow(const char* Name)
        {
            for (ImGuiWindow* Window : ImGui::GetCurrentContext()->Windows)
            {
                if (Window->WasActive && FStringView(Window->Name).Contains(Name))
                {
                    return Window;
                }
            }
            return nullptr;
        }

        void Activate(const char* Window, const char* Label)
        {
            ImGui::ActivateItemByID(FindWindow(Window)->GetID(Label));
            Draw();
            Draw();
        }

        void Type(const char* Field, const char* Text)
        {
            Activate("##NewProject", Field);
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
            ImGui::GetIO().AddKeyEvent(ImGuiKey_A, true);
            Draw();
            ImGui::GetIO().AddKeyEvent(ImGuiKey_A, false);
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
            Draw();
            ImGui::GetIO().AddInputCharactersUTF8(Text);
            Draw();
            Draw();
        }
    };
}

// It ends in a failure, since a success is added to the recent projects of whoever runs this.
TEST(BuildTool, TheNewProjectDialogStaysOpenWithTheReason)
{
    Paths::InitializePaths();
    FNewProjectRig Rig;
    Rig.Dialogs.ShowNew();
    Rig.Draw();
    Rig.Draw();

    Rig.Activate("New Project", LE_ICON_CHECK "  Create Project");
    EXPECT_FALSE(Rig.Tool.IsRunning()) << "there is no folder to create it in yet";

    Rig.Type("##ProjectName", "Harbor");
    Rig.Type("##ProjectFolder", "\"C:\\No such folder\"");
    Rig.Activate("New Project", LE_ICON_CHECK "  Create Project");
    EXPECT_TRUE(Rig.Tool.IsRunning());
    while (Rig.Tool.IsRunning())
    {
        Rig.Draw();
        Threading::Sleep(20);
    }
    EXPECT_NE(Rig.Tool.GetProblem().Find("No such folder' does not exist"), Constants::kIndexNone) << *Rig.Tool.GetProblem();

    Rig.Draw();
    Rig.Draw();
    EXPECT_TRUE(Rig.Modals.HasModal());
    EXPECT_NE(FNewProjectRig::FindWindow("##Error"), nullptr);

    Rig.Type("##ProjectName", "my game");
    Rig.Activate("New Project", LE_ICON_CHECK "  Create Project");
    EXPECT_TRUE(Rig.Tool.IsRunning()) << "a failure can be corrected and tried again";
}

TEST(BuildTool, AQuotedArgumentStaysOneArgument)
{
    EXPECT_EQ(FBuildTool::Quote("Boats that \"float\""), FString("\"Boats that 'float'\""));
    EXPECT_EQ(FBuildTool::Quote("C:\\"), FString("\"C:\\ \""));
}

// The dialogs show this text, so it has to be the reason alone.
TEST(BuildTool, AFailedCommandSaysWhy)
{
    const FString Problem = RunBuildToolCommand("CreateProject " + FBuildTool::Quote("my game"));
    EXPECT_TRUE(Problem.StartsWith("'my game' cannot name a C++ class.")) << *Problem;
}

TEST(BuildTool, TheEngineReadsTheProjectAndPluginItCreates)
{
    const TestUtil::FScopedTempMount Folder("/BuildToolTests", "LuminaBuildToolTests");
    const FString Location = Folder.Dir + "/Caf\xC3\xA9 \xE5\x90\x8D";
    ASSERT_TRUE(Filesystem::MakeDirectoryTree(Location));

    EXPECT_EQ(RunBuildToolCommand("CreateProject Harbor -Location=" + FBuildTool::Quote(Location)), FString());
    const FString Project = Location + "/Harbor";
    EXPECT_TRUE(Filesystem::Exists(Project + "/Harbor.lproject"));
    EXPECT_EQ(FBuildTool::GetTargetName(Project, "Harbor"), FString("Harbor"));
    EXPECT_EQ(FBuildTool::GetTargetName(Location, "Harbor"), FString("Lumina"));

    EXPECT_EQ(RunBuildToolCommand(Format("CreatePlugin Boats -Project={} -Description={}", FBuildTool::Quote(Project), FBuildTool::Quote("Things that float."))), FString());

    FString Error;
    FPluginDescriptor Descriptor;
    ASSERT_TRUE(FPluginDescriptor::LoadFromFile(Project + "/Plugins/Boats/Boats.lplugin", Descriptor, Error)) << *Error;
    EXPECT_EQ(Descriptor.Description, FString("Things that float."));
    ASSERT_EQ(Descriptor.Modules.Num(), 2);
    for (const FPluginModuleDescriptor& Module : Descriptor.Modules)
    {
        EXPECT_TRUE(Filesystem::Exists(Format("{}/Plugins/Boats/Source/{}/{}.Build.cs", Project, Module.Name, Module.Name))) << *Module.Name;
    }
}
