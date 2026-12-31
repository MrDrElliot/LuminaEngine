#pragma once

#include <gtest/gtest.h>

#include "Containers/StringFormat.h"
#include "Core/Object/ObjectCore.h"
#include "EngineStandInTestUtil.h"
#include "Events/Event.h"
#include "GUID/GUID.h"
#include "Input/InputContext.h"
#include "Input/InputViewport.h"
#include "Platform/Time/PlatformTime.h"
#include "UI/Core/UIBindings.h"
#include "UI/UILibrary.h"
#include "UI/UIManager.h"
#include "UI/UIScreen.h"
#include "World/Subsystems/UISubsystem.h"
#include "World/World.h"
#include "WorldTestAccess.h"

namespace Lumina::UITest
{
    // A world that shows pages, with a keyboard and a mouse that reach them.
    template<typename TBase = testing::Test>
    class TPageTest : public TBase
    {
    protected:

        void SetUp() override
        {
            TBase::SetUp();
            if (TBase::IsSkipped())
            {
                return;
            }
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
            if (!World)
            {
                return;
            }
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

        // Of every page that is loaded without an entity.
        FUIModels& GetModels()
        {
            const FUIPageLock Pages;
            if (!Pages.FindScreen(World.Get()))
            {
                Subsystem->UnloadDocument(Subsystem->LoadDocumentFromMemory("<rml><body/></rml>", "test://empty.rml"));
            }
            return *Pages.FindScreen(World.Get())->Context.Models;
        }

        // A model whose values the test sets by hand.
        TSharedPtr<FUIValueModel> AddModel(const char* Name)
        {
            const TSharedPtr<FUIValueModel> Model = MakeShared<FUIValueModel>(FName(Name));
            EXPECT_TRUE(GetModels().Add(Model));
            return Model;
        }

        // One with a list of rows that have a Name.
        TSharedPtr<FUIValueModel> MakeList(const char* Name, int32 NumRows, int32& OutItems)
        {
            const TSharedPtr<FUIValueModel> Model = AddModel(Name);
            OutItems = Model->AddList("Items");
            std::ignore = Model->AddListMember(OutItems, "Name");
            Model->ResizeList(OutItems, NumRows);
            for (int32 Row = 0; Row < NumRows; ++Row)
            {
                Model->SetCell(OutItems, Row, 0, Format("Item {}", Row));
            }
            Model->TouchList(OutItems);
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
