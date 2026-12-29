#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Physics/Ray/RayCast.h"
#include "Settings/EditorSettings.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "UI/Properties/Customizations/CoreTypeCustomization.h"
#include "UI/Properties/PropertyTable.h"
#include "World/Entity/Components/TransformComponent.h"
#include "imgui_internal.h"

using namespace Lumina;

namespace
{
    class PropertyTableTest : public ::testing::Test
    {
    protected:

        void SetUp() override
        {
            RegisterPendingTypes();
            SavedLabelWidth = GetDefault<CDetailsPanelSettings>()->LabelWidth;
            GetMutableDefault<CDetailsPanelSettings>()->LabelWidth = 0.0f;
        }

        void TearDown() override
        {
            GetMutableDefault<CDetailsPanelSettings>()->LabelWidth = SavedLabelWidth;
        }

        // A struct with plain values and a list, reached through the setting that holds one since its own accessor is not exported.
        static CStruct* LayoutType()
        {
            return static_cast<FStructProperty*>(CWorldEditorSettings::StaticClass()->GetProperty(FName("EditLayout")))->GetStruct();
        }

        // Where each table of names and values puts the line between the two, in drawing order.
        static TVector<float> DividersOf(ImGuiContext& Context)
        {
            TVector<float> Result;
            for (int32 Index = 0; Index < Context.Tables.GetMapSize(); ++Index)
            {
                const ImGuiTable* Table = Context.Tables.TryGetMapData(Index);
                if (Table != nullptr && Table->LastFrameActive == Context.FrameCount && Table->ColumnsNames.size() > 0
                    && strcmp(ImGui::TableGetColumnName(Table, 0), "##Header") == 0)
                {
                    Result.Add(Table->Columns[0].MaxX);
                }
            }
            return Result;
        }

        float SavedLabelWidth = 0.0f;
        FImGuiTestHarness Harness;
    };
}

TEST_F(PropertyTableTest, TablesAtDifferentIndentsShareOneDividerThatDraggingMoves)
{
    SViewportLayoutSettings First;
    SViewportLayoutSettings Second;
    FPropertyTable Outer(&First, LayoutType());
    FPropertyTable Inner(&Second, LayoutType());

    TVector<float> Dividers;
    const auto Draw = [&]
    {
        FImGuiTestHarness::BeginFrame();
        Outer.DrawTree(false);
        ImGui::Indent(40.0f);
        Inner.DrawTree(false);
        Dividers = DividersOf(*GImGui);
        FImGuiTestHarness::EndFrame();
    };
    ImGuiIO& IO = ImGui::GetIO();
    IO.AddMousePosEvent(900.0f, 700.0f);
    for (int32 Frame = 0; Frame < 4; ++Frame)
    {
        Draw();
    }
    ASSERT_EQ(Dividers.Num(), 2);
    EXPECT_NEAR(Dividers[0], Dividers[1], 1.5f);

    const float Before = Dividers[0];
    const float GripY = 50.0f;
    IO.AddMousePosEvent(Before, GripY);
    Draw();
    IO.AddMouseButtonEvent(0, true);
    Draw();
    IO.AddMousePosEvent(Before + 120.0f, GripY);
    Draw();
    Draw();
    IO.AddMouseButtonEvent(0, false);
    Draw();
    Draw();
    ASSERT_EQ(Dividers.Num(), 2);
    EXPECT_NEAR(Dividers[0], Before + 120.0f, 6.0f);
    EXPECT_NEAR(Dividers[0], Dividers[1], 1.5f);
    EXPECT_GT(GetDefault<CDetailsPanelSettings>()->LabelWidth, 0.0f);

    for (int32 Click = 0; Click < 2; ++Click)
    {
        IO.AddMouseButtonEvent(0, true);
        Draw();
        IO.AddMouseButtonEvent(0, false);
        Draw();
    }
    Draw();
    EXPECT_EQ(GetDefault<CDetailsPanelSettings>()->LabelWidth, 0.0f);
    EXPECT_NEAR(Dividers[0], Before, 1.5f);
    EXPECT_EQ(ImGui::GetActiveID(), 0u) << "the double click must not reach the value beside the divider";
}

TEST_F(PropertyTableTest, ALoneCategoryUnderAHeadingTakesNoHeaderOfItsOwn)
{
    SViewportLayoutSettings Value;
    FPropertyTable Table(&Value, LayoutType());
    Table.SetShowSearchBar(false);
    const auto HeightOf = [&]
    {
        float Height = 0.0f;
        for (int32 Frame = 0; Frame < 3; ++Frame)
        {
            FImGuiTestHarness::BeginFrame();
            Table.DrawTree(false);
            Height = ImGui::GetCursorPosY();
            FImGuiTestHarness::EndFrame();
        }
        return Height;
    };

    const float Boxed = HeightOf();
    Table.SetHeading(FName("Layout"));
    const float Plain = HeightOf();
    EXPECT_LT(Plain, Boxed - ImGui::GetFontSize());
    EXPECT_FALSE(Table.IsEmpty());
    EXPECT_TRUE(FPropertyTable().IsEmpty());
}

TEST_F(PropertyTableTest, AddingToAListIsOneEditAndEmptyingItIsAnother)
{
    SViewportLayoutSettings Value;
    FPropertyTable Table(&Value, LayoutType());
    Table.SetShowSearchBar(false);
    int32 Started = 0;
    int32 Finished = 0;
    Table.SetStartEditCallback([&](const FPropertyChangedEvent&) { ++Started; });
    Table.SetFinishEditCallback([&](const FPropertyChangedEvent&) { ++Finished; });

    ImRect Controls;
    const auto Draw = [&]
    {
        FImGuiTestHarness::BeginFrame();
        Table.DrawTree(false);
        for (int32 Index = 0; Index < GImGui->Tables.GetMapSize(); ++Index)
        {
            const ImGuiTable* Row = GImGui->Tables.TryGetMapData(Index);
            if (Row == nullptr || Row->LastFrameActive != GImGui->FrameCount)
            {
                continue;
            }
            for (int32 Column = 0; Column < Row->ColumnsCount; ++Column)
            {
                if (strcmp(ImGui::TableGetColumnName(Row, Column), "##Extra") == 0 && Controls.Min.x == 0.0f)
                {
                    Controls = ImRect(Row->Columns[Column].WorkMinX, Row->OuterRect.Min.y, Row->Columns[Column].WorkMaxX, Row->OuterRect.Max.y);
                }
            }
        }
        FImGuiTestHarness::EndFrame();
    };
    const auto Click = [&](float X)
    {
        ImGuiIO& IO = ImGui::GetIO();
        IO.AddMousePosEvent(X, Controls.GetCenter().y);
        Draw();
        IO.AddMouseButtonEvent(0, true);
        Draw();
        IO.AddMouseButtonEvent(0, false);
        Draw();
        Draw();
    };
    Draw();
    Draw();
    ASSERT_GT(Controls.GetWidth(), 0.0f);

    Click(Controls.Min.x + 6.0f);
    EXPECT_EQ(Value.Panes.Num(), 1);
    EXPECT_EQ(Started, 1);
    EXPECT_EQ(Finished, 1);

    Click(Controls.Max.x - 6.0f);
    EXPECT_EQ(Value.Panes.Num(), 0);
    EXPECT_EQ(Started, 2);
    EXPECT_EQ(Finished, 2);
}

TEST_F(PropertyTableTest, ACategoryFoldsFromAnywhereAlongItsRow)
{
    SViewportLayoutSettings Value;
    FPropertyTable Table(&Value, LayoutType());
    Table.SetShowSearchBar(false);
    float Height = 0.0f;
    const auto Draw = [&]
    {
        FImGuiTestHarness::BeginFrame();
        Table.DrawTree(false);
        Height = ImGui::GetCursorPosY();
        FImGuiTestHarness::EndFrame();
    };
    ImGuiIO& IO = ImGui::GetIO();
    IO.AddMousePosEvent(FImGuiTestHarness::kDisplaySize.x - 30.0f, 14.0f);
    for (int32 Frame = 0; Frame < 3; ++Frame)
    {
        Draw();
    }
    const float Open = Height;
    IO.AddMouseButtonEvent(0, true);
    Draw();
    IO.AddMouseButtonEvent(0, false);
    Draw();
    Draw();
    EXPECT_LT(Height, Open * 0.75f);
}

TEST_F(PropertyTableTest, ATransformIsAsManyEvenLinesAsItNames)
{
    STransformComponent Value;
    const TSharedPtr<FPropertyHandle> Handle = MakeShared<FPropertyHandle>(&Value, STransformComponent::StaticStruct()->GetProperty("Transform"));
    FTransformPropertyCustomization Customization;
    ASSERT_EQ(Customization.GetLineNames().Num(), 3);

    for (const bool bNamed : { false, true })
    {
        Customization.bLinesNamed = bNamed;
        FImGuiTestHarness::BeginFrame();
        ImGui::BeginGroup();
        Customization.UpdateAndDraw(Handle, FPropertyDrawArgs{});
        ImGui::EndGroup();
        EXPECT_NEAR(ImGui::GetItemRectSize().y, ImGui::GetFrameHeight() * 3.0f + ImGui::GetStyle().ItemSpacing.y * 2.0f, 0.5f);
        FImGuiTestHarness::EndFrame();
    }
}

TEST_F(PropertyTableTest, ATransformLineGoesBackToItsDefaultByItself)
{
    STransformComponent Value;
    STransformComponent Default;
    Value.Transform.SetLocation(FVector3(1.0f, 2.0f, 3.0f));
    Value.Transform.SetScale(FVector3(2.0f));
    const FPropertyHandle Handle(&Value, &Default, STransformComponent::StaticStruct()->GetProperty("Transform"));
    FTransformPropertyCustomization Customization;

    EXPECT_TRUE(Customization.LineDiffers(Handle, 0));
    EXPECT_FALSE(Customization.LineDiffers(Handle, 1));
    EXPECT_TRUE(Customization.LineDiffers(Handle, 2));

    Customization.ResetLine(Handle, 0);
    EXPECT_FALSE(Customization.LineDiffers(Handle, 0));
    EXPECT_TRUE(Customization.LineDiffers(Handle, 2));
    EXPECT_EQ(Value.Transform.GetScale(), FVector3(2.0f));
}

TEST_F(PropertyTableTest, ARotationKeepsItsValueThroughTheDegreesItIsShownIn)
{
    CStruct* Type = FindObject<CStruct>(FName("SQueryShape"));
    ASSERT_NE(Type, nullptr);
    SQueryShape Value;
    Value.Rotation = FQuat(Math::Radians(FVector3(10.0f, 80.0f, -35.0f)));
    const SQueryShape Before = Value;
    const TSharedPtr<FPropertyHandle> Handle = MakeShared<FPropertyHandle>(&Value, Type->GetProperty("Rotation"));
    FRotationPropertyCustomization Customization;

    FImGuiTestHarness::BeginFrame();
    EXPECT_EQ(Customization.UpdateAndDraw(Handle, FPropertyDrawArgs{}), EPropertyChangeOp::None);
    Customization.UpdatePropertyValue(Handle);
    FImGuiTestHarness::EndFrame();
    EXPECT_EQ(Value.Rotation, Before.Rotation);
}

TEST_F(PropertyTableTest, OnlyChangedLeavesWhatDiffersFromItsDefault)
{
    SViewportLayoutSettings Value;
    FPropertyTable Table(&Value, LayoutType());
    Table.SetShowSearchBar(false);
    const auto HeightOf = [&]
    {
        FImGuiTestHarness::BeginFrame();
        Table.DrawTree(false);
        const float Height = ImGui::GetCursorPosY();
        FImGuiTestHarness::EndFrame();
        return Height;
    };
    HeightOf();
    const float Whole = HeightOf();

    const FPropertySearch Changed{ {}, true };
    EXPECT_FALSE(Table.MatchesSearch(Changed, "Layout"));

    Value.MainShare = 0.5f;
    EXPECT_TRUE(Table.MatchesSearch(Changed, "Layout"));
    HeightOf();
    EXPECT_LT(HeightOf(), Whole);

    EXPECT_TRUE(Table.MatchesSearch({}, "Layout"));
    EXPECT_GE(HeightOf(), Whole);
}

TEST_F(PropertyTableTest, DraggingAListElementIsOneEditThatKeepsTheOthersInOrder)
{
    SViewportLayoutSettings Value;
    Value.Panes.SetNum(4);
    for (int32 Index = 0; Index < Value.Panes.Num(); ++Index)
    {
        Value.Panes[Index].Slot = 10 * (Index + 1);
    }

    FPropertyTable Table(&Value, LayoutType());
    Table.SetShowSearchBar(false);
    int32 Started = 0;
    int32 Finished = 0;
    Table.SetStartEditCallback([&](const FPropertyChangedEvent&) { ++Started; });
    Table.SetFinishEditCallback([&](const FPropertyChangedEvent&) { ++Finished; });

    // The control cells of every row, the list's own first and then one per element.
    TVector<ImRect> Controls;
    const auto Draw = [&]
    {
        FImGuiTestHarness::BeginFrame();
        Table.DrawTree(false);
        Controls.Reset();
        for (int32 Index = 0; Index < GImGui->Tables.GetMapSize(); ++Index)
        {
            const ImGuiTable* Row = GImGui->Tables.TryGetMapData(Index);
            if (Row == nullptr || Row->LastFrameActive != GImGui->FrameCount)
            {
                continue;
            }
            for (int32 Column = 0; Column < Row->ColumnsCount; ++Column)
            {
                if (strcmp(ImGui::TableGetColumnName(Row, Column), "##Extra") == 0)
                {
                    Controls.Add(ImRect(Row->Columns[Column].WorkMinX, Row->OuterRect.Min.y, Row->Columns[Column].WorkMaxX, Row->OuterRect.Max.y));
                }
            }
        }
        FImGuiTestHarness::EndFrame();
    };
    for (int32 Frame = 0; Frame < 4; ++Frame)
    {
        Draw();
    }
    Algo::Sort(Controls, [](const ImRect& A, const ImRect& B) { return A.Min.y < B.Min.y; });
    ASSERT_GE(Controls.Num(), 5);

    ImGuiIO& IO = ImGui::GetIO();
    const auto Drag = [&](int32 From, float ToY, bool bCancel)
    {
        IO.AddMousePosEvent(Controls[From + 1].Min.x + 6.0f, Controls[From + 1].GetCenter().y);
        Draw();
        IO.AddMouseButtonEvent(0, true);
        Draw();
        IO.AddMousePosEvent(Controls[From + 1].Min.x + 6.0f, ToY);
        Draw();
        Draw();
        if (bCancel)
        {
            IO.AddKeyEvent(ImGuiKey_Escape, true);
            Draw();
            IO.AddKeyEvent(ImGuiKey_Escape, false);
        }
        IO.AddMouseButtonEvent(0, false);
        Draw();
        Draw();
        Algo::Sort(Controls, [](const ImRect& A, const ImRect& B) { return A.Min.y < B.Min.y; });
    };
    const auto Order = [&]
    {
        FString Out;
        for (const SViewportPaneSettings& Pane : Value.Panes)
        {
            Out += Format("{} ", Pane.Slot);
        }
        return Out;
    };

    // The elements are open, so the lower half of one lies among its own fields.
    const TVector<ImRect> Rows = Controls;
    Drag(0, Rows[4].Min.y - 10.0f, false);
    EXPECT_EQ(Order(), FString("20 30 10 40 "));
    EXPECT_EQ(Started, 1);
    EXPECT_EQ(Finished, 1);

    Drag(3, Rows[1].Min.y + 2.0f, false);
    EXPECT_EQ(Order(), FString("40 20 30 10 "));
    EXPECT_EQ(Finished, 2);

    Drag(0, Rows[4].Max.y + 40.0f, true);
    Drag(2, Rows[3].GetCenter().y, false);
    EXPECT_EQ(Order(), FString("40 20 30 10 ")) << "neither a canceled drag nor one back to its own place";
    EXPECT_EQ(Started, 2);
}

TEST(NumericFormat, ShowsOnlyTheDecimalsAValueNeeds)
{
    const auto Shown = [](float Value, const char* Format)
    {
        char Text[64];
        ImFormatString(Text, sizeof(Text), *ImGuiX::TrimmedFormat(Format, ImGuiDataType_Float, &Value), Value);
        return FString(Text);
    };
    EXPECT_STREQ(*Shown(0.0f, "%.3f m"), "0 m");
    EXPECT_STREQ(*Shown(12.0f, "%.3f m"), "12 m");
    EXPECT_STREQ(*Shown(2.4f, "%.3f"), "2.4");
    EXPECT_STREQ(*Shown(-1.25f, "%.3f%%"), "-1.25%");
    EXPECT_STREQ(*Shown(100.0f, "%.3f"), "100");
    EXPECT_STREQ(*Shown(0.0001f, "%.3f"), "0.0001");
    EXPECT_STREQ(*Shown(-0.0000043f, "%.3f"), "0");

    const int32 Whole = 100;
    EXPECT_STREQ(*ImGuiX::TrimmedFormat("%d", ImGuiDataType_S32, &Whole), "%d");
}
