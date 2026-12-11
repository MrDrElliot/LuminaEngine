#include "ModelingLibrary.h"

#include "PolyBoolean.h"
#include "PolyMeshOps.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/ModelComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Systems/ModelSystem.h"
#include "World/World.h"

namespace Lumina
{
    namespace ModelingLibraryInternal
    {
        SModelComponent* FindModel(CWorld* World, ECS::FEntity Entity)
        {
            if (World == nullptr || !World->IsValidEntity(Entity))
            {
                return nullptr;
            }
            return World->TryGetComponent<SModelComponent>(Entity);
        }

        // Every edit goes through here, so a parametric shape is frozen before its polygons change. CModelSystem rebuilds it on its next tick.
        template<typename TEdit>
        bool Edit(CWorld* World, ECS::FEntity Entity, TEdit&& Operation)
        {
            SModelComponent* Model = FindModel(World, Entity);
            if (Model == nullptr)
            {
                return false;
            }
            Model->SyncParametricMesh();
            Model->bParametric = false;
            Operation(Model->Mesh);
            return true;
        }

        TVector<int32> FacesOrAll(const SPolyMesh& Mesh, const TVector<int32>& Faces)
        {
            TVector<int32> Out;
            if (Faces.IsEmpty())
            {
                Out.SetNum(Mesh.NumFaces());
                Algo::Iota(Out, 0);
                return Out;
            }
            for (int32 Face : Faces)
            {
                if (Face >= 0 && Face < Mesh.NumFaces())
                {
                    Out.Add(Face);
                }
            }
            return Out;
        }

        TVector<uint64> EdgeKeys(const SPolyMesh& Mesh, const TVector<int32>& Pairs)
        {
            TVector<uint64> Out;
            for (int32 Index = 0; Index + 1 < Pairs.Num(); Index += 2)
            {
                const int32 A = Pairs[Index];
                const int32 B = Pairs[Index + 1];
                if (A >= 0 && B >= 0 && A < Mesh.NumVertices() && B < Mesh.NumVertices() && A != B)
                {
                    Out.Add(SPolyMesh::EdgeKey((uint32)A, (uint32)B));
                }
            }
            return Out;
        }
    }

    using namespace ModelingLibraryInternal;

    ECS::FEntity CModelingLibrary::CreateShape(CWorld* World, EModelShape Shape, FVector3 Location, FVector3 Size, bool bCollision)
    {
        if (World == nullptr)
        {
            return ECS::NullEntity;
        }
        const ECS::FEntity Entity = World->ConstructEntity(FName(ModelPrimitives::GetShapeName(Shape)), FTransform(Location, FVector3(0.0f), FVector3(1.0f)));
        SModelComponent& Model = World->EmplaceComponent<SModelComponent>(Entity);
        Model.Primitive.Shape = Shape;
        Model.Primitive.Size = Math::Max(Size, FVector3(0.01f));
        SDynamicMeshComponent& Mesh = World->EmplaceComponent<SDynamicMeshComponent>(Entity);
        SDynamicMeshColliderComponent* Collider = bCollision ? &World->EmplaceComponent<SDynamicMeshColliderComponent>(Entity) : nullptr;
        CModelSystem::Rebuild(World->GetComponent<SModelComponent>(Entity), Mesh, Collider);
        return Entity;
    }

    bool CModelingLibrary::MakeEditable(CWorld* World, ECS::FEntity Entity)
    {
        return Edit(World, Entity, [](SPolyMesh&) {});
    }

    int32 CModelingLibrary::GetFaceCount(CWorld* World, ECS::FEntity Entity)
    {
        SModelComponent* Model = FindModel(World, Entity);
        if (Model == nullptr)
        {
            return 0;
        }
        Model->SyncParametricMesh();
        return Model->Mesh.NumFaces();
    }

    int32 CModelingLibrary::GetVertexCount(CWorld* World, ECS::FEntity Entity)
    {
        SModelComponent* Model = FindModel(World, Entity);
        if (Model == nullptr)
        {
            return 0;
        }
        Model->SyncParametricMesh();
        return Model->Mesh.NumVertices();
    }

    FVector3 CModelingLibrary::GetFaceCenter(CWorld* World, ECS::FEntity Entity, int32 Face)
    {
        SModelComponent* Model = FindModel(World, Entity);
        if (Model == nullptr)
        {
            return FVector3(0.0f);
        }
        Model->SyncParametricMesh();
        return Face >= 0 && Face < Model->Mesh.NumFaces() ? Model->Mesh.FaceCenter(Face) : FVector3(0.0f);
    }

    FVector3 CModelingLibrary::GetFaceNormal(CWorld* World, ECS::FEntity Entity, int32 Face)
    {
        SModelComponent* Model = FindModel(World, Entity);
        if (Model == nullptr)
        {
            return FVector3(0.0f);
        }
        Model->SyncParametricMesh();
        return Face >= 0 && Face < Model->Mesh.NumFaces() ? Model->Mesh.FaceNormal(Face) : FVector3(0.0f);
    }

    void CModelingLibrary::GetFaceVertices(CWorld* World, ECS::FEntity Entity, int32 Face, TVector<int32>& OutVertices)
    {
        OutVertices.Reset();
        SModelComponent* Model = FindModel(World, Entity);
        if (Model == nullptr)
        {
            return;
        }
        Model->SyncParametricMesh();
        if (Face >= 0 && Face < Model->Mesh.NumFaces())
        {
            for (uint32 Vertex : Model->Mesh.FaceVertices(Face))
            {
                OutVertices.Add((int32)Vertex);
            }
        }
    }

    void CModelingLibrary::GetFaceEdges(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, TVector<int32>& OutEdgeVertices)
    {
        OutEdgeVertices.Reset();
        SModelComponent* Model = FindModel(World, Entity);
        if (Model == nullptr)
        {
            return;
        }
        Model->SyncParametricMesh();
        FPolySelection Selection;
        Selection.Faces = FacesOrAll(Model->Mesh, Faces);
        for (uint64 Key : PolyOps::EdgesOf(Model->Mesh, Selection, EPolyElement::Face))
        {
            OutEdgeVertices.Add((int32)SPolyMesh::EdgeLow(Key));
            OutEdgeVertices.Add((int32)SPolyMesh::EdgeHigh(Key));
        }
    }

    void CModelingLibrary::FindFacesFacing(CWorld* World, ECS::FEntity Entity, FVector3 Direction, float MaxAngleDegrees, TVector<int32>& OutFaces)
    {
        OutFaces.Reset();
        SModelComponent* Model = FindModel(World, Entity);
        if (Model == nullptr)
        {
            return;
        }
        Model->SyncParametricMesh();
        OutFaces = PolyOps::SelectByNormal(Model->Mesh, Direction, MaxAngleDegrees).Faces;
    }

    bool CModelingLibrary::ExtrudeFaces(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, float Distance, bool bIndividual, TVector<int32>& OutFaces)
    {
        return Edit(World, Entity, [&](SPolyMesh& Mesh)
        {
            OutFaces = PolyOps::ExtrudeFaces(Mesh, FacesOrAll(Mesh, Faces), Distance, bIndividual).Faces;
        });
    }

    bool CModelingLibrary::InsetFaces(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, float Thickness, float Depth, bool bIndividual, TVector<int32>& OutFaces)
    {
        return Edit(World, Entity, [&](SPolyMesh& Mesh)
        {
            OutFaces = PolyOps::InsetFaces(Mesh, FacesOrAll(Mesh, Faces), Thickness, Depth, bIndividual).Faces;
        });
    }

    bool CModelingLibrary::BevelEdges(CWorld* World, ECS::FEntity Entity, const TVector<int32>& EdgeVertices, float Width, int32 Segments, float Profile)
    {
        return Edit(World, Entity, [&](SPolyMesh& Mesh)
        {
            PolyOps::BevelEdges(Mesh, EdgeKeys(Mesh, EdgeVertices), Width, Math::Clamp(Segments, 1, 64), Profile);
        });
    }

    bool CModelingLibrary::LoopCut(CWorld* World, ECS::FEntity Entity, int32 VertexA, int32 VertexB, int32 Cuts)
    {
        return Edit(World, Entity, [&](SPolyMesh& Mesh)
        {
            if (VertexA >= 0 && VertexB >= 0 && VertexA < Mesh.NumVertices() && VertexB < Mesh.NumVertices())
            {
                PolyOps::LoopCut(Mesh, (uint32)VertexA, (uint32)VertexB, Math::Clamp(Cuts, 1, 64));
            }
        });
    }

    bool CModelingLibrary::DeleteFaces(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces)
    {
        return Edit(World, Entity, [&](SPolyMesh& Mesh) { PolyOps::DeleteFaces(Mesh, FacesOrAll(Mesh, Faces)); });
    }

    bool CModelingLibrary::Subdivide(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, int32 Levels, bool bSmooth)
    {
        return Edit(World, Entity, [&](SPolyMesh& Mesh) { PolyOps::Subdivide(Mesh, FacesOrAll(Mesh, Faces), Math::Clamp(Levels, 1, 4), bSmooth); });
    }

    bool CModelingLibrary::SetFaceMaterial(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, int32 Slot)
    {
        return Edit(World, Entity, [&](SPolyMesh& Mesh) { PolyOps::SetFaceMaterial(Mesh, FacesOrAll(Mesh, Faces), (uint32)Math::Max(Slot, 0)); });
    }

    bool CModelingLibrary::ProjectUVs(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, EModelUVProjection Projection, float TileSize)
    {
        return Edit(World, Entity, [&](SPolyMesh& Mesh)
        {
            PolyOps::ProjectUVs(Mesh, FacesOrAll(Mesh, Faces), (EPolyUVProjection)Projection, Math::Max(TileSize, 0.001f));
        });
    }

    bool CModelingLibrary::SetHardEdgesByAngle(CWorld* World, ECS::FEntity Entity, float AngleDegrees)
    {
        return Edit(World, Entity, [&](SPolyMesh& Mesh) { PolyOps::SetHardEdgesByAngle(Mesh, AngleDegrees); });
    }

    bool CModelingLibrary::Mirror(CWorld* World, ECS::FEntity Entity, int32 Axis)
    {
        if (Axis < 0 || Axis > 2)
        {
            return false;
        }
        return Edit(World, Entity, [&](SPolyMesh& Mesh)
        {
            FVector3 Normal(0.0f);
            Normal[Axis] = 1.0f;
            PolyOps::Mirror(Mesh, FVector3(0.0f), Normal);
        });
    }

    bool CModelingLibrary::Boolean(CWorld* World, ECS::FEntity Target, ECS::FEntity Other, EModelBooleanOp Operation, bool bConsumeOther)
    {
        SModelComponent* TargetModel = FindModel(World, Target);
        SModelComponent* OtherModel = FindModel(World, Other);
        if (TargetModel == nullptr || OtherModel == nullptr || Target == Other)
        {
            return false;
        }
        TargetModel->SyncParametricMesh();
        OtherModel->SyncParametricMesh();

        const FMatrix4 OtherToTarget = Math::Inverse(World->GetEntityTransform(Target).GetMatrix()) * World->GetEntityTransform(Other).GetMatrix();
        SPolyMesh Result;
        if (PolyBoolean::Apply(TargetModel->Mesh, OtherModel->Mesh, OtherToTarget, (EPolyBooleanOp)Operation, Result) == EPolyBooleanResult::OpenInput)
        {
            return false;
        }
        TargetModel->Mesh = Move(Result);
        TargetModel->bParametric = false;
        if (bConsumeOther)
        {
            World->DestroyEntity(Other);
        }
        return true;
    }

    bool CModelingLibrary::IsClosed(CWorld* World, ECS::FEntity Entity)
    {
        SModelComponent* Model = FindModel(World, Entity);
        if (Model == nullptr)
        {
            return false;
        }
        Model->SyncParametricMesh();
        return PolyOps::IsClosed(Model->Mesh);
    }
}
