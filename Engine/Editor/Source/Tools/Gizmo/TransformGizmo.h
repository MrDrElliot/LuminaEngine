#pragma once

#include "Lumina.h"
#include "Core/Math/Math.h"
#include "Core/Math/Transform.h"

#define USE_IMGUI_API
#include <imgui.h>

namespace Lumina
{
    struct FVisualizerView;

    enum class EGizmoOperation : uint8
    {
        Translate,
        Rotate,
        Scale,
    };

    enum class EGizmoSpace : uint8
    {
        World,
        Local,
    };

    NODISCARD EDITOR_API const char* ToString(EGizmoOperation Operation);
    NODISCARD EDITOR_API EGizmoOperation NextGizmoOperation(EGizmoOperation Operation);

    struct EDITOR_API FGizmoSettings
    {
        EGizmoOperation Operation = EGizmoOperation::Translate;
        EGizmoSpace     Space = EGizmoSpace::World;

        bool  bSnap = false;
        float TranslateStep = 0.1f;
        float RotateStepDegrees = 5.0f;
        float ScaleStep = 0.1f;

        void ToggleSpace() { Space = Space == EGizmoSpace::World ? EGizmoSpace::Local : EGizmoSpace::World; }
    };

    // An axis is a ring while rotating, and Center is the view plane, the view ring or all three scales at once.
    enum class EGizmoHandle : uint8
    {
        AxisX,
        AxisY,
        AxisZ,
        PlaneX,
        PlaneY,
        PlaneZ,
        Center,
        None,
    };

    enum class EGizmoPhase : uint8
    {
        Idle,
        Began,
        Dragged,
        Ended,
        Canceled,
    };

    // Everything a drag has done since it began, so posing from the start each frame never drifts.
    struct EDITOR_API FGizmoDelta
    {
        EGizmoOperation Operation = EGizmoOperation::Translate;
        EGizmoSpace     Space = EGizmoSpace::World;

        // The target as it was grabbed.
        FTransform Start;

        // Translation and Rotation are in world space, and Scale is along the target's own axes.
        FVector3 Translation = FVector3(0.0f);
        FQuat    Rotation = FQuat::Identity();
        FVector3 Scale = FVector3(1.0f);

        NODISCARD bool IsIdentity() const;

        // Where the target is now.
        NODISCARD FTransform Applied() const;

        // A scale no smaller than an axis can come back from, keeping its sign.
        static constexpr float kMinScale = 0.001f;
    };

    // Move, turn and scale handles for one view, which each view owns so none sees another's hover or drag.
    class EDITOR_API FTransformGizmo
    {
    public:

        // Runs one frame of hover, press, drag and release inside the window showing View. CameraRide is how far the camera has traveled with the drag.
        EGizmoPhase Update(const FVisualizerView& View, const FTransform& Target, const FGizmoSettings& Settings, bool bInEnabled, const FVector3& CameraRide = FVector3(0.0f));

        void Draw(ImDrawList& DrawList, const FVisualizerView& View, const FTransform& Target) const;

        // Drops a drag without reporting its end, for an owner that closed the edit itself.
        void Reset() { *this = FTransformGizmo(); }

        NODISCARD bool IsDragging() const { return Active != EGizmoHandle::None; }
        NODISCARD bool IsHovered() const { return Hovered != EGizmoHandle::None && OwnsMouse(); }

        // False once a frame goes by without an update, so a gizmo that is no longer shown never holds on to clicks.
        NODISCARD bool OwnsMouse() const;

        // From a cancel until the buttons held for it have been let go, which must not count as a click on anything.
        NODISCARD bool IsAwaitingRelease() const { return bAwaitingRelease; }

        NODISCARD EGizmoHandle GetHandle() const { return IsDragging() ? Active : Hovered; }
        NODISCARD const FGizmoDelta& GetDelta() const { return Delta; }

    private:

        void Grab(const FVisualizerView& View, const FTransform& Target, FVector2 Mouse);
        void Solve(const FVisualizerView& View, FVector2 Mouse, const FVector3& CameraRide);
        void SolveTranslation(const FVisualizerView& View, FVector2 Mouse, const FVector3& Anchor);
        void SolveRotation(const FVisualizerView& View, FVector2 Mouse, const FVector3& Anchor);
        void SolveScale(const FVisualizerView& View, FVector2 Mouse, const FVector3& Anchor);

        void DrawDragGuides(ImDrawList& DrawList, const FVisualizerView& View, const FTransform& Target) const;

        EGizmoHandle   Hovered = EGizmoHandle::None;
        EGizmoHandle   Active = EGizmoHandle::None;
        FGizmoSettings Current;
        FGizmoDelta    Delta;

        // The axes the handles lie along, held still for the length of a drag.
        FQuat Axes = FQuat::Identity();

        // World length of an axis when the drag began, so the drag keeps its scale while the camera moves.
        float GrabLength = 1.0f;

        // The world direction an axis or plane drag measures along, or the axis a turn goes around.
        FVector3 DragAxis = FVector3(0.0f);
        float    GrabDistance = 0.0f;
        FVector3 GrabOffset = FVector3(0.0f);
        FVector2 GrabMouse = FVector2(0.0f);

        // A turn is summed from small steps, so it passes half and full circles without wrapping.
        FVector3 TurnZero = FVector3(0.0f);
        float    LastAngle = 0.0f;
        float    TurnedRadians = 0.0f;

        // Set for an edge-on ring and for uniform scale, which follow the cursor along one direction of the screen.
        bool     bAlongScreen = false;
        FVector2 ScreenDirection = FVector2(0.0f);
        float    ScreenPixels = 1.0f;

        bool  bEnabled = true;
        bool  bAwaitingRelease = false;
        int32 MouseOwnedFrame = -2;
    };
}
