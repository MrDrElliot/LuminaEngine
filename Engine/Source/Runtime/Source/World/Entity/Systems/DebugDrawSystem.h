#pragma once

#include "World/Entity/Components/EntityTags.h"

#include "ExclusiveSystem.h"
#include "SystemResources.h"
#include "SystemSingletons.h"
#include "Containers/Algorithm.h"
#include "Core/Math/Frustum.h"
#include "Core/Object/ObjectMacros.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Scene/RenderScene/SceneViewSettings.h"
#include "DebugDrawSystem.generated.h"

namespace Lumina
{
    class CWorld;
    class FDebugDrawRenderer;

    // One view this frame's debug drawing can show up in.
    struct FDebugDrawView
    {
        FFrustum      Frustum;
        FVector3      Origin   = FVector3(0.0f);
        ESceneOverlay Overlays = ESceneOverlay::None;
    };

    // This frame's debug-draw views; producers cull whole draw sources through ShouldDraw, never single lines.
    struct FDebugDrawState : ECS::FResource
    {
        // Holds no renderer pointer, since the renderer can die between refreshes; resolve it through DebugDraw::GetRenderer.
        TInlineVector<FDebugDrawView, 4> Views;

        // Beyond this the source is pruned regardless of the frustum. 0 disables the distance test.
        float       MaxDistanceSq   = 0.0f;

        // Master switch (DebugDraw.Enabled). Off short-circuits ShouldDraw for every source.
        bool        bEnabled        = true;

        // Off makes ShouldDraw pass everything, for when the cull itself is what you are debugging.
        bool        bCullSources    = true;

        // True while some view would draw any of these overlays.
        NODISCARD bool Shows(ESceneOverlay Overlays) const
        {
            return bEnabled && Algo::AnyOf(Views, [Overlays](const FDebugDrawView& View) { return EnumHasAnyFlags(View.Overlays, Overlays); });
        }
    };

    // Publishes FDebugDrawState once per frame, ahead of every other system, in editor and game worlds.
    REFLECT()
    class RUNTIME_API CDebugDrawSystem : public CExclusiveSystem
    {
        GENERATED_BODY()
    public:

        // Paused as well as FrameStart, so editor worlds get a view too, and its readers all run after the systems in either stage.
        void Configure() override;

        void OnExclusiveUpdate(const SExclusiveContext& Context) override;
        void OnTeardown(const SExclusiveContext& Context) override;

        // Publishes the state every frame, even in a world with no camera.
        bool HasWork(const SSystemContext& Context) override { return true; }

    private:

        ECS::TQuery<ECS::Read<SCameraComponent>, ECS::Allow<SInheritedDisabledTag>> Cameras;
        TResMut<FDebugDrawState> DrawState;
        TRes<FResolvedSceneView> ResolvedView;
        TRes<SCameraGlobalState> CameraState;
    };

    namespace DebugDraw
    {
        // This frame's state for the world, or null if it has none yet.
        RUNTIME_API const FDebugDrawState* GetState(CWorld* World);

        // The overlay's sink in this world, or null when nothing should draw; never cache it across frames.
        RUNTIME_API FDebugDrawRenderer* GetRenderer(CWorld* World, ESceneOverlay Overlay);

        // Overlays a console variable turns on in every view, on top of each view's own.
        RUNTIME_API ESceneOverlay GetForcedOverlays();

        // Turns those console variables off, leaving each view's own choice.
        RUNTIME_API void StopForcingOverlays(ESceneOverlay Overlays);

        // Coarse visibility for one draw source in the views that show its overlay, checked before generating its lines.
        RUNTIME_API bool ShouldDraw(const FDebugDrawState& State, ESceneOverlay Overlay, const FVector3& Center, float Radius);
        RUNTIME_API bool ShouldDraw(const FDebugDrawState& State, ESceneOverlay Overlay, const SAABB& Bounds);

        // From the nearest view that shows the overlay, for producers that drop detail with distance.
        RUNTIME_API float GetViewDistance(const FDebugDrawState& State, ESceneOverlay Overlay, const FVector3& Point);
    }
}
