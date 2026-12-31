#pragma once

#include "Core/Math/Math.h"
#include "Events/KeyCodes.h"
#include "UI/Core/UIStyle.h"

namespace Lumina
{
    struct FUIElement;

    // Scripts mirror these numbers, so new ones go at the end.
    enum class EUIEvent : uint8
    {
        None, MouseDown, MouseScroll, MouseOver, MouseOut, Focus, Blur, KeyDown, KeyUp, TextInput, MouseUp, Click, DoubleClick,
        Load, Unload, Show, Hide, MouseMove, DragMove, Drag, DragStart, DragOver, DragDrop, DragOut, DragEnd, HandleDrag,
        Resize, Scroll, AnimationEnd, TransitionEnd, Change, Submit, TabChange, Custom,
    };

    enum class EUIPhase : uint8 { Capture = 1, Target = 2, Bubble = 4 };

    enum EUIModifier : uint8 { UIControlKey = 1, UIShiftKey = 2, UIAltKey = 4, UIMetaKey = 8 };

    struct FUIElementEvent
    {
        EUIEvent    Id = EUIEvent::None;
        EUIPhase    Phase = EUIPhase::Target;
        uint8       Modifiers = 0;
        int8        Button = -1;
        EKey        Key{};
        bool        bFocusVisible = false;
        // Ends the walk after the current element, or at once.
        bool        bStopped = false;
        bool        bStoppedNow = false;
        FUIElement* Target = nullptr;
        FUIElement* Current = nullptr;
        FUIElement* Dragged = nullptr;
        FVector2    Mouse{ 0.0f, 0.0f };
        FVector2    Wheel{ 0.0f, 0.0f };
        // What was typed, the new value of a control or the property that is done changing.
        FString     Text;
        // Everything filled in on a form that is handed in.
        TVector<TPair<FName, FString>> Values;
        // The event's name when it is a custom one.
        FName       Name;

        void Stop(bool bNow = false);
        NODISCARD const FString* FindValue(FName Field) const;
        NODISCARD bool Has(EUIModifier Modifier) const { return (Modifiers & Modifier) != 0; }
    };

    namespace UIEvents
    {
        // Custom for any name that is not built in.
        NODISCARD RUNTIME_API EUIEvent Find(FStringView Name);
        NODISCARD RUNTIME_API FStringView NameOf(EUIEvent Event);
        NODISCARD bool CanStop(EUIEvent Event);
        NODISCARD bool Bubbles(EUIEvent Event);
    }
}
