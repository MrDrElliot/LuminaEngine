#include "UIFormControl.h"

#include "UI/Core/UILayout.h"
#include "UI/Core/UIResources.h"
#include "UI/Core/UIStylePass.h"

namespace Lumina
{
    namespace
    {
        constexpr float kSelectWidth = 128.0f;

        // Shows one of several options and drops down the rest when it is clicked.
        class FSelect final : public FUIFormControl
        {
        public:

            using FUIFormControl::FUIFormControl;

            void Begin() override
            {
                FUIContext& Context = Element.Context;
                const FUINames& Names = Context.Resources.Names;
                Arrow = Context.CreateChild(Element, Names.SelectArrow, true);
                Shown = Context.CreateChild(Element, Names.SelectValue, true);
                List = Context.CreateChild(Element, Names.SelectBox, true);
                Shown->SetProperty(EUIProp::OverflowX, FUIValue::MakeKeyword(int32(EUIOverflow::Hidden)));
                Shown->SetProperty(EUIProp::OverflowY, FUIValue::MakeKeyword(int32(EUIOverflow::Hidden)));
                List->SetProperty(EUIProp::Visibility, FUIValue::MakeKeyword(1));
                List->SetProperty(EUIProp::ZIndex, FUIValue::MakeNumber(1.0f));
                List->SetProperty(EUIProp::Clip, FUIValue::MakeKeyword(int32(EUIClip::None)));
                List->SetProperty(EUIProp::OverflowY, FUIValue::MakeKeyword(int32(EUIOverflow::Auto)));
                List->SetProperty(EUIProp::OverscrollBehavior, FUIValue::MakeKeyword(1));
                FUIFormControl::Begin();
            }

            FUIElement* ParentOf(const FUIMarkupNode& Node) override { return List; }

            void Finish() override
            {
                const FUINames& Names = Element.Context.Resources.Names;
                if (Element.Attribute(Names.Value).IsEmpty())
                {
                    FUIElement* First = nullptr;
                    ForEachOption([&](FUIElement& Option)
                    {
                        First = !First || (Option.FindAttribute(Names.Selected) && !First->FindAttribute(Names.Selected)) ? &Option : First;
                    });
                    if (First)
                    {
                        Element.SetAttribute(Names.Value, ValueOf(*First));
                    }
                }
                Refresh();
            }

            void OnAttribute(FName Name) override
            {
                FUIFormControl::OnAttribute(Name);
                bValueDirty |= Name == Element.Context.Resources.Names.Value;
                Element.Context.RequestUpdate();
            }

            void Tick() override
            {
                // Adding, removing or rewording an option all ask for a new layout of the list.
                if (bValueDirty || List->bLayoutDirty)
                {
                    Refresh();
                }
                if (bOpen && Element.Absolute != OpenedAt)
                {
                    Close();
                }
            }

            bool Measure(FVector2& OutSize, float& OutRatio) override
            {
                OutSize = FVector2(kSelectWidth * Element.Context.DpRatio, Element.Style.Font.LineHeight);
                return true;
            }

            void OnLayout() override
            {
                const FUIBox& Box = Element.Box;
                FUIBox ArrowBox = UILayout::MakeBox(*Arrow, Box.Content);
                ArrowBox.Content.y = ArrowBox.Content.y < 0.0f ? Box.Content.y : ArrowBox.Content.y;
                UILayout::SetBox(*Arrow, ArrowBox);
                const FVector2 Corner = Box.ContentOffset() + FVector2(Box.Content.x - ArrowBox.MarginSize().x, 0.0f);
                UILayout::SetOffset(*Arrow, Corner + FVector2(ArrowBox.Margin[UILeft], ArrowBox.Margin[UITop]), &Element);

                UILayout::Format(*Shown, Box.BorderSize());
                UILayout::SetOffset(*Shown, Box.ContentOffset(), &Element);
                ArrangeList();
            }

            void OnEvent(FUIElementEvent& Event) override
            {
                if (IsDisabled())
                {
                    return;
                }
                switch (Event.Id)
                {
                case EUIEvent::Click:
                    if (!Event.Target->IsInside(List))
                    {
                        bOpen ? Close() : Open();
                    }
                    else if (FUIElement* Option = OptionAround(Event.Target); Option && !Option->FindAttribute(Element.Context.Resources.Names.Disabled))
                    {
                        Event.Stop();
                        Close();
                        Element.Context.Focus(Element);
                        Choose(*Option);
                    }
                    break;
                case EUIEvent::Focus:
                case EUIEvent::Blur:
                    if (Event.Target == &Element)
                    {
                        const bool bFocus = Event.Id == EUIEvent::Focus;
                        Shown->SetPseudo(EUIPseudo::Focus, bFocus);
                        Arrow->SetPseudo(EUIPseudo::Focus, bFocus);
                        if (!bFocus)
                        {
                            Close();
                        }
                    }
                    break;
                case EUIEvent::KeyDown:
                    OnKey(Event);
                    break;
                default:
                    break;
                }
            }

        private:

            template<typename F>
            void ForEachOption(F&& Function) const
            {
                for (FUIElement* Option = List->FirstElement(); Option; Option = Option->NextElement())
                {
                    // The pattern of a data-for list is there as well, but never shown.
                    if (Option->Is(Element.Context.Resources.Names.Option) && !Option->FindAttribute(Element.Context.Resources.Names.DataFor))
                    {
                        Function(*Option);
                    }
                }
            }

            FString ValueOf(const FUIElement& Option) const
            {
                const FString* Value = Option.FindAttribute(Element.Context.Resources.Names.Value);
                return Value ? *Value : Option.InnerMarkup();
            }

            FUIElement* OptionAround(FUIElement* Inside) const
            {
                while (Inside && Inside->Parent != List)
                {
                    Inside = Inside->Parent;
                }
                return Inside && Inside->Is(Element.Context.Resources.Names.Option) ? Inside : nullptr;
            }

            FUIElement* Chosen() const
            {
                FUIElement* Found = nullptr;
                ForEachOption([&](FUIElement& Option) { Found = !Found && Option.HasPseudo(EUIPseudo::Checked) ? &Option : Found; });
                return Found;
            }

            // Marks the option the value stands for and shows what is written in it.
            void Refresh()
            {
                bValueDirty = false;
                const FString Value = GetValue();
                FUIElement* Match = nullptr;
                FUIElement* First = nullptr;
                ForEachOption([&](FUIElement& Option)
                {
                    First = First ? First : &Option;
                    Match = !Match && ValueOf(Option) == Value ? &Option : Match;
                });
                // Nothing chosen yet shows the first option, just like a page without any value.
                Match = !Match && Value.IsEmpty() ? First : Match;
                ForEachOption([&](FUIElement& Option)
                {
                    Option.SetPseudo(EUIPseudo::Checked, &Option == Match);
                    Option.SetProperty(EUIProp::Display, FUIValue::MakeKeyword(int32(EUIDisplay::Block)));
                });
                const FString Markup = Match ? Match->InnerMarkup() : Value;
                if (Markup == ShownMarkup)
                {
                    return;
                }
                ShownMarkup = Markup;
                Shown->RemoveChildren();
                if (!Match)
                {
                    FUIElement* Text = Element.Context.Create(FName());
                    Text->bText = true;
                    Text->Text = Value;
                    Shown->InsertChild(Text);
                    return;
                }
                for (const FUIElement* Child = Match->FirstChild; Child; Child = Child->Next)
                {
                    Element.Context.Clone(*Child, *Shown);
                }
            }

            void Choose(FUIElement& Option)
            {
                const FString Value = ValueOf(Option);
                if (Value != GetValue())
                {
                    SetValue(Value);
                    Refresh();
                    if (bOpen)
                    {
                        Option.ScrollIntoView();
                    }
                    SendChange(Value);
                }
            }

            void Seek(bool bForward)
            {
                const FUINames& Names = Element.Context.Resources.Names;
                FUIElement* Option = Chosen();
                Option = Option ? bForward ? Option->NextElement() : Option->PreviousElement() : List->FirstElement();
                while (Option && (!Option->Is(Names.Option) || Option->FindAttribute(Names.Disabled) || Option->FindAttribute(Names.DataFor)))
                {
                    Option = bForward ? Option->NextElement() : Option->PreviousElement();
                }
                if (Option)
                {
                    Choose(*Option);
                }
            }

            void OnKey(FUIElementEvent& Event)
            {
                switch (Event.Key)
                {
                case EKey::Up:
                case EKey::Down:
                {
                    const EUINavigation Navigation = Element.Style.Paint.Nav[Event.Key == EKey::Up ? UITop : UIBottom];
                    if (bOpen || Navigation == EUINavigation::None || Navigation == EUINavigation::Horizontal)
                    {
                        Event.Stop();
                        Seek(Event.Key == EKey::Down);
                    }
                    break;
                }
                case EKey::Enter:
                case EKey::KPEnter:
                    Event.Stop();
                    Element.Context.Click(Element);
                    break;
                case EKey::Escape:
                    if (bOpen)
                    {
                        Event.Stop();
                        Close();
                    }
                    break;
                default:
                    break;
                }
            }

            void ArrangeList()
            {
                const FUIBox& Around = Element.Box;
                const FVector2 Containing = Around.BorderSize();
                UILayout::Format(*List, Containing);
                const FUIBox Box = List->Box;
                const float Below = Containing.y + Box.Margin[UITop];
                const float Above = -Box.Margin[UIBottom];
                const float Height = Box.BorderSize().y;
                const float RoomBelow = Element.Context.Size.y - Element.Absolute.y - Below;
                const float RoomAbove = Element.Absolute.y + Above;
                float At = Below;
                if (bOpen && Height >= RoomBelow)
                {
                    const bool bAbove = Height < RoomAbove || RoomAbove > RoomBelow;
                    const float Fitting = Math::Min(Height, Math::Max(bAbove ? RoomAbove : RoomBelow, 0.0f));
                    if (Fitting < Height)
                    {
                        FUIBox Shorter = Box;
                        Shorter.Content.y = Math::Max(Fitting - Box.FrameY(), 0.0f);
                        UILayout::Format(*List, Containing, &Shorter);
                    }
                    At = bAbove ? Above - Fitting : Below;
                }
                UILayout::SetOffset(*List, FVector2(Box.Margin[UILeft], At), &Element);
            }

            void SetOpen(bool bNow)
            {
                bOpen = bNow;
                List->SetProperty(EUIProp::Visibility, FUIValue::MakeKeyword(bNow ? 0 : 1));
                for (FUIElement* Part : { List, Shown, Arrow })
                {
                    Part->SetPseudo(EUIPseudo::Checked, bNow);
                }
                Element.DirtyLayout();
                Element.DirtyStack();
            }

            void Open()
            {
                if (!bOpen)
                {
                    SetOpen(true);
                    OpenedAt = Element.Absolute;
                    if (FUIElement* Option = Chosen())
                    {
                        Element.Context.UpdateDocument(*Element.Document);
                        Option->ScrollIntoView();
                    }
                }
            }

            void Close()
            {
                if (bOpen)
                {
                    SetOpen(false);
                }
            }

            FUIElement* Arrow = nullptr;
            FUIElement* Shown = nullptr;
            FUIElement* List = nullptr;
            FString     ShownMarkup;
            FVector2    OpenedAt{ 0.0f, 0.0f };
            bool        bOpen = false;
            bool        bValueDirty = true;
        };
    }

    TUniquePtr<FUIControl> UIFormControls::MakeSelect(FUIElement& Element) { return MakeUnique<FSelect>(Element); }
}
