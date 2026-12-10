#pragma once

#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "World/ECS/SparseSet.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Systems/ExclusiveSystem.h"
#include "DynamicMeshCommitSystem.generated.h"

namespace Lumina
{
    // The world's dynamic mesh commit queue, which finds commits through change ticks, builds them on the workers nearest first, and publishes them here.
    REFLECT()
    class RUNTIME_API CDynamicMeshCommitSystem : public CExclusiveSystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;
        void OnStartup(const SExclusiveContext& Context) override;
        void OnExclusiveUpdate(const SExclusiveContext& Context) override;
        void OnTeardown(const SExclusiveContext& Context) override;

    private:

        struct FBuildInFlight
        {
            ECS::FEntity                     Entity;
            TSharedPtr<FDynamicMeshBuildJob> Job;
        };

        struct FSettleWait
        {
            ECS::FEntity                 Entity;
            const FDynamicMeshBuildData* Source = nullptr;
            double                       ReadyTime = 0.0;
        };

        void FinishBuilds(ECS::FRegistry& Registry, double Now);
        void GatherChanges(ECS::FRegistry& Registry, double Now);
        void StartBuilds(ECS::FRegistry& Registry, double Now);
        void SortWaitingByDistance(ECS::FRegistry& Registry);
        void WaitToSettle(ECS::FEntity Entity, const SDynamicMeshComponent& Mesh, double Now);

        TVector<ECS::FEntity>   Waiting;
        TVector<FBuildInFlight> InFlight;
        TVector<FSettleWait>    Settling;
        TVector<ECS::FEntity>   ChangedScratch;
        ECS::FChangeCursor      Cursor;
    };
}
