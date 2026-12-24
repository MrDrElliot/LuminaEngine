#pragma once

#define USE_IMGUI_API
#include <imgui.h>

#include "Containers/Name.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "Tools/Gizmo/TransformGizmo.h"

namespace Lumina
{
    class CWorld;

    // Which dimension a draggable dot owns, shared by the mesh collision and physics asset editors.
    enum class EShapeHandle : uint8
    {
        None,
        Radius,
        HalfHeight,
        ExtentX,
        ExtentY,
        ExtentZ,
        SwingLimit1,
        SwingLimit2,
        TwistLimit,
        SoftSwing,
        SoftTwist,
    };

    /** One draggable dot. Dragging measures along Axis from Anchor, and that distance becomes the dimension. */
    struct FShapeHandle
    {
        EShapeHandle Type = EShapeHandle::None;
        FVector3     Position;
        FVector3     Axis;
        FVector3     Anchor;
    };

    /** Drag state the shared viewport tick owns, held by whichever editor is driving it. */
    struct FShapeHandleState
    {
        FTransformGizmo Gizmo;
        EShapeHandle    ActiveHandle = EShapeHandle::None;
        bool            bGizmoTransactionOpen = false;
        bool            bHandleTransactionOpen = false;
    };

    /** Everything about this frame's viewport that the shared tick reads. */
    struct FShapeHandleFrame
    {
        FVisualizerView View;
        EGizmoOperation GizmoOperation = EGizmoOperation::Translate;
        bool            bViewportHovered = false;
        bool            bSuppressClicks = false;
        bool            bHasGizmoTarget = false;
    };

    /** What an editor supplies so the shared tick can gizmo, resize and pick its shapes. */
    class IShapeHandleHost
    {
    public:

        virtual ~IShapeHandleHost() = default;

        virtual FTransform GetGizmoPose() = 0;
        virtual void       ApplyGizmoPose(const FTransform& Pose) = 0;

        virtual void GatherShapeHandles(TVector<FShapeHandle>& OutHandles) = 0;
        virtual void ApplyShapeHandleDrag(const FShapeHandle& Handle, const FVector3& RayOrigin, const FVector3& RayDirection) = 0;
        virtual void PickShapeAtRay(const FVector3& RayOrigin, const FVector3& RayDirection) = 0;

        virtual FName GetMoveTransactionName() const = 0;
        virtual FName GetRotateTransactionName() const = 0;
        virtual FName GetResizeTransactionName() const = 0;

        virtual void BeginShapeTransaction(FName Name) = 0;
        virtual void EndShapeTransaction() = 0;

        // Backs out of the open transaction, leaving no undo step.
        virtual void CancelShapeTransaction() = 0;
    };

    /** Gizmo, then resize dots, then click-to-pick, in that priority order. */
    void TickShapeHandles(IShapeHandleHost& Host, FShapeHandleState& State, const FShapeHandleFrame& Frame);

    namespace ShapeHandles
    {
        // Shapes are sized by their dots, so Space only swaps the gizmo between moving and rotating.
        void HandleGizmoHotkey(EGizmoOperation& InOutOperation, bool bViewportHovered);

        /** Commits whichever drag left a transaction open, if either flag is set. */
        void CloseOpenDragTransaction(IShapeHandleHost& Host, FShapeHandleState& State);

        /** Cursor to world ray through an explicit viewport rect. False when it cannot be built. */
        bool BuildViewportRay(CWorld* World, const ImVec2& ViewportOrigin, const ImVec2& ViewportSize,
                              const ImVec2& ScreenPos, FVector3& OutOrigin, FVector3& OutDirection);

        /** Ray against an oriented box. OutT is the world distance, so hits of different shapes sort. */
        bool RayHitsBox(const FVector3& Origin, const FVector3& Direction, const FMatrix4& Matrix,
                        const FVector3& HalfExtent, float& OutT);

        // Ray against a sphere. OutT is the world distance, clamped to zero when the origin is inside.
        bool RayHitsSphere(const FVector3& Origin, const FVector3& Direction, const FVector3& Center, float Radius, float& OutT);

        // Ray against a capsule. OutT is the ray parameter at closest approach, close enough to order overlapping shapes.
        bool RayHitsCapsule(const FVector3& Origin, const FVector3& Direction,
                            const FVector3& SegmentStart, const FVector3& SegmentEnd, float Radius, float& OutT);

        // Parameter along Axis from Anchor closest to the ray. False when the two are near-parallel.
        bool ClosestParamOnAxisToRay(const FVector3& Anchor, const FVector3& Axis,
                                     const FVector3& RayOrigin, const FVector3& RayDirection, float& OutT);

        // Signed angle from Zero toward Ninety of where the ray crosses their plane through Anchor. False when the ray runs along the plane.
        bool AngleOnPlaneToRay(const FVector3& Anchor, const FVector3& Zero, const FVector3& Ninety,
                               const FVector3& RayOrigin, const FVector3& RayDirection, float& OutRadians);
    }
}
