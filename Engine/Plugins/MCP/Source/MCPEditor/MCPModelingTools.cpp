#include "MCPModelingTools.h"

#include "Agent/AgentEntityToken.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Modeling/ModelAssetBridge.h"
#include "Modeling/ModelingLibrary.h"
#include "Modeling/PolyMeshOps.h"
#include "Session/SessionOps.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/ModelComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Systems/ModelSystem.h"
#include "World/World.h"

namespace Lumina::MCP::MCPModelingToolsInternal
{
    bool ParseShape(const FString& Name, EModelShape& Out)
    {
        for (int32 Index = 0; Index < ModelPrimitives::ShapeCount; ++Index)
        {
            if (Name == ModelPrimitives::GetShapeName((EModelShape)Index))
            {
                Out = (EModelShape)Index;
                return true;
            }
        }
        return false;
    }

    bool ResolveModel(const FString& Token, CWorld*& OutWorld, ECS::FEntity& OutEntity, FString& OutError)
    {
        OutWorld = SessionOps::GetSceneWorld(OutError);
        if (OutWorld == nullptr)
        {
            return false;
        }
        if (!Agent::FEntityTokens::Resolve(OutWorld->GetEntityRegistry(), FStringView(Token), OutEntity, OutError))
        {
            return false;
        }
        if (OutWorld->TryGetComponent<SModelComponent>(OutEntity) == nullptr)
        {
            OutError = Format("Entity {} has no model.", Token);
            return false;
        }
        return true;
    }

    void Describe(CWorld* World, ECS::FEntity Entity, int32& OutFaces, int32& OutVertices, bool& bOutClosed)
    {
        OutFaces = CModelingLibrary::GetFaceCount(World, Entity);
        OutVertices = CModelingLibrary::GetVertexCount(World, Entity);
        bOutClosed = CModelingLibrary::IsClosed(World, Entity);
    }

    // Rebuilt inside the step, so a screenshot right after the call already shows the edit.
    void RebuildNow(CWorld* World, ECS::FEntity Entity)
    {
        SModelComponent* Model = World->TryGetComponent<SModelComponent>(Entity);
        SDynamicMeshComponent* Mesh = World->TryGetComponent<SDynamicMeshComponent>(Entity);
        if (Model != nullptr && Mesh != nullptr)
        {
            CModelSystem::Rebuild(*Model, *Mesh, World->TryGetComponent<SDynamicMeshColliderComponent>(Entity));
        }
    }
}

namespace Lumina
{
    using namespace MCP::MCPModelingToolsInternal;

    FString CModelingToolset::Create(const SModelCreateParams& In, SModelEntityResult& Out)
    {
        EModelShape Shape = EModelShape::Box;
        if (!ParseShape(In.Shape, Shape))
        {
            return Format("Shape '{}' is not one of Box, Plane, Ramp, Stairs, Cylinder, Cone, Sphere, Capsule, Torus, Arch or Pipe.", In.Shape);
        }

        FString Error;
        CWorld* World = SessionOps::GetSceneWorld(Error);
        if (World == nullptr)
        {
            return Error;
        }

        const auto Axis = [](float V) { return V > 0.0f ? V : 2.0f; };
        const FVector3 Size(Axis(In.Size.X), Axis(In.Size.Y), Axis(In.Size.Z));
        ECS::FEntity Created = ECS::NullEntity;
        SessionOps::RunCreationTransacted("Create Shape (agent)", [&]
        {
            Created = CModelingLibrary::CreateShape(World, Shape, FVector3(In.Location.X, In.Location.Y, In.Location.Z), Size, In.bCollision && !In.bCutter);
            if (In.bCutter && Created != ECS::NullEntity)
            {
                World->GetComponent<SModelComponent>(Created).bSubtractive = true;
                RebuildNow(World, Created);
            }
        }, Error);
        if (Created == ECS::NullEntity)
        {
            return Error.IsEmpty() ? FString("The world refused to create the shape.") : Error;
        }

        Out.Entity = Agent::FEntityTokens::Mint(World->GetEntityRegistry(), Created);
        Describe(World, Created, Out.Faces, Out.Vertices, Out.bClosed);
        return {};
    }

    FString CModelingToolset::Edit(const SModelEditParams& In, SModelEditResult& Out)
    {
        FString Error;
        CWorld* World = nullptr;
        ECS::FEntity Entity = ECS::NullEntity;
        if (!ResolveModel(In.Entity, World, Entity, Error))
        {
            return Error;
        }

        TVector<int32> Faces = In.Faces;
        const FVector3 Facing(In.FacingDirection.X, In.FacingDirection.Y, In.FacingDirection.Z);
        if (Math::Length(Facing) > 1e-4f)
        {
            CModelingLibrary::FindFacesFacing(World, Entity, Math::Normalize(Facing), In.FacingAngle, Faces);
            if (Faces.IsEmpty())
            {
                return "No face points that way.";
            }
        }

        ECS::FEntity Other = ECS::NullEntity;
        if (In.Operation == "Boolean")
        {
            CWorld* OtherWorld = nullptr;
            if (!ResolveModel(In.Other, OtherWorld, Other, Error))
            {
                return Error;
            }
        }

        bool bDone = false;
        FString OperationError;
        const auto Run = [&]
        {
            const FString& Op = In.Operation;
            if (Op == "Extrude")
            {
                bDone = CModelingLibrary::ExtrudeFaces(World, Entity, Faces, In.Amount, In.bFlag, Out.Faces);
            }
            else if (Op == "Inset")
            {
                bDone = CModelingLibrary::InsetFaces(World, Entity, Faces, In.Amount, 0.0f, In.bFlag, Out.Faces);
            }
            else if (Op == "Bevel")
            {
                TVector<int32> Edges = In.EdgeVertices;
                if (Edges.IsEmpty())
                {
                    CModelingLibrary::GetFaceEdges(World, Entity, Faces, Edges);
                }
                bDone = CModelingLibrary::BevelEdges(World, Entity, Edges, In.Amount, In.Count);
            }
            else if (Op == "LoopCut")
            {
                bDone = In.EdgeVertices.Num() >= 2 && CModelingLibrary::LoopCut(World, Entity, In.EdgeVertices[0], In.EdgeVertices[1], In.Count);
            }
            else if (Op == "Delete")
            {
                bDone = CModelingLibrary::DeleteFaces(World, Entity, Faces);
            }
            else if (Op == "Subdivide")
            {
                bDone = CModelingLibrary::Subdivide(World, Entity, Faces, In.Count, In.bFlag);
            }
            else if (Op == "Material")
            {
                bDone = CModelingLibrary::SetFaceMaterial(World, Entity, Faces, In.Count);
            }
            else if (Op == "ProjectUVs")
            {
                const EModelUVProjection Projection = In.Mode == "Planar" ? EModelUVProjection::Planar
                                                    : In.Mode == "Cylindrical" ? EModelUVProjection::Cylindrical : EModelUVProjection::Box;
                bDone = CModelingLibrary::ProjectUVs(World, Entity, Faces, Projection, In.Amount > 0.0f ? In.Amount : 1.0f);
            }
            else if (Op == "HardenByAngle")
            {
                bDone = CModelingLibrary::SetHardEdgesByAngle(World, Entity, In.Amount);
            }
            else if (Op == "Mirror")
            {
                bDone = CModelingLibrary::Mirror(World, Entity, In.Count);
            }
            else if (Op == "MakeEditable")
            {
                bDone = CModelingLibrary::MakeEditable(World, Entity);
            }
            else if (Op == "Boolean")
            {
                const EModelBooleanOp Operation = In.Mode == "Union" ? EModelBooleanOp::Union
                                                : In.Mode == "Intersect" ? EModelBooleanOp::Intersect : EModelBooleanOp::Subtract;
                bDone = CModelingLibrary::Boolean(World, Entity, Other, Operation, true);
                if (!bDone)
                {
                    OperationError = "The boolean was refused. Both models must be closed.";
                }
            }
            else
            {
                OperationError = Format("Operation '{}' is not one of Extrude, Inset, Bevel, LoopCut, Delete, Subdivide, Material, ProjectUVs, HardenByAngle, Mirror, Boolean or MakeEditable.", Op);
            }
            if (bDone)
            {
                RebuildNow(World, Entity);
            }
        };

        // A boolean also destroys the other model, so it needs the whole-world step rather than one entity's.
        const FName Label(Format("Model {} (agent)", In.Operation));
        const bool bTransacted = In.Operation == "Boolean" ? SessionOps::RunTransacted(Label, Run, Error) : SessionOps::RunTransacted(Label, Run, Error, { Entity });
        if (!bTransacted)
        {
            return Error;
        }
        if (!OperationError.IsEmpty())
        {
            return OperationError;
        }
        if (!bDone)
        {
            return "The operation changed nothing.";
        }
        Describe(World, Entity, Out.TotalFaces, Out.TotalVertices, Out.bClosed);
        return {};
    }

    FString CModelingToolset::SaveAsStaticMesh(const SModelSaveParams& In, SModelEntityResult& Out)
    {
        FString Error;
        CWorld* World = nullptr;
        ECS::FEntity Entity = ECS::NullEntity;
        if (!ResolveModel(In.Entity, World, Entity, Error))
        {
            return Error;
        }

        TStrongObjectPtr<CStaticMesh> Asset = ModelAssetBridge::SaveAsStaticMesh(World->GetComponent<SModelComponent>(Entity), In.Path, Error);
        if (Asset == nullptr)
        {
            return Error;
        }
        Out.Entity = In.Entity;
        if (!In.bReplace)
        {
            return {};
        }

        const bool bHadCollider = World->TryGetComponent<SDynamicMeshColliderComponent>(Entity) != nullptr;
        if (!SessionOps::RunTransacted("Replace with Static Mesh (agent)", [&]
        {
            World->RemoveComponent<SModelComponent>(Entity);
            World->RemoveComponent<SDynamicMeshComponent>(Entity);
            if (bHadCollider)
            {
                World->RemoveComponent<SDynamicMeshColliderComponent>(Entity);
                World->EmplaceComponent<SMeshColliderComponent>(Entity);
            }
            World->EmplaceComponent<SStaticMeshComponent>(Entity).StaticMesh = Asset;
        }, Error))
        {
            return Error;
        }
        return {};
    }

    FString CModelingToolset::ConvertStaticMesh(const FString& Token, SModelEntityResult& Out)
    {
        FString Error;
        CWorld* World = SessionOps::GetSceneWorld(Error);
        if (World == nullptr)
        {
            return Error;
        }
        ECS::FEntity Entity = ECS::NullEntity;
        if (!Agent::FEntityTokens::Resolve(World->GetEntityRegistry(), FStringView(Token), Entity, Error))
        {
            return Error;
        }
        const SStaticMeshComponent* Source = World->TryGetComponent<SStaticMeshComponent>(Entity);
        if (Source == nullptr || Source->StaticMesh == nullptr)
        {
            return Format("Entity {} has no static mesh.", Token);
        }

        SModelComponent Model;
        Model.bParametric = false;
        if (!ModelAssetBridge::ReadStaticMesh(Source->StaticMesh.Get(), Model.Mesh))
        {
            return "The mesh has no readable triangles.";
        }
        Model.Materials = Source->StaticMesh->Materials;
        for (int32 Slot = 0; Slot < Model.Materials.Num(); ++Slot)
        {
            Model.Materials[Slot] = Source->GetMaterialForSlot((uint32)Slot);
        }

        const bool bHadCollider = World->TryGetComponent<SMeshColliderComponent>(Entity) != nullptr;
        if (!SessionOps::RunTransacted("Edit Static Mesh as Model (agent)", [&]
        {
            World->RemoveComponent<SStaticMeshComponent>(Entity);
            if (bHadCollider)
            {
                World->RemoveComponent<SMeshColliderComponent>(Entity);
                World->EmplaceComponent<SDynamicMeshColliderComponent>(Entity);
            }
            World->EmplaceComponent<SModelComponent>(Entity) = Move(Model);
            World->EmplaceComponent<SDynamicMeshComponent>(Entity);
            RebuildNow(World, Entity);
        }, Error))
        {
            return Error;
        }

        Out.Entity = Token;
        Describe(World, Entity, Out.Faces, Out.Vertices, Out.bClosed);
        return {};
    }
}
