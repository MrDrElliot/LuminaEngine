#include "RuntimePCH.h"
#include "DynamicMeshCommitSystem.h"

#include "SystemContext.h"
#include "SystemSingletons.h"
#include "Containers/Algorithm.h"
#include "Platform/Time/PlatformTime.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/TransformComponent.h"

namespace Lumina
{
    namespace DynamicMeshCommitSystemInternal
    {
        // Source triangles building at once, past which the rest wait for a later frame; one build always starts whatever its size.
        constexpr int32 kInFlightTriangleBudget = 2'000'000;

        // How long a Settle mesh has to go without a commit before its Quality pass.
        constexpr double kSettleSeconds = 1.0;
    }

    void CDynamicMeshCommitSystem::Configure()
    {
        // PostPhysics catches what scripts committed this frame, so a small build is done by FrameEnd and draws this frame.
        RequireUpdate(EUpdateStage::PostPhysics);
        RequireUpdate(EUpdateStage::FrameEnd);
        RequireUpdate(EUpdateStage::Paused);
    }

    void CDynamicMeshCommitSystem::OnStartup(const SExclusiveContext& Context)
    {
        // Before any commit, since a write to an untracked pool leaves no stamp for this system to find.
        Context.GetRegistry().TrackChanges<SDynamicMeshComponent>();
    }

    void CDynamicMeshCommitSystem::OnExclusiveUpdate(const SExclusiveContext& Context)
    {
        LUMINA_PROFILE_SCOPE();

        ECS::FRegistry& Registry = Context.GetRegistry();
        if (Registry.FindStorage(ECS::GetComponentTypeID<SDynamicMeshComponent>()) == nullptr)
        {
            return;
        }

        const double Now = PlatformTime::Seconds();
        FinishBuilds(Registry, Now);
        GatherChanges(Registry, Now);
        StartBuilds(Registry, Now);

        // After this run's own publishes, so they are not reported back next run.
        Cursor.Advance();
    }

    void CDynamicMeshCommitSystem::OnTeardown(const SExclusiveContext& Context)
    {
        // A running build holds only its job and the data it was given, so dropping them leaves nothing to wait on.
        Waiting.Reset();
        InFlight.Reset();
        Settling.Reset();
    }

    void CDynamicMeshCommitSystem::FinishBuilds(ECS::FRegistry& Registry, double Now)
    {
        const ECS::TComponentStorage<SDynamicMeshComponent> Storage = Registry.FindStorage<SDynamicMeshComponent>();
        for (int32 Index = InFlight.Num(); Index-- > 0;)
        {
            const FBuildInFlight& Build = InFlight[Index];
            if (!Build.Job->bDone.load(std::memory_order_acquire))
            {
                continue;
            }

            // Stamped, which is how the render scene and the resolve pass learn of the new mesh.
            if (SDynamicMeshComponent* Mesh = Storage.TryGet(Build.Entity))
            {
                if (Mesh->FinishBuild(Build.Job))
                {
                    WaitToSettle(Build.Entity, *Mesh, Now);
                }
            }
            InFlight.RemoveAtSwap(Index);
        }
    }

    void CDynamicMeshCommitSystem::GatherChanges(ECS::FRegistry& Registry, double Now)
    {
        const ECS::FSparseSet* Pool = Registry.FindStorage(ECS::GetComponentTypeID<SDynamicMeshComponent>());
        ChangedScratch.Reset();
        Pool->ForEachChangedSince(Cursor.LastRun, [&](ECS::FEntity Entity, uint32) { ChangedScratch.Add(Entity); });

        const ECS::TComponentStorage<SDynamicMeshComponent> Storage = Registry.FindStorage<SDynamicMeshComponent>();
        for (ECS::FEntity Entity : ChangedScratch)
        {
            const SDynamicMeshComponent& Mesh = Storage.Read(Entity);
            if (Mesh.QueuedData)
            {
                Waiting.Add(Entity);
            }
            else if (Mesh.SettleSource && !Mesh.BuildJob)
            {
                // A CommitImmediate, which settles like a queued build.
                WaitToSettle(Entity, Mesh, Now);
            }

            if (Mesh.NeedsUploadOnShow())
            {
                Storage.Get(Entity).UploadOnShow();
            }
        }
    }

    void CDynamicMeshCommitSystem::StartBuilds(ECS::FRegistry& Registry, double Now)
    {
        using namespace DynamicMeshCommitSystemInternal;

        const ECS::TComponentStorage<SDynamicMeshComponent> Storage = Registry.FindStorage<SDynamicMeshComponent>();

        int32 Building = 0;
        for (const FBuildInFlight& Build : InFlight)
        {
            Building += Build.Job->SourceTriangles;
        }
        const auto Start = [&](ECS::FEntity Entity, TSharedPtr<FDynamicMeshBuildJob> Job)
        {
            Building += Job->SourceTriangles;
            InFlight.Add({ Entity, Move(Job) });
        };
        const auto HasBudget = [&]() { return Building < kInFlightTriangleBudget || InFlight.IsEmpty(); };

        if (!Waiting.IsEmpty())
        {
            Algo::Sort(Waiting, [](ECS::FEntity Left, ECS::FEntity Right) { return Left.Value < Right.Value; });
            Waiting.SetNum(static_cast<int32>(Algo::Unique(Waiting) - Waiting.begin()));
            SortWaitingByDistance(Registry);

            int32 Kept = 0;
            for (ECS::FEntity Entity : Waiting)
            {
                const SDynamicMeshComponent* Mesh = Storage.TryRead(Entity);
                if (Mesh == nullptr || !Mesh->QueuedData)
                {
                    continue;
                }
                // A build still running for this mesh finishes first, so each commit waiting on it coalesces into one rebuild.
                if (!HasBudget() || (Mesh->BuildJob && !Mesh->BuildJob->bDone.load(std::memory_order_acquire)))
                {
                    Waiting[Kept++] = Entity;
                    continue;
                }
                if (TSharedPtr<FDynamicMeshBuildJob> Job = Storage.GetUntracked(Entity).StartQueuedBuild())
                {
                    Start(Entity, Move(Job));
                }
            }
            Waiting.SetNum(Kept);
        }

        for (int32 Index = Settling.Num(); Index-- > 0;)
        {
            const FSettleWait Wait = Settling[Index];
            const SDynamicMeshComponent* Mesh = Storage.TryRead(Wait.Entity);
            const bool bStale = Mesh == nullptr || Mesh->SettleSource.get() != Wait.Source || Mesh->IsCommitPending();
            if (!bStale && (Wait.ReadyTime > Now || !HasBudget()))
            {
                continue;
            }
            if (!bStale)
            {
                Start(Wait.Entity, Storage.GetUntracked(Wait.Entity).StartSettleBuild());
            }
            Settling.RemoveAtSwap(Index);
        }
    }

    void CDynamicMeshCommitSystem::SortWaitingByDistance(ECS::FRegistry& Registry)
    {
        const FResolvedSceneView* View = Registry.Ctx().Find<FResolvedSceneView>();
        const ECS::TComponentStorage<SGlobalTransformComponent> Transforms = Registry.FindStorage<SGlobalTransformComponent>();
        if (View == nullptr || !View->bHasView || !Transforms || Waiting.Num() < 2)
        {
            return;
        }

        const FVector3 Origin = View->ViewVolume.GetViewPosition();
        const auto DistanceSquared = [&](ECS::FEntity Entity)
        {
            const SGlobalTransformComponent* Transform = Transforms.TryRead(Entity);
            return Transform != nullptr ? Math::DistanceSquared(Transform->GetLocation(), Origin) : FLT_MAX;
        };
        Algo::Sort(Waiting, [&](ECS::FEntity Left, ECS::FEntity Right) { return DistanceSquared(Left) < DistanceSquared(Right); });
    }

    void CDynamicMeshCommitSystem::WaitToSettle(ECS::FEntity Entity, const SDynamicMeshComponent& Mesh, double Now)
    {
        if (!Mesh.SettleSource)
        {
            return;
        }
        Settling.Add({ Entity, Mesh.SettleSource.get(), Now + DynamicMeshCommitSystemInternal::kSettleSeconds });
    }
}
