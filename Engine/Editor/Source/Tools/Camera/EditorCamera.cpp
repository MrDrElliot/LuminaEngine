#include "EditorCamera.h"

#include "Containers/Algorithm.h"
#include "Core/Math/AABB.h"
#include "Input/InputContext.h"
#include "Input/InputViewport.h"
#include "Settings/EditorSettings.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "UI/Tools/EditorTool.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        constexpr float kGlideRate = 12.0f;
        constexpr float kGlideArrival = 1e-3f;
        constexpr float kDefaultPivotDistance = 10.0f;

        FVector2 GetMouseDelta(const FInputContext& Raw)
        {
            return FVector2(static_cast<float>(Raw.GetMouseDeltaX()), static_cast<float>(Raw.GetMouseDeltaY()));
        }

        // Shared by every way of orbiting, so they all turn the view alike.
        FVector2 GetOrbitDegreesPerPixel(const CViewportCameraSettings& Settings)
        {
            return FVector2(Settings.bInvertOrbitX ? -1.0f : 1.0f, Settings.bInvertOrbitY ? -1.0f : 1.0f) * Settings.OrbitSensitivity;
        }

        // Scaled by how far off the view's target is, so a pan stays sane at any working scale.
        FVector3 GetPanDelta(const FInputContext& Raw, const CViewportCameraSettings& Settings, const STransformComponent& Transform, float Distance)
        {
            const FVector2 Signs(Settings.bInvertPanX ? -1.0f : 1.0f, Settings.bInvertPanY ? 1.0f : -1.0f);
            const FVector2 Pan = GetMouseDelta(Raw) * Signs * (Distance * Settings.PanSensitivity);
            return Transform.GetRight() * Pan.x + Transform.GetUp() * Pan.y;
        }

        float ZoomBy(float Distance, double WheelDelta, const CViewportCameraSettings& Settings)
        {
            return Math::Max(Distance - static_cast<float>(WheelDelta) * Settings.ZoomStep * Distance, FOrbitView::kMinDistance);
        }

        // A fly key held with the right button is camera intent, so the look arms without waiting for the pointer to travel.
        bool IsAnyFlyKeyDown()
        {
            constexpr ImGuiKey FlyKeys[] = { ImGuiKey_W, ImGuiKey_A, ImGuiKey_S, ImGuiKey_D, ImGuiKey_Q, ImGuiKey_E };
            return Algo::AnyOf(FlyKeys, [](ImGuiKey Key) { return ImGui::IsKeyDown(Key); });
        }

        FVector3 GetFlyDirection(const STransformComponent& Transform)
        {
            // Q and E rise along world vertical, since the camera's up makes a pitched view slide forward.
            const FVector3 WorldUp(0.0f, 1.0f, 0.0f);
            const FVector3 Forward = Transform.GetForward();
            const FVector3 Right   = Transform.GetRight();
            const struct { ImGuiKey Key; FVector3 Direction; } FlyKeys[] =
            {
                { ImGuiKey_W, Forward }, { ImGuiKey_S, -Forward },
                { ImGuiKey_D, Right },   { ImGuiKey_A, -Right },
                { ImGuiKey_E, WorldUp }, { ImGuiKey_Q, -WorldUp },
            };

            FVector3 Sum(0.0f);
            for (const auto& [Key, Direction] : FlyKeys)
            {
                Sum += ImGui::IsKeyDown(Key) ? Direction : FVector3(0.0f);
            }
            return Math::Length(Sum) > 0.0f ? Math::Normalize(Sum) : Sum;
        }
    }

    bool FEditorCamera::HasEntity() const
    {
        return World != nullptr && World->IsValidEntity(Entity) && World->HasComponent<STransformComponent>(Entity);
    }

    const STransformComponent& FEditorCamera::ReadTransform() const
    {
        return World->GetComponent<ECS::Read<STransformComponent>>(Entity);
    }

    FOrbitView FEditorCamera::GetFreeView(float Distance) const
    {
        const STransformComponent& Transform = ReadTransform();
        return FOrbitView::FromCamera(Transform.GetLocation(), Transform.GetRotation(), Distance);
    }

    void FEditorCamera::Place(const FOrbitView& View)
    {
        if (HasEntity())
        {
            STransformComponent& Transform = World->GetComponent<STransformComponent>(Entity);
            Transform.SetLocation(View.GetLocation());
            Transform.SetRotation(View.GetRotation());
        }
    }

    void FEditorCamera::SetMode(EEditorCameraMode NewMode)
    {
        if (Mode == NewMode)
        {
            return;
        }

        Mode = NewMode;
        Velocity = FVector3(0.0f);
        Glide.bActive = false;

        // Taken from where the camera is, so the first frame doesn't snap.
        if (IsOrbiting() && HasEntity())
        {
            const STransformComponent& Transform = ReadTransform();
            Orbit = FOrbitView::Around(Orbit.Target, Transform.GetLocation(), Transform.GetRotation());
            Place(Orbit);
        }
    }

    void FEditorCamera::SetOrthographic(bool bInOrthographic)
    {
        // Seeded before the flag flips, so ortho framing picks up where perspective left off.
        if (bInOrthographic && !bOrthographic && !IsOrbiting())
        {
            FreeOrthoDistance = GetViewDistance();
        }
        bOrthographic = bInOrthographic;

        // The viewport rebuilds the projection as it draws, so one that isn't drawing would keep a stale one.
        if (!bOrthographic && World != nullptr && World->IsValidEntity(Entity))
        {
            if (SCameraComponent* Lens = World->TryGetComponent<SCameraComponent>(Entity))
            {
                Lens->SetPerspectiveProjection();
            }
        }
    }

    float FEditorCamera::GetViewDistance() const
    {
        const float Distance = IsOrbiting() ? Orbit.Distance : bOrthographic ? FreeOrthoDistance : GetFreePivotDistance();
        return Math::Max(Distance, FOrbitView::kMinDistance);
    }

    float FEditorCamera::GetFreePivotDistance() const
    {
        const float Distance = FreePivot.IsSet() && HasEntity() ? Math::Distance(ReadTransform().GetLocation(), *FreePivot) : 0.0f;
        return Distance > 0.1f ? Distance : kDefaultPivotDistance;
    }

    void FEditorCamera::SetOrbitTarget(const FVector3& Target, float Distance)
    {
        Orbit.Target = Target;
        OrbitAnchor  = Target;
        if (Distance > 0.0f)
        {
            Orbit.Distance = Distance;
        }
        if (IsOrbiting())
        {
            Place(Orbit);
        }
    }

    void FEditorCamera::FrameOrbit(const SAABB& Bounds)
    {
        // First, since entering the mode takes the distance from where the camera is.
        SetMode(EEditorCameraMode::Orbit);
        SetOrbitTarget(Bounds.GetCenter(), Math::Max(GetFramingDistance(Math::Length(Bounds.GetSize()) * 0.5f), FOrbitView::kMinDistance));
    }

    float FEditorCamera::GetFramingDistance(float Radius) const
    {
        constexpr float kRoom = 1.5f;
        const float HalfFov = Math::Radians(World->GetComponent<ECS::Read<SCameraComponent>>(Entity).GetFOV() * 0.5f);
        return Radius * kRoom / Math::Tan(Math::Max(HalfFov, Math::Radians(1.0f)));
    }

    void FEditorCamera::ResetOrbitPan()
    {
        Orbit.Target = OrbitAnchor;
        if (IsOrbiting())
        {
            Place(Orbit);
        }
    }

    void FEditorCamera::MoveBy(const FVector3& Delta)
    {
        if (!HasEntity())
        {
            return;
        }

        Glide.bActive = false;
        if (IsOrbiting())
        {
            // The anchor rides along too, so Reset Pan returns to the dragged object rather than where the drag began.
            OrbitAnchor += Delta;
            Orbit.Target += Delta;
            Place(Orbit);
            return;
        }

        World->GetComponent<STransformComponent>(Entity).AddLocation(Delta);
    }

    void FEditorCamera::FocusOn(const FVector3& Point)
    {
        if (!HasEntity())
        {
            return;
        }

        SetFreePivot(Point);
        if (IsOrbiting())
        {
            OrbitAnchor = Point;
            Glide = { .bActive = true, .Location = Point };
            return;
        }

        FOrbitView Focused = GetFreeView(kDefaultPivotDistance);
        Focused.Target = Point;
        Glide = { .bActive = true, .Location = Focused.GetLocation(), .Rotation = Focused.GetRotation() };
    }

    void FEditorCamera::FlyTo(const FVector3& Location, const FQuat& Rotation)
    {
        // Orbit derives the camera from its angles and distance, so it would overwrite the placement.
        SetMode(EEditorCameraMode::Free);
        Glide = { .bActive = true, .Location = Location, .Rotation = Rotation };
    }

    void FEditorCamera::JumpTo(const FVector3& Location, const FQuat& Rotation)
    {
        FlyTo(Location, Rotation);
        Glide.bActive = false;
        Velocity = FVector3(0.0f);
        if (HasEntity())
        {
            STransformComponent& Transform = World->GetComponent<STransformComponent>(Entity);
            Transform.SetLocation(Location);
            Transform.SetRotation(Rotation);
        }
    }

    void FEditorCamera::CaptureMouse(FInputViewport* Viewport, bool bCaptured)
    {
        if (Viewport == nullptr)
        {
            return;
        }
        Viewport->GetContext().SetMouseMode(bCaptured ? EMouseMode::Captured : EMouseMode::Normal);
        FInputViewportRegistry::Get().ApplyActiveCursorMode();
        SyncImGuiInputFlags();
    }

    void FEditorCamera::ReleaseMouse(FInputViewport* Viewport)
    {
        if (Mouse.bCaptured)
        {
            Mouse.bCaptured = false;
            CaptureMouse(Viewport, false);
        }
    }

    void FEditorCamera::Tick(double DeltaTime, const FViewportInput& Input)
    {
        // Cleared first, so an early out never leaves the drag latched for later readers.
        Mouse.bLeftDragging = false;
        if (!HasEntity())
        {
            return;
        }

        const bool bAllowInput = Input.Viewport != nullptr && Input.bFocused && !ImGui::GetIO().WantTextInput;
        const FInputContext& Raw = FInputViewportRegistry::Get().GetRawInput();
        const CViewportCameraSettings& Settings = *GetDefault<CViewportCameraSettings>();

        const FGestures Gestures = ResolveGestures(Raw, Settings, Input, bAllowInput);
        TickGlide(Gestures, DeltaTime);

        // Fly look turns by plain yaw and pitch, the one motion the renderer can run ahead with.
        const bool bFlyLook = !IsOrbiting() && Gestures.bLook && !Glide.bActive;
        World->GetComponent<SCameraComponent>(Entity).MouseLookDegreesPerCount = bFlyLook ? Settings.LookSensitivity : 0.0f;

        if (IsOrbiting())
        {
            TickOrbit(Gestures, Raw, Settings);
        }
        else if (bAllowInput && !Glide.bActive)
        {
            TickFree(Gestures, Raw, Settings, DeltaTime);
        }
    }

    FEditorCamera::FGestures FEditorCamera::ResolveGestures(const FInputContext& Raw, const CViewportCameraSettings& Settings, const FViewportInput& Input, bool bAllowInput)
    {
        // Alt is read from ImGui like the other keyboard state, while the mouse comes from the raw context.
        const bool bAltDown    = ImGui::GetIO().KeyAlt;
        const bool bLeftDown   = bAllowInput && Raw.IsMouseButtonDown(EMouseKey::ButtonLeft);
        const bool bRightDown  = bAllowInput && Raw.IsMouseButtonDown(EMouseKey::ButtonRight);
        const bool bMiddleDown = bAllowInput && Raw.IsMouseButtonDown(EMouseKey::ButtonMiddle);

        // The wheel needs a stricter gate than the buttons, counting once a capture is underway or on its first held frame.
        FGestures Gestures;
        Gestures.WheelDelta = bAllowInput && (Input.bHovered || Mouse.bCaptured || bRightDown) ? Raw.GetMouseZ() : 0.0;

        // Latched out until release, so adding Alt mid-gizmo-drag cannot also start a camera gesture.
        if (!bLeftDown)
        {
            Mouse.bLeftBlocked = false;
        }
        else if (!Mouse.bLeftWasDown)
        {
            Mouse.bLeftBlocked = bAltDown ? Mouse.bGizmoHovered || Input.bViewGizmoOwnsMouse : !bRightDown;
        }
        Mouse.bLeftWasDown = bLeftDown;

        // Pixels accumulate rather than measuring from the press point, so a slow drift still arms.
        if (!bRightDown)
        {
            Mouse.bRightArmed = false;
            Mouse.RightTravel = 0.0f;
        }
        else if (!Mouse.bRightArmed)
        {
            const FVector2 Moved = GetMouseDelta(Raw);
            Mouse.RightTravel += Math::Abs(Moved.x) + Math::Abs(Moved.y);

            // Clamped under ImGui's 15px tap threshold, so a gesture can never both arm the camera and read as a tap.
            Mouse.bRightArmed = Mouse.RightTravel >= Settings.LookArmThreshold || IsAnyFlyKeyDown() || Gestures.WheelDelta != 0.0;
        }

        // Each pan chord is enabled per camera mode in the settings. Both buttons held must pan only, never pan and look at once.
        const bool bLeftGesture = bLeftDown && !Mouse.bLeftBlocked;
        Gestures.bPan = (bMiddleDown && CViewportCameraSettings::PansIn(Settings.MiddleMousePans, IsOrbiting()))
                     || (bLeftGesture && bRightDown && CViewportCameraSettings::PansIn(Settings.RightLeftMousePans, IsOrbiting()));
        // Not under a held RMB, so with RMB + LMB panning off, Alt+LMB during a look is ignored rather than tumbling on top of it.
        Gestures.bOrbit = bLeftGesture && bAltDown && !bRightDown && !Gestures.bPan;
        // A pan is never a tap, so it engages immediately; RMB alone waits to arm.
        Gestures.bLook = bRightDown && Mouse.bRightArmed && !Gestures.bPan;

        Mouse.bLeftDragging = Gestures.bPan || Gestures.bOrbit;
        bTumbling = bTumbling && Gestures.bOrbit;

        if (Gestures.IsAny())
        {
            FInputViewportRegistry::Get().SetActiveViewport(Input.Viewport);
        }
        if (Gestures.IsAny() != Mouse.bCaptured)
        {
            Mouse.bCaptured = Gestures.IsAny();
            CaptureMouse(Input.Viewport, Mouse.bCaptured);
        }
        return Gestures;
    }

    void FEditorCamera::TickGlide(const FGestures& Gestures, double DeltaTime)
    {
        // Any gesture or wheel notch lets the user take over mid-flight, and fly keys only count under a held gesture.
        if (Gestures.IsAny() || Gestures.WheelDelta != 0.0)
        {
            Glide.bActive = false;
        }
        if (!Glide.bActive)
        {
            return;
        }

        const float Alpha = 1.0f - std::exp(-kGlideRate * static_cast<float>(DeltaTime));
        const auto Approach = [this, Alpha](const FVector3& From)
        {
            const FVector3 Next = Math::Mix(From, Glide.Location, Alpha);
            Glide.bActive = Math::Distance(Next, Glide.Location) >= kGlideArrival;
            return Glide.bActive ? Next : Glide.Location;
        };

        if (IsOrbiting())
        {
            Orbit.Target = Approach(Orbit.Target);
            return;
        }

        STransformComponent& Transform = World->GetComponent<STransformComponent>(Entity);
        Transform.SetLocation(Approach(Transform.GetLocation()));
        Transform.SetRotation(Glide.bActive ? Math::Slerp(Transform.GetRotation(), Glide.Rotation, Alpha) : Glide.Rotation);
    }

    void FEditorCamera::TickFree(const FGestures& Gestures, const FInputContext& Raw, const CViewportCameraSettings& Settings, double DeltaTime)
    {
        // Nothing to fly into under a parallel projection, so the wheel drives zoom distance instead.
        if (bOrthographic && Gestures.WheelDelta != 0.0)
        {
            FreeOrthoDistance = ZoomBy(FreeOrthoDistance, Gestures.WheelDelta, Settings);
        }
        if (Gestures.bOrbit)
        {
            TickFreeTumble(Raw, Settings);
            return;
        }

        const float Seconds = static_cast<float>(DeltaTime);
        STransformComponent& Transform = World->GetComponent<STransformComponent>(Entity);
        if (Gestures.bLook || Gestures.bPan)
        {
            const float FlySpeed = Speed * Settings.FlySpeedMultiplier * (ImGui::GetIO().KeyShift ? Settings.FastMoveMultiplier : 1.0f);
            Velocity += GetFlyDirection(Transform) * (FlySpeed * Seconds);
        }

        // Analytic decay; explicit Euler (v -= v*Drag*dt) flips sign below 10 FPS and stutters.
        constexpr float Drag = 10.0f;
        Velocity *= std::exp(-Drag * Seconds);

        FVector3 Moved = Velocity * Seconds * SpeedScale;
        if (Gestures.bPan)
        {
            const float Distance = Tumble.IsSet() ? Tumble->Distance : kDefaultPivotDistance * SpeedScale;
            Moved += GetPanDelta(Raw, Settings, Transform, Distance);
        }
        Transform.AddLocation(Moved);

        if (Gestures.bLook)
        {
            Transform.SetRotation(AddMouseLook(Transform.GetRotation(), GetMouseDelta(Raw) * Settings.LookSensitivity));

            // In ortho the wheel is already spoken for as zoom.
            if (!bOrthographic)
            {
                // A ratio per notch, so a notch back always undoes a notch forward and the scale can never cross zero.
                const float Step = Math::Max(Settings.SpeedScaleStep, 1.01f);
                SpeedScale = Math::Clamp(SpeedScale * Math::Pow(Step, static_cast<float>(Gestures.WheelDelta)), kMinSpeedScale, kMaxSpeedScale);
            }
        }
    }

    void FEditorCamera::TickFreeTumble(const FInputContext& Raw, const CViewportCameraSettings& Settings)
    {
        if (!bTumbling)
        {
            bTumbling = true;
            Tumble    = GetFreeView(GetFreePivotDistance());
            Velocity  = FVector3(0.0f);
        }
        Tumble->Turn(GetOrbitDegreesPerPixel(Settings) * GetMouseDelta(Raw));
        Place(*Tumble);
    }

    void FEditorCamera::TickOrbit(const FGestures& Gestures, const FInputContext& Raw, const CViewportCameraSettings& Settings)
    {
        // Alt+LMB drives the same yaw/pitch as RMB, so the tumble is identical in both modes.
        if (Gestures.bLook || Gestures.bOrbit)
        {
            Orbit.Turn(GetOrbitDegreesPerPixel(Settings) * GetMouseDelta(Raw));
        }
        if (Gestures.bPan)
        {
            Orbit.Target += GetPanDelta(Raw, Settings, ReadTransform(), Orbit.Distance);
        }
        if (Gestures.WheelDelta != 0.0)
        {
            Orbit.Distance = ZoomBy(Orbit.Distance, Gestures.WheelDelta, Settings);
        }
        Place(Orbit);
    }

    void FEditorCamera::UpdateViewGizmo(FViewGizmo& Gizmo, const ImVec2& TopRight, const FVisualizerView& View)
    {
        // Any other camera gesture takes over from a turn to an axis still under way.
        if (Mouse.bCaptured || Glide.bActive)
        {
            Gizmo.StopSnap();
        }

        if (!IsOrbiting() && !Gizmo.IsSteering())
        {
            GizmoView = GetFreeView(GetFreePivotDistance());
        }
        FOrbitView& Steered = IsOrbiting() ? Orbit : GizmoView;
        const float DistanceBefore = Steered.Distance;

        const FViewGizmo::FMouseScale PerPixel =
        {
            .OrbitDegrees = GetOrbitDegreesPerPixel(*GetDefault<CViewportCameraSettings>()),
            .PanDistance  = View.WorldPerPixelAt(View.CameraLocation + View.CameraForward * Steered.Distance),
        };

        bool bWantsOrthographic = bOrthographic;
        const bool bSteering = Gizmo.Update(TopRight, PerPixel, Steered, bWantsOrthographic);
        if (bWantsOrthographic != bOrthographic)
        {
            SetOrthographic(bWantsOrthographic);
        }
        if (!bSteering)
        {
            return;
        }

        Glide.bActive = false;
        Velocity = FVector3(0.0f);

        // Moving closer changes nothing under a parallel projection, so in free mode zooming narrows the view instead.
        if (!IsOrbiting() && bOrthographic)
        {
            FreeOrthoDistance = Math::Max(FreeOrthoDistance * Steered.Distance / DistanceBefore, FOrbitView::kMinDistance);
            Steered.Distance = DistanceBefore;
        }
        Place(Steered);
    }

    void FEditorCamera::DrawModeSelector(float ItemWidth)
    {
        ImGui::PushItemWidth(ItemWidth);
        if (ImGui::BeginCombo("##CameraMode", IsOrbiting() ? "Orbit" : "Free", ImGuiComboFlags_HeightLarge))
        {
            if (ImGui::Selectable("Free", !IsOrbiting()))
            {
                SetMode(EEditorCameraMode::Free);
            }
            if (ImGui::Selectable("Orbit", IsOrbiting()))
            {
                SetMode(EEditorCameraMode::Orbit);
            }
            ImGui::EndCombo();
        }
        ImGui::PopItemWidth();

        // Only meaningful in orbit mode once a middle drag has moved the target off its anchor.
        if (IsOrbiting())
        {
            ImGui::SameLine();
            ImGui::BeginDisabled(Math::Distance(Orbit.Target, OrbitAnchor) <= 1e-4f);
            if (ImGui::Button(LE_ICON_HOME "##ResetPan"))
            {
                ResetOrbitPan();
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip("Reset Pan (return to anchor)");
            }
        }
    }
}
