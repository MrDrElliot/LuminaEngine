#include "RuntimePCH.h"
#include "ImportHelpers.h"
#include "SourceScene.h"
#include "Containers/StringFormat.h"
#include "Renderer/MeshData.h"
#include "Renderer/Vertex.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina::Import::Mesh
{
    namespace
    {
        struct FPlacedMesh
        {
            const FMeshResource* Mesh;
            FMatrix4             World;
            int32                FirstVertex = 0;
            int32                FirstIndex  = 0;
        };

        TVector<FPlacedMesh> CollectPlacements(const FMeshImportData& Data, bool bSkinned)
        {
            TVector<FPlacedMesh> Placed;
            auto Place = [&](int32 Index, const FMatrix4& World)
            {
                if (Data.Resources.IsValidIndex(Index) && Data.Resources[Index] && Data.Resources[Index]->bSkinnedMesh == bSkinned)
                {
                    Placed.Emplace(Data.Resources[Index].get(), World);
                }
            };

            for (const FSourceMeshInstance& Instance : Data.MeshInstances)
            {
                if (Data.MeshSlots.IsValidIndex((int32)Instance.SlotIndex))
                {
                    const FSourceMeshSlot& Slot = Data.MeshSlots[(int32)Instance.SlotIndex];
                    // A skinned mesh's inverse binds already carry the node transform, so baking it too would apply it twice.
                    Place(bSkinned ? Slot.SkinnedResource : Slot.StaticResource, bSkinned ? FMatrix4(1.0f) : Instance.WorldTransform);
                }
            }

            // A source with no scene graph, such as an OBJ, has each of its meshes where it belongs already.
            for (int32 i = 0; Data.MeshInstances.IsEmpty() && i < Data.Resources.Num(); ++i)
            {
                Place(i, FMatrix4(1.0f));
            }
            return Placed;
        }

        struct FPart
        {
            int32 FirstVertex;
            int32 VertexCount;
            int32 FirstIndex;
            int32 IndexCount;
        };

        void TransformPart(FMeshResource& Mesh, const FPart& Part, const FMatrix4& World)
        {
            const FMatrix3 Linear(World);
            const FMatrix3 NormalMatrix = Math::Transpose(Math::Inverse(Linear));
            for (int32 i = Part.FirstVertex; i < Part.FirstVertex + Part.VertexCount; ++i)
            {
                Mesh.Positions[i] = FVector3(World * FVector4(Mesh.Positions[i], 1.0f));
                Mesh.Normals[i]   = PackNormal(Math::Normalize(NormalMatrix * UnpackNormal(Mesh.Normals[i])));
            }

            // A mirrored placement turns every triangle over, so two corners trade places to keep it facing out.
            const bool bMirrored = Math::Determinant(Linear) < 0.0f;
            for (int32 i = Part.FirstIndex; bMirrored && i + 2 < Part.FirstIndex + Part.IndexCount; i += 3)
            {
                Mesh.Indices.Swap(i + 1, i + 2);
            }
        }

        void CopyPlaced(const FPlacedMesh& Placed, FMeshResource& Target)
        {
            const FMeshResource& Source = *Placed.Mesh;
            for (int32 i = 0; i < Source.GetNumVertices(); ++i)
            {
                const int32 Out = Placed.FirstVertex + i;
                Target.Positions[Out] = Source.Positions[i];
                Target.Normals[Out]   = Source.Normals[i];
                Target.UVs[Out]       = Source.UVs[i];
                Target.UVs1[Out]      = Source.UVs1[i];
                Target.Colors[Out]    = Source.Colors[i];
                if (Target.bSkinnedMesh)
                {
                    Target.JointIndices[Out] = Source.JointIndices[i];
                    Target.JointWeights[Out] = Source.JointWeights[i];
                }
            }
            for (int32 i = 0; i < Source.GetNumIndices(); ++i)
            {
                Target.Indices[Placed.FirstIndex + i] = Source.Indices[i] + (uint32)Placed.FirstVertex;
            }
            TransformPart(Target, { Placed.FirstVertex, Source.GetNumVertices(), Placed.FirstIndex, Source.GetNumIndices() }, Placed.World);
        }

        bool MergePlacements(TSpan<FPlacedMesh> Placed, FMeshResource& Target, FString& OutError)
        {
            int64 Vertices = 0;
            int64 Indices  = 0;
            for (FPlacedMesh& Piece : Placed)
            {
                Piece.FirstVertex = (int32)Vertices;
                Piece.FirstIndex  = (int32)Indices;
                Vertices += Piece.Mesh->GetNumVertices();
                Indices  += Piece.Mesh->GetNumIndices();

                if (Math::Max(Vertices, Indices) > TNumericLimits<int32>::Max())
                {
                    OutError = "Merging would flatten the scene into more vertices or indices than one mesh can hold. "
                               "Import with 'Merge Meshes' off to get one asset per unique mesh instead.";
                    return false;
                }

                for (FGeometrySurface Surface : Piece.Mesh->GeometrySurfaces)
                {
                    Surface.StartIndex += (uint32)Piece.FirstIndex;
                    Target.GeometrySurfaces.Add(Surface);
                }
            }

            Target.Name = Placed[0].Mesh->Name;
            Target.ResizeVertices((int32)Vertices);
            Target.Indices.SetNum((int32)Indices);
            Jobs::ParallelFor((uint32)Placed.Num(), [&](uint32 Index)
            {
                CopyPlaced(Placed[Index], Target);
            });

            // Only skinned pieces carry blend shapes, and those are placed by their bones rather than a transform.
            for (const FPlacedMesh& Piece : Placed)
            {
                Target.Morphs.Append(Piece.Mesh->Morphs, (uint32)Piece.FirstVertex);
            }
            Target.Morphs.NumVertices = (uint32)Vertices;
            return true;
        }
    }

    void BakeTransform(FMeshResource& Mesh, const FMatrix4& World)
    {
        TransformPart(Mesh, { 0, Mesh.GetNumVertices(), 0, Mesh.GetNumIndices() }, World);
        Mesh.Morphs.Transform(FMatrix3(World));
    }

    bool MergeMeshes(FMeshImportData& Data, FString& OutError)
    {
        TVector<TUniquePtr<FMeshResource>> Merged;
        for (const bool bSkinned : { false, true })
        {
            TVector<FPlacedMesh> Placed = CollectPlacements(Data, bSkinned);
            if (Placed.IsEmpty())
            {
                continue;
            }

            TUniquePtr<FMeshResource>& Target = Merged.AddGetRef(MakeUnique<FMeshResource>());
            Target->bSkinnedMesh = bSkinned;
            if (!MergePlacements(Placed, *Target, OutError))
            {
                return false;
            }
        }

        Data.Resources = Move(Merged);
        Data.MeshSlots.Reset();
        Data.MeshInstances.Reset();
        return true;
    }
}
