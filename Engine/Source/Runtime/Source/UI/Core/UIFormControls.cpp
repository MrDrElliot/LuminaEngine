#include "UIFormControl.h"

#include "Containers/Algorithm.h"
#include "UI/Core/UILayout.h"
#include "UI/Core/UIResources.h"

namespace Lumina
{
    namespace
    {
        constexpr double kStepDelay = 0.5;
        constexpr double kStepPeriod = 0.1;
        constexpr float  kTickSize = 16.0f;
        constexpr float  kSliderLength = 256.0f;

        // Everything with one name inside of a form, or on the page for what stands outside of any.
        template<typename F>
        void ForEachInGroup(FUIElement& Element, F&& Function)
        {
            const FUINames& Names = Element.Context.Resources.Names;
            const FStringView Group = Element.Attribute(Names.Name);
            FUIElement* Around = Element.Parent;
            while (Around && Around->Parent && !Around->Is(Names.Form))
            {
                Around = Around->Parent;
            }
            if (Group.IsEmpty() || !Around)
            {
                return;
            }
            Around->ForEachBelow([&](FUIElement& Other)
            {
                if (&Other != &Element && Other.Is(Element.Tag) && Other.Attribute(Names.Type) == Element.Attribute(Names.Type) && Other.Attribute(Names.Name) == Group)
                {
                    Function(Other);
                }
            });
        }

        // A box to tick, where only one of a group of radio buttons can be on.
        class FTickBox final : public FUIFormControl
        {
        public:

            FTickBox(FUIElement& InElement, bool bInRadio) : FUIFormControl(InElement), bRadio(bInRadio) {}

            void Begin() override
            {
                FUIFormControl::Begin();
                Element.SetPseudo(EUIPseudo::Checked, IsOn());
            }

            void OnAttribute(FName Name) override
            {
                FUIFormControl::OnAttribute(Name);
                const FUINames& Names = Element.Context.Resources.Names;
                if (Name != Names.Checked)
                {
                    return;
                }
                Element.SetPseudo(EUIPseudo::Checked, IsOn());
                if (bRadio && IsOn())
                {
                    ForEachInGroup(Element, [&](FUIElement& Other) { Other.RemoveAttribute(Names.Checked); });
                }
            }

            void OnEvent(FUIElementEvent& Event) override
            {
                if (Event.Id != EUIEvent::Click || IsDisabled() || (bRadio && IsOn()))
                {
                    return;
                }
                const FUINames& Names = Element.Context.Resources.Names;
                IsOn() ? Element.RemoveAttribute(Names.Checked) : Element.SetAttribute(Names.Checked, {});
                SendChange(IsOn() ? Element.Attribute(Names.Value, "on") : FStringView());
            }

            bool Measure(FVector2& OutSize, float& OutRatio) override
            {
                OutSize = FVector2(kTickSize, kTickSize) * Element.Context.DpRatio;
                OutRatio = 1.0f;
                return true;
            }

        private:

            bool IsOn() const { return Element.FindAttribute(Element.Context.Resources.Names.Checked) != nullptr; }

            bool bRadio = false;
        };

        // A button that hands in the form around it.
        class FSubmitButton final : public FUIFormControl
        {
        public:

            using FUIFormControl::FUIFormControl;

            // Takes what every named control of the form holds, joined where several share a name.
            void GatherValues(FUIElement& Form, FUIElementEvent& Out) const
            {
                const FUINames& Names = Element.Context.Resources.Names;
                Form.ForEachBelow([&](FUIElement& Other)
                {
                    const FName Field(Other.Attribute(Names.Name));
                    const FStringView Type = Other.Attribute(Names.Type);
                    const bool bTick = Type == "checkbox" || Type == "radio";
                    const bool bButton = Other.Is(Names.Button) || Type == "submit" || Type == "button";
                    if (Field.IsNone() || !Other.Control || !Other.Control->HasValue() || Other.HasPseudo(EUIPseudo::Disabled)
                        || (bTick && !Other.FindAttribute(Names.Checked)) || (bButton && &Other != &Element))
                    {
                        return;
                    }
                    const FString Value = bTick ? FString(Other.Attribute(Names.Value, "on")) : Other.Control->GetValue();
                    const int32 Index = Out.Values.IndexOfByPredicate([&](const TPair<FName, FString>& Entry) { return Entry.Key == Field; });
                    if (Index < 0)
                    {
                        Out.Values.Add({ Field, Value });
                        return;
                    }
                    Out.Values[Index].Value.Append(", ");
                    Out.Values[Index].Value.Append(Value);
                });
            }

            void OnEvent(FUIElementEvent& Event) override
            {
                const FUINames& Names = Element.Context.Resources.Names;
                if (Event.Id != EUIEvent::Click || IsDisabled() || Element.Attribute(Names.Type) != "submit")
                {
                    return;
                }
                FUIElement* Form = Element.Parent;
                while (Form && !Form->Is(Names.Form))
                {
                    Form = Form->Parent;
                }
                if (Form)
                {
                    FUIElementEvent Submit;
                    Submit.Id = EUIEvent::Submit;
                    Submit.Text = GetValue();
                    GatherValues(*Form, Submit);
                    Element.Context.Dispatch(*Form, Submit);
                }
            }
        };

        class FSlider final : public FUIFormControl
        {
        public:

            explicit FSlider(FUIElement& InElement) : FUIFormControl(InElement), Track(InElement, false) {}

            void Begin() override
            {
                FUIFormControl::Begin();
                const FUINames& Names = Element.Context.Resources.Names;
                Track.bVertical = Element.Attribute(Names.Orientation) == "vertical";
                Track.Create();
                Progress = Element.Context.CreateChild(*Track.Rail, Names.SliderProgress, true);
                for (FUIElement* Part : { Track.Rail, Progress })
                {
                    Part->SetProperty(EUIProp::Drag, FUIValue::MakeKeyword(int32(EUIDrag::Drag)));
                }
                ReadRange();
            }

            void OnAttribute(FName Name) override
            {
                FUIFormControl::OnAttribute(Name);
                const FUINames& Names = Element.Context.Resources.Names;
                if (Name == Names.Orientation)
                {
                    Track.bVertical = Element.Attribute(Names.Orientation) == "vertical";
                    Element.DirtyLayout();
                }
                else if (Track.Rail && (Name == Names.Value || Name == Names.Min || Name == Names.Max || Name == Names.Step))
                {
                    ReadRange();
                    PlaceHandle();
                }
            }

            bool Measure(FVector2& OutSize, float& OutRatio) override
            {
                OutSize = Track.OnAxis(kSliderLength, kTickSize) * Element.Context.DpRatio;
                return true;
            }

            void OnLayout() override
            {
                const FVector2 Content = Element.Box.Content;
                Track.Arrange(Content, Track.Along(Content));

                FUIBox Box = UILayout::MakeBox(*Track.Handle, Content);
                Box.Content.y = !Track.bVertical && Track.Handle->Style.Box.Height.IsAuto() ? Content.y : Box.Content.y;
                UILayout::SetBox(*Track.Handle, Box);

                Box = UILayout::MakeBox(*Progress, Content);
                Box.Content.y = !Track.bVertical && Progress->Style.Box.Height.IsAuto() ? Track.Rail->Box.Content.y : Box.Content.y;
                UILayout::SetBox(*Progress, Box);
                UILayout::SetOffset(*Progress, Track.Rail->Offset + FVector2(Box.Margin[UILeft], Box.Margin[UITop]), &Element);
                PlaceHandle();
            }

            void OnEvent(FUIElementEvent& Event) override
            {
                if (IsDisabled())
                {
                    return;
                }
                FVector2 Mouse = Event.Mouse;
                std::ignore = Element.Project(Mouse);
                const float At = Track.Along(Mouse);
                const bool bOnRail = Event.Target == Track.Rail || Event.Target == Progress;
                switch (Event.Id)
                {
                case EUIEvent::MouseDown:
                    if (Event.Button == 0 && bOnRail)
                    {
                        MoveTo(At - 0.5f * Track.Along(Track.Handle->Box.BorderSize()));
                    }
                    break;
                case EUIEvent::DragStart:
                    Track.Handle->SetPseudo(EUIPseudo::Active, true);
                    Anchor = At - Track.Along(Element.Absolute + Track.Handle->Offset);
                    break;
                case EUIEvent::Drag:
                    if (bOnRail || Event.Target == Track.Handle)
                    {
                        MoveTo(At - Anchor);
                    }
                    break;
                case EUIEvent::DragEnd:
                    Track.Handle->SetPseudo(EUIPseudo::Active, false);
                    break;
                case EUIEvent::KeyDown:
                {
                    const bool bMore = Event.Key == (Track.bVertical ? EKey::Down : EKey::Right);
                    if (bMore || Event.Key == (Track.bVertical ? EKey::Up : EKey::Left))
                    {
                        Event.Stop();
                        Pick(Value + (bMore ? Step : -Step));
                    }
                    break;
                }
                case EUIEvent::Focus:
                case EUIEvent::Blur:
                    if (Event.Target == &Element)
                    {
                        Track.Handle->SetPseudo(EUIPseudo::Focus, Event.Id == EUIEvent::Focus);
                    }
                    break;
                default:
                    break;
                }
                if (const float Direction = Track.Press(Event); Direction != 0.0f)
                {
                    Pick(Value + Direction * Step);
                }
            }

            void Tick() override
            {
                if (const int32 Steps = Track.Repeat())
                {
                    if (Take(Value + Steps * Step))
                    {
                        // Nothing that listens may remove the slider in the middle of an update.
                        FUIElementEvent Change;
                        Change.Id = EUIEvent::Change;
                        Change.Text = GetValue();
                        Element.Context.Queue(Element, Change);
                    }
                }
            }

        private:

            void ReadRange()
            {
                const FUINames& Names = Element.Context.Resources.Names;
                const float WantedStep = Element.NumberAttribute(Names.Step, 1.0f);
                Step = WantedStep != 0.0f ? double(Math::Abs(WantedStep)) : 1.0;
                Min = Element.NumberAttribute(Names.Min, 0.0f);
                Max = Element.NumberAttribute(Names.Max, 100.0f);
                Value = Settle(Element.NumberAttribute(Names.Value, float(Min)));
            }

            double Settle(double Wanted) const
            {
                const double Stepped = Min + std::round((Wanted - Min) / Step) * Step;
                return Math::Clamp(Stepped, Math::Min(Min, Max), Math::Max(Min, Max));
            }

            bool Take(double Wanted)
            {
                const double Settled = Settle(Wanted);
                if (Settled == Value)
                {
                    return false;
                }
                const bool bWhole = Settled == std::round(Settled);
                Element.SetAttribute(Element.Context.Resources.Names.Value, bWhole ? Format("{:.0f}", Settled) : Format("{:.6g}", Settled));
                return true;
            }

            void Pick(double Wanted)
            {
                if (Take(Wanted))
                {
                    SendChange(GetValue());
                }
            }

            // How far the handle can travel along the rail.
            float Travel() const { return Track.Along(Track.Rail->Box.Content) - Track.Along(Track.Handle->Box.MarginSize()); }
            float MarginBefore(const FUIElement& Part) const { return Track.bVertical ? Part.Box.Margin[UITop] : Part.Box.Margin[UILeft]; }

            // At is where the handle should start, on the page.
            void MoveTo(float At)
            {
                if (const float Room = Travel(); Room > 0.0f)
                {
                    const float Start = Track.Along(Element.Absolute + Track.Rail->Offset) + MarginBefore(*Track.Handle);
                    Pick(Min + double(Math::Clamp((At - Start) / Room, 0.0f, 1.0f)) * (Max - Min));
                }
            }

            void PlaceHandle()
            {
                const FUIElement& Handle = *Track.Handle;
                const float Share = Max != Min ? float((Value - Min) / (Max - Min)) : 0.0f;
                const float At = Track.Along(Track.Rail->Offset) + MarginBefore(Handle) + Travel() * Share;
                const FVector2 Offset = Track.OnAxis(At, Track.bVertical ? Handle.Box.Margin[UILeft] : Handle.Box.Margin[UITop]);
                UILayout::SetOffset(*Track.Handle, FVector2(Math::Round(Offset.x), Math::Round(Offset.y)), &Element);
                FUIBox Box = Progress->Box;
                Track.SetAlong(Box.Content, Track.Along(Track.Handle->Offset));
                UILayout::SetBox(*Progress, Box);
            }

            FUITrack    Track;
            FUIElement* Progress = nullptr;
            double      Min = 0.0;
            double      Max = 100.0;
            double      Step = 1.0;
            double      Value = 0.0;
            float       Anchor = 0.0f;
        };
    }

    // What every control does

    void FUIFormControl::Begin()
    {
        Element.SetProperty(EUIProp::TabIndex, FUIValue::MakeKeyword(1));
        OnAttribute(Element.Context.Resources.Names.Disabled);
    }

    void FUIFormControl::OnAttribute(FName Name)
    {
        const FUINames& Names = Element.Context.Resources.Names;
        if (Name != Names.Disabled)
        {
            return;
        }
        const bool bDisabled = Element.FindAttribute(Name) != nullptr;
        if (bDisabled == IsDisabled())
        {
            return;
        }
        Element.SetPseudo(EUIPseudo::Disabled, bDisabled);
        for (FUIElement* Part = Element.LastChild; Part && Part->bInternal; Part = Part->Prev)
        {
            Part->SetPseudo(EUIPseudo::Disabled, bDisabled);
        }
        if (bDisabled)
        {
            Element.SetProperty(EUIProp::Focus, FUIValue::MakeKeyword(0));
            Element.Context.Blur(Element);
        }
        else
        {
            Element.RemoveProperty(EUIProp::Focus);
        }
    }

    FString FUIFormControl::GetValue() const
    {
        return FString(Element.Attribute(Element.Context.Resources.Names.Value));
    }

    void FUIFormControl::SetValue(FStringView Value)
    {
        Element.SetAttribute(Element.Context.Resources.Names.Value, Value);
    }

    void FUIFormControl::SubmitForm()
    {
        const FUINames& Names = Element.Context.Resources.Names;
        FUIElement* Form = Element.Parent;
        while (Form && !Form->Is(Names.Form))
        {
            Form = Form->Parent;
        }
        FUIElement* Button = nullptr;
        if (Form)
        {
            Form->ForEachBelow([&](FUIElement& Other)
            {
                Button = !Button && Other.Control && Other.Attribute(Names.Type) == "submit" ? &Other : Button;
            });
        }
        if (Button)
        {
            Element.Context.Click(*Button);
        }
    }

    void FUIFormControl::SendChange(FStringView Value, bool bLineBreak)
    {
        FUIElementEvent Change;
        Change.Id = EUIEvent::Change;
        Change.Text = FString(Value);
        Change.Values.Add({ Element.Context.Resources.Names.LineBreak, bLineBreak ? "1" : "0" });
        Element.Context.Dispatch(Element, Change);
    }

    // Tracks

    void FUITrack::Create()
    {
        const FUINames& Names = Owner.Context.Resources.Names;
        Rail = Owner.Context.CreateChild(Owner, Names.SliderTrack, true);
        Handle = Owner.Context.CreateChild(Owner, Names.SliderBar, true);
        Arrows[0] = Owner.Context.CreateChild(Owner, Names.SliderArrowDec, true);
        Arrows[1] = Owner.Context.CreateChild(Owner, Names.SliderArrowInc, true);
        Handle->SetProperty(EUIProp::Drag, FUIValue::MakeKeyword(int32(EUIDrag::Drag)));
    }

    void FUITrack::Arrange(FVector2 Content, float Length)
    {
        FUIBox RailBox = UILayout::MakeBox(*Rail, Content);
        Length -= EdgesAlong(RailBox);
        RailBox.Content.y = !bVertical && RailBox.Content.y < 0.0f ? Content.y : RailBox.Content.y;
        for (FUIElement* Arrow : Arrows)
        {
            FUIBox Box = UILayout::MakeBox(*Arrow, Content);
            Box.Content = Box.Content.x < 0.0f || Box.Content.y < 0.0f ? FVector2(0.0f, 0.0f) : Box.Content;
            UILayout::SetBox(*Arrow, Box);
            Length -= Along(Box.MarginSize());
        }
        SetAlong(RailBox.Content, Length);
        UILayout::SetBox(*Rail, RailBox);

        float At = 0.0f;
        for (FUIElement* Part : { Arrows[0], Rail, Arrows[1] })
        {
            UILayout::SetOffset(*Part, OnAxis(At, 0.0f) + FVector2(Part->Box.Margin[UILeft], Part->Box.Margin[UITop]), &Owner);
            At += Along(Part->Box.MarginSize());
        }
    }

    float FUITrack::Press(const FUIElementEvent& Event)
    {
        if (Event.Id == EUIEvent::MouseUp || Event.Id == EUIEvent::MouseOut)
        {
            Held = 0.0f;
        }
        if (Event.Id != EUIEvent::MouseDown || (Event.Target != Arrows[0] && Event.Target != Arrows[1]))
        {
            return 0.0f;
        }
        Held = Event.Target == Arrows[0] ? -1.0f : 1.0f;
        NextRepeat = Owner.Context.Time + kStepDelay;
        Owner.Context.RequestUpdate(kStepDelay);
        return Held;
    }

    int32 FUITrack::Repeat()
    {
        if (Held == 0.0f)
        {
            return 0;
        }
        int32 Steps = 0;
        for (; NextRepeat <= Owner.Context.Time; NextRepeat += kStepPeriod)
        {
            ++Steps;
        }
        Owner.Context.RequestUpdate(NextRepeat - Owner.Context.Time);
        return Held < 0.0f ? -Steps : Steps;
    }

    TUniquePtr<FUIControl> UIFormControls::MakeInput(FUIElement& Element)
    {
        const FStringView Type = Element.Attribute(Element.Context.Resources.Names.Type, "text");
        // Sheets can style each type of input through a class.
        Element.SetClass(FName(Type), true);
        if (Type == "checkbox" || Type == "radio")
        {
            return MakeUnique<FTickBox>(Element, Type == "radio");
        }
        if (Type == "range")
        {
            return MakeUnique<FSlider>(Element);
        }
        return Type == "submit" || Type == "button" ? MakeButton(Element) : MakeTextField(Element);
    }

    TUniquePtr<FUIControl> UIFormControls::MakeButton(FUIElement& Element) { return MakeUnique<FSubmitButton>(Element); }
}
