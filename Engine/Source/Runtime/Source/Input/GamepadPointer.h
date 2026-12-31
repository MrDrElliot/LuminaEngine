#pragma once

#include "Core/Math/Math.h"
#include "Input/Gamepad.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    class FInputViewport;
    class FInputViewportRegistry;

    // Works whatever was made for a mouse with a pad while the cursor shows, by moving it and pressing its buttons as a mouse would.
    class FGamepadPointer
    {
    public:

        // Returns the pad without what the pointer took. A null Viewport has no cursor to move, which lets go of anything still pressed.
        FGamepadState Update(FInputViewportRegistry& Registry, FInputViewport* Viewport, const FGamepadState& Pad, float DeltaSeconds);

        // Forgets every press without releasing it, for when the input it went to was dropped too.
        void Reset();

    private:

        void Move(FInputViewportRegistry& Registry, const FInputViewport& Viewport, FVector2 To);
        void Steer(FInputViewportRegistry& Registry, FInputViewport& Viewport, const FGamepadState& Pad, float DeltaSeconds);
        // Returns whether that changed anything.
        bool Send(FInputViewportRegistry& Registry, EGamepadButton Button, bool bDown);

        // In pixels of the window, with the part of one a slow stick still has to make up.
        FVector2 At{ 0.0f, 0.0f };
        TArray<bool, (uint32)EGamepadButton::Num> Pressed = {};
        // Taken by the pointer until the player lets go, so the press that closed a page does nothing in the game under it.
        TArray<bool, (uint32)EGamepadButton::Num> Taken = {};
    };
}
