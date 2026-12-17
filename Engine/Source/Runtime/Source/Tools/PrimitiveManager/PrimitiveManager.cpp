#include "Core/Threading/Thread.h"
#include "RuntimePCH.h"
#include "PrimitiveManager.h"

#include "Core/Engine/Engine.h"
#include "Core/Object/Package/Package.h"
#include "Renderer/MeshDistanceField.h"
#include "Renderer/RenderManager.h"
#include "TaskSystem/TaskSystem.h"
#include "Tools/Import/ImportHelpers.h"
#include "World/Scene/RenderScene/SceneMeshes.h"

namespace Lumina
{
    void FPrimitiveManager::Initialize()
    {
        struct FPrimitive
        {
            TStrongObjectPtr<CStaticMesh>&  Mesh;
            const char*                     ObjectName;
            const char*                     SurfaceID;
            const char*                     DeterministicTag;
            bool                            bDistanceField;
            void                            (*Generate)(TVector<FSourceVertex>&, TVector<uint32>&);
            TUniquePtr<FMeshResource>       Resource;
        };

        // The plane is a single sheet, which a signed field cannot describe.
        FPrimitive Primitives[] =
        {
            { CubeMesh,     "EngineCubeMesh",     "CubeMesh",     "Engine.PrimitiveMesh.Cube",     true,  PrimitiveMeshes::GenerateCube },
            { SphereMesh,   "EngineSphereMesh",   "SphereMesh",   "Engine.PrimitiveMesh.Sphere",   true,  [](auto& V, auto& I) { PrimitiveMeshes::GenerateSphere(V, I); } },
            { PlaneMesh,    "EnginePlaneMesh",    "PlaneMesh",    "Engine.PrimitiveMesh.Plane",    false, PrimitiveMeshes::GeneratePlane },
            { CylinderMesh, "EngineCylinderMesh", "CylinderMesh", "Engine.PrimitiveMesh.Cylinder", true,  [](auto& V, auto& I) { PrimitiveMeshes::GenerateCylinder(V, I); } },
            { ConeMesh,     "EngineConeMesh",     "ConeMesh",     "Engine.PrimitiveMesh.Cone",     true,  [](auto& V, auto& I) { PrimitiveMeshes::GenerateCone(V, I); } },
            { CapsuleMesh,  "EngineCapsuleMesh",  "CapsuleMesh",  "Engine.PrimitiveMesh.Capsule",  true,  [](auto& V, auto& I) { PrimitiveMeshes::GenerateCapsule(V, I); } },
        };

        SDistanceFieldBuildSettings FieldSettings;
        FieldSettings.bEnabled   = true;
        FieldSettings.Resolution = 32;

        // Meshlets and the distance field are the whole cost and touch only their own resource, so the primitives build side by side.
        Jobs::ParallelFor((uint32)std::size(Primitives), [&](uint32 Index)
        {
            FPrimitive& Primitive = Primitives[Index];
            Primitive.Resource = MakeUnique<FMeshResource>();
            FMeshResource& Resource = *Primitive.Resource;

            // Scatters the interleaved build array into the resource's structure-of-arrays streams.
            TVector<FSourceVertex> GeneratedVerts;
            Primitive.Generate(GeneratedVerts, Resource.Indices);
            Resource.ReserveVertices(GeneratedVerts.Num());
            for (const FSourceVertex& V : GeneratedVerts)
            {
                Resource.AppendVertex(V);
            }

            FGeometrySurface Surface;
            Surface.ID = Primitive.SurfaceID;
            Surface.IndexCount = (uint32)Resource.Indices.Num();
            Surface.StartIndex = 0;
            Surface.MaterialIndex = 0;
            Resource.GeometrySurfaces.Add(Surface);

            // Baked before staging, since the live resource only publishes once its upload lands, and the field rides that upload.
            if (Primitive.bDistanceField && TryRender() != nullptr)
            {
                Import::Mesh::GenerateMeshlets(Resource);
                DistanceField::Build(Resource, FieldSettings, Resource.DistanceField);
            }
        }, 1);

        // Transient package with stable GUIDs so worlds reference them across save/load without disk files.
        CPackage* TransientPackage = CPackage::GetTransientPackage();
        for (FPrimitive& Primitive : Primitives)
        {
            Primitive.Mesh = NewObject<CStaticMesh>(TransientPackage, Primitive.ObjectName, FGuid::NewDeterministic(Primitive.DeterministicTag));
            Primitive.Mesh->Materials.SetNum(1);
            if (Primitive.bDistanceField && TryRender() != nullptr)
            {
                Primitive.Mesh->DistanceFieldSettings.bEnabled   = FieldSettings.bEnabled;
                Primitive.Mesh->DistanceFieldSettings.Resolution = FieldSettings.Resolution;
            }
            Primitive.Mesh->SetMeshResource(Move(Primitive.Resource));
        }
    }

    CStaticMesh* FPrimitiveManager::Get(EPrimitiveShape Shape) const
    {
        switch (Shape)
        {
        case EPrimitiveShape::Cube:     return CubeMesh.Get();
        case EPrimitiveShape::Sphere:   return SphereMesh.Get();
        case EPrimitiveShape::Plane:    return PlaneMesh.Get();
        case EPrimitiveShape::Cylinder: return CylinderMesh.Get();
        case EPrimitiveShape::Cone:     return ConeMesh.Get();
        case EPrimitiveShape::Capsule:  return CapsuleMesh.Get();
        }
        return nullptr;
    }
}
