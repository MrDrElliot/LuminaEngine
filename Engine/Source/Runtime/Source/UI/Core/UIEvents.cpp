#include "UIEvents.h"

#include "Containers/Algorithm.h"

namespace Lumina
{
    namespace
    {
        constexpr FStringView kEventNames[] =
        {
            "", "mousedown", "mousescroll", "mouseover", "mouseout", "focus", "blur", "keydown", "keyup", "textinput", "mouseup", "click", "dblclick",
            "load", "unload", "show", "hide", "mousemove", "dragmove", "drag", "dragstart", "dragover", "dragdrop", "dragout", "dragend", "handledrag",
            "resize", "scroll", "animationend", "transitionend", "change", "submit", "tabchange", "",
        };
        static_assert(std::size(kEventNames) == size_t(EUIEvent::Custom) + 1);

        constexpr uint64 EventBits(std::initializer_list<EUIEvent> Events)
        {
            uint64 Bits = 0;
            for (const EUIEvent Event : Events)
            {
                Bits |= uint64(1) << uint32(Event);
            }
            return Bits;
        }

        constexpr uint64 kUnstoppable = EventBits({ EUIEvent::Focus, EUIEvent::Blur, EUIEvent::Load, EUIEvent::Unload, EUIEvent::Show, EUIEvent::Hide,
            EUIEvent::Drag, EUIEvent::DragStart, EUIEvent::HandleDrag, EUIEvent::Resize, EUIEvent::Scroll, EUIEvent::AnimationEnd, EUIEvent::TransitionEnd,
            EUIEvent::Change, EUIEvent::TabChange });
        constexpr uint64 kStaying = EventBits({ EUIEvent::Focus, EUIEvent::Blur, EUIEvent::Load, EUIEvent::Unload, EUIEvent::Show, EUIEvent::Hide, EUIEvent::Resize });
    }

    void FUIElementEvent::Stop(bool bNow)
    {
        if (UIEvents::CanStop(Id))
        {
            bStopped = true;
            bStoppedNow |= bNow;
        }
    }

    const FString* FUIElementEvent::FindValue(FName Field) const
    {
        const int32 Index = Values.IndexOfByPredicate([&](const TPair<FName, FString>& Entry) { return Entry.Key == Field; });
        return Index >= 0 ? &Values[Index].Value : nullptr;
    }

    EUIEvent UIEvents::Find(FStringView Name)
    {
        for (uint32 Index = 1; Index < uint32(EUIEvent::Custom); ++Index)
        {
            if (EqualsIgnoreCase(kEventNames[Index], Name))
            {
                return EUIEvent(Index);
            }
        }
        return Name.IsEmpty() ? EUIEvent::None : EUIEvent::Custom;
    }

    FStringView UIEvents::NameOf(EUIEvent Event) { return kEventNames[uint32(Event)]; }
    bool UIEvents::CanStop(EUIEvent Event) { return (kUnstoppable >> uint32(Event) & 1) == 0; }
    bool UIEvents::Bubbles(EUIEvent Event) { return (kStaying >> uint32(Event) & 1) == 0; }
}
