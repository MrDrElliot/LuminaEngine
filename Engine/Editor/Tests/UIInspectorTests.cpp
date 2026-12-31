#include <gtest/gtest.h>
#include <random>

#include "Containers/StringFormat.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "EngineStandInTestUtil.h"
#include "GUID/GUID.h"
#include "ImGuiTestHarness.h"
#include "Tools/UI/DevUI/UIInspector.h"
#include "UI/Core/UIContext.h"
#include "UI/UILibrary.h"
#include "UI/UIScreen.h"
#include "World/Subsystems/UISubsystem.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    constexpr const char* kPage = R"(<rml><head><style>
        body { display: block; color: white; }
        div { display: block; }
        #under { position: absolute; left: 900px; top: 500px; width: 600px; height: 400px; }
        #box { position: absolute; left: 960px; top: 540px; width: 480px; height: 270px; background-color: red; transition: width 0.2s; }
        #box:hover, #box.wide { width: 600px; border: 2px blue; }
        @keyframes drift { from { opacity: 0; } to { opacity: 1; } }
        .moving { animation: 1s infinite drift; }
        </style></head><body data-model="Bag">
        <div id="under"></div>
        <div id="box" class="moving" data-class-wide="Count &gt; 3">{{Count}} things</div>
        <div id="list"><p data-for="Row : Items">{{Row.Name}}</p></div>
        <input type="text" value="words"/>
        </body></rml>)";

    // The inspector over a page that fills the display, driven with a mouse and a keyboard that only ImGui knows of.
    class UIInspecting : public testing::Test
    {
    protected:

        void SetUp() override
        {
            Engine.StartUserInterface();
            World = TStrongObjectPtr<CWorld>(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
            FWorldTestAccess::CreateUIState(*World);
            Subsystem = World->EnsureSubsystem<CUISubsystem>();
            ASSERT_NE(Subsystem, nullptr);

            Bag = MakeShared<FUIValueModel>(FName("Bag"));
            Subsystem->UnloadDocument(Subsystem->LoadDocumentFromMemory("<rml><body/></rml>", "test://empty.rml"));
            ASSERT_TRUE(FUIPageLock().FindScreen(World.Get())->Context.Models->Add(Bag));
            Count = Bag->AddValue("Count", EUIVarType::Double);
            const int32 Items = Bag->AddList("Items");
            std::ignore = Bag->AddListMember(Items, "Name");
            Bag->ResizeList(Items, 12);
            for (int32 Row = 0; Row < 12; ++Row)
            {
                Bag->SetCell(Items, Row, 0, Format("Thing {}", Row));
            }
            Show();
        }

        void TearDown() override
        {
            Inspector.End();
            FWorldTestAccess::DestroySubsystems(*World);
            Engine.GetUserInterface()->ForgetWorld(*World);
            World.Reset();
            Engine.StopUserInterface();
        }

        void Show()
        {
            Document = Subsystem->LoadDocumentFromMemory(kPage, "test://page.rml");
            ASSERT_NE(Document.Handle, 0u);
            UI::ShowDocument(Document, false, false);
        }

        // Everything shares one window, so every panel is reached by scrolling and clicking.
        void Frame()
        {
            Engine.GetUserInterface()->TickWorld(*World);
            CWorld* Worlds[] = { World.Get() };
            Inspector.Begin(TSpan<CWorld* const>(Worlds, 1));
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
            ImGui::SetNextWindowSize(ImVec2(640.0f, 720.0f));
            if (ImGui::Begin("Panel", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove))
            {
                Toolbar = ImGui::GetCursorScreenPos();
                Inspector.DrawToolbar();
                Inspector.DrawPanel(Panel);
            }
            ImGui::End();
            const FVector2 Size(FImGuiTestHarness::kDisplaySize.x, FImGuiTestHarness::kDisplaySize.y);
            Inspector.DrawMarks(*ImGui::GetBackgroundDrawList(), World.Get(), FVector2(0.0f), Size, !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow));
            FImGuiTestHarness::Render();
        }

        void Click(ImVec2 At, int32 Button = ImGuiMouseButton_Left)
        {
            ImGui::GetIO().AddMousePosEvent(At.x, At.y);
            Frame();
            ImGui::GetIO().AddMouseButtonEvent(Button, true);
            Frame();
            ImGui::GetIO().AddMouseButtonEvent(Button, false);
            Frame();
        }

        NODISCARD uint64 BoxHandle() const { return UI::GetElementById(Document, "box").Handle; }

        TestUtil::FEngineStandIn Engine;
        FImGuiTestHarness        Harness;
        TStrongObjectPtr<CWorld> World;
        CUISubsystem*            Subsystem = nullptr;
        SUIDocument              Document;
        TSharedPtr<FUIValueModel> Bag;
        int32                    Count = 0;
        FUIInspector             Inspector;
        EUIInspectorPanel        Panel = EUIInspectorPanel::Elements;
        ImVec2                   Toolbar;
    };
}

TEST_F(UIInspecting, AClickOnThePictureChoosesTheElementUnderIt)
{
    Frame();
    Frame();
    Click(ImVec2(Toolbar.x + 6.0f, Toolbar.y + 6.0f));
    ASSERT_TRUE(Inspector.IsPicking());

    // The page is as large as 1920 by 1080 and the display two thirds of that.
    Click(ImVec2(1000.0f * 2.0f / 3.0f + 40.0f, 600.0f * 2.0f / 3.0f));
    EXPECT_FALSE(Inspector.IsPicking());
    const uint64 Box = BoxHandle();
    const uint64 Chosen = Inspector.Focus.Chosen;
    EXPECT_TRUE(Chosen == Box || UI::GetParentElement({ Chosen }).Handle == Box);
}

TEST_F(UIInspecting, SeekingWaitsForAPageThatHasTheElement)
{
    Subsystem->UnloadDocument(Document);
    Inspector.Seek("#box.moving");
    Frame();
    EXPECT_EQ(Inspector.Focus.Chosen, 0u);
    Show();
    Frame();
    Frame();
    EXPECT_EQ(Inspector.Focus.Chosen, BoxHandle());
}

TEST_F(UIInspecting, LeavingStopsTheRecording)
{
    const auto Watched = [this]
    {
        const FUIPageLock Pages;
        return Pages.FindScreen(World.Get())->Context.Trace != nullptr;
    };
    Frame();
    EXPECT_TRUE(Watched());
    Inspector.End();
    EXPECT_FALSE(Watched());
}

TEST_F(UIInspecting, NothingAnybodyClicksOrTypesBreaksThePage)
{
    constexpr ImGuiKey kKeys[] = { ImGuiKey_Enter, ImGuiKey_Escape, ImGuiKey_Backspace, ImGuiKey_Tab, ImGuiKey_DownArrow, ImGuiKey_Delete };
    constexpr const char* kWords[] = { "1", "12px", "div", ".moving", "Count", "{", "color: red", "-", "Count + 1", "''" };
    std::mt19937 Random(20261231);
    int32 Choices = 0;
    uint64 LastChosen = 0;
    const auto Upto = [&Random](int32 Limit) { return int32(Random() % uint32(Limit)); };
    for (int32 Round = 0; Round < int32(EUIInspectorPanel::Count) * 40; ++Round)
    {
        Panel = EUIInspectorPanel(Round % int32(EUIInspectorPanel::Count));
        if (Round % 20 == 0)
        {
            Inspector.Focus.Choose(BoxHandle());
        }
        if (Round % 57 == 56)
        {
            Subsystem->UnloadDocument(Document);
            Frame();
            Show();
        }
        for (int32 Step = 0; Step < 8; ++Step)
        {
            Bag->SetNumber(Count, double(Upto(8)));
            Bag->TouchValue(Count);
            Click(ImVec2(float(Upto(640)), float(Upto(720))), Upto(6) == 0 ? ImGuiMouseButton_Right : ImGuiMouseButton_Left);
            if (Upto(3) == 0)
            {
                ImGui::GetIO().AddInputCharactersUTF8(kWords[Upto(int32(std::size(kWords)))]);
                Frame();
            }
            const ImGuiKey Key = kKeys[Upto(int32(std::size(kKeys)))];
            ImGui::GetIO().AddKeyEvent(Key, true);
            Frame();
            ImGui::GetIO().AddKeyEvent(Key, false);
            ImGui::GetIO().AddMouseWheelEvent(0.0f, float(Upto(5) - 2));
            Frame();
            Choices += std::exchange(LastChosen, Inspector.Focus.Chosen) != Inspector.Focus.Chosen ? 1 : 0;
        }
    }
    EXPECT_GT(Choices, 50) << "the clicks have to reach the panels to mean anything";
    Inspector.End();
    Subsystem->UnloadDocument(Document);
    Show();
    Frame();
    EXPECT_EQ(UI::GetProperty(UI::GetElementById(Document, "box"), "height"), "270px");
}

TEST_F(UIInspecting, OnlyElementsOfTheOpenFileKeepTheirChanges)
{
    TVector<FUIInspectorEdit> Kept;
    Inspector.Focus.KeptFile = FName("test://page.rml");
    Inspector.Focus.Keep = [&](const FUIElement&, const FUIInspectorEdit& Edit) { Kept.Add(Edit); };
    Frame();

    const FUIPageLock Pages;
    const FUIElement* Box = Pages.FindScreen(World.Get())->Context.Resolve(BoxHandle());
    ASSERT_NE(Box, nullptr);
    Inspector.Focus.Changed(*Box, FUIInspectorEdit::EKind::Property, "width", FStringView("5px"));
    Inspector.Focus.Changed(*Box, FUIInspectorEdit::EKind::Class, "wide", {});
    ASSERT_EQ(Kept.Num(), 2);
    EXPECT_EQ(*Kept[0].Value, "5px");
    EXPECT_FALSE(Kept[1].Value.IsSet());

    Inspector.Focus.KeptFile = FName("test://other.rml");
    Inspector.Focus.Changed(*Box, FUIInspectorEdit::EKind::Property, "width", FStringView("6px"));
    EXPECT_EQ(Kept.Num(), 2);
}

TEST_F(UIInspecting, ClickingTheSamePlaceGoesOnToWhatIsBehind)
{
    // Clicks this fast would otherwise be double clicks, which stay on what they hit.
    const float DoubleClickTime = std::exchange(ImGui::GetIO().MouseDoubleClickTime, 0.0f);
    const ImVec2 OnBox(800.0f, 450.0f);
    Frame();
    Inspector.SetPicking(true);
    Click(OnBox);
    EXPECT_EQ(Inspector.Focus.Chosen, BoxHandle());

    Inspector.SetPicking(true);
    Click(OnBox);
    EXPECT_EQ(Inspector.Focus.Chosen, UI::GetElementById(Document, "under").Handle);

    // With nothing further back it starts over.
    Inspector.SetPicking(true);
    Click(OnBox);
    EXPECT_EQ(Inspector.Focus.Chosen, BoxHandle());

    Inspector.SetPicking(true);
    Click(ImVec2(OnBox.x + 20.0f, OnBox.y));
    EXPECT_EQ(Inspector.Focus.Chosen, BoxHandle());
    ImGui::GetIO().MouseDoubleClickTime = DoubleClickTime;
}
