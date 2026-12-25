#include "RuntimePCH.h"
#include "World/Subsystems/SpawnSubsystem.h"

#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Core/Object/Package/Package.h"
#include "Renderer/Vertex.h"
#include "Tools/PrimitiveManager/PrimitiveManager.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/World.h"

namespace Lumina
{
    ECS::FEntity CSpawnSubsystem::SpawnStaticMesh(CStaticMesh* Mesh, const FTransform& SpawnTransform, CMaterialInterface* Material, ECS::FEntity Parent)
    {
        CWorld* World = GetWorld();
        if (World == nullptr || Mesh == nullptr)
        {
            return ECS::NullEntity;
        }

        const ECS::FEntity Entity = World->ConstructEntity("StaticMesh", SpawnTransform);
        SStaticMeshComponent& Component = World->EmplaceComponent<SStaticMeshComponent>(Entity);
        Component.SetStaticMesh(Mesh);
        for (uint32 Slot = 0; Material != nullptr && Slot < Math::Max(Mesh->GetNumMaterials(), 1u); ++Slot)
        {
            Component.SetMaterialAtSlot(Material, Slot);
        }

        if (Parent != ECS::NullEntity)
        {
            World->SetParent(Entity, Parent);
        }
        return Entity;
    }

    TStrongObjectPtr<CStaticMesh> CSpawnSubsystem::CreateStaticMesh(const float* Positions, int32 PositionFloats,
        const float* Normals, int32 NormalFloats, const float* UVs, int32 UVFloats,
        const float* Colors, int32 ColorFloats, const uint32* Indices, int32 IndexCount,
        CMaterialInterface* Material, bool bLODHierarchy)
    {
        const int32 VertexCount = PositionFloats / 3;
        if (GetWorld() == nullptr || Positions == nullptr || Indices == nullptr || VertexCount == 0 || IndexCount < 3)
        {
            return nullptr;
        }

        LUMINA_PROFILE_SCOPE();

        FDynamicMeshBuildData Data;
        Data.Positions.SetNum(VertexCount);
        Memory::Memcpy(Data.Positions.GetData(), Positions, sizeof(FVector3) * VertexCount);

        if (Normals != nullptr && NormalFloats == PositionFloats)
        {
            Data.Normals.SetNum(VertexCount);
            Memory::Memcpy(Data.Normals.GetData(), Normals, sizeof(FVector3) * VertexCount);
        }

        if (UVs != nullptr && UVFloats == VertexCount * 2)
        {
            Data.UVs.SetNum(VertexCount);
            Memory::Memcpy(Data.UVs.GetData(), UVs, sizeof(FVector2) * VertexCount);
        }

        if (Colors != nullptr && ColorFloats == VertexCount * 4)
        {
            Data.Colors.SetNum(VertexCount);
            for (int32 Index = 0; Index < VertexCount; ++Index)
            {
                const float* Color = Colors + Index * 4;
                Data.Colors[Index] = PackColor(FVector4(Color[0], Color[1], Color[2], Color[3]));
            }
        }

        Data.Indices.Reset();
        Data.Indices.Append(Indices, Indices + IndexCount);

        // Built once and drawn many times, so the slower, tighter meshlet build pays for itself.
        FMeshBuildOptions Options;
        Options.bLODHierarchy       = bLODHierarchy;
        Options.bMeshletConeCulling = true;
        Options.bFastMeshletBuild   = false;

        TUniquePtr<FMeshResource> Resource = BuildMeshResource(Data, Options);

        TStrongObjectPtr<CStaticMesh> Mesh = NewObject<CStaticMesh>(CPackage::GetTransientPackage());

        // An empty slot never reports ready, which would keep the mesh from ever drawing.
        Mesh->Materials.SetNum(1);
        Mesh->Materials[0] = Material != nullptr ? Material : static_cast<CMaterialInterface*>(CMaterial::GetDefaultMaterial());

        Mesh->SetMeshResourceBatched(Move(Resource));
        return Mesh;
    }
}
