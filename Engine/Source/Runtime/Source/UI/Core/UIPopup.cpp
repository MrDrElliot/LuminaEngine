#include "UIPopup.h"

#include "UI/Core/UIPlacement.h"
#include "UI/Core/UIResources.h"

namespace Lumina
{
    namespace
    {
        constexpr FStringView kSideNames[] = { "top", "right", "bottom", "left" };
        constexpr float       kTooltipDelay = 0.4f;
        // Long enough to get across the gap to the popup.
        constexpr double      kPopupLinger = 0.15;
        // Another tooltip shows at once this soon after the last one.
        constexpr double      kTooltipLinger = 0.3;
        // Keeps what follows the pointer out from under it.
        constexpr float       kPointerSize = 16.0f;
        constexpr int32       kRightButton = 1;

        NODISCARD EUISide OppositeOf(EUISide Side) { return EUISide((Side + 2) % 4); }

        // The box on the page around an element, its transform included.
        void FindBounds(const FUIElement& Element, FVector2& OutFrom, FVector2& OutTo)
        {
            const FVector2 Size = Element.Box.BorderSize();
            OutFrom = FVector2(FLT_MAX);
            OutTo = FVector2(-FLT_MAX);
            for (int32 Corner = 0; Corner < 4; ++Corner)
            {
                const FVector2 At = Element.ToPage(Element.Absolute + FVector2(Corner & 1 ? Size.x : 0.0f, Corner & 2 ? Size.y : 0.0f));
                OutFrom = Math::Min(OutFrom, At);
                OutTo = Math::Max(OutTo, At);
            }
        }
    }

    FUIPopup& FUIPopup::Of(const FUIElement& OnTop)
    {
        LUMINA_ASSERT(OnTop.bOnTop && OnTop.Control);
        return static_cast<FUIPopup&>(*OnTop.Control);
    }

    void FUIPopup::Begin()
    {
        Element.bOnTop = true;
        Element.SetProperty(EUIProp::Display, FUIValue::MakeKeyword(int32(EUIDisplay::None)));
        ReadAttributes();
        Element.Context.Listen(Element, EUIEvent::KeyDown, [](FUIElementEvent& Event)
        {
            FUIPopup& Popup = Of(*Event.Current);
            if (Event.Key == EKey::Escape && Popup.bOpen && Popup.IsDismissible())
            {
                Event.Stop();
                Popup.Close();
            }
        });
        Sync();
    }

    void FUIPopup::ReadAttributes()
    {
        const FUINames& Names = Element.Context.Resources.Names;
        const FStringView Wanted = Element.Attribute(Names.Trigger);
        const EUIPopupTrigger Usual = bTooltip ? EUIPopupTrigger::Hover : EUIPopupTrigger::Click;
        Trigger = Wanted == "none" ? EUIPopupTrigger::None : Wanted == "click" ? EUIPopupTrigger::Click : Wanted == "hover" ? EUIPopupTrigger::Hover
            : Wanted == "right-click" ? EUIPopupTrigger::RightClick : Usual;
        bFollows = Element.FindAttribute(Names.Follow) != nullptr;
        Delay = Element.NumberAttribute(Names.Delay, bTooltip ? kTooltipDelay : 0.0f);

        const bool bBeside = bTooltip && !bFollows;
        const FStringView Where = Element.Attribute(Names.Side);
        const int32 Named = Algo::IndexOf(kSideNames, Where);
        Side = Named >= 0 ? EUISide(Named) : bBeside ? UITop : UIBottom;
        const FStringView Line = Element.Attribute(Names.Align);
        Align = Line == "start" ? EUIPopupAlign::Start : Line == "center" ? EUIPopupAlign::Center : Line == "end" ? EUIPopupAlign::End
            : bBeside ? EUIPopupAlign::Center : EUIPopupAlign::Start;
        // The next turn finds the element again and listens for what opens it now.
        Detach();
    }

    void FUIPopup::OnAttribute(FName Name)
    {
        const FUINames& Names = Element.Context.Resources.Names;
        if (Name == Names.Open)
        {
            Sync();
        }
        else if (Name == Names.For || Name == Names.Trigger || Name == Names.Side || Name == Names.Align || Name == Names.Delay || Name == Names.Follow)
        {
            ReadAttributes();
            Element.DirtyOffsets();
            Element.Context.RequestUpdate();
        }
    }

    void FUIPopup::Open()
    {
        Element.SetAttribute(Element.Context.Resources.Names.Open, {});
    }

    void FUIPopup::Close()
    {
        Element.RemoveAttribute(Element.Context.Resources.Names.Open);
    }

    void FUIPopup::Sync()
    {
        const bool bNow = Element.FindAttribute(Element.Context.Resources.Names.Open) != nullptr;
        if (bNow == bOpen)
        {
            return;
        }
        bOpen = bNow;
        bPlaced = false;
        bLeft = !bNow;
        Since = -1.0;
        FUIDocument& Document = *Element.Document;
        if (bNow)
        {
            Element.RemoveProperty(EUIProp::Display);
            Document.OnTop.Add(&Element);
        }
        else
        {
            Element.SetProperty(EUIProp::Display, FUIValue::MakeKeyword(int32(EUIDisplay::None)));
            Document.OnTop.Remove(&Element);
        }
        Element.DirtyLayout();
        Document.Root->DirtyStack();
        FUIElementEvent Event;
        Event.Id = bNow ? EUIEvent::Show : EUIEvent::Hide;
        Element.Context.Queue(Element, Event);
        Element.Context.RequestUpdate();
    }

    void FUIPopup::Attach(FUIElement& NewAnchor)
    {
        if (AnchorHandle == NewAnchor.Handle)
        {
            return;
        }
        Detach();
        AnchorHandle = NewAnchor.Handle;
        if (IsDismissible())
        {
            const EUIEvent Opens = Trigger == EUIPopupTrigger::Click ? EUIEvent::Click : EUIEvent::MouseDown;
            Listener = Element.Context.Listen(NewAnchor, Opens, [this](FUIElementEvent& Event) { OnAnchor(Event); });
        }
        Element.DirtyOffsets();
    }

    void FUIPopup::Detach()
    {
        Element.Context.Unlisten(Listener);
        Listener = 0;
        AnchorHandle = 0;
    }

    FUIElement* FUIPopup::FindAnchor()
    {
        if (FUIElement* Anchor = GetAnchor())
        {
            return Anchor;
        }
        const FUINames& Names = Element.Context.Resources.Names;
        const FStringView For = Element.Attribute(Names.For);
        FUIElement* Found = For.IsEmpty() ? Element.Parent : nullptr;
        for (FUIElement* Around = Element.Parent; Around && !Found && !For.IsEmpty(); Around = Around->Parent)
        {
            Found = Around->FindById(FName(For));
        }
        if (Found && !Found->IsInside(&Element))
        {
            Attach(*Found);
            return Found;
        }
        if (!bWarned)
        {
            bWarned = true;
            Element.Context.Problems.Add({ true, Format("{} in {} belongs to '{}', which is not on the page", Element.Describe(), Element.Document->Path, For) });
        }
        return nullptr;
    }

    void FUIPopup::OnAnchor(FUIElementEvent& Event)
    {
        if (Event.Target->IsInside(&Element) || (Trigger == EUIPopupTrigger::RightClick && Event.Button != kRightButton))
        {
            return;
        }
        PressedAt = Event.Mouse;
        bOpen ? Close() : Open();
    }

    void FUIPopup::OnEvent(FUIElementEvent& Event)
    {
        if (Event.Id != EUIEvent::Click || !bOpen)
        {
            return;
        }
        for (const FUIElement* At = Event.Target; At && At != &Element; At = At->Parent)
        {
            if (At->FindAttribute(Element.Context.Resources.Names.Closes))
            {
                Close();
                return;
            }
        }
    }

    bool FUIPopup::Holds(const FUIElement* Other) const
    {
        const FUIElement* Anchor = Trigger == EUIPopupTrigger::Click ? GetAnchor() : nullptr;
        for (int32 Left = Element.Document->OnTop.Num(); Other && Left >= 0; --Left)
        {
            if (Other->IsInside(&Element) || (Anchor && Other->IsInside(Anchor)))
            {
                return true;
            }
            while (Other && !Other->bOnTop)
            {
                Other = Other->Parent;
            }
            Other = Other ? Of(*Other).GetAnchor() : nullptr;
        }
        return false;
    }

    bool FUIPopup::IsInView(const FUIElement& Anchor) const
    {
        if (!Anchor.IsShown())
        {
            return false;
        }
        const FVector4& Limits = Anchor.Document->Clips[Anchor.Clip].HitRect;
        const FVector2 End = Anchor.Absolute + Anchor.Box.BorderSize();
        return Anchor.Absolute.x <= Limits.z && Anchor.Absolute.y <= Limits.w && End.x >= Limits.x && End.y >= Limits.y;
    }

    void FUIPopup::Tick()
    {
        FUIContext& Context = Element.Context;
        if (bLeft && !bOpen)
        {
            bLeft = false;
            FUIElement* Focused = Context.GetFocused();
            if (FUIElement* Anchor = GetAnchor(); Focused && Focused->IsInside(&Element) && (!Anchor || !Context.Focus(*Anchor)))
            {
                Context.Blur(Element);
            }
        }
        FUIElement* Anchor = FindAnchor();
        if (!Anchor)
        {
            return;
        }
        if (bPlaced && !IsInView(*Anchor))
        {
            Close();
            return;
        }
        if (Trigger == EUIPopupTrigger::Hover)
        {
            FollowPointer(*Anchor);
        }
        if (bPlaced)
        {
            Element.SetAttribute(Context.Resources.Names.Placed, kSideNames[Placed]);
        }
        if (bOpen && bFollows)
        {
            Element.DirtyOffsets();
            Context.RequestUpdate();
        }
    }

    void FUIPopup::FollowPointer(const FUIElement& Anchor)
    {
        const bool bOver = Anchor.HasPseudo(EUIPseudo::Hover) || Anchor.HasPseudo(EUIPseudo::FocusVisible) || Element.HasPseudo(EUIPseudo::Hover);
        if (bOver == bOpen)
        {
            Since = -1.0;
            return;
        }
        FUIContext& Context = Element.Context;
        Since = Since < 0.0 ? Context.Time : Since;
        const double Left = Since + (bOver ? double(Delay) : bTooltip ? 0.0 : kPopupLinger) - Context.Time;
        if (Left > 0.0)
        {
            Context.RequestUpdate(Left);
            return;
        }
        bOver ? Open() : Close();
    }

    FVector2 FUIPopup::FindPlace()
    {
        const FUIContext& Context = Element.Context;
        const FUIElement* Anchor = GetAnchor();
        if (!Anchor)
        {
            return Element.Absolute;
        }
        FVector2 From, To;
        if (Trigger == EUIPopupTrigger::RightClick || bFollows)
        {
            From = Trigger == EUIPopupTrigger::RightClick ? PressedAt : Context.GetMouse();
            To = From + FVector2(bFollows ? kPointerSize * Context.DpRatio : 0.0f);
        }
        else
        {
            FindBounds(*Anchor, From, To);
        }

        const FUIBox& Box = Element.Box;
        const FVector2 Size = Box.BorderSize();
        const FVector2 Before(Box.Margin[UILeft], Box.Margin[UITop]);
        const FVector2 After(Box.Margin[UIRight], Box.Margin[UIBottom]);
        const int32 Along = Side == UITop || Side == UIBottom ? 1 : 0;
        const auto RoomOn = [&](EUISide At) { return At == UITop || At == UILeft ? From[Along] : Context.Size[Along] - To[Along]; };
        const float Needed = Size[Along] + Before[Along] + After[Along];
        const EUISide Other = OppositeOf(Side);
        Placed = RoomOn(Side) < Needed && RoomOn(Other) > RoomOn(Side) ? Other : Side;
        bPlaced = true;

        FVector2 At = Align == EUIPopupAlign::Start ? From : Align == EUIPopupAlign::End ? To - Size : (From + To - Size) * 0.5f;
        At[Along] = Placed == UITop || Placed == UILeft ? From[Along] - After[Along] - Size[Along] : To[Along] + Before[Along];
        At = Math::Max(Math::Min(At, Context.Size - After - Size), Before);
        return FVector2(Math::Round(At.x), Math::Round(At.y));
    }

    // Tooltips written as an attribute

    FUIElement* FUIContext::FindTipOwner() const
    {
        const FName Attribute = Resources.Names.Tooltip;
        for (FUIElement* Element = Hovered; Element; Element = Element->Parent)
        {
            if (const FString* Text = Element->FindAttribute(Attribute))
            {
                return Text->IsEmpty() ? nullptr : Element;
            }
        }
        return Focused && Focused->HasPseudo(EUIPseudo::FocusVisible) && !Focused->Attribute(Attribute).IsEmpty() ? Focused : nullptr;
    }

    void FUIContext::UpdateTip()
    {
        const FUINames& Names = Resources.Names;
        FUIElement* Owner = FindTipOwner();
        const uint64 Handle = Owner ? Owner->Handle : 0;
        if (Handle != Tip.Owner)
        {
            HideTip();
            Tip.Owner = Handle;
            Tip.ShowAt = Time - Tip.HiddenAt < kTooltipLinger ? Time : Time + kTooltipDelay;
        }
        if (!Owner || Tip.ShowAt < 0.0)
        {
            return;
        }
        if (Time < Tip.ShowAt)
        {
            RequestUpdate(Tip.ShowAt - Time);
            return;
        }
        FUIElement* Shown = Resolve(Tip.Element);
        if (!Shown || Shown->Document != Owner->Document)
        {
            if (Shown)
            {
                Destroy(*Shown);
            }
            Shown = CreateChild(*Owner->Document->Root, Names.Tooltip, true);
            Shown->SetAttribute(Names.Trigger, "none");
            Tip.Element = Shown->Handle;
            Tip.Text.Reset();
        }
        if (const FStringView Text = Owner->Attribute(Names.Tooltip); Text != Tip.Text)
        {
            Tip.Text = FString(Text);
            Shown->SetInnerText(Text);
        }
        Shown->SetAttribute(Names.Side, Owner->Attribute(Names.TooltipSide));
        FUIPopup::Of(*Shown).Attach(*Owner);
        FUIPopup::Of(*Shown).Open();
    }

    void FUIContext::HideTip()
    {
        FUIElement* Shown = Resolve(Tip.Element);
        if (Shown && Shown->FindAttribute(Resources.Names.Open))
        {
            FUIPopup::Of(*Shown).Close();
            Tip.HiddenAt = Time;
        }
    }

    // Closing by a press elsewhere

    void FUIContext::DismissBeside(const FUIElement* PressedOn)
    {
        for (const TUniquePtr<FUIDocument>& Document : Documents)
        {
            for (int32 Index = Document->OnTop.Num() - 1; Index >= 0; --Index)
            {
                FUIPopup& Popup = FUIPopup::Of(*Document->OnTop[Index]);
                if (Popup.IsDismissible() && !Popup.Holds(PressedOn))
                {
                    Popup.Close();
                }
            }
        }
    }

    bool FUIContext::DismissNewest()
    {
        TVector<FUIDocument*> Visible;
        GatherVisible(Visible);
        for (int32 Page = Visible.Num() - 1; Page >= 0; --Page)
        {
            const TVector<FUIElement*>& OnTop = Visible[Page]->OnTop;
            for (int32 Index = OnTop.Num() - 1; Index >= 0; --Index)
            {
                if (FUIPopup& Popup = FUIPopup::Of(*OnTop[Index]); Popup.IsDismissible())
                {
                    // The key goes to the focus first, and then to the popup around it.
                    if (Focused && Focused->IsInside(OnTop[Index]))
                    {
                        return false;
                    }
                    Popup.Close();
                    return true;
                }
            }
        }
        return false;
    }
}
