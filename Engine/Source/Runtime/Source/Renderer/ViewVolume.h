#pragma once

#include "Core/DisableAllWarnings.h"
#include "Core/Math/Frustum.h"
#include "Core/Object/ObjectMacros.h"
PRAGMA_DISABLE_ALL_WARNINGS
#include "Core/Math/Math.h"
PRAGMA_ENABLE_ALL_WARNINGS
#include "ViewVolume.generated.h"

namespace Lumina
{
    REFLECT()
    enum class EViewProjectionMode : uint8
    {
        Perspective,

        // Nothing shrinks with distance, for strategy, isometric and side-on games.
        Orthographic,
    };

    // How a camera projects what it sees, apart from where it stands.
    struct FViewLens
    {
        EViewProjectionMode Projection = EViewProjectionMode::Perspective;
        float               FOV = 90.0f;
        float               OrthoWidth = 10.0f;
    };

    class RUNTIME_API FViewVolume
    {
    public:

        static constexpr float DefaultFarPlane = 1000000.0f;
        static constexpr float DefaultNearPlane = 0.01f;

        FViewVolume(float fov = 90.0f, float aspect = 16.0f / 9.0f, float InNear = DefaultNearPlane, float InFar = DefaultFarPlane);

        FViewVolume& SetNear(float InNear);
        FViewVolume& SetFar(float InFar);
        FViewVolume& SetViewPosition(const FVector3& Position);
        FViewVolume& SetView(const FVector3& Position, const FVector3& ViewDirection, const FVector3& UpDirection);
        FViewVolume& SetPerspective(float InFov, float InAspect);

        // InWidth is the world-space width the viewport spans; height follows from the aspect.
        FViewVolume& SetOrthographic(float InWidth, float InAspect);

        // Everything but the aspect at once, which rebuilds the matrices a single time.
        FViewVolume& SetLens(const FViewLens& Lens, float InNear, float InFar);

        FViewVolume& SetAspectRatio(float InAspect);
        FViewVolume& SetFOV(float InFOV);

        FORCEINLINE EViewProjectionMode GetProjectionMode() const { return ProjectionMode; }
        FORCEINLINE bool IsOrthographic() const { return ProjectionMode == EViewProjectionMode::Orthographic; }
        FORCEINLINE float GetOrthoWidth() const { return OrthoWidth; }
        
        FORCEINLINE const FVector3& GetViewPosition() const { return ViewPosition; }

        FORCEINLINE const FMatrix4& GetViewMatrix() const { return ViewMatrix; }
        FORCEINLINE FMatrix4 GetInverseViewMatrix() const { return Math::Inverse(ViewMatrix); }
        FORCEINLINE const FMatrix4& GetViewProjectionMatrix() const { return ViewProjectionMatrix; }
        FORCEINLINE const FMatrix4& GetProjectionMatrix() const { return ProjectionMatrix; }
        FORCEINLINE FMatrix4 GetInverseProjectionMatrix() const { return Math::Inverse(ProjectionMatrix); }
        FORCEINLINE const FVector3& GetForwardVector() const { return ForwardVector; }
        FORCEINLINE const FVector3& GetRightVector() const { return RightVector; }
        FORCEINLINE const FVector3& GetUpVector() const { return UpVector; }
        FMatrix4 ToStandardDepthViewProjectionMatrix() const;

        // False once the point is at or behind the near plane, where the divide would mirror it on screen.
        bool WorldToScreen(const FVector3& WorldLocation, const FVector2& ViewportSize,
            FVector2& OutScreen, float& OutViewDepth) const;

        // Pixel coordinates to a world ray. Origin lands on the near plane; Direction is normalized.
        void ScreenToWorldRay(const FVector2& ScreenPosition, const FVector2& ViewportSize,
            FVector3& OutOrigin, FVector3& OutDirection) const;

        // A point WorldDistance along the ray through ScreenPosition, measured from the near plane.
        FVector3 DeprojectScreenToWorld(const FVector2& ScreenPosition, const FVector2& ViewportSize,
            float WorldDistance) const;

        FORCEINLINE float GetNear() const { return Near; }
        FORCEINLINE float GetFar() const { return Far; }
        FFrustum GetFrustum() const;
        FORCEINLINE float GetFOV() const { return FOV; }
        FORCEINLINE float GetAspectRatio() const { return AspectRatio; }

        static constexpr FVector3 UpAxis        = FVector3(0.0f,  1.0f,  0.0f);
        static constexpr FVector3 DownAxis      = FVector3(0.0f, -1.0f,  0.0f);
        static constexpr FVector3 RightAxis     = FVector3(1.0f,  0.0f,  0.0f);
        static constexpr FVector3 LeftAxis      = FVector3(-1.0f, 0.0f,  0.0f);
        static constexpr FVector3 ForwardAxis   = FVector3(0.0f,  0.0f,  1.0f);
        static constexpr FVector3 BackwardAxis  = FVector3(0.0f,  0.0f, -1.0f);
        
    private:

        void UpdateMatrices();

        void RebuildProjection();

        EViewProjectionMode ProjectionMode = EViewProjectionMode::Perspective;

        FVector3           ViewPosition;
        FVector3           ForwardVector;
        FVector3           UpVector;
        FVector3           RightVector;

        FMatrix4           ProjectionMatrix;
        FMatrix4           ViewMatrix;
        FMatrix4           ViewProjectionMatrix;

        float               Near;
        float               Far;
        
        float               FOV = 90.0f;
        float               AspectRatio = 16.0f/9.0f;
        float               OrthoWidth = 10.0f;
    };
}
