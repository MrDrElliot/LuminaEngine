#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "Containers/StringFormat.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/Structured/JsonStructuredArchive.h"
#include "Core/UpdateContext.h"
#include "Settings/EditorSettings.h"
#include "UI/Tools/ViewModeMenu.h"
#include "UI/Tools/WorldEditorTool.h"
#include "World/Subsystems/CameraSubsystem.h"
#include "World/World.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/SystemSingletons.h"
#include "WorldTestAccess.h"
#include <imgui_internal.h>

using namespace Lumina;

namespace
{
    constexpr float kStripWidth = 18.0f;
    constexpr float kFrameSeconds = 1.0f / 60.0f;

    // The world editor's viewport panel with its own layout, and nothing drawn in the main view.
    class FPanesTestTool : public FWorldEditorTool
    {
    public:
        explicit FPanesTestTool(CWorld* InWorld)
            : FWorldEditorTool(nullptr, InWorld)
        {}

        void OnInitialize() override {}
        void DrawViewport(const FUpdateContext&, ImTextureRef) override { MainWidth = ImGui::GetContentRegionAvail().x; }
        SViewportLayoutSettings& GetViewportLayout() override { return Layout; }
        void OnViewportLayoutEdited() override { ++Edits; }

        using FWorldEditorTool::DrawViewportPanel;
        using FWorldEditorTool::FindViewportPane;
        using FWorldEditorTool::EditHoveredView;
        using FWorldEditorTool::IsGameView;
        using FWorldEditorTool::RebindToWorld;
        using FWorldEditorTool::ToggleGameViewMode;

        SSceneViewSettings& MainView() { return GetWorld()->GetRenderSettings().MainView; }

        bool IsDrawn(int32 Slot)
        {
            const FViewportPaneState* Pane = FindViewportPane(Slot);
            return Pane != nullptr && Pane->DrawnFrame == ImGui::GetFrameCount();
        }

        SViewportLayoutSettings Layout;
        float MainWidth = 0.0f;
        int32 Edits = 0;
    };

    CWorld* MakeWorld()
    {
        STransformComponent::StaticStruct();
        SNameComponent::StaticStruct();
        SCameraComponent::StaticStruct();
        RegisterPendingTypes();
        CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        FWorldTestAccess::SetWorldType(*World, EWorldType::Editor);
        FWorldTestAccess::CreateSubsystem(*World, CCameraSubsystem::StaticClass());
        World->GetEntityRegistry().Ctx().Emplace<SCameraGlobalState>();
        FWorldTestAccess::CreateSingletonEntity(*World);
        return World;
    }

    struct FPanesRig
    {
        FImGuiTestHarness   Harness;
        CWorld*             World = MakeWorld();
        FPanesTestTool      Tool{ World };

        explicit FPanesRig(int32 NumViews)
        {
            for (int32 Index = 0; Index < NumViews; ++Index)
            {
                Tool.Layout.Panes.Emplace();
            }
            MoveTo(200.0f, 400.0f);
        }

        ~FPanesRig() { FWorldTestAccess::DestroySubsystems(*World); }

        void Frame()
        {
            FImGuiTestHarness::BeginFrame();
            Tool.DrawViewportPanel(FUpdateContext{});
            FImGuiTestHarness::EndFrame();
        }

        void Wait(double Seconds)
        {
            for (double Passed = 0.0; Passed < Seconds; Passed += kFrameSeconds)
            {
                Frame();
            }
        }

        void MoveTo(float X, float Y)
        {
            ImGui::GetIO().AddMousePosEvent(X, Y);
            Frame();
            Frame();
        }

        void Button(bool bDown)
        {
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, bDown);
            Frame();
            Frame();
        }

        void Click()
        {
            Button(true);
            Button(false);
        }

        static ImGuiWindow* FindWindow(const char* Part)
        {
            for (ImGuiWindow* Window : ImGui::GetCurrentContext()->Windows)
            {
                if (Window->Active && strstr(Window->Name, Part) != nullptr)
                {
                    return Window;
                }
            }
            return nullptr;
        }

        // Sweeps the cursor along a view's header until it is over the button.
        bool PressHeaderButton(const char* WindowPart, const char* Button)
        {
            ImGuiWindow* Window = FindWindow(WindowPart);
            if (Window == nullptr)
            {
                return false;
            }
            const ImGuiID Wanted = ImHashStr(Button, 0, Window->ID);
            const ImVec2 Start = Window->InnerRect.Min;
            for (float X = 8.0f; X < Window->InnerRect.GetWidth(); X += 6.0f)
            {
                MoveTo(Start.x + X, Start.y + 14.0f);
                if (ImGui::GetCurrentContext()->HoveredIdPreviousFrame == Wanted)
                {
                    Click();
                    return true;
                }
            }
            return false;
        }

        // Runs the cursor down an open menu until it is over the row.
        bool HoverRow(const char* MenuWindow, const char* Row)
        {
            ImGuiWindow* Window = FindWindow(MenuWindow);
            if (Window == nullptr)
            {
                return false;
            }
            const ImGuiID Wanted = ImHashStr("", 0, ImHashStr(Row, 0, Window->ID));
            const ImRect Rows = Window->InnerRect;
            for (float Y = 4.0f; Y < Rows.GetHeight(); Y += 6.0f)
            {
                MoveTo(Rows.Min.x + 20.0f, Rows.Min.y + Y);
                if (ImGui::GetCurrentContext()->HoveredIdPreviousFrame == Wanted)
                {
                    return true;
                }
            }
            return false;
        }

        // Where the splitter sits, one pixel into it.
        float SplitterX() const
        {
            const ImGuiWindow* Column = FindWindow("##ViewColumn");
            return Column != nullptr ? Column->Pos.x + 1.0f : 0.0f;
        }
    };
}

TEST(ViewportPanes, ACollapsedColumnSlidesOutUnderTheCursorAndGoesBackWhenItLeaves)
{
    FPanesRig Rig(1);
    const float BesideWidth = Rig.Tool.MainWidth;
    EXPECT_TRUE(Rig.Tool.IsDrawn(1));

    Rig.Tool.Layout.bAutoCollapse = true;
    Rig.Wait(0.6);
    EXPECT_FALSE(Rig.Tool.IsDrawn(1));
    EXPECT_GT(Rig.Tool.MainWidth, BesideWidth);
    EXPECT_FLOAT_EQ(Rig.Tool.MainWidth, FImGuiTestHarness::kDisplaySize.x - kStripWidth);

    // Sliding over the main view must not resize it, which would reallocate every render target.
    Rig.MoveTo(FImGuiTestHarness::kDisplaySize.x - 5.0f, 300.0f);
    EXPECT_FALSE(Rig.Tool.IsDrawn(1));
    Rig.Wait(0.3);
    EXPECT_TRUE(Rig.Tool.IsDrawn(1));
    EXPECT_FLOAT_EQ(Rig.Tool.MainWidth, FImGuiTestHarness::kDisplaySize.x - kStripWidth);

    Rig.MoveTo(1000.0f, 300.0f);
    Rig.Wait(1.0);
    EXPECT_TRUE(Rig.Tool.IsDrawn(1));

    Rig.MoveTo(200.0f, 300.0f);
    EXPECT_TRUE(Rig.Tool.IsDrawn(1));
    Rig.Wait(0.6);
    EXPECT_FALSE(Rig.Tool.IsDrawn(1));
}

TEST(ViewportPanes, ADragAcrossTheStripLeavesTheColumnShutAndAClickOpensItAtOnce)
{
    FPanesRig Rig(1);
    Rig.Tool.Layout.bAutoCollapse = true;
    Rig.Wait(0.6);

    Rig.Button(true);
    Rig.MoveTo(FImGuiTestHarness::kDisplaySize.x - 5.0f, 300.0f);
    Rig.Wait(0.5);
    EXPECT_FALSE(Rig.Tool.IsDrawn(1));

    Rig.MoveTo(200.0f, 300.0f);
    Rig.Button(false);
    ImGui::GetIO().AddMousePosEvent(FImGuiTestHarness::kDisplaySize.x - 5.0f, 300.0f);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    Rig.Frame();
    Rig.Frame();
    Rig.Frame();
    EXPECT_TRUE(Rig.Tool.IsDrawn(1));
    Rig.Button(false);

    // Pressing on the main view puts it away without the wait.
    Rig.MoveTo(200.0f, 300.0f);
    Rig.Button(true);
    EXPECT_FALSE(Rig.Tool.IsDrawn(1));
    Rig.Button(false);
}

TEST(ViewportPanes, DraggingTheSplitterToTheEdgeCollapsesAndKeepsTheOldWidth)
{
    FPanesRig Rig(1);
    Rig.Tool.Layout.MainShare = 0.6f;
    Rig.Frame();

    Rig.MoveTo(Rig.SplitterX(), 300.0f);
    Rig.Button(true);
    Rig.MoveTo(900.0f, 300.0f);
    EXPECT_NEAR(Rig.Tool.Layout.MainShare, 900.0f / 1276.0f, 0.01f);
    Rig.Button(false);
    EXPECT_FALSE(Rig.Tool.Layout.bAutoCollapse);
    const float Share = Rig.Tool.Layout.MainShare;

    Rig.MoveTo(Rig.SplitterX(), 300.0f);
    Rig.Button(true);
    Rig.MoveTo(1270.0f, 300.0f);
    EXPECT_FALSE(Rig.Tool.Layout.bAutoCollapse);
    Rig.Button(false);
    EXPECT_TRUE(Rig.Tool.Layout.bAutoCollapse);
    EXPECT_FLOAT_EQ(Rig.Tool.Layout.MainShare, Share);
    EXPECT_EQ(Rig.Tool.Edits, 2);
}

TEST(ViewportPanes, AViewPopsOutIntoItsOwnWindowAndGoesBack)
{
    FPanesRig Rig(2);
    ASSERT_TRUE(Rig.PressHeaderButton("##ViewPane", LE_ICON_OPEN_IN_NEW "##PopOut"));
    EXPECT_EQ(Rig.Tool.Edits, 1);

    const bool bFirst = Rig.Tool.Layout.Panes[0].bPoppedOut;
    EXPECT_NE(bFirst, Rig.Tool.Layout.Panes[1].bPoppedOut);
    const int32 Slot = Rig.Tool.Layout.Panes[bFirst ? 0 : 1].Slot;
    const FString Name = Format("###EditorView{}", Slot);
    const ImGuiWindow* Window = FPanesRig::FindWindow(*Name);
    ASSERT_NE(Window, nullptr);
    EXPECT_EQ(Window->ParentWindow, nullptr);
    EXPECT_TRUE(Rig.Tool.IsDrawn(1));
    EXPECT_TRUE(Rig.Tool.IsDrawn(2));

    ASSERT_TRUE(Rig.PressHeaderButton(*Name, LE_ICON_DOCK_RIGHT "##PopOut"));
    EXPECT_FALSE(Rig.Tool.Layout.Panes[0].bPoppedOut || Rig.Tool.Layout.Panes[1].bPoppedOut);
    Rig.Frame();
    EXPECT_EQ(FPanesRig::FindWindow(*Name), nullptr);
}

TEST(ViewportPanes, TheMainViewTakesThePanelOnceEveryViewIsPoppedOut)
{
    FPanesRig Rig(2);
    Rig.Tool.Layout.bAutoCollapse = true;
    for (SViewportPaneSettings& Pane : Rig.Tool.Layout.Panes)
    {
        Pane.bPoppedOut = true;
    }
    Rig.Wait(0.5);
    EXPECT_FLOAT_EQ(Rig.Tool.MainWidth, FImGuiTestHarness::kDisplaySize.x);
    EXPECT_TRUE(Rig.Tool.IsDrawn(1));
    EXPECT_TRUE(Rig.Tool.IsDrawn(2));
}

TEST(ViewportPanes, ClosingAViewLeavesTheOthersTheirCameras)
{
    FPanesRig Rig(3);
    for (int32 Slot = 1; Slot <= 3; ++Slot)
    {
        Rig.Tool.FindViewportPane(Slot)->Yaw = float(Slot);
    }

    Rig.Tool.Layout.Panes.RemoveAt(0);
    Rig.Frame();
    EXPECT_EQ(Rig.Tool.FindViewportPane(1), nullptr);
    EXPECT_FLOAT_EQ(Rig.Tool.FindViewportPane(2)->Yaw, 2.0f);
    EXPECT_FLOAT_EQ(Rig.Tool.FindViewportPane(3)->Yaw, 3.0f);

    // A new view takes the free place with a camera of its own.
    Rig.Tool.Layout.Panes.Emplace();
    Rig.Frame();
    EXPECT_EQ(Rig.Tool.Layout.Panes.Last().Slot, 1);
    EXPECT_NE(Rig.Tool.FindViewportPane(1)->Yaw, 1.0f);
}

TEST(ViewportPanes, AHandEditedLayoutStillGivesEachViewItsOwnPlace)
{
    FPanesRig Rig(3);
    Rig.Tool.Layout.Panes[0].Slot = 2;
    Rig.Tool.Layout.Panes[1].Slot = 2;
    Rig.Tool.Layout.Panes[2].Slot = 40;
    Rig.Frame();
    EXPECT_EQ(Rig.Tool.Layout.Panes[0].Slot, 2);
    EXPECT_EQ(Rig.Tool.Layout.Panes[1].Slot, 1);
    EXPECT_EQ(Rig.Tool.Layout.Panes[2].Slot, 3);
}

TEST(ViewportPanes, PickingAModeInOneViewLeavesTheOthersAsTheyWere)
{
    FPanesRig Rig(2);
    ASSERT_TRUE(Rig.PressHeaderButton("##ViewPane", "###PaneView"));
    ASSERT_TRUE(Rig.HoverRow("##Popup_", "###ViewMode"));
    Rig.Click();
    Rig.Wait(0.3);
    ASSERT_TRUE(Rig.HoverRow("##Menu_", "Base Color"));
    Rig.Click();

    const SSceneViewSettings& First  = Rig.Tool.Layout.Panes[0].View;
    const SSceneViewSettings& Second = Rig.Tool.Layout.Panes[1].View;
    const bool bFirst = First.Mode == ESceneViewMode::BaseColor;
    EXPECT_EQ((bFirst ? First : Second).Mode, ESceneViewMode::BaseColor);
    EXPECT_EQ((bFirst ? Second : First).Mode, ESceneViewMode::Lit);
    EXPECT_EQ(Rig.Tool.MainView().Mode, ESceneViewMode::Lit);
    EXPECT_EQ(Rig.Tool.Edits, 1);
}

TEST(ViewportPanes, AnExtraViewCannotPickAModeOnlyTheMainViewHas)
{
    FPanesRig Rig(1);
    ASSERT_TRUE(Rig.PressHeaderButton("##ViewPane", "###PaneView"));
    ASSERT_TRUE(Rig.HoverRow("##Popup_", "###ViewMode"));
    Rig.Click();
    Rig.Wait(0.3);
    Rig.HoverRow("##Menu_", "Velocity");
    Rig.Click();
    EXPECT_EQ(Rig.Tool.Layout.Panes[0].View.Mode, ESceneViewMode::Lit);
    EXPECT_EQ(Rig.Tool.Edits, 0);
}

TEST(ViewportPanes, OverlaysGoOnOneAfterAnotherWithoutClosingTheMenu)
{
    FPanesRig Rig(1);
    ASSERT_TRUE(Rig.PressHeaderButton("##ViewPane", "###PaneView"));
    ASSERT_TRUE(Rig.HoverRow("##Popup_", "Overlays"));
    Rig.Click();
    Rig.Wait(0.3);
    ASSERT_TRUE(Rig.HoverRow("##Menu_", "Navigation"));
    Rig.Click();
    ASSERT_TRUE(Rig.HoverRow("##Menu_", "Skeletons"));
    Rig.Click();

    const SSceneViewSettings& View = Rig.Tool.Layout.Panes[0].View;
    EXPECT_TRUE(View.Shows(ESceneOverlay::Navigation));
    EXPECT_TRUE(View.Shows(ESceneOverlay::Skeletons));
    EXPECT_FALSE(View.Shows(ESceneOverlay::Collision));
    EXPECT_EQ(Rig.Tool.MainView().Overlays, SSceneViewSettings().Overlays);
}

TEST(ViewportPanes, GameViewTogglesOnlyTheViewUnderTheCursor)
{
    FPanesRig Rig(1);
    SViewportPaneSettings& Pane = Rig.Tool.Layout.Panes[0];
    const auto OverPane = [&Rig] { Rig.MoveTo(Rig.SplitterX() + 200.0f, 400.0f); };

    OverPane();
    Rig.Tool.ToggleGameViewMode();
    EXPECT_FALSE(Pane.View.Shows(ESceneOverlay::Editor));
    EXPECT_FALSE(Rig.Tool.IsGameView());
    EXPECT_EQ(Rig.Tool.Edits, 1);

    Rig.MoveTo(200.0f, 400.0f);
    Rig.Tool.ToggleGameViewMode();
    EXPECT_TRUE(Rig.Tool.IsGameView());
    EXPECT_EQ(Rig.Tool.Edits, 1);

    // A game camera's view never draws the marks, so its setting stays for when it becomes something else.
    Pane.Kind = EViewportPaneKind::Game;
    Pane.View.SetOverlay(ESceneOverlay::Editor, true);
    OverPane();
    Rig.Tool.ToggleGameViewMode();
    EXPECT_TRUE(Pane.View.Shows(ESceneOverlay::Editor));
}

TEST(ViewportPanes, TheMainViewKeepsItsSettingsWhenItsWorldIsSwapped)
{
    FPanesRig Rig(0);
    Rig.Tool.MainView().Mode = ESceneViewMode::Roughness;
    Rig.Tool.MainView().SetOverlay(ESceneOverlay::Collision, true);

    CWorld* Play = MakeWorld();
    CWorld* Edited = Rig.Tool.GetWorld();
    Rig.Tool.RebindToWorld(Play);
    EXPECT_EQ(Rig.Tool.MainView().Mode, ESceneViewMode::Roughness);
    EXPECT_TRUE(Rig.Tool.MainView().Shows(ESceneOverlay::Collision));

    Rig.Tool.MainView().Mode = ESceneViewMode::Unlit;
    EXPECT_EQ(Edited->GetRenderSettings().MainView.Mode, ESceneViewMode::Roughness);
    Rig.Tool.RebindToWorld(Edited);
    FWorldTestAccess::DestroySubsystems(*Play);
}

TEST(ViewportPanes, EachViewsSettingsAreSavedWithItsLayout)
{
    const FPanesRig Rig(0);
    CWorldEditorSettings* Saved  = NewObjectUnowned<CWorldEditorSettings>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    CWorldEditorSettings* Loaded = NewObjectUnowned<CWorldEditorSettings>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    SViewportLayoutSettings& Written = Saved->EditLayout;
    Written.Panes.Emplace();
    Written.Panes.Emplace();
    Written.Panes.Emplace();
    Written.Panes[0].View.Mode       = ESceneViewMode::LightComplexity;
    Written.Panes[1].View.bWireframe = true;
    Written.Panes[1].View.Overlays   = ESceneOverlay::Collision | ESceneOverlay::Simulation;
    Written.Panes[2].View.Overlays   = ESceneOverlay::None;

    FJsonValue Json = FJsonValue::MakeObject();
    FJsonStructuredArchive::SaveStruct(Json, CWorldEditorSettings::StaticClass(), Saved);
    FJsonStructuredArchive::LoadStruct(Json, CWorldEditorSettings::StaticClass(), Loaded);
    const SViewportLayoutSettings& Read = Loaded->EditLayout;

    ASSERT_EQ(Read.Panes.Num(), 3);
    EXPECT_EQ(Read.Panes[0].View.Mode, ESceneViewMode::LightComplexity);
    EXPECT_EQ(Read.Panes[0].View.Overlays, SSceneViewSettings().Overlays);
    EXPECT_EQ(Read.Panes[1].View.Mode, ESceneViewMode::Lit);
    EXPECT_TRUE(Read.Panes[1].View.bWireframe);
    EXPECT_EQ(Read.Panes[1].View.Overlays, ESceneOverlay::Collision | ESceneOverlay::Simulation);
    EXPECT_EQ(Read.Panes[2].View.Overlays, ESceneOverlay::None);
}

TEST(ViewModeMenu, EveryModeAndOverlayIsOffered)
{
    constexpr int32 kUnusedMode = 19;
    for (int32 Mode = 0; Mode <= (int32)ESceneViewMode::WorldDistanceField; ++Mode)
    {
        if (Mode != kUnusedMode)
        {
            EXPECT_STRNE(ViewModeMenu::GetModeLabel((ESceneViewMode)Mode), "Unknown") << Mode;
        }
    }

    ESceneOverlay Offered = ESceneOverlay::Editor;
    for (const ViewModeMenu::FOverlayEntry& Entry : ViewModeMenu::GetOverlays())
    {
        Offered |= Entry.Overlay;
    }
    EXPECT_EQ((uint32)Offered, (1u << kNumSceneOverlays) - 1u);
}

TEST(ViewModeMenu, TurningOffAForcedOverlayStopsForcingIt)
{
    FConsoleRegistry& Console = FConsoleRegistry::Get();
    Console.SetAs("Nav.DrawDebug", true);

    SSceneViewSettings View;
    ViewModeMenu::ToggleOverlay(View, ESceneOverlay::Navigation);
    EXPECT_FALSE(Console.GetAs<bool>("Nav.DrawDebug"));
    EXPECT_FALSE(View.Shows(ESceneOverlay::Navigation));

    ViewModeMenu::ToggleOverlay(View, ESceneOverlay::Navigation);
    EXPECT_FALSE(Console.GetAs<bool>("Nav.DrawDebug"));
    EXPECT_TRUE(View.Shows(ESceneOverlay::Navigation));
}
