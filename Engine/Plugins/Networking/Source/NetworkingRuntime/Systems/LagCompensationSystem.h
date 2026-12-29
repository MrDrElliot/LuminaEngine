#pragma once

#include "Animation/SkeletalMeshUtils.h"
#include "Components/LagCompensationComponent.h"
#include "Core/Object/ObjectMacros.h"
#include "Net/LagCompensation.h"
#include "Physics/Ray/RayCast.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/EntitySystem.h"
#include "World/Entity/Systems/SystemResources.h"
#include "LagCompensationSystem.generated.h"

namespace Lumina
{
    class CWorld;

    // Records every lag compensated hitbox at the end of each host frame, the same time the transform snapshots are stamped with.
    REFLECT(HostOnly)
    class NETWORKINGRUNTIME_API CLagCompensationSystem : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;
        bool HasWork(const SSystemContext& Context) override;
        void OnUpdate(const SSystemContext& Context) override;

    private:

        ECS::TQuery<ECS::Read<SLagCompensationComponent>, ECS::Read<SGlobalTransformComponent>> Hitboxes;
        TResMut<FLagCompensationHistory> History;
    };

    // Lag compensated hit tests, a view time from the shooter's client and the rewind on the host.
    namespace LagCompensation
    {
        // Client side, the host time Target was drawn at on this screen, to send along with a shot at it. Null Target gives the usual delay.
        FUNCTION()
        NETWORKINGRUNTIME_API double GetViewTime(CWorld* World, ECS::FEntity Target);

        // Host side, a ray or swept sphere tested against every hitbox where it was at ViewTime, clamped to the rewind window.
        FUNCTION()
        NETWORKINGRUNTIME_API SLagCompensatedHit Raycast(CWorld* World, double ViewTime, FVector3 Origin, FVector3 Direction, float MaxDistance, float Thickness, ECS::FEntity Ignore);

        // The same against only the hitboxes Accept lets through.
        NETWORKINGRUNTIME_API SLagCompensatedHit RaycastWhere(CWorld* World, double ViewTime, const FVector3& Origin, const FVector3& Direction, float MaxDistance, float Thickness, TFunctionRef<bool(ECS::FEntity)> Accept);

        // Host side, where a line meets the posed skin of any body but Ignored and what it wears, each standing where it was at ViewTime. Distance is along the line, Location is on the body as it stands now.
        FUNCTION()
        NETWORKINGRUNTIME_API SRayResult RaycastBones(CWorld* World, double ViewTime, FVector3 Start, FVector3 End, float Radius, ECS::FEntity Ignored);

        // The same against one mesh alone, and with OnlyBone against that one bone of it, for a body the shooter named. A mesh is rewound by its nearest recorded parent.
        NETWORKINGRUNTIME_API TOptional<SRayResult> RaycastMeshBones(CWorld* World, double ViewTime, ECS::FEntity Mesh, const FVector3& Start, const FVector3& End, float Radius, int32 OnlyBone = Constants::kIndexNone);

        // Every posed body that stood near a line, searched for once so all the pellets of a blast can share it. Good for the frame it was made in.
        class NETWORKINGRUNTIME_API FBodiesNearLine
        {
        public:

            // Without a ViewTime everyone is taken where they stand now.
            FBodiesNearLine(CWorld& InWorld, const TOptional<double>& ViewTime, const FVector3& Start, const FVector3& End, float Radius);

            // The nearest of the bodies Accept lets through, along a line that stays inside the one they were searched for with.
            NODISCARD TOptional<SRayResult> Raycast(const FVector3& Start, const FVector3& End, float Radius, TFunctionRef<bool(ECS::FEntity)> Accept) const;

        private:

            struct FBody
            {
                ECS::FEntity                      Mesh = ECS::NullEntity;
                SkeletalUtils::FPosedBound        Bound;
                TOptional<FLagCompensationSample> Then;
            };

            CWorld&        World;
            TVector<FBody> Bodies;
        };

        // Host side, every entity whose hitbox a sphere touched at ViewTime.
        FUNCTION()
        NETWORKINGRUNTIME_API TVector<ECS::FEntity> OverlapSphere(CWorld* World, double ViewTime, FVector3 Center, float Radius);
    }
}
