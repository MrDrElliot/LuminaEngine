#include "RuntimePCH.h"
#include "UIKeyboard.h"

#include "Config/UISettings.h"
#include "Containers/Algorithm.h"
#include "Containers/Unicode.h"
#include "Core/Object/ObjectCore.h"
#include "Events/Event.h"
#include "Input/InputContext.h"
#include "Input/InputQuery.h"
#include "Input/InputViewport.h"
#include "UI/Core/UIControl.h"
#include "UI/UIScreen.h"
#include "UI/WorldUI.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        constexpr float kRepeatDelay = 0.4f;
        constexpr float kRepeatInterval = 0.07f;
        constexpr int32 kMostShownBefore = 40;

        enum class EKeyCommand : uint8 { Up, Right, Down, Left, Type, Close, Space, Shift, Layout, Send, Enter };


        // The field somebody types in, where a page on the screen comes before one in the world.
        FUIElement* FindTypedField(const CWorld& World, const FUIPageLock& Pages, bool& bOutInWorld)
        {
            bOutInWorld = false;
            if (const FUIScreen* Front = Pages.FindScreen(&World); Front && Front->Context.FindCaret())
            {
                return Front->Context.GetFocused();
            }
            const FWorldUI* UI = World.GetUIState();
            const FUIScreen* Typing = UI ? UI->WidgetPointer.FindTyping(Pages) : nullptr;
            bOutInWorld = Typing && Typing->Context.FindCaret();
            return bOutInWorld ? Typing->Context.GetFocused() : nullptr;
        }

        template<typename F>
        void ForEachKey(FUIDocument& Document, F&& Function)
        {
            const FName Tag = Document.Context.Resources.Names.Key;
            Document.Root->ForEachBelow([&](FUIElement& Element)
            {
                if (Element.Is(Tag))
                {
                    Function(Element);
                }
            });
        }

        void GatherShownKeys(FUIDocument& Document, TVector<FUIElement*>& Out)
        {
            ForEachKey(Document, [&](FUIElement& Key)
            {
                if (Key.IsShown() && Key.Box.BorderSize().x > 0.0f)
                {
                    Out.Add(&Key);
                }
            });
        }
    }

    struct FUIKeyboard::FCommand
    {
        // What a key on the page asks for it by.
        FStringView    Name;
        EKeyCommand    Command;
        EGamepadButton Button = EGamepadButton::Num;
        EGamepadButton Other = EGamepadButton::Num;
        bool           bRepeats = false;
        EKey           Key = EKey::Enter;
    };

    const FUIKeyboard::FCommand FUIKeyboard::kCommands[] = {
        { "Up", EKeyCommand::Up, EGamepadButton::DPadUp, EGamepadButton::LeftStickUp, true },
        { "Right", EKeyCommand::Right, EGamepadButton::DPadRight, EGamepadButton::LeftStickRight, true },
        { "Down", EKeyCommand::Down, EGamepadButton::DPadDown, EGamepadButton::LeftStickDown, true },
        { "Left", EKeyCommand::Left, EGamepadButton::DPadLeft, EGamepadButton::LeftStickLeft, true },
        { "Type", EKeyCommand::Type, EGamepadButton::FaceBottom, EGamepadButton::Num, true },
        { "Close", EKeyCommand::Close, EGamepadButton::FaceRight },
        { "Backspace", EKeyCommand::Send, EGamepadButton::FaceLeft, EGamepadButton::Num, true, EKey::Backspace },
        { "Space", EKeyCommand::Space, EGamepadButton::FaceTop, EGamepadButton::Num, true },
        { "CaretLeft", EKeyCommand::Send, EGamepadButton::LeftShoulder, EGamepadButton::Num, true, EKey::Left },
        { "CaretRight", EKeyCommand::Send, EGamepadButton::RightShoulder, EGamepadButton::Num, true, EKey::Right },
        { "Shift", EKeyCommand::Shift, EGamepadButton::LeftTrigger },
        { "Layout", EKeyCommand::Layout, EGamepadButton::RightTrigger },
        { "Enter", EKeyCommand::Enter, EGamepadButton::Start },
    };

    FUIDocument* FUIKeyboard::FindPage(const CWorld& World, const FUIPageLock& Pages) const
    {
        const FUIScreen* Screen = Page != 0 ? Pages.FindScreen(&World) : nullptr;
        return Screen ? Screen->Context.ResolveDocument(Page) : nullptr;
    }

    void FUIKeyboard::Follow(CWorld& World)
    {
        const FUIPageLock Pages;
        bool bInWorld = false;
        const FUIElement* Field = FindTypedField(World, Pages, bInWorld);
        if (!Field)
        {
            Close(World);
            Considered = 0;
            return;
        }
        const bool bWanted = GetDefault<CUISettings>()->bKeyboardForGamepads && Input::GetLastUsedDevice(&World) == EInputDevice::Gamepad
            && Field->Attribute(Field->Context.Resources.Names.InputMode) != "none";
        if (!IsOpen() && Field->Handle != Considered && bWanted)
        {
            Open(World);
        }
        Considered = Field->Handle;
        if (FUIDocument* Document = FindPage(World, Pages))
        {
            ShowTyped(*Document, *Field);
        }
    }

    void FUIKeyboard::Open(CWorld& World)
    {
        const FUIPageLock Pages;
        bool bInWorld = false;
        const FUIElement* Field = FindTypedField(World, Pages, bInWorld);
        FUIScreen* Screen = Field && !FindPage(World, Pages) ? Pages.OpenScreen(&World) : nullptr;
        FUIDocument* Document = Screen ? Screen->Load(FName(GetDefault<CUISettings>()->KeyboardPage)) : nullptr;
        if (!Document)
        {
            return;
        }
        Page = Document->Root->Handle;
        Considered = Field->Handle;
        Shift = EShift::Off;
        Held = EGamepadButton::Num;
        Build(World, *Document, Field->Attribute(Field->Context.Resources.Names.InputMode) == "numeric");
        ShowTyped(*Document, *Field);
        Screen->Context.Show(*Document, false, false);
        ShowLayout(*Document);

        TVector<FUIElement*> Keys;
        GatherShownKeys(*Document, Keys);
        FVector2 Middle(0.0f);
        for (const FUIElement* Key : Keys)
        {
            Middle += Key->MiddleOnPage() / float(Keys.Num());
        }
        SelectNearest(*Document, Middle);
    }

    void FUIKeyboard::Close(CWorld& World)
    {
        if (!IsOpen())
        {
            return;
        }
        const FUIPageLock Pages;
        if (FUIDocument* Document = FindPage(World, Pages))
        {
            Document->Context.Unload(*Document);
        }
        Page = Selected = 0;
    }

    void FUIKeyboard::KeyPressed(CWorld& World)
    {
        if (!bSending)
        {
            Close(World);
        }
    }

    void FUIKeyboard::Build(CWorld& World, FUIDocument& Document, bool bNumbers)
    {
        FUIContext& Context = Document.Context;
        const FUINames& Names = Context.Resources.Names;
        const TVector<FString>& Offered = GetDefault<CUISettings>()->KeyboardLayouts;
        TVector<FUIElement*> Rows;
        Layouts.Reset();
        Document.Root->ForEachBelow([&](FUIElement& Element)
        {
            if (Element.Is(Names.Row) && Element.FindAttribute(Names.Keys))
            {
                Rows.Add(&Element);
            }
            const FString* Name = Element.Is(Names.Layout) ? Element.FindAttribute(Names.Name) : nullptr;
            const bool bNumeric = Name && Element.FindAttribute(Names.Numeric);
            if (Name && (bNumeric || Offered.IsEmpty() || Offered.Contains(*Name)))
            {
                Layouts.Add(FName(*Name));
                Layout = bNumbers && bNumeric ? FName(*Name) : Layout;
            }
        });
        if (!Layouts.Contains(Layout))
        {
            Layout = Layouts.IsEmpty() ? FName() : Layouts[0];
        }

        for (FUIElement* Row : Rows)
        {
            TVector<FString> Shifted;
            StringUtils::ForEachPart(Row->Attribute(Names.Shift), ' ', [&](FStringView Sign) { Shifted.Emplace(Sign); return true; });
            int32 Index = 0;
            StringUtils::ForEachPart(FString(Row->Attribute(Names.Keys)), ' ', [&](FStringView Sign)
            {
                FUIElement* Key = Context.CreateChild(*Row, Names.Key);
                Key->SetAttribute(Names.Type, Sign);
                Key->SetAttribute(Names.Shift, Shifted.IsValidIndex(Index) ? Shifted[Index] : Unicode::ToUpper(Sign));
                ++Index;
                return true;
            });
        }

        const auto KeyOf = [Tag = Names.Key](FUIElement* Element)
        {
            while (Element && !Element->Is(Tag))
            {
                Element = Element->Parent;
            }
            return Element;
        };
        Context.Listen(*Document.Root, EUIEvent::MouseDown, [this, &World, KeyOf](FUIElementEvent& Event)
        {
            if (const FUIElement* Key = KeyOf(Event.Target); Key && Event.Button == 0)
            {
                Press(World, *Key);
            }
        });
        Context.Listen(*Document.Root, EUIEvent::MouseOver, [this, KeyOf](FUIElementEvent& Event)
        {
            if (FUIElement* Key = KeyOf(Event.Target))
            {
                Select(*Key->Document, Key);
            }
        });
    }

    void FUIKeyboard::ShowLayout(FUIDocument& Document)
    {
        const FUINames& Names = Document.Context.Resources.Names;
        Document.Root->ForEachBelow([&](FUIElement& Element)
        {
            if (Element.Is(Names.Layout))
            {
                Element.SetClass(Names.On, FName(Element.Attribute(Names.Name)) == Layout);
            }
        });
        Document.Root->SetClass(Names.Shift, Shift != EShift::Off);
        Document.Root->SetClass(Names.Locked, Shift == EShift::Locked);
        ForEachKey(Document, [&](FUIElement& Key)
        {
            if (Key.FindAttribute(Names.Type))
            {
                Key.SetInnerText(Key.Attribute(Shift == EShift::Off ? Names.Type : Names.Shift));
            }
        });
        // Which keys lie where is known only after this.
        Document.Context.UpdateDocument(Document);
    }

    void FUIKeyboard::ShowTyped(FUIDocument& Document, const FUIElement& Field) const
    {
        FStringView Before, After;
        if (!Field.Control || !Field.Control->FindTyped(Before, After))
        {
            return;
        }
        int32 From = Math::Max(Before.Len() - kMostShownBefore, 0);
        while (From < Before.Len() && (uint8(Before[From]) & 0xC0) == 0x80)
        {
            ++From;
        }
        for (const auto& [Selector, Text] : { TPair<FStringView, FStringView>{ "typed before", Before.RightChop(From) }, { "typed after", After } })
        {
            if (FUIElement* Part = Document.Root->Query(Selector))
            {
                Part->SetInnerText(Text);
            }
        }
    }

    void FUIKeyboard::Select(FUIDocument& Document, FUIElement* Key)
    {
        if (!Key || Key->Handle == Selected)
        {
            return;
        }
        const FUINames& Names = Document.Context.Resources.Names;
        if (FUIElement* Last = Document.Context.Resolve(Selected))
        {
            Last->SetClass(Names.On, false);
        }
        Key->SetClass(Names.On, true);
        Selected = Key->Handle;
        Document.Context.RequestUpdate();
    }

    void FUIKeyboard::SelectNearest(FUIDocument& Document, FVector2 Point)
    {
        TVector<FUIElement*> Keys;
        GatherShownKeys(Document, Keys);
        const auto Away = [Point](const FUIElement* Key) { return Math::Length(Key->MiddleOnPage() - Point); };
        FUIElement* Nearest = nullptr;
        for (FUIElement* Key : Keys)
        {
            Nearest = !Nearest || Away(Key) < Away(Nearest) ? Key : Nearest;
        }
        Select(Document, Nearest);
    }

    void FUIKeyboard::Step(FUIDocument& Document, EUISide Side)
    {
        const FUIElement* From = Document.Context.Resolve(Selected);
        if (!From)
        {
            return;
        }
        TVector<FUIElement*> Keys;
        GatherShownKeys(Document, Keys);
        FUIContext::FRanked Ranked;
        FUIContext::RankBeside(From->MiddleOnPage(), From->Box.BorderSize() * 0.5f, Side, Keys, Ranked);
        if (Ranked.IsEmpty())
        {
            // Past the last key it goes on from the other end.
            const FVector2 Size = Document.Context.Size;
            const FVector2 Back(Side == UILeft ? Size.x : Side == UIRight ? -Size.x : 0.0f, Side == UITop ? Size.y : Side == UIBottom ? -Size.y : 0.0f);
            FUIContext::RankBeside(From->MiddleOnPage() + Back, FVector2(0.0f), Side, Keys, Ranked);
        }
        Select(Document, Ranked.IsEmpty() ? nullptr : Ranked[0].Value);
    }

    bool FUIKeyboard::TakePad(CWorld& World, FGamepadState& Pad, float DeltaSeconds)
    {
        const bool bOpen = IsOpen();
        for (const FCommand& Command : kCommands)
        {
            for (const EGamepadButton Button : { Command.Button, Command.Other })
            {
                if (!IsOpen() || Button == EGamepadButton::Num)
                {
                    continue;
                }
                if (Pad.IsButtonPressed(Button))
                {
                    Held = Button;
                    UntilRepeat = kRepeatDelay;
                    Run(World, Command);
                }
                else if (Held == Button && Command.bRepeats && Pad.IsButtonDown(Button) && (UntilRepeat -= DeltaSeconds) <= 0.0f)
                {
                    UntilRepeat = kRepeatInterval;
                    Run(World, Command);
                }
            }
        }
        Taken.TakeFrom(Pad, [bOpen](EGamepadButton) { return bOpen; });
        if (bOpen)
        {
            Pad.Axes = {};
        }
        return bOpen;
    }

    void FUIKeyboard::Run(CWorld& World, const FCommand& Command)
    {
        const FUIPageLock Pages;
        FUIDocument* Document = FindPage(World, Pages);
        if (!Document)
        {
            Page = Selected = 0;
            return;
        }
        bool bInWorld = false;
        const FUIElement* Field = FindTypedField(World, Pages, bInWorld);
        const auto Leave = [&]
        {
            Close(World);
            if (bInWorld)
            {
                World.GetUIState()->WidgetPointer.StopTyping();
            }
        };
        switch (Command.Command)
        {
        case EKeyCommand::Up:
        case EKeyCommand::Right:
        case EKeyCommand::Down:
        case EKeyCommand::Left:
            Step(*Document, EUISide(UITop + (int32(Command.Command) - int32(EKeyCommand::Up))));
            break;
        case EKeyCommand::Type:
            if (const FUIElement* Key = Document->Context.Resolve(Selected))
            {
                Press(World, *Key);
            }
            break;
        case EKeyCommand::Close:
            Leave();
            break;
        case EKeyCommand::Space:
            SendText(" ");
            break;
        case EKeyCommand::Shift:
            Shift = Shift == EShift::Locked ? EShift::Off : EShift(uint8(Shift) + 1);
            ShowLayout(*Document);
            break;
        case EKeyCommand::Layout:
            if (const FUIElement* From = Document->Context.Resolve(Selected); From && !Layouts.IsEmpty())
            {
                const FVector2 Point = From->MiddleOnPage();
                Layout = Layouts[(Algo::IndexOf(Layouts, Layout) + 1) % Layouts.Num()];
                ShowLayout(*Document);
                SelectNearest(*Document, Point);
            }
            break;
        case EKeyCommand::Send:
            SendKey(Command.Key);
            break;
        case EKeyCommand::Enter:
        {
            const bool bGoesOn = Field && Field->Is(Field->Context.Resources.Names.TextArea);
            SendKey(EKey::Enter);
            if (!bGoesOn)
            {
                Leave();
            }
            break;
        }
        }
    }

    void FUIKeyboard::Press(CWorld& World, const FUIElement& Key)
    {
        const FUINames& Names = Key.Context.Resources.Names;
        if (const FString* Name = Key.FindAttribute(Names.Press))
        {
            for (const FCommand& Command : kCommands)
            {
                // Pressing the selected key again would never end.
                if (Command.Name == *Name && Command.Command != EKeyCommand::Type)
                {
                    Run(World, Command);
                    return;
                }
            }
            return;
        }
        FUIDocument& Document = *Key.Document;
        const FString Sign(Key.Attribute(Shift == EShift::Off ? Names.Type : Names.Shift));
        if (Shift == EShift::Once)
        {
            Shift = EShift::Off;
            ShowLayout(Document);
        }
        SendText(Sign);
    }

    void FUIKeyboard::Send(FEvent& Event)
    {
        const bool bWasSending = std::exchange(bSending, true);
        FInputViewportRegistry& Registry = FInputViewportRegistry::Get();
        Registry.OnEvent(Event);
        bSending = bWasSending;
        // It is no less a gamepad for typing.
        if (FInputViewport* Active = Registry.GetActiveViewport())
        {
            Active->GetContext().SetLastUsedDevice(EInputDevice::Gamepad);
        }
    }

    void FUIKeyboard::SendKey(EKey Key)
    {
        FKeyPressedEvent Down(Key, false, false, false, false);
        Send(Down);
        FKeyReleasedEvent Up(Key, false, false, false, false);
        Send(Up);
    }

    void FUIKeyboard::SendText(FStringView Text)
    {
        for (int32 At = 0; At < Text.Len();)
        {
            FCharInputEvent Event(DecodeUTF8Codepoint(Text, At));
            Send(Event);
        }
    }
}
