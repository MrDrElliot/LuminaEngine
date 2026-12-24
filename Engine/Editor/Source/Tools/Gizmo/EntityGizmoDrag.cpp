#include "EditorPCH.h"
#include "EntityGizmoDrag.h"

#include "TransformGizmo.h"
#include "UI/Tools/EditorEntityUtils.h"
#include "World/Entity/TransformBatch.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina
{
    namespace
    {
        SIMD::VTransform8 Gather(const TVector<FTransform>& Source, const ECS::Utils::FTransformLanes& Lanes)
        {
            FTransform* Rows[SIMD::VFloat8::Width];
            for (int32 Lane = 0; Lane < SIMD::VFloat8::Width; ++Lane)
            {
                Rows[Lane] = const_cast<FTransform*>(&Source[static_cast<int32>(Lanes.Items[Lane])]);
            }
            SIMD::VTransform8 Batch;
            Batch.Load(Rows);
            return Batch;
        }

        // Scales by Factor, keeping each result far enough from zero that it can be scaled back up.
        SIMD::VFloat8 ScaleAxis(SIMD::VFloat8 Start, SIMD::VFloat8 Factor)
        {
            using namespace SIMD;
            const VFloat8 Least = VFloat8::Broadcast(FGizmoDelta::kMinScale);
            const VFloat8 Scaled = Start * Factor;
            const VFloat8 Kept = Select(CmpLt(Scaled, VFloat8::Zero()), Min(Scaled, -Least), Max(Scaled, Least));
            return Select(CmpEq(Factor, VFloat8::Broadcast(1.0f)), Start, Kept);
        }
    }

    void FEntityGizmoDrag::Begin(ECS::FRegistry& Registry, TSpan<const ECS::FEntity> Selected)
    {
        Reset();
        bOpen = true;

        const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
        for (ECS::FEntity Entity : EditorEntityUtils::GatherHierarchyRoots(Hierarchy, Selected))
        {
            const STransformComponent* Transform = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<STransformComponent>>(Entity) : nullptr;
            if (Transform == nullptr)
            {
                continue;
            }

            const ECS::FEntity Parent = Hierarchy.GetParent(Entity);
            FTransform ParentWorld;
            if (Parent != ECS::NullEntity && Registry.HasAll<STransformComponent>(Parent))
            {
                ParentWorld = ECS::Utils::ComputeWorldTransform(Registry, Parent);

                // A flattened parent has no way back from world to local along that axis, so distances there pass through unscaled.
                FVector3 Scale = ParentWorld.GetScale();
                for (int32 Axis = 0; Axis < 3; ++Axis)
                {
                    Scale[Axis] = Scale[Axis] == 0.0f ? 1.0f : Scale[Axis];
                }
                ParentWorld.SetScale(Scale);
            }

            Entities.Add(Entity);
            StartLocals.Add(Transform->Transform);
            StartWorlds.Add(ECS::Utils::ComputeWorldTransform(Registry, Entity));
            ParentWorlds.Add(ParentWorld);
        }
    }

    void FEntityGizmoDrag::Apply(ECS::FRegistry& Registry, const FGizmoDelta& Delta)
    {
        using namespace SIMD;

        // Local space moves each entity along its own axes, and world space moves the selection as one around the target.
        const bool     bTogether = Delta.Space == EGizmoSpace::World;
        const bool     bIdentity = Delta.IsIdentity();
        const FQuat    TargetAxes = Math::Normalize(Delta.Start.GetRotation());
        const FQuat    FromTarget = Math::Conjugate(TargetAxes);

        bMoved = !bIdentity;

        const VVector8 Pivot = BroadcastVector8(Delta.Start.GetLocation());
        const VVector8 Moved = BroadcastVector8(bTogether ? Delta.Translation : FromTarget * Delta.Translation);
        const VQuat8   Turn  = BroadcastQuat8(bTogether ? Delta.Rotation : Math::Normalize(FromTarget * Delta.Rotation * TargetAxes));
        const VVector8 Scale = BroadcastVector8(Delta.Scale);
        const VVector8 Growth = BroadcastVector8(Delta.Scale - FVector3(1.0f));
        const VQuat8   Axes = BroadcastQuat8(TargetAxes);

        const auto Storage = Registry.GetStorage<STransformComponent>();
        const auto RowOf = [&](uint32 Item)
        {
            return Storage.GetSet()->FindLiveDense(Entities[static_cast<int32>(Item)]);
        };

        ECS::Utils::UpdateTransforms(Registry, 0, static_cast<uint32>(Entities.Num()), RowOf, [&](VTransform8& Local, const ECS::Utils::FTransformLanes& Lanes)
        {
            const VTransform8 Start  = Gather(StartLocals, Lanes);
            const VTransform8 World  = Gather(StartWorlds, Lanes);
            const VTransform8 Parent = Gather(ParentWorlds, Lanes);
            const VQuat8 ToParent = Conjugate(Parent.Rotation);

            const auto MoveBy = [&](const VVector8& WorldOffset)
            {
                const VVector8 Offset = Rotate(ToParent, WorldOffset);
                Local.Location = Start.Location + VVector8{ Offset.X / Parent.Scale.X, Offset.Y / Parent.Scale.Y, Offset.Z / Parent.Scale.Z };
            };

            switch (Delta.Operation)
            {
            case EGizmoOperation::Translate:
                if (bIdentity)
                {
                    Local.Location = Start.Location;
                    break;
                }
                MoveBy(bTogether ? Moved : Rotate(World.Rotation, Moved));
                break;

            case EGizmoOperation::Rotate:
                if (bIdentity)
                {
                    Local.Location = Start.Location;
                    Local.Rotation = Start.Rotation;
                    break;
                }
                if (bTogether)
                {
                    const VVector8 FromPivot = World.Location - Pivot;
                    MoveBy(Rotate(Turn, FromPivot) - FromPivot);
                    Local.Rotation = Normalize(Mul(Mul(Mul(ToParent, Turn), Parent.Rotation), Start.Rotation));
                    break;
                }
                Local.Rotation = Normalize(Mul(Start.Rotation, Turn));
                break;

            case EGizmoOperation::Scale:
                Local.Scale = { ScaleAxis(Start.Scale.X, Scale.X), ScaleAxis(Start.Scale.Y, Scale.Y), ScaleAxis(Start.Scale.Z, Scale.Z) };
                if (bIdentity)
                {
                    Local.Location = Start.Location;
                }
                else if (bTogether)
                {
                    MoveBy(Rotate(Axes, Rotate(Conjugate(Axes), World.Location - Pivot) * Growth));
                }
                break;
            }
        });
    }
}
