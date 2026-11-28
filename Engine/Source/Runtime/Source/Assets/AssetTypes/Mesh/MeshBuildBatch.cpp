#include "MeshBuildBatch.h"

#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Profiler/Profile.h"
#include "TaskSystem/TaskSystem.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/DynamicMeshComponent.h"

namespace Lumina
{
    namespace
    {
        thread_local uint32 GBatchDepth = 0;
        thread_local TVector<TStrongObjectPtr<CMesh>> GPendingMeshes;

        void FinishDynamicMeshes(ECS::FRegistry& Registry)
        {
            TVector<SDynamicMeshComponent*> Pending;
            const ECS::TComponentStorage<SDynamicMeshComponent> Storage = Registry.FindStorage<SDynamicMeshComponent>();
            for (ECS::FEntity Entity : Registry.View<const SDynamicMeshComponent>())
            {
                // Read first and written untracked, since the commit republishes render data that the resolve pass polls by version.
                if (Storage.Read(Entity).bCommitPending)
                {
                    SDynamicMeshComponent& Mesh = Storage.GetUntracked(Entity);
                    Mesh.bCommitPending = false;
                    Pending.Add(&Mesh);
                }
            }

            if (Pending.IsEmpty())
            {
                return;
            }

            // Each commit touches only its own component, and nothing adds or removes components while this runs.
            LUMINA_PROFILE_SECTION("Batched Dynamic Mesh Commits");
            Jobs::ParallelFor((uint32)Pending.Num(), [&Pending](uint32 Index)
            {
                Pending[Index]->CommitNow();
            });
        }

        void FinishStaticMeshes()
        {
            if (GPendingMeshes.IsEmpty())
            {
                return;
            }

            TVector<TStrongObjectPtr<CMesh>> Meshes = Move(GPendingMeshes);
            GPendingMeshes.Reset();

            LUMINA_PROFILE_SECTION("Batched Mesh Builds");
            Jobs::ParallelFor((uint32)Meshes.Num(), [&Meshes](uint32 Index)
            {
                if (CMesh* Mesh = Meshes[Index].Get())
                {
                    Mesh->BuildDeferredMeshlets();
                }
            });

            // Uploads and resolve-cache invalidation stay on this thread.
            for (const TStrongObjectPtr<CMesh>& Mesh : Meshes)
            {
                if (Mesh.Get() != nullptr)
                {
                    Mesh->UploadDeferredBuffers();
                }
            }
        }
    }

    FMeshBuildBatchScope::FMeshBuildBatchScope(ECS::FRegistry& InRegistry)
        : Registry(&InRegistry)
    {
        ++GBatchDepth;
    }

    FMeshBuildBatchScope::~FMeshBuildBatchScope()
    {
        // Closed first, so a build that finishing triggers runs at once rather than joining a batch nobody will flush.
        --GBatchDepth;
        FinishDynamicMeshes(*Registry);
        if (GBatchDepth == 0)
        {
            FinishStaticMeshes();
        }
    }

    bool FMeshBuildBatchScope::IsOpen()
    {
        return GBatchDepth > 0;
    }

    void FMeshBuildBatchScope::DeferMeshlets(CMesh* Mesh)
    {
        GPendingMeshes.Emplace(Mesh);
    }
}
