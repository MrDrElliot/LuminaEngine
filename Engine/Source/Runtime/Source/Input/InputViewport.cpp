#include "RuntimePCH.h"
#include "InputViewport.h"

#include "Config/GameUserSettings.h"
#include "Config/InputSettings.h"
#include "Config/UISettings.h"
#include "Core/Engine/Engine.h"
#include "Paths/Paths.h"
#include "Containers/StringFormat.h"
#include "Core/Diagnostics/BenchmarkRun.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Windows/Window.h"
#include "Events/Event.h"
#include "Input/InputActionMap.h"
#include "Input/InputContext.h"
#include "UI/UIScreen.h"
#include "World/Entity/Systems/SystemSingletons.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        void ApplyCursorModeToWindow(void* NativeWindow, EMouseMode Mode)
        {
            ECursorMode CursorMode = ECursorMode::Normal;
            switch (Mode)
            {
            case EMouseMode::Hidden:   CursorMode = ECursorMode::Hidden;   break;
            case EMouseMode::Normal:   CursorMode = ECursorMode::Normal;   break;
            case EMouseMode::Captured: CursorMode = ECursorMode::Disabled; break;
            }
            Windowing::SetCursorModeForNativeWindow(NativeWindow, CursorMode, FInputActionMap::Get().GetPlayerSettings().bRawMouseInput);
        }

        ESystemCursor ToSystemCursor(EMouseCursor Cursor)
        {
            switch (Cursor)
            {
            case EMouseCursor::None:            return ESystemCursor::Hidden;
            case EMouseCursor::Default:         return ESystemCursor::Arrow;
            case EMouseCursor::TextEditBeam:    return ESystemCursor::TextBeam;
            case EMouseCursor::ResizeLeftRight: return ESystemCursor::ResizeEastWest;
            case EMouseCursor::ResizeUpDown:    return ESystemCursor::ResizeNorthSouth;
            case EMouseCursor::ResizeSouthEast: return ESystemCursor::ResizeNorthWestSouthEast;
            case EMouseCursor::ResizeSouthWest: return ESystemCursor::ResizeNorthEastSouthWest;
            case EMouseCursor::CardinalCross:   return ESystemCursor::ResizeAll;
            case EMouseCursor::Crosshairs:      return ESystemCursor::Crosshair;
            case EMouseCursor::Hand:            return ESystemCursor::PointingHand;
            case EMouseCursor::GrabHand:        return ESystemCursor::PointingHand;
            case EMouseCursor::GrabHandClosed:  return ESystemCursor::PointingHand;
            case EMouseCursor::SlashedCircle:   return ESystemCursor::NotAllowed;
            case EMouseCursor::EyeDropper:      return ESystemCursor::Crosshair;
            }
            return ESystemCursor::Arrow;
        }

        int32 ToPageButton(EMouseKey Button)
        {
            switch (Button)
            {
            case EMouseKey::ButtonLeft:   return 0;
            case EMouseKey::ButtonRight:  return 1;
            case EMouseKey::ButtonMiddle: return 2;
            default:                      return int32(Button);
            }
        }

        uint8 ToPageModifiers(bool bControl, bool bShift, bool bAlt, bool bMeta)
        {
            return uint8((bControl ? UIControlKey : 0) | (bShift ? UIShiftKey : 0)
                | (bAlt ? UIAltKey : 0) | (bMeta ? UIMetaKey : 0));
        }

        uint8 HeldModifiers(const FInputContext& Context)
        {
            const bool bMeta = Context.IsKeyDownRaw(EKey::LeftSuper) || Context.IsKeyDownRaw(EKey::RightSuper);
            return ToPageModifiers(Context.IsCtrlDownRaw(), Context.IsShiftDownRaw(), Context.IsAltDownRaw(), bMeta);
        }

        // Turning the wheel away scrolls up.
        FVector2 ToPageLines(FEvent& Event)
        {
            return FVector2(0.0f, -float(Event.As<FMouseScrolledEvent>().GetOffset()));
        }

        uint8 HeldModifiers(const FKeyEvent& Event)
        {
            return ToPageModifiers(Event.IsCtrlDown(), Event.IsShiftDown(), Event.IsAltDown(), Event.IsSuperDown());
        }
    }

    FInputViewport::FInputViewport()
        : Context(MakeUnique<FInputContext>())
    {
    }

    FInputViewport::~FInputViewport()
    {
        FInputViewportRegistry::Get().Unregister(this);
    }

    void FInputViewport::SetWindowRect(int MinX, int MinY, int MaxX, int MaxY)
    {
        Context->SetWindowRect(MinX, MinY, MaxX, MaxY);
    }

    void FInputViewport::SetRenderTargetSize(uint32 W, uint32 H)
    {
        Context->SetRenderTargetSize(W, H);
    }

    bool FInputViewport::ContainsWindowPoint(int WindowX, int WindowY) const
    {
        return Context->ContainsWindowPoint(WindowX, WindowY);
    }

    bool FInputViewport::RouteEvent(FEvent& Event)
    {
        if (FWorldUI* UI = World && Event.IsA<FKeyPressedEvent>() ? World->GetUIState() : nullptr)
        {
            UI->Keyboard.KeyPressed(*World);
        }

        // What is typed into the world never reaches the game, or it would walk the player away from the page.
        if (SendTextToWidget(Event))
        {
            return true;
        }

        // State updates run unconditionally, or a fallback-routed release leaves keys down forever.
        Context->OnEvent(Event);

        const EInputMode Mode = Context->GetInputMode();
        if (Mode != EInputMode::UI && Mode != EInputMode::GameAndUI)
        {
            if (FWorldUI* UI = World && Event.IsA<FMouseButtonPressedEvent>() ? World->GetUIState() : nullptr)
            {
                UI->WidgetPointer.PressedElsewhere();
            }
            return false;
        }

        if (Event.IsA<FKeyPressedEvent>() || Event.IsA<FKeyReleasedEvent>() || Event.IsA<FCharInputEvent>() || Event.IsA<FTextEditEvent>())
        {
            const FUIPageLock Pages;
            FUIScreen* Screen = Pages.FindScreen(World);
            return Screen && SendTextTo(*Screen, Event);
        }
        if (Event.IsA<FTouchEvent>())
        {
            return SendTouchToPages(Event.As<FTouchEvent>());
        }

        // A move or press outside the panel is not the UI's, while a release always goes through so a drag can finish.
        if (Event.IsA<FMouseMovedEvent>())
        {
            const FMouseMovedEvent& Move = Event.As<FMouseMovedEvent>();
            return ContainsWindowPoint(int(Move.GetX()), int(Move.GetY())) && SendMouseToPages(Event);
        }
        if (Event.IsA<FMouseButtonPressedEvent>())
        {
            const FMouseButtonEvent& Press = Event.As<FMouseButtonPressedEvent>();
            return ContainsWindowPoint(int(Press.GetX()), int(Press.GetY())) && SendMouseToPages(Event);
        }
        return SendMouseToPages(Event);
    }

    FVector2 FInputViewport::PictureToPages(FVector2 Point, FVector2 PageSize) const
    {
        const FVector2 Picture(float(Context->GetRenderTargetWidth()), float(Context->GetRenderTargetHeight()));
        return Picture.x > 0.0f && Picture.y > 0.0f ? Point * PageSize / Picture : Point;
    }

    TOptional<FVector4> FInputViewport::FindCaret() const
    {
        const FUIPageLock Pages;
        const FUIScreen* Screen = Pages.FindScreen(World);
        const FWorldUI* UI = World ? World->GetUIState() : nullptr;
        TOptional<FVector4> Caret = Screen ? Screen->Context.FindCaret() : TOptional<FVector4>();
        const FVector2 Picture(float(Context->GetRenderTargetWidth()), float(Context->GetRenderTargetHeight()));
        FVector2 Scale = Caret && Picture.x > 0.0f && Picture.y > 0.0f ? Picture / Screen->Context.Size : FVector2(1.0f, 1.0f);
        if (!Caret && UI)
        {
            Caret = UI->WidgetPointer.FindCaret(*World);
        }
        if (!Caret)
        {
            return {};
        }
        double Left, Top, Right, Bottom;
        Context->ContextToWindow(Caret->x * Scale.x, Caret->y * Scale.y, Left, Top);
        Context->ContextToWindow((Caret->x + Caret->z) * Scale.x, (Caret->y + Caret->w) * Scale.y, Right, Bottom);
        return FVector4(float(Left), float(Top), float(Right - Left), float(Bottom - Top));
    }

    bool FInputViewport::SendTouchToPages(const FTouchEvent& Event)
    {
        const FUIPageLock Pages;
        FUIScreen* Screen = Pages.FindScreen(World);
        if (!Screen)
        {
            return false;
        }
        double X, Y;
        Context->WindowToContext(Event.GetX(), Event.GetY(), X, Y);
        FUIContext& UI = Screen->Context;
        const FVector2 At = PictureToPages(FVector2(float(X), float(Y)), UI.Size);
        const uint8 Modifiers = HeldModifiers(*Context);
        switch (Event.GetPhase())
        {
        case ETouchPhase::Began:    return UI.TouchBegin(Event.GetFinger(), At, Modifiers);
        case ETouchPhase::Moved:    return UI.TouchMove(Event.GetFinger(), At, Modifiers);
        case ETouchPhase::Ended:    return UI.TouchEnd(Event.GetFinger(), At, Modifiers);
        case ETouchPhase::Canceled: return UI.TouchCancel(Event.GetFinger());
        }
        return false;
    }

    bool FInputViewport::SendMouseToPages(FEvent& Event)
    {
        const FVector2 Mouse(float(Context->GetMouseXRaw()), float(Context->GetMouseYRaw()));
        const bool bMoved = Event.IsA<FMouseMovedEvent>();
        if (bMoved && Mouse == LastPageMouse)
        {
            return bLastPageMoveUsed;
        }

        LastPageMouse = bMoved ? Mouse : LastPageMouse;
        const FUIPageLock Pages;
        FUIScreen* Screen = Pages.FindScreen(World);
        const bool bUsed = (Screen && SendMouseToScreen(*Screen, Event, Mouse)) || SendMouseToWidget(Event);
        bLastPageMoveUsed = bMoved ? bUsed : bLastPageMoveUsed;
        return bUsed;
    }

    bool FInputViewport::SendMouseToScreen(FUIScreen& Screen, FEvent& Event, FVector2 Mouse)
    {
        FUIContext& UI = Screen.Context;
        const uint8 Modifiers = HeldModifiers(*Context);
        if (Event.IsA<FMouseMovedEvent>())
        {
            return UI.MouseMove(PictureToPages(Mouse, UI.Size), Modifiers);
        }
        if (Event.IsA<FMouseButtonPressedEvent>())
        {
            return UI.MouseButton(ToPageButton(Event.As<FMouseButtonPressedEvent>().GetButton()), true, Modifiers);
        }
        if (Event.IsA<FMouseButtonReleasedEvent>())
        {
            return UI.MouseButton(ToPageButton(Event.As<FMouseButtonReleasedEvent>().GetButton()), false, Modifiers);
        }
        if (Event.IsA<FMouseScrolledEvent>())
        {
            return UI.MouseWheel(ToPageLines(Event), Modifiers);
        }
        return false;
    }

    bool FInputViewport::SendMouseToWidget(FEvent& Event)
    {
        FWorldUI* UI = World ? World->GetUIState() : nullptr;
        if (!UI)
        {
            return false;
        }
        FUIWidgetPointer& Pointer = UI->WidgetPointer;
        const uint8 Modifiers = HeldModifiers(*Context);
        if (Event.IsA<FMouseButtonPressedEvent>())
        {
            // The mouse may have moved since the frame that was drawn.
            Pointer.Follow(*World);
            const bool bPointsAtPage = Pointer.GetScreen() != 0;
            Pointer.Button(ToPageButton(Event.As<FMouseButtonPressedEvent>().GetButton()), true, Modifiers);
            return bPointsAtPage;
        }
        if (Event.IsA<FMouseButtonReleasedEvent>())
        {
            return Pointer.Button(ToPageButton(Event.As<FMouseButtonReleasedEvent>().GetButton()), false, Modifiers);
        }
        if (Event.IsA<FMouseScrolledEvent>())
        {
            return Pointer.Wheel(ToPageLines(Event), Modifiers);
        }
        return Pointer.GetScreen() != 0;
    }

    bool FInputViewport::SendTextToWidget(FEvent& Event)
    {
        const bool bKeyDown = Event.IsA<FKeyPressedEvent>();
        const FWorldUI* UI = World && (bKeyDown || Event.IsA<FCharInputEvent>() || Event.IsA<FTextEditEvent>()) ? World->GetUIState() : nullptr;
        if (!UI)
        {
            return false;
        }
        const FUIPageLock Pages;
        FUIScreen* const Typing = UI->WidgetPointer.FindTyping(Pages);
        const FUIScreen* const Front = Typing ? Pages.FindScreen(World) : nullptr;
        if (!Typing || (Front && Front->Context.FindCaret()))
        {
            return false;
        }
        if (bKeyDown && Event.As<FKeyPressedEvent>().GetKeyCode() == EKey::Escape)
        {
            World->GetUIState()->WidgetPointer.StopTyping();
            return true;
        }
        SendTextTo(*Typing, Event);
        return true;
    }

    bool FInputViewport::SendTextTo(FUIScreen& Screen, FEvent& Event)
    {
        if (Event.IsA<FTextEditEvent>())
        {
            const FTextEditEvent& Edit = Event.As<FTextEditEvent>();
            return Screen.Context.TextEdit(Edit.GetText(), Edit.GetCursor());
        }
        if (Event.IsA<FCharInputEvent>())
        {
            FString Text;
            StringUtils::AppendUtf8(Text, Event.As<FCharInputEvent>().GetCodepoint());
            return Screen.Context.TextInput(Text);
        }
        const FKeyEvent& Key = Event.As<FKeyEvent>();
        return Screen.Context.Key(Key.GetKeyCode(), Event.IsA<FKeyPressedEvent>(), HeldModifiers(Key));
    }

    FInputViewportRegistry::FInputViewportRegistry()
        : RawInput(MakeUnique<FInputContext>())
    {
    }

    FInputViewportRegistry& FInputViewportRegistry::Get()
    {
        static FInputViewportRegistry Instance;
        return Instance;
    }

    void FInputViewportRegistry::Register(FInputViewport* Viewport)
    {
        if (Viewport == nullptr) return;
        if (Algo::Contains(Viewports, Viewport)) return;
        Viewports.Add(Viewport);

        if (ActiveViewport == nullptr)
        {
            SetActiveViewport(Viewport);
        }
    }

    void FInputViewportRegistry::Unregister(FInputViewport* Viewport)
    {
        if (Viewport == nullptr) return;

        Viewports.RemoveSingle(Viewport);

        if (ActiveViewport     == Viewport) ActiveViewport     = Viewports.IsEmpty() ? nullptr : Viewports[0];
        if (HoveredViewport    == Viewport) HoveredViewport    = nullptr;
        if (MousePressViewport == Viewport) MousePressViewport = nullptr;

        ApplyActiveCursorMode();
    }

    void FInputViewportRegistry::ReplaceWorld(const CWorld* OldWorld, CWorld* NewWorld)
    {
        if (OldWorld == nullptr)
        {
            return;
        }
        for (FInputViewport* Viewport : Viewports)
        {
            if (Viewport->GetWorld() == OldWorld)
            {
                Viewport->SetWorld(NewWorld);
            }
        }
    }

    FInputViewport* FInputViewportRegistry::FindViewportForWorld(const CWorld* World) const
    {
        if (World == nullptr)
        {
            return nullptr;
        }

        for (FInputViewport* Viewport : Viewports)
        {
            if (Viewport->GetWorld() == World)
            {
                return Viewport;
            }
        }
        return nullptr;
    }

    void FInputViewportRegistry::SetActiveViewport(FInputViewport* Viewport)
    {
        if (ActiveViewport == Viewport)
        {
            return;
        }
        if (ActiveViewport != nullptr)
        {
            ActiveViewport->GetContext().ResetState();
        }
        ActiveViewport = Viewport;
        ApplyActiveCursorMode();
    }

    void FInputViewportRegistry::UpdateViewportFocus(FInputViewport* Viewport, bool bHovered, bool bEditorFocused)
    {
        if (Viewport == nullptr)
        {
            return;
        }

        if (bHovered)
        {
            HoveredViewport = Viewport;
        }
        else if (HoveredViewport == Viewport)
        {
            HoveredViewport = nullptr;
        }

        void* const Window = Viewport->GetNativeWindowHandle();
        const bool bWindowFocused = Windowing::IsNativeWindowFocused(Window);
        const bool bWindowGainedFocus = bWindowFocused && Window != FocusedWindow;
        FocusedWindow = bWindowFocused ? Window : FocusedWindow;

        if (!bGameInputFocused)
        {
            if (bEditorFocused)
            {
                SetActiveViewport(Viewport);
            }
            return;
        }

        // Editor focus lies under a captured cursor, so a preview window takes over as it gains OS focus, never from one given focus since.
        const bool bActiveWindowFocused = ActiveViewport != nullptr && Windowing::IsNativeWindowFocused(ActiveViewport->GetNativeWindowHandle());
        if (!bActiveWindowFocused && bWindowGainedFocus)
        {
            SetActiveViewport(Viewport);
        }
    }

    void FInputViewportRegistry::TakeGameFocus(FInputViewport* Viewport)
    {
        if (Viewport != nullptr)
        {
            SetActiveViewport(Viewport);
        }
        SetGameInputFocused(true);
    }

    bool FInputViewportRegistry::IsGameOwningInput() const
    {
        const CWorld* ActiveWorld = ActiveViewport != nullptr ? ActiveViewport->GetWorld() : nullptr;
        return bGameInputFocused && !bDevOverlayCapturing && ActiveWorld != nullptr && ActiveWorld->IsGameWorld();
    }

    void FInputViewportRegistry::SetHoveredViewport(FInputViewport* Viewport)
    {
        HoveredViewport = Viewport;
    }

    void FInputViewportRegistry::SetGameInputFocused(bool bFocused)
    {
        if (bGameInputFocused == bFocused)
        {
            return;
        }
        bGameInputFocused = bFocused;

        // Each world's desired mouse mode is preserved rather than wiped, so it survives the round-trip.
        ApplyActiveCursorMode();
    }

    void FInputViewportRegistry::SetDevOverlayCapturing(bool bCapturing)
    {
        if (bDevOverlayCapturing == bCapturing)
        {
            return;
        }
        bDevOverlayCapturing = bCapturing;

        // A key held as the overlay opens would otherwise stay down for the game until it is pressed again.
        OnWindowFocusLost();
        ApplyActiveCursorMode();
    }

    bool FInputViewportRegistry::IsActiveViewportReceivingGamepad() const
    {
        if (ActiveViewport == nullptr || !bGameInputFocused || bDevOverlayCapturing)
        {
            return false;
        }
        if (Gamepads.IsPretending())
        {
            return true;
        }

        void* Window = ActiveViewport->GetNativeWindowHandle();
        if (Window == nullptr)
        {
            FWindow* Primary = Windowing::TryGetPrimaryWindowHandle();
            Window = Primary != nullptr ? Primary->GetWindow() : nullptr;
        }
        return Window != nullptr && Windowing::IsNativeWindowFocused(Window);
    }

    void FInputViewportRegistry::FeedGamepads(float DeltaSeconds)
    {
        const CInputSettings* Settings = GetDefault<CInputSettings>();
        FGamepadTuning Tuning;
        Tuning.StickDeadZone = Settings->GamepadStickDeadZone;
        Tuning.TriggerDeadZone = Settings->GamepadTriggerDeadZone;
        Tuning.TriggerPressThreshold = Settings->GamepadTriggerPressThreshold;
        Tuning.StickPressThreshold = Settings->GamepadStickPressThreshold;
        Gamepads.Poll(Tuning);

        const FGamepadState Disconnected;
        const bool bActiveReceives = IsActiveViewportReceivingGamepad();
        const bool bPoints = bActiveReceives && Settings->bGamepadMovesPointer && !IsRebinding() && Gamepads.GetCombined().bConnected
            && GetActiveEffectiveMouseMode() == EMouseMode::Normal;
        FGamepadState Pad = Gamepads.GetCombined();
        CWorld* const Receiver = bActiveReceives && !IsRebinding() ? ActiveViewport->GetWorld() : nullptr;
        const bool bTypes = Receiver && Receiver->GetUIState() && Receiver->GetUIState()->Keyboard.TakePad(*Receiver, Pad, DeltaSeconds);
        const FGamepadState Rest = Pointer.Update(*this, bPoints && !bTypes ? ActiveViewport : nullptr, Pad, DeltaSeconds);
        for (FInputViewport* V : Viewports)
        {
            V->GetContext().SetGamepadState((bActiveReceives && V == ActiveViewport) ? Rest : Disconnected);
        }
        RawInput->SetGamepadState(Gamepads.GetCombined());
    }

    bool FInputViewportRegistry::BeginRebind(FName Action, int32 BindingIndex)
    {
        const SInputAction* Found = FInputActionMap::Get().FindAction(Action);
        if (Found == nullptr || BindingIndex < 0 || BindingIndex >= Found->Bindings.Num()
            || Found->Bindings[BindingIndex].Source != EInputAxisSource::Key)
        {
            return false;
        }
        RebindAction = Action;
        RebindIndex = BindingIndex;
        bRebindArmed = false;
        RebindConflict = FName();
        return true;
    }

    void FInputViewportRegistry::PollRebind()
    {
        if (RebindAction.IsNone())
        {
            return;
        }

        // The press that opened the capture, such as a menu click, can still read as pressed on the first frame.
        if (!bRebindArmed)
        {
            bRebindArmed = true;
            return;
        }

        FInputActionMap& Map = FInputActionMap::Get();
        const SInputAction* Action = Map.FindAction(RebindAction);
        const EKey PressedKey = RawInput->GetFirstPressedKey();
        if (Action == nullptr || RebindIndex >= Action->Bindings.Num() || PressedKey == EKey::Escape)
        {
            CancelRebind();
            return;
        }

        // A slot keeps its device class, so the keyboard column of a menu never ends up holding a pad button.
        const SKey& Current = Action->Bindings[RebindIndex].Key;
        SKey Captured;
        if (!Current.IsGamepad())
        {
            const EMouseKey PressedButton = RawInput->GetFirstPressedMouseButton();
            Captured = PressedKey != EKey::Num ? SKey(PressedKey) : PressedButton != EMouseKey::Num ? SKey(PressedButton) : SKey();
        }
        if (!Captured.IsValid() && !Current.IsKeyboard() && !Current.IsMouse())
        {
            const EGamepadButton PadButton = Gamepads.GetFirstPressedButton();
            Captured = PadButton != EGamepadButton::Num ? SKey(PadButton) : SKey();
        }
        if (!Captured.IsValid())
        {
            return;
        }

        const FName Rebound = RebindAction;
        CancelRebind();
        RebindConflict = Map.FindActionUsingKey(Captured, Rebound);
        CGameUserSettings::Get().SetBindingOverride(Rebound, RebindIndex, Captured);

        // Otherwise the held capture key reads as a fresh press of its new action on the next frame.
        for (FInputViewport* V : Viewports)
        {
            V->GetContext().ResetState();
        }
        RawInput->ResetState();
    }

    void FInputViewportRegistry::BeginFrame(double DeltaSeconds)
    {
        FeedGamepads((float)DeltaSeconds);
        PollRebind();

        // Evaluated once after the events pump, so every query sees one snapshot and edges fire once.
        const FInputActionMap& Map = FInputActionMap::Get();
        for (FInputViewport* V : Viewports)
        {
            Map.UpdateContext(V->GetContext(), (float)DeltaSeconds);
        }

        Map.UpdateContext(*RawInput, (float)DeltaSeconds);

        // Hover moves without any event the registry sees, so the cursor image follows it once a frame.
        ApplyActiveCursor();
        ApplyTextEntry();
    }

    void FInputViewportRegistry::EndFrame()
    {
        for (FInputViewport* V : Viewports)
        {
            V->GetContext().EndFrame();
        }

        RawInput->EndFrame();
        LateLookWorld = nullptr;
    }

    bool FInputViewportRegistry::PumpLateMouseLook()
    {
        LateLookWorld = nullptr;

        FWindow* Window = Windowing::TryGetPrimaryWindowHandle();
        const CWorld* World = ActiveViewport != nullptr ? ActiveViewport->GetWorld() : nullptr;
        const FResolvedSceneView* View = World != nullptr ? World->GetResolvedView() : nullptr;
        if (Window == nullptr || View == nullptr || View->MouseLookDegreesPerCount <= 0.0f || !IsActiveCursorCaptured())
        {
            return false;
        }

        // Only the primary window holds its events, so a viewport in a window of its own keeps the update's view.
        const void* NativeWindow = ActiveViewport->GetNativeWindowHandle();
        if (NativeWindow != nullptr && NativeWindow != Window->GetWindow())
        {
            return false;
        }

        Window->PumpLateMessages();
        LateLookWorld = World;
        return true;
    }

    FVector2 FInputViewportRegistry::GetLateMouseLook(const CWorld* World) const
    {
        if (World == nullptr || World != LateLookWorld)
        {
            return FVector2(0.0f);
        }
        return Windowing::GetPrimaryWindowHandle()->GetLateMouseDelta() * World->GetResolvedView()->MouseLookDegreesPerCount;
    }

    void FInputViewportRegistry::OnWindowFocusLost()
    {
        for (FInputViewport* V : Viewports)
        {
            V->GetContext().ResetState();
        }

        RawInput->ResetState();
        Gamepads.Reset();
        Pointer.Reset();
    }

    bool FInputViewportRegistry::OnEvent(FEvent& Event)
    {
        const bool bIsMouseEvent =
               Event.IsA<FMouseMovedEvent>()
            || Event.IsA<FMouseButtonPressedEvent>()
            || Event.IsA<FMouseButtonReleasedEvent>()
            || Event.IsA<FMouseScrolledEvent>();

        const bool bIsKeyEvent =
               Event.IsA<FKeyPressedEvent>()
            || Event.IsA<FKeyReleasedEvent>()
            || Event.IsA<FCharInputEvent>()
            || Event.IsA<FTextEditEvent>();

        if (Event.IsA<FTouchEvent>())
        {
            return RouteTouch(Event.As<FTouchEvent>());
        }
        if (!bIsMouseEvent && !bIsKeyEvent)
        {
            return false;
        }

        RawInput->OnEvent(Event);
        if (Event.IsA<FMouseMovedEvent>())
        {
            LastMouseWindowX = static_cast<int32>(Event.As<FMouseMovedEvent>().GetX());
            LastMouseWindowY = static_cast<int32>(Event.As<FMouseMovedEvent>().GetY());
        }

        FInputViewport* Target = bIsKeyEvent ? ActiveViewport : ResolveMouseTarget(Event);
        if (Target == nullptr)
        {
            return false;
        }
        if (Target->RouteEvent(Event))
        {
            return true;
        }

        // A key the game has bound is handled here, so it never reaches the console or the editor below.
        const bool bKeyPress = Event.IsA<FKeyPressedEvent>() || Event.IsA<FKeyReleasedEvent>();
        return bKeyPress && Target == ActiveViewport && IsGameOwningInput()
            && FInputActionMap::Get().IsKeyBound(SKey(static_cast<FKeyEvent&>(Event).GetKeyCode()), Target->GetContext());
    }

    bool FInputViewportRegistry::RouteTouch(FTouchEvent& Event)
    {
        const ETouchPhase Phase = Event.GetPhase();
        const bool bBegins = Phase == ETouchPhase::Began;
        const bool bUsed = ActiveViewport != nullptr && ActiveViewport->RouteEvent(Event);
        if (bBegins && !bUsed && !MouseFinger)
        {
            MouseFinger = Event.GetFinger();
        }
        if (MouseFinger != Event.GetFinger())
        {
            return bUsed;
        }

        const FVector2 Before = GetLastMousePosition();
        FMouseMovedEvent Move(Event.GetX(), Event.GetY(), bBegins ? 0.0f : Event.GetX() - Before.x, bBegins ? 0.0f : Event.GetY() - Before.y);
        OnEvent(Move);
        if (bBegins)
        {
            FMouseButtonPressedEvent Press(EMouseKey::ButtonLeft, Event.GetX(), Event.GetY());
            OnEvent(Press);
        }
        else if (Phase != ETouchPhase::Moved)
        {
            MouseFinger.Reset();
            FMouseButtonReleasedEvent Release(EMouseKey::ButtonLeft, Event.GetX(), Event.GetY());
            OnEvent(Release);
        }
        return true;
    }

    FInputViewport* FInputViewportRegistry::ResolveMouseTarget(FEvent& Event)
    {
        // Hover is meaningless under a disabled cursor, and only the active viewport's cursor is ever captured.
        const bool bCaptured = IsActiveCursorCaptured();
        FInputViewport* Target = bCaptured ? ActiveViewport
                               : MousePressViewport != nullptr ? MousePressViewport
                               : HoveredViewport != nullptr ? HoveredViewport
                               : ActiveViewport;

        if (Event.IsA<FMouseButtonPressedEvent>() && !bCaptured)
        {
            MousePressViewport = Target;
        }
        else if (Event.IsA<FMouseButtonReleasedEvent>())
        {
            bool bAnyButtonDown = false;
            for (uint32 Button = (uint32)EMouseKey::Button0; Button <= (uint32)EMouseKey::ButtonLast; ++Button)
            {
                bAnyButtonDown = bAnyButtonDown || RawInput->IsMouseButtonDownRaw((EMouseKey)Button);
            }
            MousePressViewport = bAnyButtonDown ? MousePressViewport : nullptr;
        }
        return Target;
    }

    void FInputViewportRegistry::ApplyActiveCursorMode()
    {
        void* const ActiveWindow = (ActiveViewport != nullptr) ? ActiveViewport->GetNativeWindowHandle() : nullptr;

        for (FInputViewport* V : Viewports)
        {
            void* const Window = V->GetNativeWindowHandle();
            if (Window == nullptr || Window == ActiveWindow)
            {
                continue;
            }
            ApplyCursorModeToWindow(Window, EMouseMode::Normal);
        }

        if (ActiveViewport != nullptr)
        {
            ApplyCursorModeToWindow(ActiveWindow, GetActiveEffectiveMouseMode());
        }
        ApplyActiveCursor();
    }

    EMouseMode FInputViewportRegistry::GetActiveEffectiveMouseMode() const
    {
        // A benchmark run is unattended, and a captured cursor would vanish from whoever is using the machine.
        if (ActiveViewport == nullptr || Benchmark::IsActive() || bDevOverlayCapturing)
        {
            return EMouseMode::Normal;
        }

        // Releasing focus shows the cursor without discarding the world's desired mode.
        const CWorld* ActiveWorld = ActiveViewport->GetWorld();
        if (ActiveWorld != nullptr && ActiveWorld->IsGameWorld() && !bGameInputFocused)
        {
            return EMouseMode::Normal;
        }
        return ActiveViewport->GetContext().GetMouseMode();
    }

    bool FInputViewportRegistry::IsActiveCursorCaptured() const
    {
        return GetActiveEffectiveMouseMode() == EMouseMode::Captured;
    }

    void FInputViewportRegistry::SetMouseMode(EMouseMode Mode, const CWorld* CallerWorld)
    {
        // Each player's script sets only its own window, so an inactive one cannot wipe the focused capture.
        FInputViewport* Target = FindViewportForWorld(CallerWorld);
        if (Target == nullptr)
        {
            Target = ActiveViewport;
        }
        if (Target == nullptr)
        {
            return;
        }
        Target->GetContext().SetMouseMode(Mode);
        ApplyActiveCursorMode();
    }

    void FInputViewportRegistry::SetMouseCursor(EMouseCursor Cursor, const CWorld* CallerWorld)
    {
        FInputViewport* Target = FindViewportForWorld(CallerWorld);
        if (Target == nullptr)
        {
            Target = ActiveViewport;
        }
        if (Target == nullptr)
        {
            return;
        }
        Target->GetContext().SetMouseCursor(Cursor);
        ApplyActiveCursor();
    }

    const FInputViewport* FInputViewportRegistry::GetGameCursorViewport() const
    {
        // Over the editor or a dev overlay, or with the cursor hidden or captured, the window keeps the editor's or the system's own.
        if (ActiveViewport == nullptr || !IsGameOwningInput())
        {
            return nullptr;
        }

        // The editor reports no hover while the game holds input, so the last mouse position decides it then.
        const bool bPointerOver = HoveredViewport == ActiveViewport
            || (HoveredViewport == nullptr && ActiveViewport->ContainsWindowPoint(LastMouseWindowX, LastMouseWindowY));
        if (!bPointerOver)
        {
            return nullptr;
        }
        return GetActiveEffectiveMouseMode() == EMouseMode::Normal ? ActiveViewport : nullptr;
    }

    void* FInputViewportRegistry::ResolveCursor(EMouseCursor Cursor)
    {
        const CUISettings* Settings = GetDefault<CUISettings>();
        if (const SHardwareCursor* Hardware = Settings != nullptr ? Settings->FindHardwareCursor(Cursor) : nullptr)
        {
            const FString Key = Format("{}#{},{}", Hardware->Image, Hardware->Hotspot.x, Hardware->Hotspot.y);
            void** Cached = HardwareCursorImages.Find(Key);
            if (Cached == nullptr)
            {
                const bool bProjectRelative = Hardware->Image[0] != '/' && Global::GEngine != nullptr;
                const FFixedString Path = bProjectRelative ? Paths::Combine(Global::GEngine->GetProjectPath(), Hardware->Image) : FFixedString(*Hardware->Image, Hardware->Image.Len());
                HardwareCursorImages.Emplace(Key, Windowing::CreateCursorFromImage(Path, Hardware->Hotspot));
                Cached = HardwareCursorImages.Find(Key);
            }
            if (Cached != nullptr && *Cached != nullptr)
            {
                return *Cached;
            }
        }

        const int32 Index = static_cast<int32>(Cursor);
        if (SystemCursors[Index] == nullptr)
        {
            SystemCursors[Index] = Windowing::CreateSystemCursor(ToSystemCursor(Cursor));
        }
        return SystemCursors[Index];
    }

    void FInputViewportRegistry::ApplyTextEntry()
    {
        FWindow* Window = Windowing::TryGetPrimaryWindowHandle();
        if (Window == nullptr)
        {
            return;
        }
        void* const Shown = ActiveViewport != nullptr ? ActiveViewport->GetNativeWindowHandle() : nullptr;
        const bool bGame = IsGameOwningInput() && (Shown == nullptr || Shown == Window->GetWindow());
        const TOptional<FVector4> Caret = bGame ? ActiveViewport->FindCaret() : TOptional<FVector4>();
        Window->SetTextEntry(Caret ? ETextEntry::Inline : bGame ? ETextEntry::Off : ETextEntry::System, Caret ? *Caret : FVector4(0.0f));
        Window->SetTakesTouch(bGame && GetActiveEffectiveMouseMode() == EMouseMode::Normal);
    }

    void FInputViewportRegistry::ApplyActiveCursor()
    {
        // Without a window there is no platform cursor to make, as in a headless run or a test.
        if (Windowing::TryGetPrimaryWindowHandle() == nullptr)
        {
            return;
        }

        const FInputViewport* Owner = GetGameCursorViewport();
        void* const Window = Owner != nullptr ? Owner->GetNativeWindowHandle() : nullptr;
        if (bGameCursorApplied && (Owner == nullptr || Window != AppliedCursorWindow))
        {
            Windowing::SetCursorForNativeWindow(AppliedCursorWindow, nullptr);
            bGameCursorApplied = false;
        }
        if (Owner == nullptr)
        {
            return;
        }

        // Set every frame rather than on change, since the editor's own UI may swap the cursor in the frame before it stands back.
        const EMouseCursor Chosen = Owner->GetContext().GetMouseCursor();
        FUIManager* UI = FUIManager::TryGet();
        Windowing::SetCursorForNativeWindow(Window, ResolveCursor(UI && Owner->GetWorld() ? UI->GetCursor(*Owner->GetWorld(), Chosen) : Chosen));
        AppliedCursorWindow = Window;
        bGameCursorApplied = true;
    }
}
