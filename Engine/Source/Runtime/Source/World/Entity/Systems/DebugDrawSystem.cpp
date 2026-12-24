#include "RuntimePCH.h"
#include "DebugDrawSystem.h"
#include "Core/Console/ConsoleVariable.h"
#include "Renderer/DebugDrawRenderer.h"
#include "World/Scene/RenderScene/RenderScene.h"
#include "World/World.h"

namespace Lumina
{
    static TConsoleVar<bool> CVarDebugDrawEnabled("DebugDraw.Enabled", true,
        "Master switch for immediate-mode debug lines (physics, navigation, skeletons).");

    static TConsoleVar<bool> CVarDebugDrawCullSources("DebugDraw.CullSources", true,
        "Frustum/distance cull debug draw at source granularity. Off draws every source, for debugging the cull itself.");

    static TConsoleVar<float> CVarDebugDrawDistance("DebugDraw.MaxDistance", 0.0f,
        "Prune debug sources further than this from the camera. 0 disables the distance test.");

    static TConsoleVar<bool> CVarNavDrawDebug("Nav.DrawDebug", false,
        "Draws the navmesh in every view, on top of each view's own toggle.");

    static TConsoleVar<bool> CVarPhysicsDebug("Physics.Debug.Draw", false,
        "Draws Box3D collision in every view, on top of each view's own toggle. Severe performance impact.");

    void CDebugDrawSystem::Configure()
    {
        QueuesNoCommands();

        #if !defined(LE_SHIPPING)
        RequireUpdate(EUpdateStage::FrameStart);
        RequireUpdate(EUpdateStage::Paused);
        #endif
    }

    void CDebugDrawSystem::OnExclusiveUpdate(const SExclusiveContext& Context)
    {
        #if !defined(LE_SHIPPING)
        FDebugDrawState& State = *DrawState;
        State.bEnabled     = CVarDebugDrawEnabled.GetValue();
        State.bCullSources = CVarDebugDrawCullSources.GetValue();
        State.Views.Reset();

        const float MaxDistance = CVarDebugDrawDistance.GetValue();
        State.MaxDistanceSq = (MaxDistance > 0.0f) ? (MaxDistance * MaxDistance) : 0.0f;

        const ESceneOverlay Forced = DebugDraw::GetForcedOverlays();
        auto AddView = [&](const FViewVolume& Volume, const FVector3& Origin, const SSceneViewSettings& Settings)
        {
            State.Views.Add({ Volume.GetFrustum(), Origin, Settings.Overlays | Forced });
        };

        const CWorld* World = Context.GetWorld();
        const SWorldRenderSettings* Render = World->FindRenderSettings();
        const SSceneViewSettings MainView = Render != nullptr ? Render->MainView : SSceneViewSettings();

        // The resolved view is one frame old, which is fine for a broad-phase cull.
        if (const FResolvedSceneView& Resolved = *ResolvedView; Resolved.bHasView)
        {
            AddView(Resolved.ViewVolume, Resolved.ViewVolume.GetViewPosition(), MainView);
        }
        // Before the first bake (world just loaded) fall back to the live camera so frame one still draws.
        else if (const SCameraComponent* Camera = Cameras.TryGet<SCameraComponent>(CameraState->ActiveCameraEntity))
        {
            AddView(Camera->GetViewVolume(), Camera->GetPosition(), MainView);
        }

        if (const IRenderScene* Renderer = World->GetRenderer())
        {
            Renderer->ForEachExtraView([&](const FViewVolume& Volume, const SSceneViewSettings& Settings)
            {
                AddView(Volume, Volume.GetViewPosition(), Settings);
            });
        }
        #endif
    }

    void CDebugDrawSystem::OnTeardown(const SExclusiveContext& Context)
    {
        #if !defined(LE_SHIPPING)
        Context.GetRegistry().Ctx().Erase<FDebugDrawState>();
        #endif
    }

    namespace DebugDraw
    {
        const FDebugDrawState* GetState(CWorld* World)
        {
            #if !defined(LE_SHIPPING)
            if (World == nullptr)
            {
                return nullptr;
            }

            return World->GetEntityRegistry().Ctx().Find<FDebugDrawState>();
            #else
            return nullptr;
            #endif
        }

        FDebugDrawRenderer* GetRenderer(CWorld* World, ESceneOverlay Overlay)
        {
            const FDebugDrawState* State = GetState(World);
            if (State == nullptr || !State->Shows(Overlay))
            {
                return nullptr;
            }

            // Read live off the world so a torn-down renderer reads as null instead of a stale pointer.
            return World->GetDebugDraw(Overlay);
        }

        ESceneOverlay GetForcedOverlays()
        {
            #if !defined(LE_SHIPPING)
            return (CVarNavDrawDebug.GetValue() ? ESceneOverlay::Navigation : ESceneOverlay::None)
                 | (CVarPhysicsDebug.GetValue() ? ESceneOverlay::Collision : ESceneOverlay::None);
            #else
            return ESceneOverlay::None;
            #endif
        }

        void StopForcingOverlays(ESceneOverlay Overlays)
        {
            #if !defined(LE_SHIPPING)
            if (EnumHasAnyFlags(Overlays, ESceneOverlay::Navigation))
            {
                *CVarNavDrawDebug.GetValuePtr() = false;
            }
            if (EnumHasAnyFlags(Overlays, ESceneOverlay::Collision))
            {
                *CVarPhysicsDebug.GetValuePtr() = false;
            }
            #endif
        }

        #if !defined(LE_SHIPPING)
        template<typename TFrustumTest>
        static bool ShouldDrawSource(const FDebugDrawState& State, ESceneOverlay Overlay, const FVector3& Center, float Radius, TFrustumTest&& FrustumTest)
        {
            if (!State.bEnabled)
            {
                return false;
            }

            return Algo::AnyOf(State.Views, [&](const FDebugDrawView& View)
            {
                if (!EnumHasAnyFlags(View.Overlays, Overlay))
                {
                    return false;
                }

                if (!State.bCullSources)
                {
                    return true;
                }

                // Radius-inclusive so a large source straddling the limit is not popped by its origin.
                const float Reach = Math::Max(0.0f, Math::Length(Center - View.Origin) - Radius);
                return (State.MaxDistanceSq <= 0.0f || Reach * Reach <= State.MaxDistanceSq) && FrustumTest(View.Frustum);
            });
        }
        #endif

        bool ShouldDraw(const FDebugDrawState& State, ESceneOverlay Overlay, const FVector3& Center, float Radius)
        {
            #if !defined(LE_SHIPPING)
            return ShouldDrawSource(State, Overlay, Center, Radius, [&](const FFrustum& Frustum) { return Frustum.IntersectsSphere(Center, Radius); });
            #else
            return false;
            #endif
        }

        bool ShouldDraw(const FDebugDrawState& State, ESceneOverlay Overlay, const SAABB& Bounds)
        {
            #if !defined(LE_SHIPPING)
            const FVector3 Extent = (Bounds.Max - Bounds.Min) * 0.5f;
            return ShouldDrawSource(State, Overlay, (Bounds.Min + Bounds.Max) * 0.5f, Math::Length(Extent), [&](const FFrustum& Frustum) { return Frustum.IsInside(Bounds); });
            #else
            return false;
            #endif
        }

        float GetViewDistance(const FDebugDrawState& State, ESceneOverlay Overlay, const FVector3& Point)
        {
            float Nearest = TNumericLimits<float>::Max();
            for (const FDebugDrawView& View : State.Views)
            {
                if (EnumHasAnyFlags(View.Overlays, Overlay))
                {
                    Nearest = Math::Min(Nearest, Math::Length(Point - View.Origin));
                }
            }
            return Nearest;
        }
    }
}
