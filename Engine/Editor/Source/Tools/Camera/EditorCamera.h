#pragma once

#include "Core/Math/Math.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Templates/Optional.h"
#include "Tools/Gizmo/ViewGizmo.h"
#include "World/ECS/Entity.h"

namespace Lumina
{
    class CViewportCameraSettings;
    class CWorld;
    class FInputContext;
    class FInputViewport;
    struct FVisualizerView;
    struct SAABB;
    struct STransformComponent;
}

namespace Lumina
{
    enum class EEditorCameraMode : uint8
    {
        Free,
        Orbit,
    };

    // The camera a tool's viewport is seen through, flown freely or turned around a target.
    class EDITOR_API FEditorCamera
    {
    public:

        // The range the mouse wheel moves the speed scale through while the view is being turned.
        static constexpr float kMinSpeedScale = 0.2f;
        static constexpr float kMaxSpeedScale = 100.0f;

        // The viewport it is seen through, as of this frame.
        struct FViewportInput
        {
            FInputViewport* Viewport = nullptr;
            bool            bFocused = false;
            bool            bHovered = false;
            bool            bViewGizmoOwnsMouse = false;
        };

        // Both belong to the tool, which swaps them when its world changes.
        FEditorCamera(const TStrongObjectPtr<CWorld>& InWorld, const ECS::FEntity& InEntity) : World(InWorld), Entity(InEntity) {}
        LE_NO_COPYMOVE(FEditorCamera);

        void Tick(double DeltaTime, const FViewportInput& Input);

        // For a viewport going away mid gesture, which nothing else would give the cursor back for.
        void ReleaseMouse(FInputViewport* Viewport);

        // Hides and locks the cursor to Viewport while it drags a camera, or gives it back.
        static void CaptureMouse(FInputViewport* Viewport, bool bCaptured);

        NODISCARD EEditorCameraMode GetMode() const { return Mode; }
        NODISCARD bool IsOrbiting() const { return Mode == EEditorCameraMode::Orbit; }
        void SetMode(EEditorCameraMode NewMode);
        void DrawModeSelector(float ItemWidth = 95.0f);

        NODISCARD bool IsOrthographic() const { return bOrthographic; }
        void SetOrthographic(bool bInOrthographic);

        // How far ahead the point is that the view turns and zooms around.
        NODISCARD float GetViewDistance() const;

        void SetOrbitTarget(const FVector3& Target, float Distance = -1.0f);

        // Orbits the middle of Bounds from where all of it is in view.
        void FrameOrbit(const SAABB& Bounds);

        // How far back a ball of this radius fits the view with some room around it.
        NODISCARD float GetFramingDistance(float Radius) const;

        void ResetOrbitPan();

        // The point a free camera turns around, until something is focused.
        void SetFreePivot(const FVector3& Point) { FreePivot = Point; }

        void MoveBy(const FVector3& Delta);

        // Glides over, unless the user takes the camera on the way.
        void FocusOn(const FVector3& Point);
        void FlyTo(const FVector3& Location, const FQuat& Rotation);
        void JumpTo(const FVector3& Location, const FQuat& Rotation);
        NODISCARD bool IsGliding() const { return Glide.bActive; }

        // A look, pan or orbit has the cursor.
        NODISCARD bool HasMouse() const { return Mouse.bCaptured; }

        // The left button is moving the camera, so it is not a click for the viewport.
        NODISCARD bool IsLeftDragging() const { return Mouse.bLeftDragging; }

        // Alt and left turns the view, except over a gizmo that wants the press.
        NODISCARD bool IsGizmoHovered() const { return Mouse.bGizmoHovered; }
        void SetGizmoHovered(bool bHovered) { Mouse.bGizmoHovered = bHovered; }

        void UpdateViewGizmo(FViewGizmo& Gizmo, const ImVec2& TopRight, const FVisualizerView& View);

        float   Speed = 50.0f;
        float   SpeedScale = 1.0f;

    private:

        // What the mouse and keys ask for this frame, resolved once and read by each mode.
        struct FGestures
        {
            bool   bLook = false;
            bool   bPan = false;
            bool   bOrbit = false;
            double WheelDelta = 0.0;

            NODISCARD bool IsAny() const { return bLook || bPan || bOrbit; }
        };

        struct FMouseState
        {
            bool   bCaptured = false;

            // A right press is the context-menu tap until the pointer travels, since capturing on press hides the release.
            bool   bRightArmed = false;
            float  RightTravel = 0.0f;

            // A press with no camera modifier belongs to selection and the gizmo until it is released.
            bool   bLeftWasDown = false;
            bool   bLeftBlocked = false;
            bool   bLeftDragging = false;
            bool   bGizmoHovered = false;
        };

        // Where the camera is headed, or in orbit mode where its target is.
        struct FGlide
        {
            bool     bActive = false;
            FVector3 Location = FVector3(0.0f);
            FQuat    Rotation = FQuat(1.0f, 0.0f, 0.0f, 0.0f);
        };

        NODISCARD bool HasEntity() const;
        NODISCARD const STransformComponent& ReadTransform() const;
        NODISCARD FOrbitView GetFreeView(float Distance) const;
        NODISCARD float GetFreePivotDistance() const;
        void Place(const FOrbitView& View);

        FGestures ResolveGestures(const FInputContext& Raw, const CViewportCameraSettings& Settings, const FViewportInput& Input, bool bAllowInput);
        void TickGlide(const FGestures& Gestures, double DeltaTime);
        void TickFree(const FGestures& Gestures, const FInputContext& Raw, const CViewportCameraSettings& Settings, double DeltaTime);
        void TickFreeTumble(const FInputContext& Raw, const CViewportCameraSettings& Settings);
        void TickOrbit(const FGestures& Gestures, const FInputContext& Raw, const CViewportCameraSettings& Settings);

        const TStrongObjectPtr<CWorld>& World;
        const ECS::FEntity&             Entity;

        EEditorCameraMode       Mode = EEditorCameraMode::Free;
        FVector3                Velocity = FVector3(0.0f);
        FMouseState             Mouse;
        FGlide                  Glide;

        // A pan moves the target, and ResetOrbitPan returns it to OrbitAnchor.
        FOrbitView              Orbit = { .Distance = 5.0f, .Pitch = -15.0f };
        FVector3                OrbitAnchor = FVector3(0.0f);

        // Held for the whole of an Alt and left drag, since recomputing it each frame crawls toward the camera.
        TOptional<FOrbitView>   Tumble;
        bool                    bTumbling = false;
        TOptional<FVector3>     FreePivot;

        // What the view gizmo steers in free mode, held from when it takes over until it lets go.
        FOrbitView              GizmoView;

        // The width is rebuilt from the view distance each frame, so toggling keeps the framing at the pivot.
        bool                    bOrthographic = false;
        float                   FreeOrthoDistance = 10.0f;
    };
}
