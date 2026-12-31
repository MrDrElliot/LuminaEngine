#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "EngineStandInTestUtil.h"
#include "Events/Event.h"
#include "GUID/GUID.h"
#include "Input/InputContext.h"
#include "Input/InputViewport.h"
#include "ScriptTestUtil.h"
#include "UI/UILibrary.h"
#include "UI/UIManager.h"
#include "World/Subsystems/UISubsystem.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    // A world that shows pages, with a keyboard and a mouse that reach them.
    class UIPages : public testing::Test
    {
    protected:

        void SetUp() override
        {
            Engine.StartUserInterface();
            World = TStrongObjectPtr<CWorld>(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
            FWorldTestAccess::CreateUIState(*World);
            Subsystem = World->EnsureSubsystem<CUISubsystem>();
            ASSERT_NE(Subsystem, nullptr);

            FInputViewportRegistry& Registry = FInputViewportRegistry::Get();
            Viewport.SetWorld(World.Get());
            Viewport.GetContext().SetInputMode(EInputMode::UI);
            Registry.Register(&Viewport);
            PreviousViewport = Registry.GetActiveViewport();
            Registry.SetActiveViewport(&Viewport);
        }

        void TearDown() override
        {
            FInputViewportRegistry& Registry = FInputViewportRegistry::Get();
            Registry.SetActiveViewport(PreviousViewport == &Viewport ? nullptr : PreviousViewport);
            Registry.Unregister(&Viewport);
            FWorldTestAccess::DestroySubsystems(*World);
            Engine.GetUserInterface()->ForgetWorld(*World);
            World.Reset();
            Engine.StopUserInterface();
        }

        SUIDocument Show(FStringView Body, FStringView Styles = {})
        {
            const FString Page = Format("<rml><head><style>{}</style></head><body>{}</body></rml>", Styles, Body);
            const SUIDocument Document = Subsystem->LoadDocumentFromMemory(Page, "test://page.rml");
            EXPECT_NE(Document.Handle, 0u);
            UI::ShowDocument(Document, false, false);
            Tick();
            return Document;
        }

        void Tick() { Engine.GetUserInterface()->TickWorld(*World); }

        void Press(EKey Key, bool bControl = false, bool bShift = false)
        {
            FKeyPressedEvent Down(Key, bControl, bShift, false, false);
            FInputViewportRegistry::Get().OnEvent(Down);
            FKeyReleasedEvent Up(Key, bControl, bShift, false, false);
            FInputViewportRegistry::Get().OnEvent(Up);
            Tick();
        }

        void Type(const char* Text)
        {
            for (; *Text != 0; ++Text)
            {
                FCharInputEvent Event{ uint32(*Text) };
                FInputViewportRegistry::Get().OnEvent(Event);
            }
            Tick();
        }

        // Plays a pad over a page as large as the element named Page, starting at its top left corner.
        void TapPad(const SUIDocument& Document, const char* Page, std::initializer_list<EGamepadButton> Buttons)
        {
            FInputViewportRegistry& Registry = FInputViewportRegistry::Get();
            const bool bWasFocused = Registry.IsGameInputFocused();
            Registry.SetGameInputFocused(true);
            Registry.SetHoveredViewport(&Viewport);
            const FVector4 Area = UI::GetElementBox(UI::GetElementById(Document, Page));
            Viewport.SetWindowRect(0, 0, int(Area.z), int(Area.w));
            Viewport.SetRenderTargetSize(uint32(Area.z), uint32(Area.w));
            Viewport.GetContext().SetMouseMode(EMouseMode::Normal);
            FMouseMovedEvent Start(300.0f, 2.0f, 1.0f, 1.0f);
            Registry.OnEvent(Start);
            Tick();
            for (const EGamepadButton Button : Buttons)
            {
                for (const bool bDown : { true, false })
                {
                    Registry.GetGamepads().Pretend(Button, bDown);
                    Registry.BeginFrame(1.0 / 60.0);
                    Tick();
                    Registry.EndFrame();
                }
            }
            Registry.GetGamepads().StopPretending();
            Registry.BeginFrame(1.0 / 60.0);
            Registry.EndFrame();
            Registry.SetGameInputFocused(bWasFocused);
        }

        TestUtil::FEngineStandIn Engine;
        TStrongObjectPtr<CWorld> World;
        CUISubsystem*            Subsystem = nullptr;
        FInputViewport           Viewport;
        FInputViewport*          PreviousViewport = nullptr;
    };
}

TEST_F(UIPages, AHandlerRunsWithTheElementsThatRaisedTheEvent)
{
    const SUIElement Target = UI::GetElementById(Show("<div id='target'>Click</div>"), "target");
    ASSERT_NE(Target.Handle, 0u);

    int32 Clicks = 0;
    SUIElement Seen;
    const SUIEventListener Listener = Subsystem->AddEventHandler(Target, "click", [&](const FUIEvent& Event)
    {
        ++Clicks;
        Seen = Event.Current;
    });
    ASSERT_NE(Listener.Handle, 0u);

    UI::ClickElement(Target);
    EXPECT_EQ(Clicks, 1);
    EXPECT_EQ(Seen.Handle, Target.Handle);

    Subsystem->RemoveEventListener(Listener);
    UI::ClickElement(Target);
    EXPECT_EQ(Clicks, 1) << "a removed handler must not run again";
}

TEST_F(UIPages, AHandlerMayRemoveItselfAndItsPageWhileItRuns)
{
    const SUIDocument Document = Show("<div id='target'>Click</div>");
    const SUIElement Target = UI::GetElementById(Document, "target");

    int32 Clicks = 0;
    const auto Kept = MakeShared<int32>(7);
    SUIEventListener Listener;
    Listener = Subsystem->AddEventHandler(Target, "click", [&, Kept](const FUIEvent&)
    {
        ++Clicks;
        Subsystem->RemoveEventListener(Listener);
        Subsystem->UnloadDocument(Document);
        EXPECT_EQ(*Kept, 7) << "the handler must outlive the call that removed it";
    });

    UI::ClickElement(Target);
    UI::ClickElement(Target);
    EXPECT_EQ(Clicks, 1);
}

TEST_F(UIPages, AnEmptyHandlerAddsNoListener)
{
    const SUIElement Target = UI::GetElementById(Show("<div id='target'>Click</div>"), "target");
    EXPECT_EQ(Subsystem->AddEventHandler(Target, "click", FUIEventHandler()).Handle, 0u);
}

TEST_F(UIPages, HandlesToWhatIsGoneDoNothing)
{
    const SUIDocument Document = Show("<div id='list'><p id='row'>One</p></div>");
    const SUIElement Row = UI::GetElementById(Document, "row");
    ASSERT_NE(Row.Handle, 0u);

    UI::SetInnerRml(UI::GetElementById(Document, "list"), "<p>Two</p>");
    UI::SetClass(Row, "hot", true);
    UI::ClickElement(Row);
    EXPECT_FALSE(UI::IsClassSet(Row, "hot"));
    EXPECT_EQ(UI::GetInnerRml(Row), FString(""));

    Subsystem->UnloadDocument(Document);
    Tick();
    EXPECT_EQ(UI::GetDocumentRoot(Document).Handle, 0u);
    EXPECT_EQ(UI::GetElementById(Document, "list").Handle, 0u);
}

TEST_F(UIPages, BoxesShareARowAndKeepTheirPadding)
{
    const SUIDocument Document = Show(
        "<div id='row'><div id='fixed'></div><div id='rest'></div><div id='half'></div></div>",
        "#row { display: flex; position: absolute; left: 10px; top: 20px; width: 400px; height: 50px; padding: 5px; }"
        "#fixed { width: 100px; } #rest { flex: 1; } #half { width: 25%; margin-left: 20px; }");
    const auto Box = [&](const char* Id) { return UI::GetElementBox(UI::GetElementById(Document, Id)); };
    EXPECT_EQ(Box("row"), FVector4(10.0f, 20.0f, 410.0f, 60.0f));
    EXPECT_EQ(Box("fixed"), FVector4(15.0f, 25.0f, 100.0f, 50.0f));
    EXPECT_EQ(Box("rest"), FVector4(115.0f, 25.0f, 180.0f, 50.0f));
    EXPECT_EQ(Box("half"), FVector4(315.0f, 25.0f, 100.0f, 50.0f));

    // A box is up to date as soon as it is asked for, without waiting for the next frame.
    UI::SetProperty(UI::GetElementById(Document, "fixed"), "width", "150px");
    EXPECT_EQ(Box("rest"), FVector4(165.0f, 25.0f, 130.0f, 50.0f));
}

TEST_F(UIPages, ValuesAndListsReachThePage)
{
    const SUIDataModel Model = Subsystem->CreateDataModel("shop", {}, {});
    ASSERT_NE(Model.Handle, 0u);
    const int32 Money = UI::BindScalar(Model, "Money", EUIVarType::Int);
    const int32 Items = UI::BindList(Model, "Items");
    ASSERT_EQ(UI::BindListMember(Model, Items, "Name"), 0);
    ASSERT_EQ(UI::BindListMember(Model, Items, "Price"), 1);
    UI::SetNumber(Model, Money, 30.0);
    const auto Fill = [&](TSpan<const char* const> Names)
    {
        UI::ResizeList(Model, Items, Names.Num());
        for (int32 Row = 0; Row < Names.Num(); ++Row)
        {
            UI::SetListCell(Model, Items, Row, 0, Names[Row]);
            UI::SetListCell(Model, Items, Row, 1, Format("{}", (Row + 1) * 10));
        }
        UI::MarkListDirty(Model, Items);
    };
    constexpr const char* kFirst[] = { "Rope", "Lamp" };
    Fill(kFirst);

    const SUIDocument Document = Show(
        "<div data-model='shop'><span id='money'>{{ Money * 2 }} left</span><span id='poor' data-if='Money &lt; 25'>Poor</span>"
        "<div id='rows'><p data-for='Item, i : Items' data-class-dear='Item.Price &gt; 10'>{{ i }} {{ Item.Name }}</p></div></div>");
    const auto Inner = [&](const char* Id) { return UI::GetInnerRml(UI::GetElementById(Document, Id)); };
    EXPECT_EQ(Inner("money"), FString("60 left"));
    const SUIElement Rows = UI::GetElementById(Document, "rows");
    EXPECT_TRUE(Inner("rows").Contains("0 Rope"));
    EXPECT_TRUE(Inner("rows").Contains("1 Lamp"));
    EXPECT_NE(UI::QuerySelector(Rows, "p.dear").Handle, 0u);

    constexpr const char* kSecond[] = { "Rope", "Lamp", "Tent" };
    Fill(kSecond);
    UI::SetNumber(Model, Money, 5.0);
    UI::MarkDirty(Model, Money);
    Tick();
    EXPECT_EQ(Inner("money"), FString("10 left"));
    EXPECT_TRUE(Inner("rows").Contains("2 Tent"));

    UI::DestroyDataModel(Model);
    UI::SetNumber(Model, Money, 1.0);
    Tick();
    EXPECT_NE(Subsystem->CreateDataModel("shop", {}, {}).Handle, 0u) << "a destroyed model must free its name";
}

// A name keeps the capitals it was first written with anywhere in the engine, which a page must not notice.
TEST_F(UIPages, CapitalsInNamesDoNotMatter)
{
    const FName Spelled[] = { "FOCUS", "MARGIN-LEFT", "DATA-STYLE-MARGIN-LEFT", "DATA-EVENT-FOCUS", "KEY_IDENTIFIER", "SIZE" };
    EXPECT_FALSE(Spelled[0].IsNone());
    const SUIDataModel Model = Subsystem->CreateDataModel("capitals", {}, {});
    const int32 Seen = UI::BindScalar(Model, "Size", EUIVarType::Int);
    ASSERT_GE(Seen, 0);
    const int32 Rows = UI::BindList(Model, "Rows");
    UI::ResizeList(Model, Rows, 3);

    const SUIDocument Document = Show(
        "<div data-model='capitals'><div id='moved' data-style-margin-left=\"'12px'\"></div>"
        "<button id='field' tabindex='auto' data-event-focus='Size = 5'></button><span id='seen'>{{ Size }} {{ Rows.size }}</span></div>",
        "#moved { display: block; width: 10px; height: 10px; }");
    EXPECT_EQ(UI::GetElementBox(UI::GetElementById(Document, "moved")).x, 12.0f);
    UI::FocusElement(UI::GetElementById(Document, "field"));
    Tick();
    EXPECT_EQ(UI::GetInnerRml(UI::GetElementById(Document, "seen")), FString("5 3"));
}

TEST_F(UIPages, ABoundObjectShowsAndTakesItsBindValues)
{
    Scripting::FScriptExportSchema Schema;
    Schema.Fields.Add(ScriptTest::ScalarField("Health", EPropertyTypeFlags::Int32));
    Schema.Fields[0].Meta.Set(FName("Bind"), "Health");
    CScriptClass* Class = ScriptTest::MintWith("UIPages_ViewModel", Schema);
    ASSERT_NE(Class, nullptr);

    CObject* ViewModel = NewObjectUnowned(Class, nullptr, NAME_None, FGuid::New(), OF_Transient);
    FProperty* Health = Class->GetProperty(FName("Health"));
    ASSERT_NE(Health, nullptr);
    *Health->GetValuePtr<int32>(ViewModel) = 42;

    const SUIDataModel Model = Subsystem->BindObject(ViewModel, "HudModel");
    ASSERT_NE(Model.Handle, 0u);
    const SUIDocument Document = Show("<div data-model='HudModel'><span id='text'>{{ Health }}</span><input id='field' type='text' data-value='Health'/></div>");
    const SUIElement Text = UI::GetElementById(Document, "text");
    const SUIElement Field = UI::GetElementById(Document, "field");
    EXPECT_EQ(UI::GetInnerRml(Text), FString("42"));
    EXPECT_EQ(UI::GetAttribute(Field, "value"), FString("42"));

    *Health->GetValuePtr<int32>(ViewModel) = 43;
    Tick();
    EXPECT_EQ(UI::GetInnerRml(Text), FString("43"));

    UI::FocusElement(Field);
    Press(EKey::A, true);
    Type("7");
    EXPECT_EQ(*Health->GetValuePtr<int32>(ViewModel), 7);
    EXPECT_EQ(UI::GetInnerRml(Text), FString("7"));

    EXPECT_EQ(Subsystem->BindObject(ViewModel, "HudModel").Handle, 0u) << "a taken model name must be refused";
    Subsystem->UnbindObject(Model);
    EXPECT_NE(Subsystem->BindObject(ViewModel, "HudModel").Handle, 0u) << "unbinding must free the name";
}

TEST_F(UIPages, ATextBoxCopiesCutsAndPastesFromTheKeyboard)
{
    const SUIElement Field = UI::GetElementById(Show("<input type='text' id='field' value='cold' maxlength='10'/>"), "field");
    ASSERT_NE(Field.Handle, 0u);
    UI::FocusElement(Field);
    const auto Value = [&]() { return UI::GetAttribute(Field, "value"); };

    Press(EKey::A, true);
    Press(EKey::C, true);
    Press(EKey::Home);
    Press(EKey::V, true);
    EXPECT_EQ(Value(), FString("coldcold"));

    Press(EKey::V, true);
    const FString Full = Value();
    EXPECT_EQ(Full.Len(), 10) << "a paste stops at the box's own length";

    Press(EKey::A, true);
    Press(EKey::X, true);
    EXPECT_EQ(Value(), FString(""));
    Press(EKey::V, true);
    EXPECT_EQ(Value(), Full);
}

TEST_F(UIPages, ATextBoxEditsAtTheCaret)
{
    const SUIElement Field = UI::GetElementById(Show("<input type='text' id='field' value='one three'/>"), "field");
    UI::FocusElement(Field);
    Press(EKey::Home);
    Press(EKey::Right, true);
    Type("two ");
    EXPECT_EQ(UI::GetAttribute(Field, "value"), FString("one two three"));

    Press(EKey::Backspace, true);
    EXPECT_EQ(UI::GetAttribute(Field, "value"), FString("one three"));

    Press(EKey::End, false, true);
    Press(EKey::Delete);
    EXPECT_EQ(UI::GetAttribute(Field, "value"), FString("one "));
}

TEST_F(UIPages, ControlsAnswerToTheKeyboard)
{
    const SUIDocument Document = Show(
        "<input type='range' id='slider' min='0' max='10' step='1' value='5'/>"
        "<input type='checkbox' id='box'/>"
        "<select id='pick'><option value='a'>First</option><option value='b'>Second</option></select>",
        "input.range, select { display: block; width: 200px; height: 20px; }");
    int32 Changes = 0;
    const auto Watch = [&](const char* Id)
    {
        const SUIElement Element = UI::GetElementById(Document, Id);
        Subsystem->AddEventHandler(Element, "change", [&Changes](const FUIEvent&) { ++Changes; });
        UI::FocusElement(Element);
        return Element;
    };

    const SUIElement Slider = Watch("slider");
    Press(EKey::Right);
    EXPECT_EQ(UI::GetAttribute(Slider, "value"), FString("6"));
    EXPECT_EQ(Changes, 1);

    const SUIElement Box = Watch("box");
    UI::ClickElement(Box);
    Tick();
    EXPECT_EQ(Changes, 2);

    const SUIElement Pick = Watch("pick");
    Press(EKey::Down);
    EXPECT_EQ(UI::GetAttribute(Pick, "value"), FString("b"));
    EXPECT_EQ(Changes, 3);
}

TEST_F(UIPages, APadFindsWhatIsTiltedAndNothingUnderAnotherPage)
{
    const char* const Styles = "body { position: absolute; left: 0; top: 0; width: 100%; height: 100%; }"
        ".row { position: absolute; left: 300px; width: 40px; height: 20px; } #sheet { position: absolute; left: 0; top: 0; width: 100%; height: 100%; }";
    int32 Under = 0;
    int32 Over = 0;
    const SUIDocument Below = Show("<div class='row' id='under' style='top: 60px'>Under</div>", Styles);
    Subsystem->AddEventHandler(UI::GetElementById(Below, "under"), "click", [&](const FUIEvent&) { ++Under; });
    const SUIDocument Above = Show("<div id='sheet' style='transform: rotate(-20deg)'><div class='row' id='over' style='top: 200px'>Over</div></div>", Styles);
    Subsystem->AddEventHandler(UI::GetElementById(Above, "over"), "click", [&](const FUIEvent&) { ++Over; });

    TapPad(Above, "sheet", { EGamepadButton::DPadDown, EGamepadButton::FaceBottom });
    EXPECT_EQ(Under, 0);
    EXPECT_EQ(Over, 1);
}

TEST_F(UIPages, APadPressesWhatAMouseWould)
{
    const SUIDocument Document = Show(
        "<div class='row' id='near'>Near</div><div class='row' id='plain'>Plain</div><div class='row' id='far'>Far</div><div id='page'></div>",
        "body, #page { position: absolute; left: 0; top: 0; width: 100%; height: 100%; } #page { pointer-events: none; }"
        ".row { display: block; width: 200px; height: 40px; margin-bottom: 20px; }");
    int32 Near = 0;
    int32 Far = 0;
    Subsystem->AddEventHandler(UI::GetElementById(Document, "near"), "click", [&](const FUIEvent&) { ++Near; });
    Subsystem->AddEventHandler(UI::GetElementById(Document, "far"), "click", [&](const FUIEvent&) { ++Far; });

    FInputViewportRegistry& Registry = FInputViewportRegistry::Get();
    const bool bWasFocused = Registry.IsGameInputFocused();
    Registry.SetGameInputFocused(true);
    Registry.SetHoveredViewport(&Viewport);
    const FVector4 Page = UI::GetElementBox(UI::GetElementById(Document, "page"));
    Viewport.SetWindowRect(0, 0, int(Page.z), int(Page.w));
    Viewport.SetRenderTargetSize(uint32(Page.z), uint32(Page.w));
    Viewport.GetContext().SetMouseMode(EMouseMode::Normal);
    FMouseMovedEvent Start(100.0f, 2.0f, 1.0f, 1.0f);
    Registry.OnEvent(Start);
    Tick();

    FGamepadDevices& Pads = Registry.GetGamepads();
    const auto Tap = [&](EGamepadButton Button)
    {
        for (const bool bDown : { true, false })
        {
            Pads.Pretend(Button, bDown);
            Registry.BeginFrame(1.0 / 60.0);
            EXPECT_FALSE(Viewport.GetContext().GetGamepadRaw().IsButtonDown(Button)) << "the game must not hear what a page used";
            Tick();
            Registry.EndFrame();
        }
    };

    Tap(EGamepadButton::FaceBottom);
    EXPECT_EQ(Near, 1);
    Tap(EGamepadButton::DPadDown);
    Tap(EGamepadButton::FaceBottom);
    EXPECT_EQ(Near, 1);
    EXPECT_EQ(Far, 1) << "the pointer skips what cannot be pressed";
    Tap(EGamepadButton::DPadUp);
    Tap(EGamepadButton::FaceBottom);
    EXPECT_EQ(Near, 2);
    EXPECT_EQ(Viewport.GetContext().GetLastUsedDevice(), EInputDevice::Gamepad);

    // A press the page began stays away from the game after the page has gone.
    Pads.Pretend(EGamepadButton::FaceRight, true);
    Registry.BeginFrame(1.0 / 60.0);
    Viewport.GetContext().SetMouseMode(EMouseMode::Captured);
    Registry.EndFrame();
    Registry.BeginFrame(1.0 / 60.0);
    EXPECT_FALSE(Viewport.GetContext().IsKeyDownRaw(EKey::Escape));
    EXPECT_FALSE(Viewport.GetContext().GetGamepadRaw().IsButtonDown(EGamepadButton::FaceRight));
    Registry.EndFrame();
    Pads.Pretend(EGamepadButton::FaceRight, false);
    Registry.BeginFrame(1.0 / 60.0);
    Registry.EndFrame();
    Pads.Pretend(EGamepadButton::FaceRight, true);
    Registry.BeginFrame(1.0 / 60.0);
    EXPECT_TRUE(Viewport.GetContext().GetGamepadRaw().IsButtonDown(EGamepadButton::FaceRight));
    Registry.EndFrame();

    Pads.StopPretending();
    Registry.BeginFrame(1.0 / 60.0);
    Registry.EndFrame();
    Registry.SetGameInputFocused(bWasFocused);
}
