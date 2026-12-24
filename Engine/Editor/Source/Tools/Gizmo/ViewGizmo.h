#pragma once

#include "Lumina.h"
#include "Core/Math/Math.h"

#define USE_IMGUI_API
#include <imgui.h>

namespace Lumina
{
    // A camera held at a distance from the point it looks at. The angles are in degrees and place the camera, yaw around from +Z and pitch up from level.
    struct EDITOR_API FOrbitView
    {
        FVector3 Target = FVector3(0.0f);
        float    Distance = 10.0f;
        float    Yaw = 0.0f;
        float    Pitch = 0.0f;

        static constexpr float kMinDistance = 0.05f;

        // The view a camera already has, taking the point Distance ahead of it as the target.
        NODISCARD static FOrbitView FromCamera(const FVector3& Location, const FQuat& Rotation, float Distance);

        // The view of Target from where a camera is, whichever way it faces.
        NODISCARD static FOrbitView Around(const FVector3& Target, const FVector3& Location, const FQuat& Rotation);

        NODISCARD FQuat    GetRotation() const;
        NODISCARD FVector3 GetLocation() const;

        // Tilting stops at straight up and straight down.
        void Turn(FVector2 Degrees);

    private:

        void PlaceAlong(const FVector3& Direction, const FVector3& CameraUp);
    };

    // The orientation ball and camera buttons in the corner of a viewport, which each viewport owns so none steers another's camera.
    class EDITOR_API FViewGizmo
    {
    public:

        struct FMouseScale
        {
            FVector2 OrbitDegrees = FVector2(0.4f);
            float    PanDistance = 0.01f;
        };

        // Left clear between it and the viewport's edges.
        static constexpr float kMargin = 12.0f;

        static constexpr ImU32 kIconColor = IM_COL32(215, 215, 215, 225);

        NODISCARD static ImVec2 GetSize();

        // Draws into the current window and takes this frame's mouse. True while it is steering Camera, whose distance alone changes with zoom.
        bool Update(ImVec2 TopRight, const FMouseScale& PerPixel, FOrbitView& Camera, bool& bOrthographic);

        // Leaves the camera where a turn to an axis has got to, for another gesture to take over.
        void StopSnap() { bSnapping = false; }
        void Reset() { *this = FViewGizmo(); }

        NODISCARD bool IsSteering() const { return bSnapping || Held == EPart::Ball || Held == EPart::Zoom || Held == EPart::Pan; }
        NODISCARD bool OwnsMouse() const { return Hovered != EPart::None || Held != EPart::None; }

    private:

        enum class EPart : uint8
        {
            None,
            Ball,
            Zoom,
            Pan,
            Projection,
        };

        struct FPress
        {
            bool bBegan = false;
            bool bHeld = false;
            bool bClicked = false;
        };

        FPress TakeMouse(EPart Part, ImVec2 Center, float Radius);
        FPress DrawButton(EPart Part, ImVec2 Center, float Scale, const char* Icon, const char* Tooltip, bool bLit = false);
        void   StartSnap(int32 Axis, const FOrbitView& Camera);
        void   TickSnap(FOrbitView& Camera);

        EPart Hovered = EPart::None;
        EPart Held = EPart::None;

        // True once a press on the ball can no longer be a click on an axis.
        bool  bTurning = false;
        int32 PressedAxis = -1;

        bool     bSnapping = false;
        float    SnapSeconds = 0.0f;
        FVector2 SnapFrom = FVector2(0.0f);
        FVector2 SnapTo = FVector2(0.0f);
    };
}
