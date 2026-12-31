#pragma once

#include "UI/Core/UIControl.h"
#include "UI/Core/UIStyle.h"

namespace Lumina
{
    enum class EUIPopupTrigger : uint8 { None, Click, Hover, RightClick };
    enum class EUIPopupAlign : uint8 { Start, Center, End };

    // Floats over the whole page next to the element it belongs to, such as a menu or a tooltip. It is open while it has the open attribute.
    class FUIPopup final : public FUIControl
    {
    public:

        FUIPopup(FUIElement& InElement, bool bInTooltip) : FUIControl(InElement), bTooltip(bInTooltip) {}

        // The popup of an element that is shown over its page.
        NODISCARD static FUIPopup& Of(const FUIElement& OnTop);

        void Begin() override;
        void OnAttribute(FName Name) override;
        void OnEvent(FUIElementEvent& Event) override;
        void Tick() override;

        void Open();
        void Close();
        // Puts it next to an element of the page, whatever its attributes say.
        void Attach(FUIElement& NewAnchor);
        void Detach();
        // Where its corner goes once everything else on the page has its place.
        NODISCARD FVector2 FindPlace();
        // Whether a press anywhere else and the Escape key close it.
        NODISCARD bool IsDismissible() const { return Trigger == EUIPopupTrigger::Click || Trigger == EUIPopupTrigger::RightClick; }
        // Whether something is a part of it, which includes the popups that open from inside of it.
        NODISCARD bool Holds(const FUIElement* Other) const;

    private:

        void ReadAttributes();
        void Sync();
        void OnAnchor(FUIElementEvent& Event);
        void FollowPointer(const FUIElement& Anchor);
        NODISCARD FUIElement* GetAnchor() const { return Element.Context.Resolve(AnchorHandle); }
        NODISCARD FUIElement* FindAnchor();
        NODISCARD bool IsInView(const FUIElement& Anchor) const;

        uint64          AnchorHandle = 0;
        uint64          Listener = 0;
        // When the pointer came or went, less than zero while there is nothing to wait for.
        double          Since = -1.0;
        float           Delay = 0.0f;
        FVector2        PressedAt{ 0.0f, 0.0f };
        EUIPopupTrigger Trigger = EUIPopupTrigger::None;
        EUIPopupAlign   Align = EUIPopupAlign::Start;
        EUISide         Side = UIBottom;
        // The side it ended up on, which is the other one where there is more room there.
        EUISide         Placed = UIBottom;
        bool            bTooltip = false;
        bool            bFollows = false;
        bool            bOpen = false;
        bool            bPlaced = false;
        bool            bLeft = false;
        bool            bWarned = false;
    };
}
