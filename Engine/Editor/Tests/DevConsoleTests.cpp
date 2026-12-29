#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "Core/Console/ConsoleVariable.h"
#include "Tools/UI/DevUI/DevConsole.h"

using namespace Lumina;

namespace
{
    constexpr const char* kTestCommands[] = { "Zeta.One", "Zeta.Two", "Other.ZetaThree" };

    // An open console with three commands of its own to complete.
    struct FConsoleRig
    {
        FImGuiTestHarness Harness;
        FDevConsole       Console;
        bool              bInsideWindow = false;

        explicit FConsoleRig(bool bInInsideWindow)
            : bInsideWindow(bInInsideWindow)
        {
            for (const char* Name : kTestCommands)
            {
                FConsoleRegistry::Get().RegisterCommand(FConsoleCommand(Name, "", [](const FConsoleArgs&) {}));
            }
            ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
            Console.SetOpen(true);
            for (int32 Index = 0; Index < 30; ++Index)
            {
                Frame();
            }
        }

        ~FConsoleRig()
        {
            Console.SetOpen(false);
            for (const char* Name : kTestCommands)
            {
                FConsoleRegistry::Get().UnregisterCommand(Name);
            }
        }

        // The editor draws the console inside the play viewport's window, and a packaged game draws it on its own.
        void Frame()
        {
            const FVector2 Size(FImGuiTestHarness::kDisplaySize.x, FImGuiTestHarness::kDisplaySize.y);
            if (bInsideWindow)
            {
                FImGuiTestHarness::BeginFrame();
                Console.Draw(FVector2(0.0f), Size, nullptr);
                FImGuiTestHarness::EndFrame();
            }
            else
            {
                ImGui::NewFrame();
                Console.Draw(FVector2(0.0f), Size, nullptr);
                FImGuiTestHarness::Render();
            }
        }

        void Type(const char* Text)
        {
            ImGui::GetIO().AddInputCharactersUTF8(Text);
            Frame();
            Frame();
        }

        FString Tab()
        {
            ImGui::GetIO().AddKeyEvent(ImGuiKey_Tab, true);
            Frame();
            Frame();
            ImGui::GetIO().AddKeyEvent(ImGuiKey_Tab, false);
            Frame();
            return FString(Console.GetInput());
        }
    };
}

class FDevConsoleTab : public testing::TestWithParam<bool> {};

TEST_P(FDevConsoleTab, StepsThroughNamesHoldingTheText)
{
    FConsoleRig Rig(GetParam());
    Rig.Type("zeta");
    ASSERT_EQ(Rig.Console.GetInput(), FStringView("zeta"));
    EXPECT_EQ(Rig.Tab(), FString("Zeta.One"));
    EXPECT_EQ(Rig.Tab(), FString("Zeta.Two"));
    EXPECT_EQ(Rig.Tab(), FString("Other.ZetaThree"));
    EXPECT_EQ(Rig.Tab(), FString("Zeta.One"));
}

TEST_P(FDevConsoleTab, ALoneMatchIsReadyForItsValue)
{
    FConsoleRig Rig(GetParam());
    Rig.Type("tathree");
    EXPECT_EQ(Rig.Tab(), FString("Other.ZetaThree "));
    EXPECT_EQ(Rig.Tab(), FString("Other.ZetaThree "));
}

INSTANTIATE_TEST_SUITE_P(Placement, FDevConsoleTab, testing::Bool(), [](const testing::TestParamInfo<bool>& Info)
{
    return Info.param ? "InAToolWindow" : "OnItsOwn";
});
