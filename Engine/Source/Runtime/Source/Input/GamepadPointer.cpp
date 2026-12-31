#include "RuntimePCH.h"
#include "GamepadPointer.h"

#include "Config/InputSettings.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Windows/Window.h"
#include "Events/Event.h"
#include "Input/InputContext.h"
#include "Input/InputViewport.h"
#include "UI/Core/UIContext.h"
#include "UI/UIScreen.h"

namespace Lumina
{
    namespace
    {
        // Slows over something that can be pressed, so the pointer is easy to stop on it.
        constexpr float kSlowOverTarget = 0.45f;
        constexpr float kScrollLinesPerSecond = 14.0f;
        constexpr float kPointerCurve = 1.8f;

        constexpr TPair<EGamepadButton, EUISide> kSteps[] = {
            { EGamepadButton::DPadUp, UITop },
            { EGamepadButton::DPadRight, UIRight },
            { EGamepadButton::DPadDown, UIBottom },
            { EGamepadButton::DPadLeft, UILeft },
        };

        constexpr EGamepadButton kPresses[] = { EGamepadButton::FaceBottom, EGamepadButton::FaceLeft, EGamepadButton::FaceRight };

        [[nodiscard]] bool IsPointers(EGamepadButton Button)
        {
            const bool bStick = Button >= EGamepadButton::LeftStickUp && Button <= EGamepadButton::RightStickRight;
            return bStick || (Button >= EGamepadButton::DPadUp && Button <= EGamepadButton::DPadLeft)
                || Algo::Contains(kPresses, Button);
        }

        [[nodiscard]] FVector2 ToWindow(const FInputViewport& Viewport, FVector2 Picture)
        {
            double X = 0.0;
            double Y = 0.0;
            Viewport.GetContext().ContextToWindow(Picture.x, Picture.y, X, Y);
            return FVector2(float(X), float(Y));
        }

        [[nodiscard]] FVector2 PictureSize(const FInputViewport& Viewport)
        {
            const FInputContext& Context = Viewport.GetContext();
            return FVector2(float(Context.GetRenderTargetWidth()), float(Context.GetRenderTargetHeight()));
        }
    }

    bool FGamepadPointer::Send(FInputViewportRegistry& Registry, EGamepadButton Button, bool bDown)
    {
        if (Pressed[(uint32)Button] == bDown)
        {
            return false;
        }
        Pressed[(uint32)Button] = bDown;
        if (Button == EGamepadButton::FaceRight)
        {
            FKeyPressedEvent Down(EKey::Escape, false, false, false, false);
            FKeyReleasedEvent Up(EKey::Escape, false, false, false, false);
            Registry.OnEvent(bDown ? static_cast<FEvent&>(Down) : Up);
            return true;
        }
        const EMouseKey Mouse = Button == EGamepadButton::FaceLeft ? EMouseKey::ButtonRight : EMouseKey::ButtonLeft;
        FMouseButtonPressedEvent Down(Mouse, At.x, At.y);
        FMouseButtonReleasedEvent Up(Mouse, At.x, At.y);
        Registry.OnEvent(bDown ? static_cast<FEvent&>(Down) : Up);
        return true;
    }

    void FGamepadPointer::Move(FInputViewportRegistry& Registry, const FInputViewport& Viewport, FVector2 To)
    {
        const FVector2 Low = ToWindow(Viewport, FVector2(0.0f));
        const FVector2 High = ToWindow(Viewport, PictureSize(Viewport)) - FVector2(1.0f);
        const FVector2 From = At;
        At = Math::Clamp(To, Low, Math::Max(Low, High));
        if (At == From)
        {
            return;
        }
        FMouseMovedEvent Event(At.x, At.y, At.x - From.x, At.y - From.y);
        Registry.OnEvent(Event);
        if (!Registry.GetGamepads().IsPretending())
        {
            Windowing::MoveCursor(Viewport.GetNativeWindowHandle(), At);
        }
    }

    void FGamepadPointer::Steer(FInputViewportRegistry& Registry, FInputViewport& Viewport, const FGamepadState& Pad, float DeltaSeconds)
    {
        const FVector2 Size = PictureSize(Viewport);
        const FVector2 Stick(Pad.GetAxis(EGamepadAxis::LeftX), -Pad.GetAxis(EGamepadAxis::LeftY));
        TOptional<FVector2> Target;
        bool bOverTarget = false;
        {
            const FUIPageLock Pages;
            if (FUIScreen* Screen = Pages.FindScreen(Viewport.GetWorld()); Screen != nullptr && Size.x > 0.0f && Size.y > 0.0f)
            {
                bOverTarget = Screen->Context.IsOverTarget();
                for (const TPair<EGamepadButton, EUISide>& Step : kSteps)
                {
                    if (Pad.IsButtonPressed(Step.Key))
                    {
                        Target = Screen->Context.FindTarget(Step.Value);
                    }
                }
                if (Target.IsSet())
                {
                    Target = ToWindow(Viewport, *Target * Size / Screen->Context.Size);
                }
            }
        }

        if (Target.IsSet())
        {
            Move(Registry, Viewport, *Target);
        }
        else if (const float Push = Math::Length(Stick); Push > 0.0f)
        {
            const float Panel = ToWindow(Viewport, Size).y - ToWindow(Viewport, FVector2(0.0f)).y;
            const float Speed = Panel * GetDefault<CInputSettings>()->GamepadPointerSpeed * (bOverTarget ? kSlowOverTarget : 1.0f);
            Move(Registry, Viewport, At + Stick * (Math::Pow(Math::Min(Push, 1.0f), kPointerCurve - 1.0f) * Speed * DeltaSeconds));
        }

        if (const float Turn = Pad.GetAxis(EGamepadAxis::RightY); Turn != 0.0f)
        {
            FMouseScrolledEvent Event(EMouseKey::Scroll, Turn * kScrollLinesPerSecond * DeltaSeconds);
            Registry.OnEvent(Event);
        }
    }

    FGamepadState FGamepadPointer::Update(FInputViewportRegistry& Registry, FInputViewport* Viewport, const FGamepadState& Pad, float DeltaSeconds)
    {
        if (Viewport != nullptr)
        {
            // The mouse may have moved the cursor since.
            const FVector2 Cursor = Registry.GetLastMousePosition();
            At = Math::Length(Cursor - At) >= 1.5f ? Cursor : At;
            Steer(Registry, *Viewport, Pad, DeltaSeconds);
        }
        bool bUsed = false;
        for (const EGamepadButton Button : kPresses)
        {
            if (Viewport != nullptr && Pad.IsButtonPressed(Button))
            {
                bUsed |= Send(Registry, Button, true);
            }
            else if (Viewport == nullptr || !Pad.IsButtonDown(Button))
            {
                bUsed |= Send(Registry, Button, false);
            }
        }

        FGamepadState Rest = Pad;
        for (uint32 Index = 0; Index < (uint32)EGamepadButton::Num; ++Index)
        {
            const EGamepadButton Button = EGamepadButton(Index);
            const bool bDown = Pad.IsButtonDown(Button);
            Taken[Index] = bDown && (Taken[Index] || (Viewport != nullptr && IsPointers(Button)));
            if (Taken[Index])
            {
                Rest.Buttons[Index] = Input::EButtonState::Up;
                bUsed = true;
            }
        }
        if (Viewport != nullptr)
        {
            for (const EGamepadAxis Axis : { EGamepadAxis::LeftX, EGamepadAxis::LeftY, EGamepadAxis::RightX, EGamepadAxis::RightY })
            {
                bUsed |= Pad.GetAxis(Axis) != 0.0f;
                Rest.Axes[(uint32)Axis] = 0.0f;
            }
        }
        // What was sent as a mouse still came from the pad.
        if (FInputViewport* Active = Registry.GetActiveViewport(); Active != nullptr && bUsed)
        {
            Active->GetContext().SetLastUsedDevice(EInputDevice::Gamepad);
        }
        return Rest;
    }

    void FGamepadPointer::Reset()
    {
        Pressed = {};
        Taken = {};
    }
}
