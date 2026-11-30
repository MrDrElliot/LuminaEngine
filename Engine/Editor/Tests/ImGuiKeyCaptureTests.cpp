#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "Tools/UI/ImGui/ImGuiKeyCapture.h"

using namespace Lumina;

namespace
{
    void SetKey(ImGuiKey Key, bool bDown)
    {
        ImGui::GetIO().AddKeyEvent(Key, bDown);
    }

    void PopupFrame(bool bOpen, bool bModal = false, bool bWithTextField = false)
    {
        FImGuiTestHarness::BeginFrame();
        if (bOpen)
        {
            ImGui::OpenPopup("Popup");
        }
        const bool bVisible = bModal ? ImGui::BeginPopupModal("Popup") : ImGui::BeginPopup("Popup");
        if (bVisible)
        {
            if (bWithTextField)
            {
                char Buffer[16] = {};
                if (ImGui::GetActiveID() == 0)
                {
                    ImGui::SetKeyboardFocusHere();
                }
                ImGui::InputText("##Field", Buffer, sizeof(Buffer));
            }
            ImGui::TextUnformatted("Item");
            ImGui::EndPopup();
        }
        FImGuiTestHarness::EndFrame();
    }

    int OpenPopupCount()
    {
        return ImGui::GetCurrentContext()->OpenPopupStack.Size;
    }
}

TEST(ImGuiKeyCapture, AConsumedPressIsHiddenFromEveryLaterReader)
{
    FImGuiTestHarness Harness;

    SetKey(ImGuiKey_Escape, true);
    FImGuiTestHarness::BeginFrame();
    EXPECT_TRUE(ImGuiX::ConsumeKeyPress(ImGuiKey_Escape));
    EXPECT_FALSE(ImGuiX::ConsumeKeyPress(ImGuiKey_Escape));
    EXPECT_FALSE(ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    FImGuiTestHarness::EndFrame();
}

TEST(ImGuiKeyCapture, TheNextPressIsFreeAgain)
{
    FImGuiTestHarness Harness;

    SetKey(ImGuiKey_Escape, true);
    FImGuiTestHarness::BeginFrame();
    EXPECT_TRUE(ImGuiX::ConsumeKeyPress(ImGuiKey_Escape));
    FImGuiTestHarness::EndFrame();

    SetKey(ImGuiKey_Escape, false);
    FImGuiTestHarness::BeginFrame();
    FImGuiTestHarness::EndFrame();

    SetKey(ImGuiKey_Escape, true);
    FImGuiTestHarness::BeginFrame();
    EXPECT_TRUE(ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    EXPECT_TRUE(ImGuiX::ConsumeKeyPress(ImGuiKey_Escape));
    FImGuiTestHarness::EndFrame();
}

TEST(ImGuiKeyCapture, ImGuiSpendsEscapeOnAnOpenPopup)
{
    FImGuiTestHarness Harness;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    PopupFrame(false);
    EXPECT_FALSE(ImGuiX::WillImGuiTakeEscape());

    PopupFrame(true);
    ASSERT_EQ(OpenPopupCount(), 1);
    EXPECT_TRUE(ImGuiX::WillImGuiTakeEscape());

    // The premise the editor relies on, that ImGui closes the popup on this press and leaves the key unlocked.
    SetKey(ImGuiKey_Escape, true);
    FImGuiTestHarness::BeginFrame();
    EXPECT_EQ(OpenPopupCount(), 0);
    EXPECT_TRUE(ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    FImGuiTestHarness::EndFrame();

    EXPECT_FALSE(ImGuiX::WillImGuiTakeEscape());
}

TEST(ImGuiKeyCapture, AModalPopupLeavesEscapeToItsOwner)
{
    FImGuiTestHarness Harness;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    PopupFrame(true, /*bModal*/ true);
    ASSERT_EQ(OpenPopupCount(), 1);
    EXPECT_FALSE(ImGuiX::WillImGuiTakeEscape());
}

TEST(ImGuiKeyCapture, AnActiveTextFieldInAPopupLeavesEscapeToTheField)
{
    FImGuiTestHarness Harness;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    PopupFrame(true, /*bModal*/ false, /*bWithTextField*/ true);
    PopupFrame(false, false, true);
    PopupFrame(false, false, true);
    ASSERT_NE(ImGui::GetActiveID(), 0u);
    EXPECT_FALSE(ImGuiX::WillImGuiTakeEscape());
}
