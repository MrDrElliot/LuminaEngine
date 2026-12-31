#include "RuntimePCH.h"
#include "Input/InputQuery.h"

#include "Config/GameUserSettings.h"

#include "Input/InputActionMap.h"
#include "Input/InputContext.h"
#include "Input/InputViewport.h"

namespace Lumina::Input
{
    const FInputContext* GetReceivingContext(const CWorld* World)
    {
        if (World == nullptr)
        {
            return nullptr;
        }

        const FInputViewportRegistry& Registry = FInputViewportRegistry::Get();
        const FInputViewport* Viewport = Registry.FindViewportForWorld(World);

        // Both conditions are global, so exactly one world is driven and the focus toggle stops all of them.
        if (Viewport == nullptr || !Registry.IsGameInputFocused() || Viewport != Registry.GetActiveViewport())
        {
            return nullptr;
        }
        return &Viewport->GetContext();
    }

    bool IsReceivingInput(const CWorld* World)
    {
        return GetReceivingContext(World) != nullptr;
    }

    const SInputActionState& GetActionState(const CWorld* World, const SInputActionHandle& Action)
    {
        static const SInputActionState Empty;
        const FInputContext* Context = GetReceivingContext(World);
        return Context != nullptr ? FInputActionMap::Get().GetActionState(Action, *Context) : Empty;
    }

    // A world must arm its pause layer while the editor holds focus, or the layer silently fails.
    static FInputContext* FindOwnContext(const CWorld* World)
    {
        FInputViewport* Viewport = FInputViewportRegistry::Get().FindViewportForWorld(World);
        return Viewport != nullptr ? &Viewport->GetContext() : nullptr;
    }

    void PushLayer(const CWorld* World, FName Layer)
    {
        if (FInputContext* Context = FindOwnContext(World))
        {
            Context->PushInputLayer(Layer);
        }
    }

    bool PopLayer(const CWorld* World, FName Layer)
    {
        FInputContext* Context = FindOwnContext(World);
        return Context != nullptr && Context->PopInputLayer(Layer);
    }

    bool HasLayer(const CWorld* World, FName Layer)
    {
        const FInputContext* Context = FindOwnContext(World);
        return Context != nullptr && Context->HasInputLayer(Layer);
    }

    void ClearLayers(const CWorld* World)
    {
        if (FInputContext* Context = FindOwnContext(World))
        {
            Context->ClearInputLayers();
        }
    }

    // Scripts can pass any value, including the Num an unbound SKey holds, and the context getters index without a check.
    template<typename EnumType>
    static const FInputContext* GetReceivingContextFor(const CWorld* World, EnumType Value)
    {
        return (uint32)Value < (uint32)EnumType::Num ? GetReceivingContext(World) : nullptr;
    }

    bool IsKeyDown(const CWorld* World, EKey Key)
    {
        const FInputContext* Context = GetReceivingContextFor(World, Key);
        return Context != nullptr && Context->IsKeyDown(Key);
    }

    bool IsKeyPressed(const CWorld* World, EKey Key)
    {
        const FInputContext* Context = GetReceivingContextFor(World, Key);
        return Context != nullptr && Context->IsKeyPressed(Key);
    }

    bool IsKeyReleased(const CWorld* World, EKey Key)
    {
        const FInputContext* Context = GetReceivingContextFor(World, Key);
        return Context != nullptr && Context->IsKeyReleased(Key);
    }

    bool IsMouseButtonDown(const CWorld* World, EMouseKey Button)
    {
        const FInputContext* Context = GetReceivingContextFor(World, Button);
        return Context != nullptr && Context->IsMouseButtonDown(Button);
    }

    bool IsMouseButtonPressed(const CWorld* World, EMouseKey Button)
    {
        const FInputContext* Context = GetReceivingContextFor(World, Button);
        return Context != nullptr && Context->IsMouseButtonPressed(Button);
    }

    bool IsMouseButtonReleased(const CWorld* World, EMouseKey Button)
    {
        const FInputContext* Context = GetReceivingContextFor(World, Button);
        return Context != nullptr && Context->IsMouseButtonReleased(Button);
    }

    FVector2 GetMousePosition(const CWorld* World)
    {
        const FInputContext* Context = GetReceivingContext(World);
        return Context != nullptr ? FVector2((float)Context->GetMouseX(), (float)Context->GetMouseY()) : FVector2(0.0f);
    }

    FVector2 GetMouseDelta(const CWorld* World)
    {
        const FInputContext* Context = GetReceivingContext(World);
        return Context != nullptr ? FVector2((float)Context->GetMouseDeltaX(), (float)Context->GetMouseDeltaY()) : FVector2(0.0f);
    }

    float GetMouseWheel(const CWorld* World)
    {
        const FInputContext* Context = GetReceivingContext(World);
        return Context != nullptr ? (float)Context->GetMouseZ() : 0.0f;
    }

    bool IsGamepadConnected(const CWorld* World)
    {
        const FInputContext* Context = GetReceivingContext(World);
        return Context != nullptr && Context->IsGamepadConnected();
    }

    bool IsGamepadButtonDown(const CWorld* World, EGamepadButton Button)
    {
        const FInputContext* Context = GetReceivingContextFor(World, Button);
        return Context != nullptr && Context->IsGamepadButtonDown(Button);
    }

    bool IsGamepadButtonPressed(const CWorld* World, EGamepadButton Button)
    {
        const FInputContext* Context = GetReceivingContextFor(World, Button);
        return Context != nullptr && Context->IsGamepadButtonPressed(Button);
    }

    bool IsGamepadButtonReleased(const CWorld* World, EGamepadButton Button)
    {
        const FInputContext* Context = GetReceivingContextFor(World, Button);
        return Context != nullptr && Context->IsGamepadButtonReleased(Button);
    }

    float GetGamepadAxis(const CWorld* World, EGamepadAxis Axis)
    {
        const FInputContext* Context = GetReceivingContextFor(World, Axis);
        return Context != nullptr ? Context->GetGamepadAxis(Axis) : 0.0f;
    }

    FVector2 GetGamepadLeftStick(const CWorld* World)
    {
        return FVector2(GetGamepadAxis(World, EGamepadAxis::LeftX), GetGamepadAxis(World, EGamepadAxis::LeftY));
    }

    FVector2 GetGamepadRightStick(const CWorld* World)
    {
        return FVector2(GetGamepadAxis(World, EGamepadAxis::RightX), GetGamepadAxis(World, EGamepadAxis::RightY));
    }

    bool ConsumeBufferedPress(const CWorld* World, const SInputActionHandle& Action)
    {
        FInputContext* Context = GetReceivingContext(World) != nullptr ? FindOwnContext(World) : nullptr;
        return Context != nullptr && Context->ConsumeBufferedPress(FInputActionMap::Get().FindStateIndex(Action, *Context));
    }

    bool ConsumeAction(const CWorld* World, const SInputActionHandle& Action)
    {
        FInputContext* Context = GetReceivingContext(World) != nullptr ? FindOwnContext(World) : nullptr;
        return Context != nullptr && Context->ConsumeAction(FInputActionMap::Get().FindStateIndex(Action, *Context));
    }

    void ReleaseToggle(const CWorld* World, const SInputActionHandle& Action)
    {
        if (FInputContext* Context = FindOwnContext(World))
        {
            Context->ReleaseToggle(FInputActionMap::Get().FindStateIndex(Action, *Context));
        }
    }

    EInputDevice GetLastUsedDevice(const CWorld* World)
    {
        const FInputContext* Context = FindOwnContext(World);
        return Context != nullptr ? Context->GetLastUsedDevice() : EInputDevice::KeyboardMouse;
    }

    EGamepadFamily GetGamepadFamily()
    {
        // Pads are global, while a viewport that is not active is fed a disconnected one with no family.
        return FInputViewportRegistry::Get().GetGamepads().GetCombined().Family;
    }

    FString GetBindingCaps(const SInputActionBinding& Binding)
    {
        const auto PadCap = [](EGamepadButton Button)
        {
            const FString Name = StaticEnum<EGamepadButton>()->GetNameAtValue(uint64(Button)).ToString();
            return FString("pad:") + FString(Name.View().RightChop(Name.View().FindLast(':') + 1));
        };
        switch (Binding.Source)
        {
        case EInputAxisSource::Key:                 break;
        case EInputAxisSource::MouseWheel:          return "mouse:Wheel";
        case EInputAxisSource::GamepadLeftX:
        case EInputAxisSource::GamepadLeftY:        return "pad:LeftStick";
        case EInputAxisSource::GamepadRightX:
        case EInputAxisSource::GamepadRightY:       return "pad:RightStick";
        case EInputAxisSource::GamepadLeftTrigger:  return PadCap(EGamepadButton::LeftTrigger);
        case EInputAxisSource::GamepadRightTrigger: return PadCap(EGamepadButton::RightTrigger);
        default:                                    return Binding.GetDisplayName();
        }
        if (Binding.Key.IsGamepad())
        {
            return (Binding.With != EGamepadButton::Num ? PadCap(Binding.With) + "+" : FString()) + PadCap(Binding.Key.GamepadButton);
        }
        if (Binding.Key.Device == EKeyDevice::Mouse)
        {
            switch (Binding.Key.MouseButton)
            {
            case EMouseKey::ButtonLeft:   return "mouse:Left";
            case EMouseKey::ButtonRight:  return "mouse:Right";
            case EMouseKey::ButtonMiddle: return "mouse:Middle";
            default:                      break;
            }
        }
        return Binding.Key.IsValid() ? Binding.Key.GetDisplayName() : FString();
    }

    FString GetActionCaps(const SInputActionHandle& Action, bool bGamepad)
    {
        const FInputActionMap& Map = FInputActionMap::Get();
        const int32 Index = Map.ResolveIndex(Action);
        if (Index == Constants::kIndexNone)
        {
            return FString();
        }
        for (const SInputActionBinding& Binding : Map.GetAllActions()[Index].Bindings)
        {
            const bool bKey = Binding.Source == EInputAxisSource::Key;
            if ((bKey ? Binding.Key.IsValid() && Binding.Key.IsGamepad() : IsGamepadSource(Binding.Source)) == bGamepad && (!bKey || Binding.Key.IsValid()))
            {
                return GetBindingCaps(Binding);
            }
        }
        return FString();
    }

    FString GetActionPrompt(const CWorld* World, const SInputActionHandle& Action, bool bShort)
    {
        const FInputActionMap& Map = FInputActionMap::Get();
        const int32 Index = Map.ResolveIndex(Action);
        if (Index == Constants::kIndexNone)
        {
            return FString();
        }

        const bool bGamepad = GetLastUsedDevice(World) == EInputDevice::Gamepad;
        const EGamepadFamily Family = GetGamepadFamily();
        for (const SInputActionBinding& Binding : Map.GetAllActions()[Index].Bindings)
        {
            if (Binding.Source == EInputAxisSource::Key)
            {
                if (Binding.Key.IsValid() && Binding.Key.IsGamepad() == bGamepad)
                {
                    if (!bGamepad)
                    {
                        return Binding.Key.GetDisplayName();
                    }
                    const auto NameOf = bShort ? GetGamepadButtonShortName : GetGamepadButtonDisplayName;
                    const FString Button = NameOf(Binding.Key.GamepadButton, Family);
                    return Binding.With != EGamepadButton::Num ? NameOf(Binding.With, Family) + "+" + Button : Button;
                }
                continue;
            }

            if (IsGamepadSource(Binding.Source) == bGamepad)
            {
                return Binding.GetDisplayName(Family);
            }
        }
        return FString();
    }

    bool DefineAction(const SInputActionDefinition& Action)
    {
        return FInputActionMap::Get().DefineAction(Action);
    }

    bool RemoveAction(const FName& Action)
    {
        return FInputActionMap::Get().RemoveAction(Action);
    }

    bool DefineMappingContext(const SInputMappingContext& MappingContext)
    {
        return FInputActionMap::Get().DefineMappingContext(MappingContext);
    }

    bool RemoveMappingContext(const FName& MappingContext)
    {
        return FInputActionMap::Get().RemoveMappingContext(MappingContext);
    }

    static const SInputActionBinding* FindBinding(FName Action, int32 BindingIndex)
    {
        const SInputAction* Found = FInputActionMap::Get().FindAction(Action);
        return (Found != nullptr && BindingIndex >= 0 && BindingIndex < Found->Bindings.Num()) ? &Found->Bindings[BindingIndex] : nullptr;
    }

    int32 FindActionIndex(const FName& Action)
    {
        return FInputActionMap::Get().FindActionIndex(Action);
    }

    int32 GetBindingCount(const FName& Action)
    {
        const SInputAction* Found = FInputActionMap::Get().FindAction(Action);
        return Found != nullptr ? Found->Bindings.Num() : 0;
    }

    FString GetBindingDisplayName(const FName& Action, int32 BindingIndex)
    {
        const SInputActionBinding* Binding = FindBinding(Action, BindingIndex);
        return Binding != nullptr ? Binding->GetDisplayName(GetGamepadFamily()) : FString();
    }

    bool IsBindingRebindable(const FName& Action, int32 BindingIndex)
    {
        const SInputActionBinding* Binding = FindBinding(Action, BindingIndex);
        return Binding != nullptr && Binding->Source == EInputAxisSource::Key;
    }

    bool BeginRebind(const FName& Action, int32 BindingIndex)
    {
        return FInputViewportRegistry::Get().BeginRebind(Action, BindingIndex);
    }

    void CancelRebind()
    {
        FInputViewportRegistry::Get().CancelRebind();
    }

    bool IsRebinding()
    {
        return FInputViewportRegistry::Get().IsRebinding();
    }

    FName GetRebindConflict()
    {
        return FInputViewportRegistry::Get().GetRebindConflict();
    }

    void ResetBindings(const FName& Action)
    {
        CGameUserSettings::Get().ResetBindingOverrides(Action);
    }

    TSpan<const SInputEvent> GetFrameEvents(const CWorld* World)
    {
        const FInputContext* Context = GetReceivingContext(World);
        if (Context == nullptr)
        {
            return TSpan<const SInputEvent>();
        }
        const TVector<SInputEvent>& Events = Context->GetFrameEvents();
        return TSpan<const SInputEvent>(Events.GetData(), Events.Num());
    }

    void SetMouseMode(const CWorld* World, EMouseMode Mode)
    {
        FInputViewportRegistry::Get().SetMouseMode(Mode, World);
    }

    void SetMouseCursor(const CWorld* World, EMouseCursor Cursor)
    {
        FInputViewportRegistry::Get().SetMouseCursor(Cursor, World);
    }

    EMouseCursor GetMouseCursor(const CWorld* World)
    {
        const FInputContext* Context = FindOwnContext(World);
        return Context != nullptr ? Context->GetMouseCursor() : EMouseCursor::Default;
    }

    EMouseMode GetMouseMode(const CWorld* World)
    {
        const FInputContext* Context = FindOwnContext(World);
        return Context != nullptr ? Context->GetMouseMode() : EMouseMode::Normal;
    }

    void SetInputMode(const CWorld* World, EInputMode Mode)
    {
        if (FInputContext* Context = FindOwnContext(World))
        {
            Context->SetInputMode(Mode);
        }
    }

    EInputMode GetInputMode(const CWorld* World)
    {
        const FInputContext* Context = FindOwnContext(World);
        return Context != nullptr ? Context->GetInputMode() : EInputMode::Game;
    }

    float GetAxisPair(const CWorld* World, const SInputActionHandle& Positive, const SInputActionHandle& Negative)
    {
        // Resolved once, since GetActionState would re-derive the context per side.
        const FInputContext* Context = GetReceivingContext(World);
        if (Context == nullptr)
        {
            return 0.0f;
        }

        const FInputActionMap& Map = FInputActionMap::Get();
        const float Up   = Map.GetActionState(Positive, *Context).IsDown() ? 1.0f : 0.0f;
        const float Down = Map.GetActionState(Negative, *Context).IsDown() ? 1.0f : 0.0f;
        return Up - Down;
    }
}
