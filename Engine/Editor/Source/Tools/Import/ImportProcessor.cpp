#include "EditorPCH.h"
#include "ImportProcessor.h"

#include "MeshImporter.h"
#include "Core/Object/Cast.h"
#include "Renderer/MeshData.h"
#include "Tools/Import/SourceScene.h"

namespace Lumina
{
    using namespace Import::Mesh;

    namespace
    {
        bool MatchesAny(const TVector<FString>& Patterns, FStringView Name)
        {
            return !Name.IsEmpty() && Algo::AnyOf(Patterns, [Name](const FString& Pattern)
            {
                return !Pattern.IsEmpty() && MatchesWildcard(Name, Pattern.View());
            });
        }

        SAABB LocalBounds(const FMeshResource& Resource)
        {
            if (Resource.Positions.IsEmpty())
            {
                return SAABB();
            }
            SAABB Bounds(Resource.Positions[0], Resource.Positions[0]);
            for (const FVector3& Position : Resource.Positions)
            {
                Bounds.Min = Math::Min(Bounds.Min, Position);
                Bounds.Max = Math::Max(Bounds.Max, Position);
            }
            return Bounds;
        }
    }

    void SSkipMeshesProcessor::PostParseMesh(FImportContext& Context, FMeshImportData& Data) const
    {
        TVector<bool> Skip(Data.Resources.Num(), false);
        for (int32 Index = 0; Index < Data.Resources.Num(); ++Index)
        {
            const TUniquePtr<FMeshResource>& Resource = Data.Resources[Index];
            Skip[Index] = Resource && MatchesAny(Patterns, Resource->Name.ToString().View());
        }

        // A mesh only some of whose placements match keeps its geometry, and only those placements go.
        TVector<FSourceMeshInstance> Kept;
        Kept.Reserve(Data.MeshInstances.Num());
        for (const FSourceMeshInstance& Instance : Data.MeshInstances)
        {
            const bool bNodeMatches = Instance.NodeIndex < static_cast<uint32>(Data.SceneNodes.Num())
                && MatchesAny(Patterns, Data.SceneNodes[Instance.NodeIndex].Name.ToString().View());
            if (!bNodeMatches)
            {
                Kept.Add(Instance);
            }
        }

        for (int32 SlotIndex = 0; SlotIndex < Data.MeshSlots.Num(); ++SlotIndex)
        {
            const bool bPlaced = Algo::AnyOf(Kept, [SlotIndex](const FSourceMeshInstance& Instance) { return Instance.SlotIndex == static_cast<uint32>(SlotIndex); });
            const bool bWasPlaced = Algo::AnyOf(Data.MeshInstances, [SlotIndex](const FSourceMeshInstance& Instance) { return Instance.SlotIndex == static_cast<uint32>(SlotIndex); });
            if (bPlaced || !bWasPlaced)
            {
                continue;
            }
            for (const int32 Resource : { Data.MeshSlots[SlotIndex].StaticResource, Data.MeshSlots[SlotIndex].SkinnedResource })
            {
                if (Resource >= 0 && Resource < Skip.Num())
                {
                    Skip[Resource] = true;
                }
            }
        }

        Data.MeshInstances = Move(Kept);
        for (int32 Index = 0; Index < Skip.Num(); ++Index)
        {
            if (Skip[Index])
            {
                Data.Resources[Index].reset();
            }
        }
    }

    void SFitToHeightProcessor::PostParseMesh(FImportContext& Context, FMeshImportData& Data) const
    {
        CMeshImporter* MeshImporter = Cast<CMeshImporter>(&Context.Importer);
        if (MeshImporter == nullptr)
        {
            return;
        }

        TVector<SAABB> Local(Data.Resources.Num());
        for (int32 Index = 0; Index < Data.Resources.Num(); ++Index)
        {
            Local[Index] = Data.Resources[Index] ? LocalBounds(*Data.Resources[Index]) : SAABB();
        }

        bool bAny = false;
        SAABB Bounds;
        auto Grow = [&](const SAABB& Box)
        {
            if (!Box.IsValid())
            {
                return;
            }
            Bounds = bAny ? SAABB(Math::Min(Bounds.Min, Box.Min), Math::Max(Bounds.Max, Box.Max)) : Box;
            bAny = true;
        };

        for (const FSourceMeshInstance& Instance : Data.MeshInstances)
        {
            if (Instance.SlotIndex >= static_cast<uint32>(Data.MeshSlots.Num()))
            {
                continue;
            }
            for (const int32 Resource : { Data.MeshSlots[Instance.SlotIndex].StaticResource, Data.MeshSlots[Instance.SlotIndex].SkinnedResource })
            {
                if (Resource >= 0 && Resource < Local.Num())
                {
                    // A skinned mesh is placed by its bones alone.
                    Grow(Data.Resources[Resource]->bSkinnedMesh ? Local[Resource] : Local[Resource].ToWorld(Instance.WorldTransform));
                }
            }
        }

        // Sources with no scene graph place every mesh at the origin.
        if (!bAny)
        {
            Algo::ForEach(Local, Grow);
        }

        const float Height = Bounds.GetSize().y;
        if (bAny && Height > 0.0f)
        {
            MeshImporter->Scale = TargetHeight / Height;
        }
    }
}
