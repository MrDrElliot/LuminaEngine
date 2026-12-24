#include "EditorPCH.h"
#include "SkeletonBinding.h"

#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Log/Log.h"
#include "Renderer/MeshData.h"
#include "Renderer/SkeletonResource.h"
#include "Tools/Import/SourceScene.h"

namespace Lumina::Import::Mesh
{
    namespace
    {
        struct FBoneRemapResult
        {
            bool   bApplied           = false;
            uint32 MatchedBones       = 0;
            uint32 UnmatchedBones     = 0;
            uint32 DroppedInfluences  = 0;
            uint32 ClampedInfluences  = 0;
            FName  FirstUnmatched;
        };

        // A file numbers only the bones its own clusters bind, so modular pieces disagree on order and count.
        FBoneRemapResult RemapJointIndicesToSkeleton(FMeshImportData& Data, const FSkeletonResource& Target)
        {
            FBoneRemapResult Result;

            if (Data.Skeletons.IsEmpty() || !Data.Skeletons[0] || Data.Skeletons[0]->Bones.IsEmpty())
            {
                return Result;
            }

            const FSkeletonResource& Source = *Data.Skeletons[0];

            TVector<int32> SourceToTarget(Source.Bones.Num(), Constants::kIndexNone);
            for (int32 i = 0; i < Source.Bones.Num(); ++i)
            {
                const int32 TargetIndex = Target.FindBoneIndex(Source.Bones[i].Name);
                SourceToTarget[i] = TargetIndex;

                if (TargetIndex >= 0)
                {
                    ++Result.MatchedBones;
                }
                else
                {
                    ++Result.UnmatchedBones;
                    if (Result.FirstUnmatched.IsNone())
                    {
                        Result.FirstUnmatched = Source.Bones[i].Name;
                    }
                }
            }

            // A different rig entirely; rewriting would weight every vertex to bone 0.
            if (Result.MatchedBones == 0)
            {
                return Result;
            }

            for (const TUniquePtr<FMeshResource>& ResourcePtr : Data.Resources)
            {
                FMeshResource* Resource = ResourcePtr.get();
                if (Resource == nullptr || !Resource->bSkinnedMesh)
                {
                    continue;
                }

                const int32 VertexCount = Math::Min(Resource->JointIndices.Num(), Resource->JointWeights.Num());
                for (int32 v = 0; v < VertexCount; ++v)
                {
                    FU16Vector4& Indices = Resource->JointIndices[v];
                    FU8Vector4& Weights = Resource->JointWeights[v];

                    uint32 Surviving = 0;
                    for (int32 w = 0; w < 4; ++w)
                    {
                        if (Weights[w] == 0)
                        {
                            Indices[w] = 0;
                            continue;
                        }

                        const uint32 Old = Indices[w];
                        const int32  New = (Old < static_cast<uint32>(SourceToTarget.Num())) ? SourceToTarget[Old] : Constants::kIndexNone;

                        if (New < 0)
                        {
                            Indices[w] = 0;
                            Weights[w] = 0;
                            ++Result.DroppedInfluences;
                            continue;
                        }

                        if (New > kMaxJointIndex)
                        {
                            ++Result.ClampedInfluences;
                        }

                        Indices[w] = (uint16)Math::Min(New, kMaxJointIndex);
                        Surviving += Weights[w];
                    }

                    // Matches PackSkinWeights, where the quartet sums to 255 and an empty one goes rigid to bone 0.
                    if (Surviving == 0)
                    {
                        Indices = FU16Vector4(0, 0, 0, 0);
                        Weights = FU8Vector4(255, 0, 0, 0);
                        continue;
                    }

                    if (Surviving != 255)
                    {
                        int32 Redistributed = 0;
                        int32 Largest       = 0;
                        for (int32 w = 0; w < 4; ++w)
                        {
                            Weights[w] = (uint8)(((uint32)Weights[w] * 255u) / Surviving);
                            Redistributed += Weights[w];
                            Largest = (Weights[w] > Weights[Largest]) ? w : Largest;
                        }
                        Weights[Largest] = (uint8)(Weights[Largest] + (255 - Redistributed));
                    }
                }
            }

            Result.bApplied = true;
            return Result;
        }
    }

    bool BindSkinning(FMeshImportData& Data, const CSkeleton& Target)
    {
        const FSkeletonResource* Resource = Target.GetSkeletonResource();
        if (Resource == nullptr || Resource->GetNumBones() == 0)
        {
            LOG_WARN("[Import] skeleton '{}' has no bones to bind to.", Target.GetName());
            return false;
        }

        const FBoneRemapResult Remap = RemapJointIndicesToSkeleton(Data, *Resource);
        if (!Remap.bApplied)
        {
            LOG_WARN("[Import] no bone of this file matches '{}' by name.", Target.GetName());
            return false;
        }

        LOG_INFO("[Import] bound skinning to '{}': {}/{} bones matched by name.",
                 Target.GetName(), Remap.MatchedBones, Remap.MatchedBones + Remap.UnmatchedBones);

        if (Remap.UnmatchedBones > 0)
        {
            LOG_WARN("[Import] {} bone(s) of this file are missing from '{}' (first: '{}'); {} vertex influence(s) "
                     "were dropped and their weights redistributed.",
                     Remap.UnmatchedBones, Target.GetName(), Remap.FirstUnmatched, Remap.DroppedInfluences);
        }
        if (Remap.ClampedInfluences > 0)
        {
            LOG_ERROR("[Import] '{}' indexes bones past {}, so {} influence(s) clamped and will skin to "
                      "the wrong bone.", Target.GetName(), kMaxJointIndex, Remap.ClampedInfluences);
        }
        return true;
    }
}
