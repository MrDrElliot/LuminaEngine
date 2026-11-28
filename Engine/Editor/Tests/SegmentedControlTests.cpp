#include <gtest/gtest.h>
#include <random>

#include "ImGuiTestHarness.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"
#include "Settings/EditorSettings.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Properties/Customizations/CoreTypeCustomization.h"

using namespace Lumina;

namespace
{
    const char* const kItems[] = { "Nowhere", "Orbit", "Free", "Both", "A segment label far too long to fit", "Six" };

    struct FDrawn
    {
        bool   bChanged = false;
        ImVec2 Min;
        ImVec2 Max;
    };

    FDrawn DrawControl(int32& Index, int32 Count, float Width = 400.0f)
    {
        FImGuiTestHarness::BeginFrame();
        FDrawn Out;
        Out.bChanged = ImGuiX::SegmentedControl("##segmented", &Index, kItems, Count, Width);
        Out.Min = ImGui::GetItemRectMin();
        Out.Max = ImGui::GetItemRectMax();
        FImGuiTestHarness::EndFrame();
        return Out;
    }

    ImVec2 SegmentCenter(const FDrawn& Drawn, float TrackWidth, int32 Count, int32 Segment)
    {
        const float SegmentWidth = TrackWidth / float(Count);
        return ImVec2(Drawn.Min.x + SegmentWidth * (float(Segment) + 0.5f), (Drawn.Min.y + Drawn.Max.y) * 0.5f);
    }

    void Mouse(ImVec2 Pos, bool bDown)
    {
        ImGui::GetIO().AddMousePosEvent(Pos.x, Pos.y);
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, bDown);
    }

    void TapKey(ImGuiKey Key, int32& Index, int32 Count)
    {
        ImGui::GetIO().AddKeyEvent(Key, true);
        DrawControl(Index, Count);
        ImGui::GetIO().AddKeyEvent(Key, false);
        DrawControl(Index, Count);
    }
}

TEST(SegmentedControl, ClickingPicksAndDraggingPastEitherEndClamps)
{
    FImGuiTestHarness Harness;
    constexpr int32 Count = 4;
    int32 Index = 0;

    ImGui::GetIO().AddMousePosEvent(-100.0f, -100.0f);
    DrawControl(Index, Count);
    const FDrawn Drawn = DrawControl(Index, Count);

    Mouse(SegmentCenter(Drawn, 400.0f, Count, 2), true);
    EXPECT_TRUE(DrawControl(Index, Count).bChanged);
    EXPECT_EQ(Index, 2);
    EXPECT_FALSE(DrawControl(Index, Count).bChanged) << "a held press changes the pick once";

    Mouse(ImVec2(Drawn.Max.x + 500.0f, Drawn.Min.y - 300.0f), true);
    DrawControl(Index, Count);
    EXPECT_EQ(Index, Count - 1);

    Mouse(ImVec2(Drawn.Min.x - 500.0f, Drawn.Max.y + 300.0f), true);
    DrawControl(Index, Count);
    EXPECT_EQ(Index, 0);

    Mouse(ImVec2(-100.0f, -100.0f), false);
    DrawControl(Index, Count);
    EXPECT_EQ(Index, 0);
}

TEST(SegmentedControl, ArrowsStepWhileFocusedAndStopAtTheEnds)
{
    FImGuiTestHarness Harness;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    constexpr int32 Count = 3;
    int32 Index = Constants::kIndexNone;

    ImGui::GetIO().AddMousePosEvent(-100.0f, -100.0f);
    DrawControl(Index, Count);
    const FDrawn Drawn = DrawControl(Index, Count);
    EXPECT_EQ(Index, Constants::kIndexNone) << "an unset index stays unset until something is picked";

    Mouse(SegmentCenter(Drawn, 400.0f, Count, 0), true);
    DrawControl(Index, Count);
    Mouse(ImVec2(-100.0f, -100.0f), false);
    DrawControl(Index, Count);
    ASSERT_EQ(Index, 0);

    for (int32 Step = 0; Step < 6; ++Step)
    {
        TapKey(ImGuiKey_RightArrow, Index, Count);
    }
    EXPECT_EQ(Index, Count - 1);

    for (int32 Step = 0; Step < 6; ++Step)
    {
        TapKey(ImGuiKey_LeftArrow, Index, Count);
    }
    EXPECT_EQ(Index, 0);
}

// Debug builds keep IM_ASSERT, so this is where a bad ID, focus or edit mark would abort the run.
TEST(SegmentedControl, RandomInputOverEveryShapeNeverAssertsOrPicksOutOfRange)
{
    FImGuiTestHarness Harness;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    std::mt19937 Rng(1234u);
    std::uniform_real_distribution<float> X(-50.0f, FImGuiTestHarness::kDisplaySize.x + 50.0f);
    std::uniform_real_distribution<float> Y(-50.0f, 200.0f);
    std::uniform_int_distribution<int32> Roll(0, 99);

    int32 Indices[4] = { 0, Constants::kIndexNone, 42, 3 };
    const ImGuiKey Keys[] = { ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_Tab, ImGuiKey_Space, ImGuiKey_Enter, ImGuiKey_Escape };

    for (int32 Frame = 0; Frame < 4000; ++Frame)
    {
        ImGuiIO& IO = ImGui::GetIO();
        IO.DeltaTime = Roll(Rng) < 5 ? 0.5f : 1.0f / 60.0f;
        IO.AddMousePosEvent(X(Rng), Y(Rng));
        if (Roll(Rng) < 30)
        {
            IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Roll(Rng) < 50);
        }
        if (Roll(Rng) < 20)
        {
            IO.AddKeyEvent(Keys[Roll(Rng) % std::size(Keys)], Roll(Rng) < 50);
        }
        if (Roll(Rng) < 3)
        {
            Indices[Roll(Rng) % 4] = Roll(Rng) - 50;
        }

        const int32 Count = 1 + Frame / 700;
        int32 Before[4];
        std::copy(std::begin(Indices), std::end(Indices), Before);

        FImGuiTestHarness::BeginFrame();
        ImGuiX::SegmentedControl("##zero", &Indices[0], kItems, Count, 0.0f);
        ImGuiX::SegmentedControl("Labeled##one", &Indices[1], kItems, Count, 300.0f);
        ImGuiX::SegmentedControl("##narrow", &Indices[2], kItems, Count, 4.0f);
        if (ImGui::BeginTable("##table", 2))
        {
            ImGui::TableNextColumn();
            ImGui::TextUnformatted("Row");
            ImGui::TableNextColumn();
            ImGuiX::SegmentedControl("##cell", &Indices[3], kItems, Count, ImGui::GetContentRegionAvail().x);
            ImGui::EndTable();
        }
        EXPECT_FALSE(ImGuiX::SegmentedControl("##empty", &Indices[0], kItems, 0));
        FImGuiTestHarness::EndFrame();

        for (int32 Slot = 0; Slot < 4; ++Slot)
        {
            if (Indices[Slot] != Before[Slot])
            {
                EXPECT_GE(Indices[Slot], 0);
                EXPECT_LT(Indices[Slot], Count);
            }
        }
    }
}

TEST(SegmentedControl, SegmentedEnumPropertyCommitsThePickedValue)
{
    FImGuiTestHarness Harness;
    RegisterPendingTypes();

    CViewportCameraSettings* Settings = GetMutableDefault<CViewportCameraSettings>();
    const EViewportPanModes Saved = Settings->MiddleMousePans;
    Settings->MiddleMousePans = EViewportPanModes::Both;

    FProperty* Property = CViewportCameraSettings::StaticClass()->GetProperty("MiddleMousePans");
    ASSERT_NE(Property, nullptr);
    ASSERT_TRUE(Property->HasEditorFlag(EPropertyEditorFlags::Segmented));
    TSharedPtr<FPropertyHandle> Handle = MakeShared<FPropertyHandle>(Settings, Property);
    FEnumPropertyCustomization Customization;

    ImVec2 Min, Max;
    auto Frame = [&]
    {
        FImGuiTestHarness::BeginFrame();
        const EPropertyChangeOp Result = Customization.UpdateAndDraw(Handle, FPropertyDrawArgs());
        Min = ImGui::GetItemRectMin();
        Max = ImGui::GetItemRectMax();
        FImGuiTestHarness::EndFrame();
        if (Result == EPropertyChangeOp::Started || Result == EPropertyChangeOp::Updated)
        {
            Customization.UpdatePropertyValue(Handle);
        }
    };

    ImGui::GetIO().AddMousePosEvent(-100.0f, -100.0f);
    Frame();
    Frame();

    const ImVec2 FirstSegment(Min.x + (Max.x - Min.x) * 0.125f, (Min.y + Max.y) * 0.5f);
    Mouse(FirstSegment, true);
    Frame();
    Mouse(FirstSegment, false);
    for (int32 Settle = 0; Settle < 4; ++Settle)
    {
        Frame();
    }

    EXPECT_EQ(Settings->MiddleMousePans, EViewportPanModes::Nowhere);
    Settings->MiddleMousePans = Saved;
}
