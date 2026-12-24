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

        void CopyPlaced(const FPlacedMesh& Placed, FMeshResource& Target)
        {
            const FMeshResource& Source = *Placed.Mesh;
            const FMatrix3 Linear(Placed.World);
            const FMatrix3 NormalMatrix = Math::Transpose(Math::Inverse(Linear));
            for (int32 i = 0; i < Source.GetNumVertices(); ++i)
            {
                const int32 Out = Placed.FirstVertex + i;
                Target.Positions[Out] = FVector3(Placed.World * FVector4(Source.Positions[i], 1.0f));
                Target.Normals[Out]   = PackNormal(Math::Normalize(NormalMatrix * UnpackNormal(Source.Normals[i])));
                Target.UVs[Out]       = Source.UVs[i];
                Target.UVs1[Out]      = Source.UVs1[i];
                Target.Colors[Out]    = Source.Colors[i];
                if (Target.bSkinnedMesh)
                {
                    Target.JointIndices[Out] = Source.JointIndices[i];
                    Target.JointWeights[Out] = Source.JointWeights[i];
                }
            }

            const int32 IndexCount = Source.GetNumIndices();
            for (int32 i = 0; i < IndexCount; ++i)
            {
                Target.Indices[Placed.FirstIndex + i] = Source.Indices[i] + (uint32)Placed.FirstVertex;
            }

            // A mirrored placement turns every triangle over, so two corners trade places to keep it facing out.
            const bool bMirrored = Math::Determinant(Linear) < 0.0f;
            for (int32 i = Placed.FirstIndex; bMirrored && i + 2 < Placed.FirstIndex + IndexCount; i += 3)
            {
                Target.Indices.Swap(i + 1, i + 2);
            }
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
            return true;
        }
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
