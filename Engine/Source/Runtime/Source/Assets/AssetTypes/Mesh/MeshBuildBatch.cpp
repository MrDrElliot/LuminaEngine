#include "MeshBuildBatch.h"

#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Profiler/Profile.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina
{
    namespace
    {
        thread_local uint32 GBatchDepth = 0;
        thread_local TVector<TStrongObjectPtr<CMesh>> GPendingMeshes;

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

    FMeshBuildBatchScope::FMeshBuildBatchScope()
    {
        ++GBatchDepth;
    }

    FMeshBuildBatchScope::~FMeshBuildBatchScope()
    {
        // Closed first, so a build that finishing triggers runs at once rather than joining a batch nobody will flush.
        --GBatchDepth;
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
