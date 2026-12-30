#pragma once

#include "World/ECS/Registry.h"

#include "Containers/Vector.h"
#include "Core/Math/Transform.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Renderer/RenderLayers.h"
#include "Renderer/ViewVolume.h"
#include "PostProcessSettings.h"
#include "CameraComponent.generated.h"


namespace Lumina
{
    struct FPropertyChangedEvent;

    // Names a playing camera shake, so it can be stopped with a blend out.
    REFLECT()
    struct RUNTIME_API SCameraShakeHandle
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        uint32 Id = 0;

        bool IsValid() const { return Id != 0; }

        bool operator==(const SCameraShakeHandle& Other) const { return Id == Other.Id; }
    };

    class CMaterialInterface;

    // Interpolation curve for blending the active camera, mapped by EvaluateCameraBlend.
    REFLECT()
    enum class ECameraBlendFunction : uint8
    {
        Linear      = 0, // Constant velocity.
        EaseIn      = 1, // Quadratic; starts slow.
        EaseOut     = 2, // Quadratic; ends slow.
        EaseInOut   = 3, // Smoothstep; slow at both ends. The cinematic default.
    };

    /** Maps normalized blend time [0..1] through Function to an eased [0..1] alpha. */
    RUNTIME_API float EvaluateCameraBlend(ECameraBlendFunction Function, float Alpha);

    // Yaw about world up, then pitch about the camera's right, stopping a degree short of vertical.
    RUNTIME_API FQuat AddMouseLook(const FQuat& Rotation, FVector2 YawPitchDegrees);
    RUNTIME_API FViewVolume AddMouseLook(const FViewVolume& View, FVector2 YawPitchDegrees);

    // Result of CCameraSubsystem::WorldToScreen. Blittable so C# receives it by value.
    REFLECT()
    struct RUNTIME_API SScreenProjection
    {
        GENERATED_BODY()

        /** Pixel coordinates, origin top-left, +Y down. Meaningless unless bOnScreen. */
        PROPERTY(Hidden)
        FVector2 Position;

        /** View-space forward distance in world units, positive in front. Valid even when off screen. */
        PROPERTY(Hidden)
        float Depth = 0.0f;

        /** False when the point is at or behind the near plane, where a projected point mirrors. */
        PROPERTY(Hidden)
        bool bOnScreen = false;
    };

    // Result of CCameraSubsystem::ScreenToWorldRay. Blittable so C# receives it by value.
    REFLECT()
    struct RUNTIME_API SWorldRay
    {
        GENERATED_BODY()

        /** On the near plane, not at the camera position. */
        PROPERTY(Hidden)
        FVector3 Origin;

        /** Normalized. */
        PROPERTY(Hidden)
        FVector3 Direction;

        /** False when the world has no rendered view to deproject through. */
        PROPERTY(Hidden)
        bool bValid = false;
    };

    REFLECT(Component, Replicated = Once, Category = "Camera")
    struct RUNTIME_API SCameraComponent
    {
        GENERATED_BODY()

        void SetView(const FVector3& Position, const FVector3& ViewDirection, const FVector3& UpDirection)
        {
            ViewVolume.SetView(Position, ViewDirection, UpDirection);
        }

        // Bakes the resolved view into the view volume without writing the authored lens, so matrix consumers match the render.
        void SetResolvedView(const FVector3& Position, const FVector3& ViewDirection, const FVector3& UpDirection, const FViewLens& Lens)
        {
            ApplyLens(Lens);
            ViewVolume.SetView(Position, ViewDirection, UpDirection);
        }

        FUNCTION()
        void SetFOV(float NewFOV)
        {
            FOV = NewFOV;
            ViewVolume.SetFOV(NewFOV);
        }
        
        // Where in the world a Point drawn in the foreground layer is seen to be from Eye, since that layer has a lens of its own. A tracer or a beam leaves a held weapon there.
        FUNCTION()
        FVector3 ForegroundToWorld(const FTransform& Eye, const FVector3& Point) const
        {
            if (ForegroundFOV <= 0.0f)
            {
                return Point;
            }
            const float Widen = Math::Tan(Math::Radians(FOV) * 0.5f) / Math::Tan(Math::Radians(ForegroundFOV) * 0.5f);
            const FVector3 Seen = Eye.InverseTransformPosition(Point);
            return Eye.TransformPosition(FVector3(Seen.x * Widen, Seen.y * Widen, Seen.z));
        }

        void SetAspectRatio(float NewAspect)
        {
            ViewVolume.SetAspectRatio(NewAspect);
        }

        /** Width is the world-space span across the viewport. Lower FarPlane with it, as the default range leaves too little depth precision. */
        FUNCTION()
        void SetOrthographic(float Width)
        {
            Projection = EViewProjectionMode::Orthographic;
            OrthoWidth = Width;
            ViewVolume.SetOrthographic(Width, ViewVolume.GetAspectRatio());
        }

        FUNCTION()
        void SetPerspectiveProjection()
        {
            Projection = EViewProjectionMode::Perspective;
            ViewVolume.SetPerspective(FOV, ViewVolume.GetAspectRatio());
        }

        FUNCTION()
        bool IsOrthographic() const { return Projection == EViewProjectionMode::Orthographic; }

        FUNCTION()
        float GetOrthoWidth() const { return OrthoWidth; }

        void SetPosition(const FVector3& NewPosition)
        {
            ViewVolume.SetViewPosition(NewPosition);
        }

        FUNCTION()
        float GetFOV() const { return ViewVolume.GetFOV(); }

        FUNCTION()
        float GetAspectRatio() const { return ViewVolume.GetAspectRatio(); }

        FUNCTION()
        const FMatrix4& GetViewMatrix() const { return ViewVolume.GetViewMatrix(); }

        FUNCTION()
        const FMatrix4& GetProjectionMatrix() const { return ViewVolume.GetProjectionMatrix(); }

        FUNCTION()
        const FMatrix4& GetViewProjectionMatrix() const { return ViewVolume.GetViewProjectionMatrix(); }
        const FViewVolume& GetViewVolume() const { return ViewVolume; }
        
        FUNCTION()
        FVector3 GetPosition() const { return ViewVolume.GetViewPosition(); }
        
        FUNCTION()
        FVector3 GetForwardVector() const { return ViewVolume.GetForwardVector(); }
        
        FUNCTION()
        FVector3 GetRightVector() const { return ViewVolume.GetRightVector(); }

        PROPERTY(Editable, Category = "Camera")
        EViewProjectionMode Projection = EViewProjectionMode::Perspective;

        /** Vertical field of view in degrees. */
        PROPERTY(Editable, Category = "Camera", Units = "deg", EditCondition = "Projection == Perspective", EditConditionHides)
        float FOV = 90.0f;

        /** World-space span across the viewport. Lower FarPlane with it, as the default range leaves too little depth precision. */
        PROPERTY(Editable, Category = "Camera", ClampMin = 0.01f, Units = "m", EditCondition = "Projection == Orthographic", EditConditionHides)
        float OrthoWidth = 10.0f;

        /** Nearest distance drawn. Raising it buys depth precision everywhere further out. */
        PROPERTY(Editable, Category = "Camera", ClampMin = 0.001f)
        float NearPlane = FViewVolume::DefaultNearPlane;

        /** Furthest distance drawn. */
        PROPERTY(Editable, Category = "Camera", ClampMin = 1.0f)
        float FarPlane = FViewVolume::DefaultFarPlane;
        
        // Render layers this camera draws.
        PROPERTY(Editable, Category = "Camera|Render Layers")
        SRenderLayerMask CullMask = SRenderLayerMask(RenderLayers::kAllMask);

        // Draws the Foreground layer over the world at this vertical field of view, for first-person hands and weapons. Zero draws it in place.
        PROPERTY(Editable, Category = "Camera|Render Layers", Units = "deg", ClampMin = 0.0f, ClampMax = 170.0f)
        float ForegroundFOV = 0.0f;

        // How far toward the camera Foreground geometry is pulled so walls never cut into it. The near plane comes in with it, so NearPlane still cuts it where authored.
        PROPERTY(Editable, Category = "Camera|Render Layers", ClampMin = 0.01f, ClampMax = 1.0f)
        float ForegroundDepthScale = 0.1f;

        FViewLayerSettings GetViewLayers() const
        {
            return FViewLayerSettings{ CullMask.Bits, ForegroundFOV, ForegroundDepthScale };
        }

        // The lens as authored, which a camera blend can differ from while it runs.
        FViewLens GetLens() const
        {
            return FViewLens{ Projection, FOV, OrthoWidth };
        }

        FString GetSetupWarning(const ECS::FRegistry&, ECS::FEntity) const
        {
            return NearPlane < FarPlane ? FString() : FString("Its near plane is past its far plane, so it sees nothing.");
        }

        // Kept above zero, where a perspective projection has no depth.
        float GetNearPlane() const { return Math::Max(NearPlane, kMinNearPlane); }

        void ApplyCameraProperties()
        {
            ApplyLens(GetLens());
        }

        #if USING(WITH_EDITOR)
        void PostEditChange(const FPropertyChangedEvent& Event) { ApplyCameraProperties(); }
        #endif

        /** When true, this camera activates automatically when the entity is spawned. */
        PROPERTY(Editable, Category = "Camera")
        bool bAutoActivate = false;

        // Turns the rendered view by mouse motion that arrives after the update, so set it to the look code's degrees per count. Zero is off.
        PROPERTY(Editable, Category = "Camera|Input", ClampMin = 0.0f)
        float MouseLookDegreesPerCount = 0.0f;

        // Per-camera color grading and tone mapping applied in the composite pass, defaulting to an identity grade with AGX.
        PROPERTY(Editable, Category = "Camera", DefaultCollapsed)
        SPostProcessSettings PostProcess;

        // Fullscreen post-process materials run in order after tone mapping, each with Emissive replacing scene color.
        PROPERTY(Editable, Category = "Camera|Post Process")
        TVector<TStrongObjectPtr<CMaterialInterface>> PostProcessMaterials;

    private:

        static constexpr float kMinNearPlane = 0.001f;

        // A script can set any planes, so a pair that would invert the projection is pulled apart here.
        void ApplyLens(const FViewLens& Lens)
        {
            const bool bPullsForeground = Lens.Projection == EViewProjectionMode::Perspective && GetViewLayers().IsForegroundActive();
            const float Near = Math::Max(NearPlane * (bPullsForeground ? ForegroundDepthScale : 1.0f), kMinNearPlane);
            ViewVolume.SetLens(Lens, Near, Math::Max(FarPlane, Near + 0.01f));
        }

        FViewVolume ViewVolume;
    };
}
