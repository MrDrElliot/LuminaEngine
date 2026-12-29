#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Events/Event.h"
#include "GUID/GUID.h"
#include "Input/InputContext.h"
#include "Input/InputViewport.h"
#include "ScriptTestUtil.h"
#include "UI/RmlUiBridge.h"
#include "World/Subsystems/UISubsystem.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    constexpr const char* kButtonDocument = "<rml><body><div id=\"target\">Click</div></body></rml>";

    class UISubsystemNative : public testing::Test
    {
    protected:
        void SetUp() override
        {
            ASSERT_TRUE(RmlUi::Initialize(false));
            World = TStrongObjectPtr<CWorld>(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
            FWorldTestAccess::CreateUIContext(*World);
            UI = World->EnsureSubsystem<CUISubsystem>();
            ASSERT_NE(UI, nullptr);
        }

        void TearDown() override
        {
            FWorldTestAccess::DestroySubsystems(*World);
            RmlUi::DestroyWorldUI(World.Get());
            World.Reset();
            RmlUi::Shutdown();
        }

        void* AsPtr(SUIElement Element) const { return reinterpret_cast<void*>(Element.Handle); }

        TStrongObjectPtr<CWorld> World;
        CUISubsystem* UI = nullptr;
    };
}

TEST_F(UISubsystemNative, AHandlerRunsWithTheElementsThatRaisedTheEvent)
{
    const SUIDocument Document = UI->LoadDocumentFromMemory(kButtonDocument, "test://native_handler.rml");
    ASSERT_NE(Document.Handle, 0u);
    void* Target = RmlUi::DocumentGetElementById(reinterpret_cast<void*>(Document.Handle), "target");
    ASSERT_NE(Target, nullptr);

    SUIElement Element;
    Element.Handle = reinterpret_cast<uint64>(Target);

    int32 Clicks = 0;
    SUIElement Seen;
    const SUIEventListener Listener = UI->AddEventHandler(Element, "click", [&](const FUIEvent& Event)
    {
        ++Clicks;
        Seen = Event.Current;
    });
    ASSERT_NE(Listener.Handle, 0u);

    RmlUi::ElementClick(Target);
    EXPECT_EQ(Clicks, 1);
    EXPECT_EQ(AsPtr(Seen), Target);

    UI->RemoveEventListener(Listener);
    RmlUi::TickWorldUI(World.Get());
    RmlUi::ElementClick(Target);
    EXPECT_EQ(Clicks, 1) << "a removed handler must not run again";

    UI->UnloadDocument(Document);
}

TEST_F(UISubsystemNative, AnEmptyHandlerAddsNoListener)
{
    const SUIDocument Document = UI->LoadDocumentFromMemory(kButtonDocument, "test://empty_handler.rml");
    SUIElement Element;
    Element.Handle = reinterpret_cast<uint64>(RmlUi::DocumentGetElementById(reinterpret_cast<void*>(Document.Handle), "target"));
    EXPECT_EQ(UI->AddEventHandler(Element, "click", FUIEventHandler()).Handle, 0u);
    UI->UnloadDocument(Document);
}

TEST_F(UISubsystemNative, ABoundObjectShowsAndTakesItsBindValues)
{
    Scripting::FScriptExportSchema Schema;
    Schema.Fields.Add(ScriptTest::ScalarField("Health", EPropertyTypeFlags::Int32));
    Schema.Fields[0].Meta.Set(FName("Bind"), "Health");
    CScriptClass* Class = ScriptTest::MintWith("UINative_ViewModel", Schema);
    ASSERT_NE(Class, nullptr);

    CObject* ViewModel = NewObjectUnowned(Class, nullptr, NAME_None, FGuid::New(), OF_Transient);
    FProperty* Health = Class->GetProperty(FName("Health"));
    ASSERT_NE(Health, nullptr);
    *Health->GetValuePtr<int32>(ViewModel) = 42;

    const SUIDataModel Model = UI->BindObject(ViewModel, "HudModel");
    ASSERT_NE(Model.Handle, 0u);
    void* ModelPtr = reinterpret_cast<void*>(Model.Handle);
    EXPECT_EQ(RmlUi::GetObjectModelValue(ModelPtr, "Health"), FString("42"));

    EXPECT_TRUE(RmlUi::SetObjectModelValue(ModelPtr, "Health", "7"));
    EXPECT_EQ(*Health->GetValuePtr<int32>(ViewModel), 7);

    EXPECT_EQ(UI->BindObject(ViewModel, "HudModel").Handle, 0u) << "a taken model name must be refused";

    UI->UnbindObject(Model);
    EXPECT_TRUE(UI->BindObject(ViewModel, "HudModel").Handle != 0u) << "unbinding must free the name";
}

// Without a window the clipboard is private to the UI, so this leaves the desktop's alone.
TEST_F(UISubsystemNative, ATextBoxCopiesCutsAndPastesFromTheKeyboard)
{
    constexpr const char* kFieldDocument = "<rml><body><input type=\"text\" id=\"field\" value=\"cold\" maxlength=\"10\"/></body></rml>";
    const SUIDocument Document = UI->LoadDocumentFromMemory(kFieldDocument, "test://clipboard.rml");
    ASSERT_NE(Document.Handle, 0u);
    void* Page = reinterpret_cast<void*>(Document.Handle);
    RmlUi::ShowDocument(Page, false, false);
    void* Field = RmlUi::DocumentGetElementById(Page, "field");
    ASSERT_NE(Field, nullptr);
    RmlUi::TickWorldUI(World.Get());
    RmlUi::ElementFocus(Field);

    FInputViewportRegistry& Registry = FInputViewportRegistry::Get();
    FInputViewport Viewport;
    Viewport.SetWorld(World.Get());
    Viewport.GetContext().SetInputMode(EInputMode::UI);
    Registry.Register(&Viewport);
    FInputViewport* Previous = Registry.GetActiveViewport();
    Registry.SetActiveViewport(&Viewport);

    const auto Press = [&](EKey Key, bool bCtrl)
    {
        FKeyPressedEvent Event(Key, bCtrl, false, false, false);
        Registry.OnEvent(Event);
    };
    const auto Value = [&]() { return RmlUi::ElementGetAttribute(Field, "value"); };

    Press(EKey::A, true);
    Press(EKey::C, true);
    Press(EKey::Home, false);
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

    Registry.SetActiveViewport(Previous);
    Registry.Unregister(&Viewport);
}
