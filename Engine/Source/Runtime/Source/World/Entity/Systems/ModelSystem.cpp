#include "RuntimePCH.h"
#include "ModelSystem.h"

#include "SystemContext.h"
#include "Modeling/ModelMeshBuild.h"
#include "TaskSystem/TaskSystem.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/ModelComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"

namespace Lumina
{
    namespace ModelSystemInternal
    {
        constexpr uint32 kParallelThreshold = 8;

        void ApplyMaterials(SModelComponent& Model, SDynamicMeshComponent& Mesh)
        {
            Mesh.MaterialOverrides.Reset();
            for (const TStrongObjectPtr<CMaterialInterface>& Material : Model.Materials)
            {
                Mesh.MaterialOverrides.Add(Material);
            }
            Model.BuiltMaterialsKey = Model.ComputeMaterialsKey();
        }

        void CommitColliderFor(const SModelComponent& Model, SDynamicMeshColliderComponent& Collider)
        {
            TVector<FVector3> Positions;
            TVector<uint32> Indices;
            if (!Model.bSubtractive)
            {
                ModelMeshBuild::BuildCollision(Model.Mesh, Positions, Indices);
            }
            Collider.Commit(Move(Positions), Move(Indices));
        }

        // Stages the render streams and returns false when there is nothing to draw.
        bool Stage(SModelComponent& Model, SDynamicMeshComponent& Mesh, SDynamicMeshColliderComponent* Collider)
        {
            Model.SyncParametricMesh();
            Model.BuiltHash = Model.ComputeBuildHash();
            Model.bBuilt    = true;

            if (Collider != nullptr)
            {
                CommitColliderFor(Model, *Collider);
            }

            FDynamicMeshBuildData Data;
            if (!Model.bSubtractive)
            {
                ModelMeshBuild::BuildRender(Model.Mesh, Model.SmoothAngle, Model.UVScale, Data);
            }

            if (Data.Indices.IsEmpty())
            {
                Mesh.ClearMesh();
                return false;
            }

            // The overrides have to land before the commit, which is what resolves the surface materials.
            ApplyMaterials(Model, Mesh);
            Mesh.SetBuildData(Move(Data));
            return true;
        }
    }

    void CModelSystem::Configure()
    {
        QueuesNoCommands();

        RequireUpdate(EUpdateStage::FrameStart);
        RequireUpdate(EUpdateStage::Paused);
    }

    bool CModelSystem::Rebuild(SModelComponent& Model, SDynamicMeshComponent& Mesh, SDynamicMeshColliderComponent* Collider)
    {
        Mesh.BuildProfile = EDynamicMeshBuildProfile::Settle;
        return ModelSystemInternal::Stage(Model, Mesh, Collider) && Mesh.Commit();
    }

    bool CModelSystem::RebuildImmediate(SModelComponent& Model, SDynamicMeshComponent& Mesh, SDynamicMeshColliderComponent* Collider)
    {
        Mesh.BuildProfile = EDynamicMeshBuildProfile::Fast;
        return ModelSystemInternal::Stage(Model, Mesh, Collider) && Mesh.CommitImmediate();
    }

    void CModelSystem::GatherDirty()
    {
        DirtyScratch.Reset();
        ColliderScratch.Reset();
        MaterialScratch.Reset();
        DirtyLookup.BeginPass(ChangedModels.View(), NewColliders.View());

        ChangedModels.ForEach([&](ECS::FEntity Entity, const SModelComponent& Model, const SDynamicMeshComponent&)
        {
            if (!Model.bBuilt || Model.BuiltHash != Model.ComputeBuildHash())
            {
                DirtyScratch.Add(Entity);
                DirtyLookup.ByEntityIndex[Entity.GetIndex()] = { Entity, DirtyLookup.Stamp };
            }
            else if (Model.BuiltMaterialsKey != Model.ComputeMaterialsKey())
            {
                MaterialScratch.Add(Entity);
            }
        });

        // A rebuild already commits the collider, and so does a caller that built with it in place.
        NewColliders.ForEach([&](ECS::FEntity Entity, const SModelComponent&, const SDynamicMeshComponent&)
        {
            const SDynamicMeshColliderComponent& Collider = NewColliders.Get<SDynamicMeshColliderComponent>(Entity);
            if (DirtyLookup.Find(Entity) == nullptr && Collider.LoadGeometryVersion() == 0)
            {
                ColliderScratch.Add(Entity);
            }
        });
    }

    void CModelSystem::OnUpdate(const SSystemContext& Context)
    {
        using namespace ModelSystemInternal;

        GatherDirty();

        for (ECS::FEntity Entity : MaterialScratch)
        {
            SDynamicMeshComponent& Mesh = Builds.Get<SDynamicMeshComponent>(Entity);
            ApplyMaterials(Builds.Get<SModelComponent>(Entity), Mesh);
            Mesh.MarkRenderStateDirty();
        }

        for (ECS::FEntity Entity : ColliderScratch)
        {
            CommitCollision(Builds.Get<SModelComponent>(Entity), Colliders.Get<SDynamicMeshColliderComponent>(Entity));
        }

        if (DirtyScratch.IsEmpty())
        {
            return;
        }

        const auto RebuildOne = [&](uint32 Index)
        {
            const ECS::FEntity Entity = DirtyScratch[Index];
            Rebuild(Builds.Get<SModelComponent>(Entity), Builds.Get<SDynamicMeshComponent>(Entity), Colliders.TryGet<SDynamicMeshColliderComponent>(Entity));
        };

        Jobs::ParallelForOrSerial((uint32)DirtyScratch.Num(), kParallelThreshold, RebuildOne, 1);
    }

    void CModelSystem::CommitCollision(const SModelComponent& Model, SDynamicMeshColliderComponent& Collider)
    {
        ModelSystemInternal::CommitColliderFor(Model, Collider);
    }
}
