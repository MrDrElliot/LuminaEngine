#pragma once

#include "World/ECS/Registry.h"

#include "EntitySystem.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/PostProcessComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/TransformComponent.h"
#include "SystemResources.h"
#include "SystemSingletons.h"
#include "CameraSystem.generated.h"

namespace Lumina
{

    // Camera shake parameters; the shake is additive on the rendered view and never moves the camera entity.
    REFLECT()
    struct RUNTIME_API SCameraShakeParams
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FVector3 LocationAmplitude = FVector3(0.0f);  // max local-space positional offset per axis (world units)

        PROPERTY(Hidden)
        FVector3 RotationAmplitude = FVector3(0.0f);  // max rotation per axis in degrees (X pitch, Y yaw, Z roll)

        PROPERTY(Hidden)
        float    Frequency         = 10.0f;           // oscillation rate (Hz)

        PROPERTY(Hidden)
        float    Duration          = 0.5f;            // seconds; <= 0 loops until explicitly stopped

        PROPERTY(Hidden)
        float    BlendInTime       = 0.05f;

        PROPERTY(Hidden)
        float    BlendOutTime      = 0.2f;
    };

    // Bakes the active camera and its post process blend into the FResolvedSceneView singleton CWorld::Extract forwards, after the systems that move cameras.
    REFLECT()
    class CCameraSystem : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;

        void OnStartup(const SExclusiveContext& Context) override;
        void OnUpdate(const SSystemContext& Context) override;
        // Clears the resolved view every frame, even with no camera to fill it.
        bool HasWork(const SSystemContext& Context) override { return true; }

        /** Restamps the active camera's ViewVolume from its live transform, advancing no blend or shake clock. */
        RUNTIME_API static void ResolveActiveCameraView(ECS::FRegistry& Registry);

        //~ Active-camera management on the SCameraGlobalState singleton.

        /** Switch the active camera. BlendTime > 0 eases from the current view; 0 snaps. */
        static void SetActiveCamera(ECS::FRegistry& Registry, ECS::FEntity Entity, float BlendTime = 0.0f, ECameraBlendFunction Function = ECameraBlendFunction::EaseInOut);
        static ECS::FEntity GetActiveCameraEntity(ECS::FRegistry& Registry);

        // A fade and letterbox laid over the live camera, which zero clears.
        RUNTIME_API static void SetCinematicOverlay(ECS::FRegistry& Registry, float Fade, FVector3 FadeColor, float LetterboxAspect);
        static SCameraComponent* GetActiveCamera(ECS::FRegistry& Registry);

        //~ Camera shake on the SCameraGlobalState singleton. Additive on the rendered view; multiple shakes sum.

        /** Start a shake; returns a non-zero handle to stop it (0 on failure). */
        static SCameraShakeHandle PlayCameraShake(ECS::FRegistry& Registry, const SCameraShakeParams& Params);
        /** Stop one shake by handle; it fades out over its BlendOutTime rather than cutting abruptly. */
        static void StopCameraShake(ECS::FRegistry& Registry, SCameraShakeHandle Handle);
        /** Immediately clear every active shake. */
        static void StopAllCameraShakes(ECS::FRegistry& Registry);

    private:

        // The camera to view through once the active one is gone, null when none would start on its own.
        ECS::FEntity FindNextCamera(const SCameraGlobalState& State);

        ECS::TQuery<ECS::Read<SPostProcessComponent>, ECS::Read<SGlobalTransformComponent>> Volumes;
        ECS::TQuery<ECS::Write<SCameraComponent>, ECS::Read<STransformComponent>, ECS::Read<SGlobalTransformComponent>, ECS::Allow<SInheritedDisabledTag>> Cameras;
        ECS::TQuery<ECS::Read<SCameraComponent>> EnabledCameras;
        TResMut<FResolvedSceneView> ResolvedView;
        TResMut<SCameraGlobalState> GlobalState;
    };
}
