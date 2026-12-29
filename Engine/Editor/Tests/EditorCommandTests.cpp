#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "ScriptableEditorTestTypes.h"
#include "Core/Object/ObjectCore.h"
#include "UI/Properties/PropertyTable.h"
#include "UI/Shell/EditorCommands.h"
#include "UI/Widgets/CategorizedPicker.h"

using namespace Lumina;

namespace
{
    void ClickAt(ImVec2 Point, TFunctionRef<void()> Frame)
    {
        ImGui::GetIO().AddMousePosEvent(Point.x, Point.y);
        Frame();
        Frame();
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        Frame();
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        Frame();
        Frame();
    }
}

TEST(EditorCommands, AMenuHoldsOnlyItsOwnCommandsInTheOrderTheyWereAdded)
{
    FEditorCommands Commands;
    Commands.Menu("File");
    Commands.Add("Save", [] {});
    Commands.Group("More");
    Commands.Submenu("Recent");
    Commands.Add("First", [] {});
    Commands.Submenu();
    Commands.Add("Exit", [] {});
    Commands.Menu("Help");
    Commands.Add("About", [] {}).bEnabled = false;

    const TSpan<const FEditorCommand> All = Commands.GetAll();
    ASSERT_EQ(All.Num(), 4);
    EXPECT_STREQ(All[1].Submenu, "Recent");
    EXPECT_STREQ(All[1].Heading, "More");
    EXPECT_STREQ(All[2].Submenu, "");
    EXPECT_EQ(All[1].Group, All[2].Group);
    EXPECT_NE(All[0].Group, All[1].Group);
    EXPECT_STREQ(All[3].Menu, "Help");
    EXPECT_STREQ(All[3].Heading, "");
    EXPECT_FALSE(All[3].bEnabled);
}

TEST(EditorCommands, ClickingAnItemRunsItAndADisabledOneDoesNothing)
{
    FImGuiTestHarness Harness;
    int32 Ran = 0;
    FEditorCommands Commands;
    Commands.Menu("File");
    Commands.Add("Blocked", [&Ran] { Ran += 100; }).bEnabled = false;
    Commands.Add("Works", [&Ran] { ++Ran; });

    ImVec2 Last;
    const auto Frame = [&]
    {
        FImGuiTestHarness::BeginFrame();
        Commands.DrawMenu("File");
        Last = ImGui::GetItemRectMin();
        FImGuiTestHarness::EndFrame();
    };
    Frame();
    Frame();
    ClickAt(ImVec2(Last.x + 5.0f, Last.y + 5.0f), Frame);
    EXPECT_EQ(Ran, 1);
    ClickAt(ImVec2(Last.x + 5.0f, 5.0f), Frame);
    EXPECT_EQ(Ran, 1);
}

TEST(EditorCommands, TypingIntoThePickerAndPressingEnterPicksTheBestMatch)
{
    FImGuiTestHarness Harness;
    FCategorizedPicker Picker;
    FString Picked;
    const auto Frame = [&]
    {
        FImGuiTestHarness::BeginFrame();
        const FPickerItem* Item = Picker.DrawContents([](TVector<FPickerItem>& Out)
        {
            Out.Add(FPickerItem{ .Name = "Save All", .Key = "1", .Category = "File", .Detail = "Ctrl+Shift+S" });
            Out.Add(FPickerItem{ .Name = "Profiler", .Key = "2", .Category = "Tools/Debug" });
        });
        if (Item != nullptr)
        {
            Picked = Item->Key;
        }
        FImGuiTestHarness::EndFrame();
    };
    Frame();
    Frame();
    ImGui::GetIO().AddInputCharactersUTF8("prof");
    Frame();
    Frame();
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
    Frame();
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
    Frame();
    EXPECT_EQ(Picked, FString("2"));
}

TEST(PropertyTableButtons, PressingOneIsReportedAsOneEditAroundTheCall)
{
    FImGuiTestHarness Harness;
    RegisterPendingTypes();
    SButtonTestValue Value;
    FPropertyTable Table(&Value, SButtonTestValue::StaticStruct());
    FString Order;
    Table.SetStartEditCallback([&](const FPropertyChangedEvent& Event) { Order += Format("start {} {};", Event.PropertyName, Value.Presses); });
    Table.SetPostEditCallback([&](const FPropertyChangedEvent&) { Order += Format("changed {};", Value.Presses); });
    Table.SetFinishEditCallback([&](const FPropertyChangedEvent&) { Order += Format("finish {};", Value.Presses); });

    ImVec2 Below;
    bool bReadOnly = false;
    const auto Frame = [&]
    {
        FImGuiTestHarness::BeginFrame();
        Table.DrawTree(bReadOnly);
        Below = ImGui::GetCursorScreenPos();
        FImGuiTestHarness::EndFrame();
    };
    Frame();
    Frame();

    // The buttons are the last thing drawn, and the one taking an argument is not among them.
    const auto Press = [&]
    {
        for (float Up = 4.0f; Up < 40.0f && Order.IsEmpty(); Up += 6.0f)
        {
            ClickAt(ImVec2(20.0f, Below.y - Up), Frame);
        }
    };
    bReadOnly = true;
    Press();
    EXPECT_EQ(Value.Presses, 0);

    bReadOnly = false;
    Press();
    EXPECT_EQ(Value.Presses, 1);
    EXPECT_EQ(Order, FString("start Press Me 0;changed 1;finish 1;"));
}
