#include "EditorPCH.h"
#include "OBJImporter.h"

#include "Containers/StringFormat.h"
#include "Core/Progress/SlowTask.h"
#include "Formats/ObjFile.h"
#include "Renderer/MeshData.h"
#include "Renderer/Vertex.h"
#include "SourceSceneBuilder.h"

namespace Lumina
{
    using namespace Import;
    using namespace Import::Mesh;

    namespace
    {
        FMeshImportMaterial ReadMaterial(const FObjFile::FMaterial& Source, FSourceSceneBuilder& Builder)
        {
            auto AddImage = [&Builder](const FString& File, ETextureColorSpace Role) -> int32
            {
                if (File.IsEmpty())
                {
                    return Constants::kIndexNone;
                }
                FSourceImage Image;
                Image.Key                = File;
                Image.ResolvedPath       = Builder.PathBesideSource(File.View());
                Image.IntendedColorSpace = Role;
                return Builder.AddImage(Move(Image));
            };

            FMeshImportMaterial Material;
            Material.Name            = Source.Name.IsEmpty() ? FString("Material") : Source.Name;
            Material.BaseColorFactor = FVector4(Source.Diffuse, Source.Dissolve);
            Material.EmissiveColor   = Source.Emission;
            Material.MetallicFactor  = Source.Metallic;
            Material.AlphaMode       = Source.Dissolve < 0.999f ? EImportAlphaMode::Blend : EImportAlphaMode::Opaque;

            // Classic OBJ has no roughness, so derive it from shininess and let authored PBR roughness win.
            Material.RoughnessFactor = Source.Roughness > 0.0f ? Source.Roughness : Math::Sqrt(2.0f / (Math::Max(Source.Shininess, 0.0f) + 2.0f));

            Material.BaseColorImage = AddImage(Source.DiffuseMap, ETextureColorSpace::SRGB);
            // A bump slot usually holds a height map, so only the dedicated normal slot is cooked as one.
            Material.NormalImage    = Source.NormalMap.IsEmpty() ? AddImage(Source.BumpMap, ETextureColorSpace::Linear)
                                                                 : AddImage(Source.NormalMap, ETextureColorSpace::NormalMap);
            Material.EmissiveImage  = AddImage(Source.EmissionMap, ETextureColorSpace::SRGB);
            Material.OcclusionImage = AddImage(Source.AmbientMap, ETextureColorSpace::Linear);

            // The material has no channel for these, and they still come in as textures.
            for (const FString* Unused : { &Source.SpecularMap, &Source.ShininessMap, &Source.MetallicMap, &Source.RoughnessMap })
            {
                AddImage(*Unused, ETextureColorSpace::Linear);
            }
            return Material;
        }

        void ReadCorners(const FObjFile& File, const FObjFile::FSurface& Surface, FMeshResource& Resource)
        {
            const int32 Base = Resource.GetNumVertices();
            Resource.ResizeVertices(Base + Surface.Corners.Num());
            for (int32 i = 0; i < Surface.Corners.Num(); ++i)
            {
                const FObjFile::FCorner& Corner = Surface.Corners[i];
                const int32 Vertex = Base + i;
                Resource.Positions[Vertex] = File.Positions[Corner.Position];
                Resource.Normals[Vertex]   = Corner.Normal != Constants::kIndexNone ? PackNormal(Math::Normalize(File.Normals[Corner.Normal])) : 0;
                Resource.UVs[Vertex]       = Corner.UV != Constants::kIndexNone ? Math::PackHalf2x16(File.UVs[Corner.UV]) : 0;
                // OBJ carries a single UV channel, mirrored so a material sampling set 1 behaves.
                Resource.UVs1[Vertex]      = Resource.UVs[Vertex];
                Resource.Colors[Vertex]    = 0xFFFFFFFFu;
                Resource.Tangents[Vertex]  = 0;
                Resource.Indices.Add(static_cast<uint32>(Vertex));
            }
        }
    }

    bool COBJImporter::ParseMeshSource(const FImportRequest& Request, FMeshImportData& OutData, FString& OutError, FScopedSlowTask* Progress)
    {
        FObjFile File;
        if (!File.Load(Request.SourcePath.View(), OutError))
        {
            return false;
        }

        FSourceSceneBuilder Builder(OutData, Request.SourcePath.View(), Progress);
        Builder.Step(0.45f, "Reading materials...");
        OutData.Materials.Reserve(File.Materials.Num());
        for (const FObjFile::FMaterial& Material : File.Materials)
        {
            OutData.Materials.Add(ReadMaterial(Material, Builder));
        }

        Builder.Step(0.55f, "Reading geometry...");
        int32 Corners = 0;
        TVector<int32> SurfacesOfShape(File.ShapeNames.Num(), 0);
        for (const FObjFile::FSurface& Surface : File.Surfaces)
        {
            Corners += Surface.Corners.Num();
            ++SurfacesOfShape[Surface.Shape];
        }

        TUniquePtr<FMeshResource> Resource = MakeUnique<FMeshResource>();
        Resource->Name = Builder.SourceName();
        Resource->ReserveVertices(Corners);
        Resource->Indices.Reserve(Corners);
        Resource->GeometrySurfaces.Reserve(File.Surfaces.Num());
        for (const FObjFile::FSurface& Surface : File.Surfaces)
        {
            FFixedString Name(File.ShapeNames[Surface.Shape]);
            if (SurfacesOfShape[Surface.Shape] > 1)
            {
                Name.Append("_Mat").Append(Format("{}", Surface.Material));
            }

            FGeometrySurface& Out = Resource->GeometrySurfaces.EmplaceGetRef();
            Out.ID            = Name;
            Out.MaterialIndex = static_cast<int16>(Surface.Material);
            Out.StartIndex    = static_cast<uint32>(Resource->Indices.Num());
            Out.IndexCount    = static_cast<uint32>(Surface.Corners.Num());
            ReadCorners(File, Surface, *Resource);
        }

        OutData.SourceNodeCount = static_cast<uint32>(File.ShapeNames.Num());
        OutData.Resources.Add(Move(Resource));
        return true;
    }
}
