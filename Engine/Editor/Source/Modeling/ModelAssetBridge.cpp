#include "ModelAssetBridge.h"

#include "Assets/AssetTypes/GeometryCollection/FractureGeometry.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Assets/Factories/Factory.h"
#include "Core/Math/Packing.h"
#include "Core/Object/Package/Package.h"
#include "Core/Plugin/MountRoots.h"
#include "FileSystem/FileSystem.h"
#include "Modeling/ModelMeshBuild.h"
#include "Modeling/PolyMeshOps.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/ModelComponent.h"

namespace Lumina::ModelAssetBridge
{
    TStrongObjectPtr<CStaticMesh> SaveAsStaticMesh(const SModelComponent& Model, FStringView RequestedPath, FString& OutError)
    {
        FFixedString PackagePath(VFS::HasExtension(RequestedPath, ".lasset") ? VFS::RemoveExtension(RequestedPath) : RequestedPath);
        if (!MountRoots::IsInFolder(FStringView(PackagePath), MountRoots::kContent))
        {
            OutError = Format("{} is not under a Content folder such as /Game/Content, so the asset would never be found.", RequestedPath);
            return nullptr;
        }
        CPackage::AddPackageExt(PackagePath);
        if (VFS::Exists(PackagePath))
        {
            OutError = Format("{} already exists. Pick another name.", PackagePath);
            return nullptr;
        }
        const FStringView Folder = VFS::Parent(PackagePath, true);
        if (!VFS::IsDirectory(Folder) && !VFS::CreateDir(Folder))
        {
            OutError = Format("Could not create the folder {}.", Folder);
            return nullptr;
        }

        SModelComponent Source = Model;
        Source.SyncParametricMesh();
        if (Source.Mesh.IsEmpty())
        {
            OutError = "The model has no faces to save.";
            return nullptr;
        }

        FDynamicMeshBuildData Data;
        ModelMeshBuild::BuildRender(Source.Mesh, Source.SmoothAngle, Source.UVScale, Data);
        if (Data.Indices.IsEmpty())
        {
            OutError = "The model produced no triangles.";
            return nullptr;
        }

        int32 SlotCount = Math::Max(Source.Materials.Num(), 1);
        for (const FDynamicMeshSection& Section : Data.Sections)
        {
            SlotCount = Math::Max(SlotCount, Section.MaterialSlot + 1);
        }

        // An asset is drawn far more than it is rebuilt, so it gets the full build an imported mesh gets.
        FMeshBuildOptions Options;
        Options.bLODHierarchy = true;
        Options.bGenerateTangents = true;
        Options.bMeshletConeCulling = true;
        Options.bFastMeshletBuild = false;
        TUniquePtr<FMeshResource> Resource = BuildMeshResource(Data, Options);
        if (!Resource)
        {
            OutError = "Building the mesh resource failed.";
            return nullptr;
        }

        TStrongObjectPtr<CStaticMesh> Mesh = CFactory::CreateNewOf<CStaticMesh>(FStringView(PackagePath));
        if (Mesh == nullptr)
        {
            OutError = Format("Could not create an asset at {}.", PackagePath);
            return nullptr;
        }

        Mesh->Materials = Source.Materials;
        Mesh->Materials.SetNum(SlotCount);
        ModelMeshBuild::BuildCollision(Source.Mesh, Mesh->Collision.TriangleVertices, Mesh->Collision.TriangleIndices);
        Mesh->Collision.bUseTriangleMesh = true;
        Mesh->SetMeshResource(Move(Resource));
        Mesh->GenerateBoundingBox();

        if (!CPackage::SavePackage(Mesh->GetPackage(), FStringView(PackagePath)))
        {
            OutError = Format("Saving {} failed.", PackagePath);
            return nullptr;
        }
        return Mesh;
    }

    bool ReadStaticMesh(const CStaticMesh* Mesh, SPolyMesh& Out)
    {
        if (Mesh == nullptr)
        {
            return false;
        }

        Fracture::Geometry::FSourceSurface Surface;
        Fracture::Geometry::GatherSourceSurface(Mesh, Surface);
        if (Surface.Triangles.IsEmpty())
        {
            return false;
        }

        Out.Reset();
        for (const FVector3& P : Surface.WeldedPositions)
        {
            Out.AddVertex(P);
        }
        for (const Fracture::Geometry::FSourceTriangle& Triangle : Surface.Triangles)
        {
            const uint32 Vertices[3] = { Triangle.Welded[0], Triangle.Welded[1], Triangle.Welded[2] };
            if (Vertices[0] == Vertices[1] || Vertices[1] == Vertices[2] || Vertices[0] == Vertices[2])
            {
                continue;
            }
            const FVector2 UVs[3] =
            {
                Math::UnpackHalf2x16(Triangle.Vertices[0].UV),
                Math::UnpackHalf2x16(Triangle.Vertices[1].UV),
                Math::UnpackHalf2x16(Triangle.Vertices[2].UV),
            };
            Out.AddFace(Vertices, UVs, Triangle.MaterialIndex);
        }

        PolyOps::WeldByDistance(Out, PolyOps::SelectAll(Out, EPolyElement::Vertex).Vertices, 1e-5f);
        PolyOps::MergeCoplanarFaces(Out, PolyOps::SelectAll(Out, EPolyElement::Face).Faces);
        Out.RemoveUnusedVertices();
        return Out.NumFaces() > 0;
    }
}
