#include <gtest/gtest.h>

#include "Config/UISettings.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "EngineStandInTestUtil.h"
#include "Events/Event.h"
#include "FileSystem/FileSystem.h"
#include "GUID/GUID.h"
#include "Containers/Unicode.h"
#include "Input/InputContext.h"
#include "Input/InputQuery.h"
#include "Input/InputViewport.h"
#include "Paths/Paths.h"
#include "Platform/Time/PlatformTime.h"
#include "ScriptTestUtil.h"
#include "UI/Core/UIExpression.h"
#include "UI/Core/UIStyleSheet.h"
#include "UI/UILibrary.h"
#include "UI/UIManager.h"
#include "UI/UIPreview.h"
#include "UI/UIScreen.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/WidgetComponent.h"
#include "World/Entity/Systems/SystemSingletons.h"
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

        // A model with one list of rows that have a Name.
        SUIDataModel MakeList(const char* Name, int32 NumRows, int32& OutItems)
        {
            const SUIDataModel Model = Subsystem->CreateDataModel(Name, {}, {});
            OutItems = UI::BindList(Model, "Items");
            std::ignore = UI::BindListMember(Model, OutItems, "Name");
            UI::ResizeList(Model, OutItems, NumRows);
            for (int32 Row = 0; Row < NumRows; ++Row)
            {
                UI::SetListCell(Model, OutItems, Row, 0, Format("Item {}", Row));
            }
            UI::MarkListDirty(Model, OutItems);
            return Model;
        }

        void Tick() { Engine.GetUserInterface()->TickWorld(*World); }

        // Pages move by the clock on the wall.
        template<typename TDone>
        bool TickUntil(TDone&& Done, double Longest = 3.0)
        {
            for (const double End = PlatformTime::Seconds() + Longest; PlatformTime::Seconds() < End;)
            {
                Tick();
                if (Done())
                {
                    return true;
                }
                PlatformTime::Sleep(0.001);
            }
            return false;
        }

        void Touch(ETouchPhase Phase, float X, float Y, uint32 Finger = 1)
        {
            FTouchEvent Event(Finger, Phase, X, Y);
            FInputViewportRegistry::Get().OnEvent(Event);
            Tick();
        }

        void Mouse(float X, float Y)
        {
            Viewport.SetWindowRect(0, 0, 1000, 1000);
            FMouseMovedEvent Event(X, Y, 1.0f, 1.0f);
            FInputViewportRegistry::Get().OnEvent(Event);
            Tick();
        }

        void Compose(const char* Text, int32 Cursor)
        {
            FTextEditEvent Event(Text, Cursor);
            FInputViewportRegistry::Get().OnEvent(Event);
            Tick();
        }

        static FString StyleOf(const SUIDocument& Document, const char* Id, const char* Name) { return UI::GetProperty(UI::GetElementById(Document, Id), Name); }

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

TEST_F(UIPages, VariablesReachWhatIsInsideAndFallBack)
{
    const SUIDocument Document = Show(
        "<div id='outer'><p id='inner'>a</p></div><p id='plain'>b</p><p id='own' style='--gap: 7px'>c</p>",
        ":root { --gap: 10px; --tint: #ff0000; --twice: var(--gap) var(--gap); --loop: var(--pool); --pool: var(--loop); }"
        "#outer { --gap: 24px; } p { margin: var(--twice); color: var(--tint); padding-left: var(--nothing, 3px); padding-right: var(--loop, 5px); width: var(--nothing); }");
    EXPECT_EQ(StyleOf(Document, "plain", "margin-left"), FString("10px"));
    EXPECT_EQ(StyleOf(Document, "inner", "margin-left"), FString("10px")) << "a variable is worked out where it is written";
    EXPECT_EQ(StyleOf(Document, "inner", "--gap"), FString("24px"));
    EXPECT_EQ(StyleOf(Document, "own", "--gap"), FString("7px"));
    EXPECT_EQ(StyleOf(Document, "plain", "color"), FString("#ff0000"));
    EXPECT_EQ(StyleOf(Document, "plain", "padding-left"), FString("3px"));
    EXPECT_EQ(StyleOf(Document, "plain", "padding-right"), FString("5px")) << "variables that need each other have no value";
    EXPECT_EQ(StyleOf(Document, "plain", "width"), FString("auto"));

    UI::SetProperty(UI::GetDocumentRoot(Document), "--tint", "#00ff00");
    EXPECT_EQ(StyleOf(Document, "inner", "color"), FString("#00ff00"));
    UI::RemoveProperty(UI::GetDocumentRoot(Document), "--tint");
    EXPECT_EQ(StyleOf(Document, "inner", "color"), FString("#ff0000"));
}

TEST_F(UIPages, ImportantAndSharedKeywordsDecideWhichValueWins)
{
    const SUIDocument Document = Show(
        "<div id='outer'><p id='a' class='loud' style='width: 5px; height: 5px'>a</p><p id='b'>b</p></div>",
        "#outer { color: #102030; width: 300px; } p { width: 50px; color: #ffffff; } .loud { width: 80px !important; height: 9px; }"
        "#b { width: inherit; color: unset; margin-left: 4px; margin-left: initial; }");
    EXPECT_EQ(StyleOf(Document, "a", "width"), FString("80px"));
    EXPECT_EQ(StyleOf(Document, "a", "height"), FString("5px"));
    EXPECT_EQ(StyleOf(Document, "b", "width"), FString("300px"));
    EXPECT_EQ(StyleOf(Document, "b", "color"), FString("#102030"));
    EXPECT_EQ(StyleOf(Document, "b", "margin-left"), FString("0px"));
}

TEST_F(UIPages, SizesCanBeCalculated)
{
    const SUIDocument Document = Show(
        "<div id='outer'><div id='a'></div><div id='b'></div><div id='c'></div><div id='d'></div></div>",
        "div { display: block; height: 10px; } #outer { --half: calc(50% - 20px); width: 400px; }"
        "#a { width: calc(100% - 2 * (30px + 10px)); } #b { width: min(75%, 200px); } #c { width: clamp(100px, 5%, 300px); } #d { width: max(var(--half), 1px); margin-left: calc(3 * 4px); }");
    const auto Width = [&](const char* Id) { return UI::GetElementBox(UI::GetElementById(Document, Id)).z; };
    EXPECT_EQ(Width("a"), 320.0f);
    EXPECT_EQ(Width("b"), 200.0f);
    EXPECT_EQ(Width("c"), 100.0f);
    EXPECT_EQ(Width("d"), 180.0f);
    EXPECT_EQ(UI::GetElementBox(UI::GetElementById(Document, "d")).x, 12.0f);
}

TEST_F(UIPages, ColorsFollowTheTextAndMix)
{
    const SUIDocument Document = Show("<p id='a'>a</p>",
        "p { color: #336699; border: 2px currentcolor; background-color: color-mix(in srgb, #ff0000, #0000ff); image-color: lab(100% 0 0); }"
        "p.on { color: #ffffff; }");
    EXPECT_EQ(StyleOf(Document, "a", "border-top-color"), FString("#336699"));
    EXPECT_EQ(StyleOf(Document, "a", "background-color"), FString("#800080"));
    EXPECT_EQ(StyleOf(Document, "a", "image-color"), FString("#ffffff"));
    UI::SetClass(UI::GetElementById(Document, "a"), "on", true);
    EXPECT_EQ(StyleOf(Document, "a", "border-top-color"), FString("#ffffff"));
}

TEST_F(UIPages, SelectorsInsideOfSelectorsNoticeChanges)
{
    const SUIDocument Document = Show("<div id='outer'><p id='a' class='x'>a</p><p id='b'>b</p></div><p id='c' class='1st'>c</p>",
        "p { width: 1px; } :is(.open, .wide) :is(p, span) { width: 2px; } p:not(.shut p, .x) { height: 3px; } :where(#a) { width: 9px; } .\\31 st { width: 4px; }");
    EXPECT_EQ(StyleOf(Document, "a", "width"), FString("1px")) << ":where counts for nothing";
    EXPECT_EQ(StyleOf(Document, "b", "height"), FString("3px"));
    EXPECT_EQ(StyleOf(Document, "c", "width"), FString("4px"));
    UI::SetClass(UI::GetElementById(Document, "outer"), "wide", true);
    EXPECT_EQ(StyleOf(Document, "b", "width"), FString("2px"));
    UI::SetClass(UI::GetElementById(Document, "outer"), "shut", true);
    EXPECT_EQ(StyleOf(Document, "b", "height"), FString("auto"));
}

TEST_F(UIPages, ThemesAndNestedMediaTurnRulesOn)
{
    const SUIDocument Document = Show("<p id='a'>a</p>",
        "p { width: 1px; height: 1px; } @media (theme: Dark) { p { width: 2px; } @media (min-width: 100px) { p { height: 2px; } } }"
        "@media (max-width: 10px) or (min-height: 100px) { p { margin-left: 5px; } } @media (max-width: 10px), (orientation: landscape) { p { margin-right: 6px; } }");
    EXPECT_EQ(StyleOf(Document, "a", "width"), FString("1px"));
    EXPECT_EQ(StyleOf(Document, "a", "margin-left"), FString("5px"));
    EXPECT_EQ(StyleOf(Document, "a", "margin-right"), FString("6px"));
    Subsystem->SetTheme("dark", true);
    EXPECT_TRUE(Subsystem->IsThemeActive("Dark"));
    Tick();
    EXPECT_EQ(StyleOf(Document, "a", "width"), FString("2px"));
    EXPECT_EQ(StyleOf(Document, "a", "height"), FString("2px"));
    Subsystem->SetTheme("Dark", false);
    Tick();
    EXPECT_EQ(StyleOf(Document, "a", "width"), FString("1px"));
}

TEST_F(UIPages, ElementsCanBeFoundMadeMovedAndRemoved)
{
    const SUIDocument Document = Show("<div id='list' class='box'><p>one</p><p class='mid'>two</p><p>three</p></div><div id='other'></div>");
    const SUIElement List = UI::GetElementById(Document, "list");
    const SUIElement Other = UI::GetElementById(Document, "other");
    const TVector<SUIElement> All = UI::QuerySelectorAll(List, "p");
    ASSERT_EQ(All.Num(), 3);
    EXPECT_EQ(UI::GetChildElements(List).Num(), 3);
    EXPECT_EQ(UI::GetNextElement(All[0]).Handle, All[1].Handle);
    EXPECT_EQ(UI::GetPreviousElement(All[2]).Handle, All[1].Handle);
    EXPECT_EQ(UI::GetPreviousElement(All[0]).Handle, 0u);
    EXPECT_EQ(UI::GetParentElement(All[1]).Handle, List.Handle);
    EXPECT_EQ(UI::FindClosest(All[1], ".box").Handle, List.Handle);
    EXPECT_TRUE(UI::MatchesSelector(All[1], "div > .mid"));
    EXPECT_TRUE(UI::IsElementInside(All[1], List));
    EXPECT_FALSE(UI::IsElementInside(List, All[1]));
    EXPECT_EQ(UI::GetElementTag(All[1]), FString("p"));
    EXPECT_EQ(UI::GetElementDocument(All[1]).Handle, Document.Handle);
    EXPECT_EQ(UI::GetOuterRml(All[1]), FString("<p class=\"mid\">two</p>"));

    const SUIElement Added = UI::InsertRml(List, "<p id='new'>new</p><p>newer</p>", All[1]);
    EXPECT_EQ(UI::GetAttribute(Added, "id"), FString("new"));
    EXPECT_EQ(UI::GetPreviousElement(Added).Handle, All[0].Handle);
    EXPECT_EQ(UI::GetNextElement(UI::GetNextElement(Added)).Handle, All[1].Handle);

    UI::MoveElement(All[2], List, All[0]);
    EXPECT_EQ(UI::GetChildElements(List)[0].Handle, All[2].Handle);
    UI::MoveElement(List, All[0], {});
    EXPECT_EQ(UI::GetParentElement(All[0]).Handle, List.Handle) << "nothing can go inside of itself";
    UI::MoveElement(All[1], Other, {});
    EXPECT_EQ(UI::GetInnerRml(Other), FString("<p class=\"mid\">two</p>"));
    const SUIElement Copy = UI::CloneElement(All[1], Other);
    EXPECT_EQ(UI::GetInnerRml(Copy), FString("two"));
    UI::RemoveElement(All[1]);
    EXPECT_EQ(UI::GetChildElements(Other).Num(), 1);
    EXPECT_EQ(UI::GetElementTag(All[1]), FString());

    const SUIElement Field = UI::CreateElement(Other, "input");
    UI::SetElementValue(Field, "typed");
    EXPECT_EQ(UI::GetElementValue(Field), FString("typed"));
    Tick();
}

TEST_F(UIPages, AFormHandsInEveryNamedField)
{
    const SUIDocument Document = Show(
        "<form id='form'><input name='who' type='text' value='Ann'/><input name='pet' type='checkbox' value='cat' checked/><input name='pet' type='checkbox' value='dog'/>"
        "<input name='pet' type='checkbox' value='owl' checked/><input name='off' value='x' disabled/><select name='size'><option value='s'>S</option><option value='m' selected>M</option></select>"
        "<button id='send' type='submit' name='way' value='post'>Send</button><button type='submit' name='way' value='drop'>Drop</button></form>");
    const SUIElement Form = UI::GetElementById(Document, "form");
    FString Seen;
    Subsystem->AddEventHandler(Form, "submit", [&](const FUIEvent& Event)
    {
        for (const char* Field : { "who", "pet", "off", "size", "way" })
        {
            Seen.Append(Format("{}={};", Field, UI::GetSubmittedValue(Event.Target, Field)));
        }
    });
    UI::ClickElement(UI::GetElementById(Document, "send"));
    EXPECT_EQ(Seen, FString("who=Ann;pet=cat, owl;off=;size=m;way=post;"));
    EXPECT_EQ(UI::GetSubmittedValue(Form, "who"), FString()) << "only while the event is on its way";
}

TEST_F(UIPages, EventsCarryWhatHappened)
{
    const SUIDocument Document = Show("<div id='outer'><input id='field' type='text' value='a'/></div>");
    const SUIElement Outer = UI::GetElementById(Document, "outer");
    FString Changed;
    FString Said;
    Subsystem->AddEventHandler(Outer, "change", [&](const FUIEvent& Event) { Changed = Event.Text; });
    Subsystem->AddEventHandler(Outer, "news", [&](const FUIEvent& Event) { Said = Event.Text; });
    UI::FocusElement(UI::GetElementById(Document, "field"));
    Type("b");
    EXPECT_TRUE(Changed == "ab" || Changed == "ba");
    UI::SendEvent(UI::GetElementById(Document, "field"), "news", "rain");
    EXPECT_EQ(Said, FString("rain"));
}

TEST_F(UIPages, CodeCanMoveAPropertyAndLeaveItThere)
{
    const SUIDocument Document = Show("<div id='outer'><div id='a'></div></div>", "div { display: block; height: 10px; } #outer { width: 1000px; } #a { width: 100px; }");
    const SUIElement Target = UI::GetElementById(Document, "a");
    UI::AnimateProperty(Target, "width", "300px", 0.04f, "cubic-in-out");
    UI::AddAnimationKey(Target, "width", "50%", 0.04f, "");
    EXPECT_TRUE(TickUntil([&] { const float Width = UI::GetElementBox(Target).z; return Width > 100.0f && Width < 500.0f; }));
    EXPECT_TRUE(TickUntil([&] { return UI::GetElementBox(Target).z == 500.0f; }));
    Tick();
    EXPECT_EQ(StyleOf(Document, "a", "width"), FString("50%"));
}

TEST_F(UIPages, CodeCanScroll)
{
    const SUIDocument Document = Show("<div id='box'><div class='row'></div><div id='mid' class='row'></div><div class='row'></div><div id='last' class='row'></div></div>",
        "div { display: block; } #box { width: 100px; height: 100px; overflow: hidden scroll; } .row { height: 80px; }");
    const SUIElement Box = UI::GetElementById(Document, "box");
    EXPECT_EQ(UI::GetScrollRange(Box).y, 220.0f);
    UI::ScrollElementTo(Box, FVector2(0.0f, 1000.0f));
    EXPECT_EQ(UI::GetScrollOffset(Box).y, 220.0f);
    UI::ScrollIntoView(UI::GetElementById(Document, "mid"), EUIScrollTo::Start);
    EXPECT_EQ(UI::GetScrollOffset(Box).y, 80.0f);
    UI::ScrollIntoView(UI::GetElementById(Document, "mid"), EUIScrollTo::Center);
    EXPECT_EQ(UI::GetScrollOffset(Box).y, 70.0f);
    UI::ScrollIntoView(UI::GetElementById(Document, "last"));
    EXPECT_EQ(UI::GetScrollOffset(Box).y, 220.0f);
    UI::ScrollElementTo(Box, FVector2(0.0f, 0.0f), true);
    EXPECT_GT(UI::GetScrollOffset(Box).y, 0.0f);
    EXPECT_TRUE(TickUntil([&] { return UI::GetScrollOffset(Box).y == 0.0f; }));
}

TEST_F(UIPages, PagesCallFunctionsAndRunCommandsFromPlainListeners)
{
    Subsystem->AddFunction("money", [](TSpan<const FUIData> Arguments) { return FUIData(Format("{} rub", Arguments[0].AsText())); });
    const SUIDataModel Model = Subsystem->CreateDataModel("till", {}, {});
    const int32 Price = UI::BindScalar(Model, "Price", EUIVarType::Int);
    UI::SetNumber(Model, Price, 5.0);
    const SUIDocument Document = Show(
        "<div data-model='till'><p id='piped'>{{ Price | money }}</p><p id='called'>{{ money(Price + 1) }}</p><button id='up' onclick='Price += 1'>Up</button>"
        "<tabset id='tabs' data-value='Price'><tab>a</tab><panel>A</panel><tab>b</tab><panel>B</panel></tabset></div>");
    const auto Inner = [&](const char* Id) { return UI::GetInnerRml(UI::GetElementById(Document, Id)); };
    EXPECT_EQ(Inner("piped"), FString("5 rub"));
    EXPECT_EQ(Inner("called"), FString("6 rub"));
    UI::ClickElement(UI::GetElementById(Document, "up"));
    Tick();
    EXPECT_EQ(Inner("piped"), FString("6 rub"));
    UI::SetElementValue(UI::GetElementById(Document, "tabs"), "1");
    Tick();
    EXPECT_EQ(Inner("piped"), FString("1 rub")) << "a tabset tells the model which tab is up";
}

TEST_F(UIPages, ARoundBarCutsASliceOutOfItsFill)
{
    const SUIDocument Document = Show("<progress id='bar' value='0.25' direction='clockwise' start-edge='right'></progress>", "progress { display: block; width: 100px; height: 100px; }");
    const SUIElement Bar = UI::GetElementById(Document, "bar");
    const SUIElement Fill = UI::QuerySelector(Bar, "fill");
    ASSERT_NE(Fill.Handle, 0u);
    EXPECT_EQ(UI::GetElementBox(Fill).z, 100.0f);
    EXPECT_TRUE(UI::GetProperty(Fill, "mask-image").Contains("from 90deg"));
    UI::SetElementValue(Bar, "1");
    Tick();
    EXPECT_FALSE(UI::GetProperty(Fill, "mask-image").Contains("conic")) << "a full one is whole";
}

TEST_F(UIPages, AFingerScrollsAndAnotherTaps)
{
    const SUIDocument Document = Show("<div id='box'><div class='row' id='first'></div><div class='row'></div><div class='row'></div><div class='row'></div></div><button id='side'></button>",
        "div { display: block; } #box { position: absolute; left: 0px; top: 0px; width: 100px; height: 100px; overflow: hidden scroll; } .row { height: 400px; } scrollbarvertical { width: 5px; }"
        "#side { position: absolute; left: 200px; top: 0px; width: 50px; height: 50px; }");
    const SUIElement Box = UI::GetElementById(Document, "box");
    int32 Rows = 0;
    int32 Sides = 0;
    Subsystem->AddEventHandler(UI::GetElementById(Document, "first"), "click", [&](const FUIEvent&) { ++Rows; });
    Subsystem->AddEventHandler(UI::GetElementById(Document, "side"), "click", [&](const FUIEvent&) { ++Sides; });

    Touch(ETouchPhase::Began, 40.0f, 80.0f);
    Touch(ETouchPhase::Moved, 41.0f, 78.0f);
    EXPECT_EQ(UI::GetScrollOffset(Box).y, 0.0f) << "a shaky finger only means to press";
    Touch(ETouchPhase::Ended, 41.0f, 78.0f);
    EXPECT_EQ(Rows, 1);

    Touch(ETouchPhase::Began, 40.0f, 80.0f);
    for (int32 Step = 1; Step <= 6; ++Step)
    {
        PlatformTime::Sleep(0.005);
        Touch(ETouchPhase::Moved, 40.0f, 80.0f - 10.0f * float(Step));
    }
    const float Dragged = UI::GetScrollOffset(Box).y;
    EXPECT_GE(Dragged, 50.0f);
    Touch(ETouchPhase::Began, 210.0f, 10.0f, 2);
    Touch(ETouchPhase::Ended, 210.0f, 10.0f, 2);
    EXPECT_EQ(Sides, 1) << "a second finger presses while the first one holds";
    Touch(ETouchPhase::Ended, 40.0f, 20.0f);
    EXPECT_EQ(Rows, 1) << "a finger that scrolled presses nothing";
    EXPECT_TRUE(TickUntil([&] { return UI::GetScrollOffset(Box).y > Dragged + 20.0f; })) << "it glides on";
    Touch(ETouchPhase::Began, 40.0f, 50.0f);
    const float Caught = UI::GetScrollOffset(Box).y;
    PlatformTime::Sleep(0.05);
    Tick();
    EXPECT_EQ(UI::GetScrollOffset(Box).y, Caught) << "a finger stops it";
    Touch(ETouchPhase::Canceled, 40.0f, 50.0f);
}

TEST_F(UIPages, AnInputMethodWritesIntoTheField)
{
    const SUIDocument Document = Show("<input id='field' type='text' value='ab' maxlength='6'/>", "input { display: inline-block; width: 300px; height: 20px; }");
    const SUIElement Field = UI::GetElementById(Document, "field");
    FString Last;
    Subsystem->AddEventHandler(Field, "change", [&](const FUIEvent& Event) { Last = Event.Text; });
    EXPECT_FALSE(Engine.GetUserInterface()->FindCaret(*World).IsSet());
    UI::FocusElement(Field);
    Press(EKey::End);
    ASSERT_TRUE(Engine.GetUserInterface()->FindCaret(*World).IsSet());

    Compose("ni", 2);
    EXPECT_EQ(UI::GetElementValue(Field), FString("abni"));
    EXPECT_TRUE(Last.IsEmpty()) << "nothing was typed yet";
    Compose("nih", 1);
    EXPECT_EQ(UI::GetElementValue(Field), FString("abnih"));
    Type("N");
    EXPECT_EQ(UI::GetElementValue(Field), FString("abN")) << "what is typed takes the place of what was put together";
    EXPECT_EQ(Last, FString("abN"));
    Compose("x", 1);
    Compose("", 0);
    EXPECT_EQ(UI::GetElementValue(Field), FString("abN"));
}

TEST_F(UIPages, ATextBoxStepsBackAndForward)
{
    const SUIDocument Document = Show("<input id='field' type='text' value=''/><input id='locked' type='text' value='keep' readonly/>", "input { display: inline-block; width: 300px; height: 20px; }");
    const SUIElement Field = UI::GetElementById(Document, "field");
    const auto Value = [&] { return UI::GetElementValue(Field); };
    UI::FocusElement(Field);
    Type("one two");
    Press(EKey::Backspace);
    Press(EKey::Backspace);
    EXPECT_EQ(Value(), FString("one t"));
    Press(EKey::Z, true);
    EXPECT_EQ(Value(), FString("one two"));
    Press(EKey::Z, true);
    EXPECT_EQ(Value(), FString("one"));
    Press(EKey::Z, true);
    EXPECT_EQ(Value(), FString(""));
    Press(EKey::Y, true);
    Press(EKey::Z, true, true);
    EXPECT_EQ(Value(), FString("one two"));
    Type("!");
    Press(EKey::Y, true);
    EXPECT_EQ(Value(), FString("one two!")) << "typing leaves nothing to go forward to";
    UI::SetElementValue(Field, "fresh");
    Press(EKey::Z, true);
    EXPECT_EQ(Value(), FString("fresh"));

    UI::FocusElement(UI::GetElementById(Document, "locked"));
    Type("x");
    Press(EKey::Backspace);
    EXPECT_EQ(UI::GetElementValue(UI::GetElementById(Document, "locked")), FString("keep"));
}

TEST_F(UIPages, ThePageChoosesTheCursor)
{
    Show("<div id='a'></div><div id='b'></div>", "div { position: absolute; top: 0px; width: 50px; height: 50px; } #a { left: 0px; cursor: ew-resize; } #b { left: 100px; }");
    const auto Shown = [&] { return Engine.GetUserInterface()->GetCursor(*World, EMouseCursor::Crosshairs); };
    Mouse(10.0f, 10.0f);
    EXPECT_EQ(Shown(), EMouseCursor::ResizeLeftRight);
    Mouse(110.0f, 10.0f);
    EXPECT_EQ(Shown(), EMouseCursor::Crosshairs) << "the game's own stays where the page asks for none";
}

TEST_F(UIPages, AHandleMovesAndSizesItsWindow)
{
    const SUIDocument Document = Show("<div id='window'><handle id='bar' move_target='window'></handle><handle id='grip' size_target='window'></handle></div>",
        "body { display: block; width: 1000px; height: 800px; } #window { position: absolute; left: 50px; top: 40px; width: 200px; height: 100px; } handle { position: absolute; width: 20px; height: 20px; } #bar { left: 0px; top: 0px; } #grip { right: 0px; bottom: 0px; }");
    const SUIElement Bar = UI::GetElementById(Document, "bar");
    const auto Drag = [&](FVector2 From, FVector2 To)
    {
        Touch(ETouchPhase::Began, From.x, From.y);
        Touch(ETouchPhase::Moved, (From.x + To.x) * 0.5f, (From.y + To.y) * 0.5f);
        Touch(ETouchPhase::Moved, To.x, To.y);
        Touch(ETouchPhase::Ended, To.x, To.y);
        return UI::GetElementBox(UI::GetElementById(Document, "window"));
    };
    const FVector4 Moved = Drag(FVector2(60.0f, 50.0f), FVector2(90.0f, 70.0f));
    EXPECT_EQ(Moved.x, 80.0f);
    EXPECT_EQ(Moved.y, 60.0f);
    const FVector4 Sized = Drag(FVector2(270.0f, 150.0f), FVector2(300.0f, 140.0f));
    EXPECT_EQ(Sized.x, 80.0f);
    EXPECT_EQ(Sized.z, 230.0f);
    EXPECT_EQ(Sized.w, 90.0f);
    UI::SetAttribute(Bar, "axis", "x");
    const FVector4 Slid = Drag(FVector2(90.0f, 70.0f), FVector2(110.0f, 95.0f));
    EXPECT_EQ(Slid.x, 100.0f);
    EXPECT_EQ(Slid.y, 60.0f);
}

TEST_F(UIPages, ADrawingOnThePageIsAsLargeAsItsView)
{
    const SUIDocument Document = Show("<svg id='icon' viewBox='0 0 24 12'><path d='M0 0H24V12Z'/></svg><svg id='wide' viewBox='0 0 24 12' width='48'><g><rect width='4' height='4'/></g></svg>"
        "<svg id='cut' viewBox='0 0 24 12' crop-to-content><rect x='6' y='2' width='8' height='4'/></svg><p id='after'>text</p>", "svg, p { display: block; }");
    const auto BoxOf = [&](FStringView Id) { return UI::GetElementBox(UI::GetElementById(Document, Id)); };
    EXPECT_EQ(BoxOf("icon").z, 24.0f);
    EXPECT_EQ(BoxOf("icon").w, 12.0f);
    EXPECT_EQ(BoxOf("wide").z, 48.0f);
    EXPECT_EQ(BoxOf("wide").w, 24.0f);
    EXPECT_EQ(BoxOf("cut").z, 8.0f);
    EXPECT_EQ(BoxOf("cut").w, 4.0f);
    EXPECT_EQ(BoxOf("after").y, 40.0f);
    // The shapes are the picture and not something to find on the page.
    EXPECT_EQ(UI::QuerySelectorAll(UI::GetElementById(Document, "wide"), "rect").Num(), 0);
}

TEST(UIStyles, RulesRememberWhereTheyWereWritten)
{
    TVector<FUIDiagnostic> Problems;
    const TSharedPtr<const FUIStyleSheet> Sheet = FUIStyleSheet::Parse("/* two\n lines */\n.first,\n.second > p { color: red; }\n\n@media (min-width: 1px)\n{\n  .third { color: blue; }\n}\n", "Test.rcss", Problems);
    ASSERT_EQ(Sheet->Rules.Num(), 3);
    EXPECT_EQ(Sheet->Rules[0].Line, 3);
    EXPECT_EQ(Sheet->Rules[0].Written, FString(".first"));
    EXPECT_EQ(Sheet->Rules[1].Written, FString(".second > p"));
    EXPECT_EQ(Sheet->Rules[2].Line, 8);
}

TEST_F(UIPages, GridTracksShareTheRoom)
{
    const SUIDocument Document = Show(R"(<div id="grid"><p id="a"/><p id="b"/><p id="c"/><p id="wide"/><p id="late"/></div>)",
        "p { display: block; height: 20px; } #grid { display: grid; width: 330px; gap: 10px; grid-template-columns: 100px 1fr 2fr; } #wide { grid-column: 1 / -1; } #late { order: -1; height: auto; }");
    const auto BoxOf = [&](const char* Id) { return UI::GetElementBox(UI::GetElementById(Document, Id)); };
    const FVector4 Grid = BoxOf("grid");
    // The one that is ordered first takes the first cell and is as tall as its row.
    EXPECT_EQ(BoxOf("late"), FVector4(Grid.x, Grid.y, 100.0f, 20.0f));
    EXPECT_EQ(BoxOf("a"), FVector4(Grid.x + 110.0f, Grid.y, 70.0f, 20.0f));
    EXPECT_EQ(BoxOf("b"), FVector4(Grid.x + 190.0f, Grid.y, 140.0f, 20.0f));
    EXPECT_EQ(BoxOf("c"), FVector4(Grid.x, Grid.y + 30.0f, 100.0f, 20.0f));
    EXPECT_EQ(BoxOf("wide"), FVector4(Grid.x, Grid.y + 60.0f, 330.0f, 20.0f));
    EXPECT_EQ(Grid.w, 80.0f);
}

TEST_F(UIPages, GridAreasAreNamedInTheStyle)
{
    const SUIDocument Document = Show(R"(<div id="page"><p id="body"/><p id="side"/><p id="head"/></div>)",
        "p { display: block; } #page { display: grid; width: 400px; height: 300px; grid-template: 50px 1fr / 80px 1fr; grid-template-areas: 'head head' 'side body'; } #head { grid-area: head; } #side { grid-area: side; } #body { grid-area: body; justify-self: end; align-self: center; width: 100px; height: 40px; }");
    const auto BoxOf = [&](const char* Id) { return UI::GetElementBox(UI::GetElementById(Document, Id)); };
    const FVector4 Page = BoxOf("page");
    EXPECT_EQ(BoxOf("head"), FVector4(Page.x, Page.y, 400.0f, 50.0f));
    EXPECT_EQ(BoxOf("side"), FVector4(Page.x, Page.y + 50.0f, 80.0f, 250.0f));
    EXPECT_EQ(BoxOf("body"), FVector4(Page.x + 300.0f, Page.y + 155.0f, 100.0f, 40.0f));
}

TEST_F(UIPages, GridsRepeatAsManyColumnsAsFit)
{
    const SUIDocument Document = Show(R"(<div id="grid"><p/><p/><p id="third"/><p id="fourth"/></div>)",
        "p { display: block; aspect-ratio: 2; } #grid { display: grid; width: 320px; gap: 10px; grid-template-columns: repeat(auto-fill, minmax(90px, 1fr)); }");
    const auto BoxOf = [&](const char* Id) { return UI::GetElementBox(UI::GetElementById(Document, Id)); };
    const FVector4 Grid = BoxOf("grid");
    EXPECT_EQ(BoxOf("third"), FVector4(Grid.x + 220.0f, Grid.y, 100.0f, 50.0f));
    EXPECT_EQ(BoxOf("fourth"), FVector4(Grid.x, Grid.y + 60.0f, 100.0f, 50.0f));
    UI::SetAttribute(UI::GetElementById(Document, "grid"), "style", "width: 210px;");
    Tick();
    EXPECT_EQ(BoxOf("third"), FVector4(Grid.x, Grid.y + 60.0f, 100.0f, 50.0f));
}

TEST_F(UIPages, BoxesKeepTheirAspectRatio)
{
    const SUIDocument Document = Show(R"(<div id="wide"/><div id="tall"/><div id="full"><p/></div><div id="row"><p id="item"/></div>)",
        "div { display: block; width: 160px; } p { display: block; height: 100px; } #wide { aspect-ratio: 16 / 9; } #tall { width: auto; height: 50px; aspect-ratio: 0.5; position: absolute; } #full { aspect-ratio: 4; } #row { display: flex; height: 60px; } #item { height: auto; aspect-ratio: 1; }");
    const auto SizeOf = [&](const char* Id) { const FVector4 Box = UI::GetElementBox(UI::GetElementById(Document, Id)); return FVector2(Box.z, Box.w); };
    EXPECT_EQ(SizeOf("wide"), FVector2(160.0f, 90.0f));
    EXPECT_EQ(SizeOf("tall"), FVector2(25.0f, 50.0f));
    // What is inside is taller than the ratio allows for.
    EXPECT_EQ(SizeOf("full"), FVector2(160.0f, 100.0f));
    EXPECT_EQ(SizeOf("item"), FVector2(60.0f, 60.0f));
}

TEST_F(UIPages, ScriptsSelectText)
{
    const SUIDocument Document = Show(R"(<input id="name" type="text" value="Привет, you"/><div id="other"/>)", "input { display: block; width: 200px; height: 20px; }");
    const SUIElement Name = UI::GetElementById(Document, "name");
    EXPECT_TRUE(UI::SelectText(Name, 0, 6));
    EXPECT_EQ(UI::GetTextSelection(Name), FIntVector2(0, 6));
    UI::FocusElement(Name);
    Type("Hi");
    EXPECT_EQ(UI::GetAttribute(Name, "value"), FString("Hi, you"));
    EXPECT_TRUE(UI::SelectText(Name));
    EXPECT_EQ(UI::GetTextSelection(Name), FIntVector2(0, 7));
    EXPECT_FALSE(UI::SelectText(UI::GetElementById(Document, "other")));
    EXPECT_EQ(UI::GetTextSelection(UI::GetElementById(Document, "other")), FIntVector2(-1, -1));
}

TEST_F(UIPages, LongListsOnlyBuildWhatCanBeSeen)
{
    constexpr int32 kNumRows = 5000;
    int32 Items = -1;
    const SUIDataModel Model = MakeList("bag", kNumRows, Items);
    const SUIDocument Document = Show("<div id='list' data-model='bag'><p data-for='Item, i : Items' data-virtual data-attr-id='i'>{{ Item.Name }}</p></div>",
        "p { display: block; height: 18px; margin-bottom: 2px; } p:nth-child(even) { width: 50px; } #list { display: block; width: 200px; height: 200px; overflow: auto; } scrollbarvertical { width: 10px; }");
    const SUIElement List = UI::GetElementById(Document, "list");
    const auto NumBuilt = [&] { return UI::QuerySelectorAll(List, "p").Num(); };
    const auto BoxOf = [&](int32 Row) { return UI::GetElementBox(UI::GetElementById(Document, Format("{}", Row))); };
    EXPECT_LT(NumBuilt(), 40);
    EXPECT_EQ(UI::GetScrollRange(List).y, float(kNumRows * 20 - 200));
    EXPECT_EQ(BoxOf(3).y, 60.0f);

    // Far away from everything that exists, and a row is where it would be with all of them.
    UI::ScrollElementTo(List, FVector2(0.0f, 40000.0f));
    Tick();
    EXPECT_LT(NumBuilt(), 40);
    EXPECT_EQ(BoxOf(2000).y, 0.0f);
    EXPECT_EQ(BoxOf(2009).y, 180.0f);
    EXPECT_EQ(BoxOf(2001).z, 50.0f);
    EXPECT_NE(BoxOf(2000).z, 50.0f);
    EXPECT_EQ(UI::GetScrollRange(List).y, float(kNumRows * 20 - 200));

    UI::ScrollToRow(List, kNumRows - 1);
    Tick();
    EXPECT_TRUE(UI::GetInnerRml(List).Contains(Format("Item {}", kNumRows - 1)));
    EXPECT_EQ(BoxOf(kNumRows - 1).y, 180.0f);

    UI::ResizeList(Model, Items, 4);
    UI::MarkListDirty(Model, Items);
    Tick();
    EXPECT_EQ(NumBuilt(), 5) << "four rows and their pattern";
    EXPECT_EQ(UI::GetScrollRange(List).y, 0.0f);
}

TEST_F(UIPages, LongGridsOnlyBuildWhatCanBeSeen)
{
    int32 Items = -1;
    std::ignore = MakeList("bag", 1000, Items);
    const SUIDocument Document = Show("<div id='list' data-model='bag'><p data-for='Item, i : Items' data-virtual data-attr-id='i'/></div>",
        "p { display: block; height: 40px; } #list { display: grid; grid-template-columns: repeat(auto-fill, minmax(60px, 1fr)); gap: 10px; width: 210px; height: 300px; overflow: auto; } scrollbarvertical { width: 10px; }");
    const SUIElement List = UI::GetElementById(Document, "list");
    const auto BoxOf = [&](int32 Row) { return UI::GetElementBox(UI::GetElementById(Document, Format("{}", Row))); };
    EXPECT_LT(UI::QuerySelectorAll(List, "p").Num(), 80);
    // 1000 cells in rows of three and a gap between every two rows.
    EXPECT_EQ(UI::GetScrollRange(List).y, 334.0f * 50.0f - 10.0f - 300.0f);
    UI::ScrollToRow(List, 601, EUIScrollTo::Start);
    Tick();
    EXPECT_EQ(BoxOf(601), FVector4(70.0f, 0.0f, 60.0f, 40.0f));
    EXPECT_EQ(BoxOf(605), FVector4(140.0f, 50.0f, 60.0f, 40.0f));
}

namespace
{
    // One page of 400 by 200 pixels on a sign two meters wide, read by somebody two meters in front of it.
    class UIWidgets : public UIPages
    {
    protected:

        void SetUp() override
        {
            UIPages::SetUp();
            VFS::Mount<VFS::FMemoryFileSystem>(FFixedString(kAlias));
            World->EmplaceSingleton<SCameraGlobalState>();
            Viewport.GetContext().SetInputMode(EInputMode::Game);
            Viewport.GetContext().SetMouseMode(EMouseMode::Captured);
        }

        void TearDown() override
        {
            UIPages::TearDown();
            VFS::Unmount(kAlias);
        }

        SUIDocument PutUp(FStringView Body, FStringView Styles)
        {
            VFS::WriteFile("/WidgetTests/Sign.rml", FStringView(Format("<rml><head><style>{}</style></head><body>{}</body></rml>", Styles, Body)));
            Sign = World->ConstructEntity("Sign");
            SWidgetComponent& Widget = World->EmplaceComponent<SWidgetComponent>(Sign);
            Widget.DocumentPath.Path = "/WidgetTests/Sign.rml";
            Widget.DrawWidth = 400;
            Widget.DrawHeight = 200;
            Widget.WorldSize = FVector2(2.0f, 1.0f);
            Widget.bBillboard = false;
            Widget.bInteractive = true;
            Tick();
            return Subsystem->GetWidgetDocument(Sign);
        }

        // Looks at the pixel of the page from Distance meters in front of it, or from behind it for less than zero.
        void LookAt(float X, float Y, float Distance = 2.0f)
        {
            const FVector3 Spot(X / 200.0f - 1.0f, 0.5f - Y / 200.0f, 0.0f);
            Subsystem->PointWithRay(Spot - FVector3(0.0f, 0.0f, Distance), FVector3(0.0f, 0.0f, Distance < 0.0f ? -1.0f : 1.0f));
            Tick();
        }

        static constexpr FStringView kAlias = "/WidgetTests";
        ECS::FEntity Sign = ECS::NullEntity;
    };
}

TEST_F(UIWidgets, APageInTheWorldIsPressedWhereThePlayerLooks)
{
    const SUIDocument Document = PutUp("<button id='low'>Go</button>", "button { display: block; position: absolute; left: 300px; top: 150px; width: 50px; height: 30px; }");
    const SUIElement Button = UI::GetElementById(Document, "low");
    ASSERT_NE(Button.Handle, 0u);
    int32 Clicks = 0;
    Subsystem->AddEventHandler(Button, "click", [&](const FUIEvent&) { ++Clicks; });
    const auto PressHere = [&]
    {
        const bool bUsed = Subsystem->PressWidget(true);
        Subsystem->PressWidget(false);
        Tick();
        return bUsed;
    };

    LookAt(325.0f, 165.0f);
    EXPECT_EQ(Subsystem->GetPointedWidget(), Sign);
    EXPECT_TRUE(UI::IsPseudoClassSet(Button, "hover"));
    EXPECT_TRUE(PressHere());
    EXPECT_EQ(Clicks, 1);

    LookAt(20.0f, 20.0f);
    EXPECT_EQ(Subsystem->GetPointedWidget(), Sign);
    EXPECT_FALSE(PressHere()) << "nothing there takes a press";
    LookAt(325.0f, 165.0f, 3.5f);
    EXPECT_EQ(Subsystem->GetPointedWidget(), ECS::FEntity(ECS::NullEntity)) << "out of reach";
    LookAt(325.0f, 165.0f, -2.0f);
    EXPECT_EQ(Subsystem->GetPointedWidget(), ECS::FEntity(ECS::NullEntity)) << "seen from behind";
    EXPECT_FALSE(UI::IsPseudoClassSet(Button, "hover"));
    EXPECT_FALSE(PressHere());
    EXPECT_EQ(Clicks, 1);
}

TEST_F(UIWidgets, ASliderInTheWorldFollowsTheLookPastItsEnd)
{
    const SUIDocument Document = PutUp("<input id='heat' type='range' min='0' max='10' step='1' value='0'/>", "input { display: block; position: absolute; left: 100px; top: 50px; width: 200px; height: 20px; } slidertrack, sliderbar { height: 20px; } sliderbar { width: 20px; }");
    const SUIElement Heat = UI::GetElementById(Document, "heat");
    LookAt(110.0f, 60.0f);
    EXPECT_TRUE(Subsystem->PressWidget(true));
    LookAt(900.0f, 60.0f);
    EXPECT_EQ(Subsystem->GetPointedWidget(), Sign) << "a held page keeps the pointer";
    Subsystem->PressWidget(false);
    Tick();
    EXPECT_EQ(UI::GetAttribute(Heat, "value"), FString("10"));
    Tick();
    EXPECT_EQ(Subsystem->GetPointedWidget(), ECS::FEntity(ECS::NullEntity));
}

TEST_F(UIWidgets, TypingInTheWorldStaysOutOfTheGame)
{
    const SUIDocument Document = PutUp("<input id='code' type='text'/>", "input { display: block; position: absolute; left: 100px; top: 50px; width: 200px; height: 20px; }");
    const SUIElement Code = UI::GetElementById(Document, "code");
    FInputViewportRegistry& Registry = FInputViewportRegistry::Get();
    const auto Hold = [&](EKey Key)
    {
        FKeyPressedEvent Down(Key, false, false, false, false);
        Registry.OnEvent(Down);
        const bool bGameSaw = Viewport.GetContext().IsKeyDownRaw(Key);
        FKeyReleasedEvent Up(Key, false, false, false, false);
        Registry.OnEvent(Up);
        return bGameSaw;
    };

    EXPECT_TRUE(Hold(EKey::W));
    LookAt(150.0f, 60.0f);
    Subsystem->PressWidget(true);
    Subsystem->PressWidget(false);
    EXPECT_FALSE(Hold(EKey::W));
    Type("4711");
    EXPECT_EQ(UI::GetAttribute(Code, "value"), FString("4711"));

    EXPECT_FALSE(Hold(EKey::Escape)) << "escape only leaves the field";
    Type("9");
    EXPECT_EQ(UI::GetAttribute(Code, "value"), FString("4711"));
    EXPECT_TRUE(Hold(EKey::W));
}

TEST_F(UIPages, RowsWithAKeyFollowTheirItem)
{
    int32 Items = 0;
    const SUIDataModel Model = Subsystem->CreateDataModel("bag", {}, {});
    Items = UI::BindList(Model, "Items");
    std::ignore = UI::BindListMember(Model, Items, "Id");
    std::ignore = UI::BindScalar(Model, "Picked", EUIVarType::String);
    std::ignore = UI::BindListMember(Model, Items, "Name");
    const auto Fill = [&](std::initializer_list<const char*> Ids)
    {
        UI::ResizeList(Model, Items, int32(Ids.size()));
        int32 Row = 0;
        for (const char* Id : Ids)
        {
            UI::SetListCell(Model, Items, Row, 0, Id);
            UI::SetListCell(Model, Items, Row++, 1, Format("item {}", Id));
        }
        UI::MarkListDirty(Model, Items);
        Tick();
    };
    Fill({ "a", "b", "c", "d" });
    const SUIDocument Page = Show(R"(<div id="list" data-model="bag"><b id="picked">{{ Picked }}</b><p data-for="Item, i : Items" data-key="Item.Id" data-attr-id="Item.Id" data-attr-place="i"><input type="text" value="kept"/><span data-event-click="Picked = i + ' ' + Item.Name">{{ i }} {{ Item.Name }}</span></p></div>)");
    const auto Row = [&](const char* Id) { return UI::GetElementById(Page, Id); };
    const auto Order = [&]
    {
        FString Out;
        for (const SUIElement Each : UI::QuerySelectorAll(UI::GetElementById(Page, "list"), "p"))
        {
            Out.Append(UI::GetAttribute(Each, "id"));
        }
        return Out;
    };
    const SUIElement Second = Row("b");
    const SUIElement Field = UI::QuerySelector(Second, "input");
    UI::FocusElement(Field);

    // Something new comes first, the last goes away and two change places.
    Fill({ "x", "c", "b", "a" });
    EXPECT_STREQ(*Order(), "xcba");
    EXPECT_EQ(Row("b").Handle, Second.Handle);
    EXPECT_STREQ(*UI::GetAttribute(Second, "place"), "2");
    EXPECT_STREQ(*UI::GetInnerRml(UI::QuerySelector(Second, "span")), "2 item b");
    EXPECT_EQ(Row("d").Handle, 0u);

    // The field still has the focus, and a click is one on the row's new place.
    Type("!");
    EXPECT_NE(UI::GetAttribute(Field, "value").View().Find("!"), Constants::kIndexNone);
    UI::ClickElement(UI::QuerySelector(Second, "span"));
    Tick();
    EXPECT_STREQ(*UI::GetInnerRml(UI::GetElementById(Page, "picked")), "2 item b");
    EXPECT_STREQ(*UI::GetInnerRml(UI::QuerySelector(Row("c"), "span")), "1 item c");

    Fill({ "b" });
    EXPECT_STREQ(*Order(), "b");
    EXPECT_EQ(Row("b").Handle, Second.Handle);
    EXPECT_STREQ(*UI::GetInnerRml(UI::QuerySelector(Second, "span")), "0 item b");
    Fill({});
    EXPECT_STREQ(*Order(), "");
}

TEST_F(UIPages, ALongListWithKeysKeepsTheRowsInView)
{
    int32 Items = 0;
    const SUIDataModel Model = MakeList("bag", 1000, Items);
    const SUIDocument Page = Show("<div id='list' data-model='bag'><p data-for='Item, i : Items' data-key='Item.Name' data-virtual data-attr-place='i'>{{ Item.Name }}</p></div>",
        "p { display: block; height: 20px; } #list { display: block; width: 200px; height: 200px; overflow: auto; } scrollbarvertical { width: 10px; }");
    const SUIElement List = UI::GetElementById(Page, "list");
    UI::ScrollToRow(List, 500, EUIScrollTo::Start);
    Tick();
    const auto Find = [&](FStringView Name)
    {
        for (const SUIElement Each : UI::QuerySelectorAll(List, "p"))
        {
            if (UI::GetInnerRml(Each) == Name)
            {
                return Each;
            }
        }
        return SUIElement();
    };
    const SUIElement Seen = Find("Item 503");
    ASSERT_NE(Seen.Handle, 0u);

    for (int32 Row = 0; Row < 1000; ++Row)
    {
        UI::SetListCell(Model, Items, Row, 0, Row == 0 ? FString("New") : Format("Item {}", Row - 1));
    }
    UI::MarkListDirty(Model, Items);
    Tick();
    EXPECT_EQ(Find("Item 503").Handle, Seen.Handle);
    EXPECT_STREQ(*UI::GetAttribute(Seen, "place"), "504");
    EXPECT_LT(UI::QuerySelectorAll(List, "p").Num(), 40);
}

TEST_F(UIPages, APromptShowsWhatThePlayerHolds)
{
    SInputActionDefinition Action;
    Action.Name = FName("UITestJump");
    Action.Bindings.Add(SInputActionBinding(SKey(EKey::Space)));
    SInputActionBinding Pad{ SKey(EGamepadButton::FaceLeft) };
    Pad.With = EGamepadButton::LeftShoulder;
    Action.Bindings.Add(Pad);
    Input::DefineAction(Action);
    const SUIDocument Page = Show(R"(<prompt id="jump" action="UITestJump"/><prompt id="back" pad="FaceRight" key="Esc"/><prompt id="plain" show="mouse:Left"/>)");
    const auto Inside = [&](const char* Id) { return UI::GetInnerRml(UI::GetElementById(Page, Id)); };
    EXPECT_STREQ(*Inside("jump"), "<cap>Space</cap>");
    EXPECT_STREQ(*Inside("back"), "<cap>Esc</cap>");

    Viewport.GetContext().SetLastUsedDevice(EInputDevice::Gamepad);
    Tick();
    EXPECT_NE(Inside("jump").View().Find("LeftShoulder"), Constants::kIndexNone) << *Inside("jump");
    EXPECT_NE(Inside("jump").View().Find("FaceLeft"), Constants::kIndexNone) << *Inside("jump");
    EXPECT_NE(Inside("back").View().Find("FaceRight"), Constants::kIndexNone) << *Inside("back");
    EXPECT_NE(Inside("plain").View().Find("Left"), Constants::kIndexNone) << *Inside("plain");
    Input::RemoveAction(FName("UITestJump"));
}

namespace
{
    // The page with the keys that ships with the engine.
    class UIKeyboard : public UIPages
    {
    protected:

        void SetUp() override
        {
            UIPages::SetUp();
            Paths::InitializePaths();
            VFS::Mount<VFS::FNativeFileSystem>(kAlias, FStringView(Paths::GetEngineResourceDirectory()));
            GetMutableDefault<CUISettings>()->KeyboardPage = "/KeyboardTests/UI/Keyboard.rml";
            GetMutableDefault<CUISettings>()->ButtonPictures = "/KeyboardTests/UI/Buttons";
        }

        void TearDown() override
        {
            GetMutableDefault<CUISettings>()->KeyboardPage = "/Engine/Resources/UI/Keyboard.rml";
            GetMutableDefault<CUISettings>()->ButtonPictures.Empty();
            VFS::Unmount(kAlias);
            UIPages::TearDown();
        }

        static constexpr const char* kAlias = "/KeyboardTests";
    };
}

TEST_F(UIKeyboard, AButtonPictureTakesTheRoomItNeeds)
{
    const SUIDocument Page = Show(R"(<div id="line" style="text-align: right"><prompt id="hint" show="pad:FaceLeft+pad:FaceRight"/>Put down</div>)",
        "div { display: block; } prompt { display: inline-block; vertical-align: middle; white-space: nowrap; } prompt img { height: 20px; image-color: currentcolor; }");
    const SUIElement Hint = UI::GetElementById(Page, "hint");
    EXPECT_NE(UI::GetInnerRml(Hint).View().Find("FaceRight.svg"), Constants::kIndexNone) << *UI::GetInnerRml(Hint);
    EXPECT_NEAR(UI::GetElementBox(Hint).z, 40.0f, 1.0f);
}

TEST_F(UIKeyboard, APadTypesOnTheKeyboardOnScreen)
{
    const SUIDocument Name = Show(R"(<div id="sheet"><input type="text" id="name" value="ab"/></div>)", "body, #sheet { position: absolute; left: 0; top: 0; width: 100%; height: 100%; } #name { position: absolute; left: 280px; top: 60px; width: 200px; height: 30px; }");
    const SUIElement Field = UI::GetElementById(Name, "name");
    TapPad(Name, "sheet", { EGamepadButton::DPadDown, EGamepadButton::FaceBottom });
    ASSERT_TRUE(Subsystem->IsKeyboardOpen());

    TapPad(Name, "sheet", { EGamepadButton::RightShoulder, EGamepadButton::RightShoulder, EGamepadButton::FaceTop, EGamepadButton::FaceLeft, EGamepadButton::FaceLeft });
    EXPECT_STREQ(*UI::GetAttribute(Field, "value"), "a");
    TapPad(Name, "sheet", { EGamepadButton::DPadUp, EGamepadButton::LeftTrigger, EGamepadButton::FaceBottom, EGamepadButton::FaceBottom });
    const FString Typed = UI::GetAttribute(Field, "value");
    ASSERT_EQ(Typed.Len(), 3) << *Typed;
    EXPECT_TRUE(Typed[1] == Unicode::ToUpper(uint32(Typed[2]))) << *Typed;
    EXPECT_TRUE(Subsystem->IsKeyboardOpen());

    TapPad(Name, "sheet", { EGamepadButton::Start });
    EXPECT_FALSE(Subsystem->IsKeyboardOpen());
    Tick();
    EXPECT_FALSE(Subsystem->IsKeyboardOpen()) << "it opened again on the field it was closed on";
}

TEST_F(UIKeyboard, TheKeyboardOnScreenLeavesOnceSomebodyTypes)
{
    const SUIDocument Name = Show(R"(<input type="text" id="name"/>)");
    UI::FocusElement(UI::GetElementById(Name, "name"));
    Tick();
    EXPECT_FALSE(Subsystem->IsKeyboardOpen()) << "nobody holds a pad";
    Subsystem->OpenKeyboard();
    EXPECT_TRUE(Subsystem->IsKeyboardOpen());
    Press(EKey::A);
    EXPECT_FALSE(Subsystem->IsKeyboardOpen());
}

namespace
{
    constexpr const char* kPopupStyles = "body { width: 1000px; height: 1000px; } popup, tooltip { position: absolute; margin: 10px; width: 100px; height: 40px; }"
        " p { display: block; height: 10px; } button { position: absolute; display: block; width: 80px; height: 20px; }";

    class UIPopups : public UIPages
    {
    protected:

        void Click(EMouseKey Button, float X, float Y)
        {
            Mouse(X, Y);
            FMouseButtonPressedEvent Down(Button, X, Y);
            FInputViewportRegistry::Get().OnEvent(Down);
            Tick();
            FMouseButtonReleasedEvent Up(Button, X, Y);
            FInputViewportRegistry::Get().OnEvent(Up);
            Tick();
        }

        static SUIElement Find(const SUIDocument& Document, const char* Selector) { return UI::QuerySelector(SUIElement{ Document.Handle }, Selector); }

        void ExpectCorner(const SUIDocument& Document, const char* Selector, float X, float Y)
        {
            const FVector4 Box = UI::GetElementBox(Find(Document, Selector));
            EXPECT_FLOAT_EQ(Box.x, X) << Selector;
            EXPECT_FLOAT_EQ(Box.y, Y) << Selector;
        }

        static bool Has(const SUIDocument& Document, const char* Selector) { return Find(Document, Selector).Handle != 0; }
    };
}

TEST_F(UIPopups, APopupOpensNextToItsButtonAndClosesAgain)
{
    const SUIDocument Document = Show("<button id=\"sort\" style=\"left: 100px; top: 50px;\">Sort</button>"
        "<popup id=\"menu\" for=\"sort\"><p id=\"pick\" closes>By name</p><p id=\"stay\">More</p></popup>", kPopupStyles);
    EXPECT_FALSE(Has(Document, "#menu[open]"));

    Click(EMouseKey::ButtonLeft, 120.0f, 60.0f);
    EXPECT_TRUE(Has(Document, "#menu[open][placed=\"bottom\"]"));
    ExpectCorner(Document, "#menu", 100.0f, 80.0f);

    Click(EMouseKey::ButtonLeft, 120.0f, 95.0f);
    EXPECT_TRUE(Has(Document, "#menu[open]")) << "a press inside keeps it";
    Click(EMouseKey::ButtonLeft, 120.0f, 85.0f);
    EXPECT_FALSE(Has(Document, "#menu[open]")) << "a row that closes it";

    Click(EMouseKey::ButtonLeft, 120.0f, 60.0f);
    Click(EMouseKey::ButtonLeft, 120.0f, 60.0f);
    EXPECT_FALSE(Has(Document, "#menu[open]")) << "the button again";

    Click(EMouseKey::ButtonLeft, 120.0f, 60.0f);
    Click(EMouseKey::ButtonLeft, 600.0f, 600.0f);
    EXPECT_FALSE(Has(Document, "#menu[open]")) << "a press elsewhere";

    Click(EMouseKey::ButtonLeft, 120.0f, 60.0f);
    EXPECT_TRUE(Has(Document, "#menu[open]"));
    Press(EKey::Escape);
    EXPECT_FALSE(Has(Document, "#menu[open]")) << "Escape";
}

TEST_F(UIPopups, APopupStaysOnTheScreenAndOutsideOfWhatScrolls)
{
    const SUIDocument Document = Show("<button style=\"left: 1890px; top: 1050px;\"><popup id=\"corner\" trigger=\"none\" open/></button>"
        "<div style=\"display: block; position: absolute; left: 200px; top: 0px; width: 100px; height: 100px; overflow: auto; transform: scale(2); transform-origin: 0 0; opacity: 0.5;\">"
        "<p style=\"height: 60px;\"/><p id=\"row\" style=\"height: 20px;\"><popup id=\"inside\" side=\"right\" align=\"center\" trigger=\"none\" open/></p><p style=\"height: 500px;\"/></div>", kPopupStyles);
    ExpectCorner(Document, "#corner", 1810.0f, 1000.0f);
    EXPECT_TRUE(Has(Document, "#corner[placed=\"top\"]")) << "no room below";

    const FVector4 Row = UI::GetElementBox(Find(Document, "#row"));
    ExpectCorner(Document, "#inside", 200.0f + Row.z * 2.0f + 10.0f, 120.0f);
    Mouse(200.0f + Row.z * 2.0f + 20.0f, 130.0f);
    EXPECT_TRUE(Has(Document, "#inside:hover")) << "neither the scrolling nor the scale around it reaches it";

    UI::ScrollElementTo(Find(Document, "div"), FVector2(0.0f, 30.0f));
    Tick();
    ExpectCorner(Document, "#inside", 200.0f + Row.z * 2.0f + 10.0f, 60.0f);
    UI::ScrollElementTo(Find(Document, "div"), FVector2(0.0f, 300.0f));
    Tick();
    EXPECT_FALSE(Has(Document, "#inside[open]")) << "what it belongs to scrolled out of view";
}

TEST_F(UIPopups, AMenuOpensWhereTheRightButtonWasPressed)
{
    const SUIDocument Document = Show("<button id=\"item\" style=\"left: 100px; top: 100px; width: 300px; height: 300px;\"/><popup id=\"menu\" for=\"item\" trigger=\"right-click\"/>", kPopupStyles);
    Click(EMouseKey::ButtonLeft, 200.0f, 200.0f);
    EXPECT_FALSE(Has(Document, "#menu[open]"));
    Click(EMouseKey::ButtonRight, 200.0f, 200.0f);
    ExpectCorner(Document, "#menu[open]", 200.0f, 210.0f);
    Click(EMouseKey::ButtonRight, 150.0f, 300.0f);
    ExpectCorner(Document, "#menu[open]", 150.0f, 310.0f);
    Click(EMouseKey::ButtonLeft, 120.0f, 120.0f);
    EXPECT_FALSE(Has(Document, "#menu[open]"));
}

TEST_F(UIPopups, ATooltipShowsAfterAMomentAndFollowsItsText)
{
    const SUIDocument Document = Show("<button id=\"buy\" tooltip=\"Costs five\" style=\"left: 300px; top: 300px;\"><b id=\"word\">Buy</b></button>"
        "<button id=\"sell\" tooltip=\"Pays two\" tooltip-side=\"right\" style=\"left: 300px; top: 500px;\"/><button id=\"plain\" style=\"left: 600px; top: 500px;\"/>", kPopupStyles);
    const auto Shown = [&]() -> FString { return Has(Document, "tooltip[open]") ? UI::GetInnerRml(Find(Document, "tooltip")) : FString(); };
    Mouse(310.0f, 310.0f);
    EXPECT_EQ(Shown(), "");
    EXPECT_TRUE(TickUntil([&] { return Shown() == "Costs five"; }));
    ExpectCorner(Document, "tooltip", 290.0f, 250.0f);

    UI::SetAttribute(Find(Document, "#buy"), "tooltip", "Costs six");
    Tick();
    EXPECT_EQ(Shown(), "Costs six");

    Mouse(310.0f, 510.0f);
    EXPECT_EQ(Shown(), "Pays two") << "the next one shows at once";
    ExpectCorner(Document, "tooltip", 390.0f, 490.0f);

    Click(EMouseKey::ButtonLeft, 310.0f, 510.0f);
    EXPECT_EQ(Shown(), "") << "a press takes it away";
    Mouse(610.0f, 510.0f);
    EXPECT_EQ(Shown(), "");
}

TEST_F(UIPopups, AWrittenTooltipShowsWhileItsParentIsPointedAt)
{
    const SUIDocument Document = Show("<button id=\"rifle\" style=\"left: 300px; top: 300px;\">Rifle<tooltip delay=\"0\" follow><b>Rifle</b> fires slowly</tooltip></button>", kPopupStyles);
    EXPECT_FALSE(Has(Document, "tooltip[open]"));
    Mouse(310.0f, 310.0f);
    Tick();
    ExpectCorner(Document, "tooltip[open]", 310.0f, 336.0f);
    Mouse(330.0f, 305.0f);
    Tick();
    ExpectCorner(Document, "tooltip[open]", 330.0f, 331.0f);
    Mouse(10.0f, 10.0f);
    Tick();
    EXPECT_FALSE(Has(Document, "tooltip[open]"));
}

TEST_F(UIPopups, AModelKnowsWhenAPopupClosedItself)
{
    const SUIDataModel Model = Subsystem->CreateDataModel("Shop", {}, {});
    const int32 Open = UI::BindScalar(Model, "bOpen", EUIVarType::Bool);
    UI::SetNumber(Model, Open, 0.0);
    const SUIDocument Document = Show("<div data-model=\"Shop\"><button id=\"at\" style=\"left: 100px; top: 100px;\"/>"
        "<popup id=\"menu\" for=\"at\" data-attrif-open=\"bOpen\" data-event-show=\"bOpen = 1\" data-event-hide=\"bOpen = 0\"/></div>", kPopupStyles);
    UI::SetNumber(Model, Open, 1.0);
    UI::MarkDirty(Model, Open);
    Tick();
    EXPECT_TRUE(Has(Document, "#menu[open]"));
    Click(EMouseKey::ButtonLeft, 700.0f, 700.0f);
    Tick();
    EXPECT_FALSE(Has(Document, "#menu[open]"));
    UI::SetNumber(Model, Open, 1.0);
    UI::MarkDirty(Model, Open);
    Tick();
    EXPECT_TRUE(Has(Document, "#menu[open]"));
}

namespace
{
    // Looks at a page the way the inspector does.
    class UIWatching : public UIPages
    {
    protected:

        void Look(TFunctionRef<void(FUIContext& Context)> Function)
        {
            const FUIPageLock Pages;
            FUIScreen* Screen = Pages.FindScreen(World.Get());
            ASSERT_NE(Screen, nullptr);
            Function(Screen->Context);
        }

        void StartWatching()
        {
            Look([](FUIContext& Context) { Context.Watch(true); });
            Tick();
            Look([](FUIContext& Context)
            {
                Context.Trace->ForgetWork();
                Context.Trace->ForgetEvents();
            });
        }

        static const FUITrace::FCause* FindCause(const FUITrace::FUpdate& Update, EUIChange Kind, FStringView What)
        {
            for (const FUITrace::FCause& Cause : Update.Causes)
            {
                if (Cause.Kind == Kind && Cause.What == What)
                {
                    return &Cause;
                }
            }
            return nullptr;
        }
    };
}

TEST_F(UIWatching, AnUpdateKnowsWhatMadeItNecessary)
{
    const SUIDocument Document = Show("<div id=\"box\"/><div id=\"other\"/>", "body { display: block; } div { display: block; height: 10px; } .tall { height: 90px; }");
    StartWatching();
    Tick();
    Look([](FUIContext& Context) { EXPECT_TRUE(Context.Trace->GetUpdates().IsEmpty()) << "nothing changed"; });

    UI::SetClass(UI::GetElementById(Document, "box"), "tall", true);
    Tick();
    Look([](FUIContext& Context)
    {
        const TRingBuffer<FUITrace::FUpdate>& Updates = Context.Trace->GetUpdates();
        ASSERT_EQ(Updates.Num(), 1);
        const FUITrace::FUpdate& Update = Updates.Last();
        EXPECT_TRUE(Update.bDrawn);
        const FUITrace::FCause* Cause = FindCause(Update, EUIChange::Class, "tall");
        ASSERT_NE(Cause, nullptr);
        EXPECT_EQ(Cause->Where, "div#box");
        EXPECT_GE(Update.Work[int32(EUIWork::Style)], 1);
        EXPECT_GE(Update.Work[int32(EUIWork::Layout)], 1);
        EXPECT_GT(Update.Whole, 0.0f);
        const FUITrace::FCost* Cost = Context.Trace->GetCosts().Find(Cause->Element);
        ASSERT_NE(Cost, nullptr);
        EXPECT_EQ(Cost->Times[int32(EUIWork::Style)], 1);
    });
    Tick();
    Look([](FUIContext& Context) { EXPECT_EQ(Context.Trace->GetNumUpdates(), 1u) << "a page at rest is left alone"; });

    Look([](FUIContext& Context)
    {
        Context.Watch(false);
        EXPECT_FALSE(Context.Trace);
    });
}

TEST_F(UIWatching, DataNothingOnScreenDependsOnDrawsNothing)
{
    const SUIDataModel Model = Subsystem->CreateDataModel("Clock", {}, {});
    const int32 Seconds = UI::BindScalar(Model, "Seconds", EUIVarType::Double);
    UI::SetNumber(Model, Seconds, 1.0);
    std::ignore = Show("<p data-model=\"Clock\" data-class-late=\"Seconds &gt; 100\">Time</p>");
    StartWatching();
    UI::SetNumber(Model, Seconds, 2.0);
    UI::MarkDirty(Model, Seconds);
    Tick();
    Look([](FUIContext& Context)
    {
        ASSERT_EQ(Context.Trace->GetUpdates().Num(), 1);
        const FUITrace::FUpdate& Update = Context.Trace->GetUpdates().Last();
        EXPECT_FALSE(Update.bDrawn);
        ASSERT_NE(FindCause(Update, EUIChange::Data, "Clock.Seconds"), nullptr);
        EXPECT_EQ(FindCause(Update, EUIChange::Data, "Clock.Seconds")->Where, "read in 1 places");
        EXPECT_EQ(Context.Trace->GetNumDrawn(), 0u);
    });
    UI::SetNumber(Model, Seconds, 101.0);
    UI::MarkDirty(Model, Seconds);
    Tick();
    Look([](FUIContext& Context) { EXPECT_EQ(Context.Trace->GetNumDrawn(), 1u); });
}

TEST_F(UIWatching, EventsTellWhoHeardThem)
{
    const SUIDocument Document = Show("<div id=\"outer\"><button id=\"go\">Go</button><button id=\"idle\">Idle</button></div>");
    StartWatching();
    UI::ClickElement(UI::GetElementById(Document, "idle"));
    Tick();
    Look([](FUIContext& Context)
    {
        const FUITrace::FEvent* Click = Algo::FindIf(Context.Trace->GetEvents(), [](const FUITrace::FEvent& Event) { return Event.What == "click"; });
        ASSERT_NE(Click, Context.Trace->GetEvents().end());
        EXPECT_EQ(Click->Where, "button#idle");
        EXPECT_EQ(Click->NumHeard, 0);
        Context.Trace->bKeepsEvents = false;
        Context.Trace->ForgetEvents();
    });
    UI::ClickElement(UI::GetElementById(Document, "idle"));
    Look([](FUIContext& Context) { EXPECT_TRUE(Context.Trace->GetEvents().IsEmpty()) << "paused"; });
}

TEST_F(UIWatching, DataBehindAnElementIsSpelledOut)
{
    int32 Items = 0;
    const SUIDataModel Model = MakeList("Bag", 3, Items);
    const int32 Weight = UI::BindScalar(Model, "Weight", EUIVarType::Double);
    UI::SetNumber(Model, Weight, 12.0);
    const SUIDocument Document = Show("<div data-model=\"Bag\"><p id=\"heavy\" data-class-over=\"Weight &gt; 10\">{{Weight}} kg</p>"
        "<p class=\"row\" data-for=\"Item, At : Items\" data-attr-title=\"Item.Name\">{{At}}</p></div>");
    Look([&](FUIContext& Context)
    {
        const FUIElement* Heavy = Context.Resolve(UI::GetElementById(Document, "heavy").Handle);
        ASSERT_NE(Heavy, nullptr);
        TVector<FUIReading> Readings;
        Context.Models->Describe(*Heavy, Readings);
        ASSERT_EQ(Readings.Num(), 1);
        EXPECT_EQ(Readings[0].Attribute, "data-class-over");
        EXPECT_EQ(Readings[0].Written, "Weight > 10");
        EXPECT_EQ(Readings[0].Shows, "1");

        const FUIElement* Row = Heavy->NextElement();
        while (Row && Row->Attribute("title") != "Item 1")
        {
            Row = Row->NextElement();
        }
        ASSERT_NE(Row, nullptr);
        TVector<TPair<FString, FString>> Names;
        Context.Models->DescribeNames(*Row, Names);
        ASSERT_EQ(Names.Num(), 2);
        EXPECT_EQ(Names[0].Key, "Item");
        EXPECT_EQ(Names[0].Value, "Items[1]");
        EXPECT_EQ(Names[1].Value, "1");

        FUIData Answer;
        FString Problem;
        EXPECT_TRUE(Context.Models->Evaluate(*Row, "Item.Name", false, Answer, Problem)) << *Problem;
        EXPECT_EQ(Answer.AsText(), "Item 1");
        EXPECT_FALSE(Context.Models->Evaluate(*Row, "Nothing + 1", false, Answer, Problem));
        EXPECT_FALSE(Problem.IsEmpty());

        const FUIModel* Bag = Context.Models->Find("Bag");
        ASSERT_NE(Bag, nullptr);
        int32 Readers = 0;
        Context.Models->ForEachReader(*Bag, Bag->FindVariable("Weight"), [&](FUIElement&) { ++Readers; });
        EXPECT_EQ(Readers, 2) << "the class and the text";
    });
}

TEST_F(UIPages, ElementsKnowWhereTheyWereWritten)
{
    const FString Page = "<rml><head></head><body data-model=\"Bag\">\n<p data-for=\"Row : Items\">\n<b>{{Row.Name}}</b></p>\n<i class=\"last\"/></body></rml>";
    int32 Items = 0;
    std::ignore = MakeList("Bag", 3, Items);
    const SUIDocument Document = Subsystem->LoadDocumentFromMemory(Page, "test://places.rml");
    UI::ShowDocument(Document, false, false);
    Tick();

    const FUIPageLock Pages;
    const FUIScreen* Screen = Pages.FindScreen(World.Get());
    ASSERT_NE(Screen, nullptr);
    int32 Rows = 0;
    Screen->Context.GetDocuments().Last()->Root->ForEachBelow([&](const FUIElement& Element)
    {
        if (Element.Tag == FName("b"))
        {
            ++Rows;
            EXPECT_EQ(Element.Written.From, Page.Find("<b>"));
            EXPECT_EQ(Page.Mid(Element.Written.From, Element.Written.To - Element.Written.From), "<b>{{Row.Name}}</b>");
            EXPECT_EQ(Element.Written.Line, 3);
        }
        if (Element.Tag == FName("i"))
        {
            EXPECT_EQ(Page.Mid(Element.Written.From, Element.Written.To - Element.Written.From), "<i class=\"last\"/>");
            EXPECT_EQ(Element.Written.Line, 4);
        }
    });
    EXPECT_GE(Rows, 3);
}

TEST_F(UIPages, SheetsBeingWrittenStandInForTheirFiles)
{
    TVector<FUIDiagnostic> Problems;
    const FString Page = "<rml><head><link type=\"text/rcss\" href=\"unsaved.rcss\"/></head><body><p id=\"it\">words</p></body></rml>";
    {
        FUIPreview Preview;
        const FUIUnsavedSheet Sheet{ "/Game/unsaved.rcss", "p { display: block;\nwidht: 5px; width: 123px; }" };
        ASSERT_TRUE(Preview.ShowPage(Page, "/Game/page.rml", Problems, TSpan<const FUIUnsavedSheet>(&Sheet, 1)));
        Tick();
        const FUIPageLock Pages;
        FUIScreen* Screen = Pages.FindScreen(Preview.GetScreen());
        ASSERT_NE(Screen, nullptr);
        EXPECT_FALSE(Screen->Context.GetDocuments().IsEmpty());
    }
    // The test has no default sheet, which is a problem of its own.
    Problems.RemoveAll([](const FUIDiagnostic& Problem) { return Problem.Path != FName("/Game/unsaved.rcss"); });
    ASSERT_EQ(Problems.Num(), 1);
    EXPECT_EQ(Problems[0].Line, 2);
    EXPECT_TRUE(Problems[0].Message.Contains("widht"));
}
