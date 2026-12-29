#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"

using namespace Lumina;

namespace
{
    enum class ENumberField : uint8 { Drag, Slider, Input };

    // One number field at the top left of the window, typed into the way a person would.
    class ImGuiXNumeric : public testing::TestWithParam<ENumberField>
    {
    protected:

        void Frame(int32 Count = 1)
        {
            for (int32 Index = 0; Index < Count; ++Index)
            {
                FImGuiTestHarness::BeginFrame();
                ImGui::SetNextItemWidth(300.0f);
                switch (GetParam())
                {
                case ENumberField::Drag:   ImGuiX::DragFloat("##Field", &Value, 0.1f); break;
                case ENumberField::Slider: ImGuiX::SliderFloat("##Field", &Value, 0.0f, 100.0f, "%.3f"); break;
                case ENumberField::Input:  ImGuiX::InputFloat("##Field", &Value); break;
                }
                FImGuiTestHarness::EndFrame();
            }
        }

        void Click()
        {
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            Frame(2);
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            Frame(2);
        }

        void Type(const char* Text, ImGuiKey End = ImGuiKey_Enter)
        {
            Frame(2);
            ImGui::GetIO().AddMousePosEvent(200.0f, 10.0f);
            Frame(2);

            const bool bNeedsCtrl = GetParam() != ENumberField::Input;
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, bNeedsCtrl);
            Click();
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
            Frame();

            ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
            ImGui::GetIO().AddKeyEvent(ImGuiKey_A, true);
            Frame(2);
            ImGui::GetIO().AddKeyEvent(ImGuiKey_A, false);
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
            Frame();
            ImGui::GetIO().AddInputCharactersUTF8(Text);
            Frame(3);
            ImGui::GetIO().AddKeyEvent(End, true);
            Frame(2);
            ImGui::GetIO().AddKeyEvent(End, false);
            Frame(2);
        }

        FImGuiTestHarness   Harness;
        float               Value = 7.0f;
    };
}

TEST_P(ImGuiXNumeric, ASumIsWorkedOut)
{
    Type("90/4");
    EXPECT_FLOAT_EQ(Value, 22.5f);
    Type("(1.5+2)*3");
    EXPECT_FLOAT_EQ(Value, 10.5f);
    Type("42");
    EXPECT_FLOAT_EQ(Value, 42.0f);
}

TEST_P(ImGuiXNumeric, TextThatIsNoNumberLeavesTheValue)
{
    Type("90/");
    EXPECT_FLOAT_EQ(Value, 7.0f);
    Type("5", ImGuiKey_Escape);
    EXPECT_FLOAT_EQ(Value, 7.0f);
}

INSTANTIATE_TEST_SUITE_P(EveryField, ImGuiXNumeric, testing::Values(ENumberField::Drag, ENumberField::Slider, ENumberField::Input));
