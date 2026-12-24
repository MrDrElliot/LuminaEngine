#include "RuntimePCH.h"
#include "DebugVisualizerSystem.h"

#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Core/Math/AABB.h"
#include "World/WorldDebugInterface.h"
#include "World/WorldTypes.h"

namespace Lumina
{
    namespace
    {
        // Measured speed eases toward each frame's reading, so a jittery step does not flicker the arrow.
        constexpr float kVelocitySmoothing = 12.0f;

        // Longer than this between frames reads as a teleport rather than movement.
        constexpr float kMaxSampleGap = 0.5f;
    }

    void CDebugVisualizerSystem::Configure()
    {
        QueuesNoCommands();

        #if !defined(LE_SHIPPING)
        RequireUpdate(EUpdateStage::FrameEnd);
        RequireUpdate(EUpdateStage::Paused);
        #endif
    }

    void CDebugVisualizerSystem::OnUpdate(const SSystemContext& Context)
    {
        #if !defined(LE_SHIPPING)
        const FDebugDrawState& State = *DrawState;
        if (!State.Shows(ESceneOverlay::World))
        {
            return;
        }

        const bool  bEditWorld = Context.GetWorldType() == EWorldType::Editor;
        const float DeltaTime  = Context.GetDeltaTime();
        FWorldDebugInterface& Debug = Context.Debug();
        const ECS::FHierarchy& Hierarchy = Context.GetHierarchy();

        Visualizers.ParallelForEach([&](ECS::FEntity Entity, ECS::TMut<SDebugVisualizerComponent> VisualizerMut, const SGlobalTransformComponent& Transform,
            const SNameComponent* Name, const SStaticMeshComponent* StaticMesh, const SSkeletalMeshComponent* SkeletalMesh)
        {
            const SDebugVisualizerComponent& Visualizer = VisualizerMut.Get();
            if (bEditWorld && !Visualizer.bShowInEditor)
            {
                return;
            }

            const FVector3 Location = Transform.GetLocation();
            const EDebugEntityParts Parts = Visualizer.Parts;

            SAABB LocalBounds;
            if (StaticMesh != nullptr)
            {
                LocalBounds = StaticMesh->GetAABB();
            }
            else if (SkeletalMesh != nullptr)
            {
                LocalBounds = SkeletalMesh->GetAABB();
            }
            const FMatrix4 Matrix = Transform.GetMatrix();
            const SAABB Bounds = LocalBounds.IsValid() ? LocalBounds.ToWorld(Matrix) : SAABB(Location, Location);
            const float Reach  = LocalBounds.IsValid() ? Math::Max(Math::Length(Bounds.GetSize()) * 0.5f, 0.25f) : 0.5f;

            if (State.bCullSources && !DebugDraw::ShouldDraw(State, ESceneOverlay::World, Bounds.GetCenter(), Reach + 1.0f))
            {
                return;
            }

            const bool bTracksMotion = EnumHasAnyFlags(Parts, EDebugEntityParts::Velocity | EDebugEntityParts::Trail);
            if (bTracksMotion && DeltaTime > 0.0f)
            {
                SDebugVisualizerComponent& Mutable = VisualizerMut.GetMut();
                if (!Mutable.bHasLastPosition || DeltaTime > kMaxSampleGap)
                {
                    Mutable.Velocity = FVector3(0.0f);
                    Mutable.Trail.Reset();
                }
                else
                {
                    const FVector3 Measured = (Location - Mutable.LastPosition) / DeltaTime;
                    Mutable.Velocity = Math::Lerp(Mutable.Velocity, Measured, Math::Min(1.0f, DeltaTime * kVelocitySmoothing));
                }
                Mutable.LastPosition     = Location;
                Mutable.bHasLastPosition = true;

                if (EnumHasAnyFlags(Parts, EDebugEntityParts::Trail))
                {
                    Mutable.TrailClock += DeltaTime;
                    if (Mutable.Trail.IsEmpty() || Mutable.TrailClock >= SDebugVisualizerComponent::kTrailInterval)
                    {
                        Mutable.TrailClock = 0.0f;
                        const int32 MaxPoints = Math::Max(2, (int32)(Visualizer.TrailSeconds / SDebugVisualizerComponent::kTrailInterval));
                        if (Mutable.Trail.Num() >= MaxPoints)
                        {
                            Mutable.Trail.RemoveAt(0, Mutable.Trail.Num() - MaxPoints + 1);
                        }
                        Mutable.Trail.Add(Location);
                    }
                }
            }

            TInlineVector<FVector3, 16> Children;
            if (EnumHasAnyFlags(Parts, EDebugEntityParts::Hierarchy))
            {
                Hierarchy.ForEachChild(Entity, [&](ECS::FEntity Child)
                {
                    if (const SGlobalTransformComponent* ChildTransform = Transforms.TryGet<SGlobalTransformComponent>(Child))
                    {
                        Children.Add(ChildTransform->GetLocation());
                    }
                });
            }

            const FString Label = (EnumHasAnyFlags(Parts, EDebugEntityParts::Name) && Name != nullptr) ? Name->Name.ToString() : FString();

            FDebugEntityView View;
            View.Location    = Location;
            View.Rotation    = Transform.GetRotation();
            View.Matrix      = Matrix;
            View.LocalBounds = LocalBounds.IsValid() ? &LocalBounds : nullptr;
            View.Velocity    = &Visualizer.Velocity;
            View.Name        = Label;
            View.Children    = Children;
            View.Trail       = Visualizer.Trail;
            Debug.DrawEntityView(View, Parts, Visualizer.Color);
        });
        #endif
    }
}
