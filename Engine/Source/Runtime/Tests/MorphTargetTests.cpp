#include <bit>

#include <gtest/gtest.h>

#include "Animation/SkeletalMeshMerge.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Containers/Algorithm.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Renderer/MeshData.h"
#include "Renderer/MeshQuantization.h"
#include "Renderer/MorphTargets.h"
#include "Renderer/SkeletonResource.h"
#include "Renderer/Vertex.h"
#include "World/Entity/Components/SimpleAnimationComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/World.h"
#include "MorphTestMesh.h"
#include "WorldTestAccess.h"

using namespace Lumina;
using namespace Lumina::TestUtil;

namespace LuminaMorphTargetTests
{
    FVector3 RestPosition(const FMeshletData& MD, int32 Copy)
    {
        return DecodeMeshPosition(MD.PositionGrid, MD.MeshletSkinnedVertices[Copy].Position);
    }

    // What the shader adds to one meshlet vertex for one shape.
    FVector3 BakedOffset(const FMorphGpuData& Baked, int32 Meshlet, uint32 Local, uint32 Shape)
    {
        const FMorphRange& Range = Baked.Ranges[Meshlet];
        for (uint32 b = Range.FirstBlock; b < Range.FirstBlock + Range.NumBlocks; ++b)
        {
            const FMorphBlock& Block = Baked.Blocks[static_cast<int32>(b)];
            const uint64 Mask = Block.MovedMask[0] | (static_cast<uint64>(Block.MovedMask[1]) << 32);
            if (Block.Shape == Shape && (Mask >> Local & 1u) != 0u)
            {
                const uint32 Before = static_cast<uint32>(std::popcount(Mask & ((1ull << Local) - 1ull)));
                const FMorphDelta& Delta = Baked.Deltas[static_cast<int32>(Block.FirstDelta + Before)];
                return FVector3(Delta.Position[0], Delta.Position[1], Delta.Position[2]) * (Block.Scale / 32767.0f);
            }
        }
        return FVector3(0.0f);
    }

    TEST(MorphTargets, PackingKeepsOffsetsAndDropsWhatNobodySees)
    {
        FMorphFrame Frame;
        Frame.Pack({ { 7, FVector3(0.5f, -2.0f, 0.0f), FVector3(0.0f, 0.5f, 0.0f) },
                     { 2, FVector3(0.25f, 0.0f, 1.0f), FVector3(0.0f) },
                     { 5, FVector3(1.0e-9f, 0.0f, 0.0f), FVector3(0.0f) } });

        ASSERT_EQ(Frame.Vertices.Num(), 2);
        EXPECT_EQ(Frame.Vertices[0], 2u);
        EXPECT_EQ(Frame.Vertices[1], 7u);
        EXPECT_NEAR(Math::Length(Frame.Unpack(1).Position - FVector3(0.5f, -2.0f, 0.0f)), 0.0f, 2.0e-4f);
        EXPECT_NEAR(Math::Length(Frame.Unpack(1).Normal - FVector3(0.0f, 0.5f, 0.0f)), 0.0f, 2.0e-4f);
    }

    TEST(MorphTargets, AnInBetweenFadesIntoTheFullShape)
    {
        FMorphTarget Target = MakeTarget("Blink", { { 0, FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f) } }, 0.5f);
        FMorphFrame& Full = Target.Frames.AddDefaultedGetRef();
        Full.Pack({ { 0, FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f) } });

        const auto At = [&Target](float Weight)
        {
            const TVector<FMorphOffset> Offsets = Target.Sample(Weight);
            return Offsets.IsEmpty() ? FVector3(0.0f) : Offsets[0].Position;
        };
        EXPECT_NEAR(Math::Length(At(0.25f) - FVector3(0.5f, 0.0f, 0.0f)), 0.0f, 1.0e-3f);
        EXPECT_NEAR(Math::Length(At(0.5f) - FVector3(1.0f, 0.0f, 0.0f)), 0.0f, 1.0e-3f);
        EXPECT_NEAR(Math::Length(At(0.75f) - FVector3(0.5f, 0.5f, 0.0f)), 0.0f, 1.0e-3f);
        EXPECT_NEAR(Math::Length(At(1.0f) - FVector3(0.0f, 1.0f, 0.0f)), 0.0f, 1.0e-3f);
        EXPECT_NEAR(Math::Length(At(0.0f)), 0.0f, 1.0e-6f);
    }

    TEST(MorphTargets, RenumberingFollowsSplitAndMergedVertices)
    {
        FMorphTargetSet Set;
        Set.NumVertices = 3;
        Set.Targets.Add(MakeTarget("A", { { 0, FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f) }, { 2, FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f) } }));

        const uint32 SourceOf[] = { 2, 1, 0, 2 };
        Set.Expand(SourceOf);
        EXPECT_EQ(Set.NumVertices, 4u);
        ASSERT_EQ(Set.Targets[0].Frames[0].Vertices.Num(), 3);
        EXPECT_NEAR(Set.Targets[0].Frames[0].Unpack(0).Position.y, 1.0f, 1.0e-4f);
        EXPECT_EQ(Set.Targets[0].Frames[0].Vertices[1], 2u);
        EXPECT_NEAR(Set.Targets[0].Frames[0].Unpack(1).Position.x, 1.0f, 1.0e-4f);

        const uint32 OldToNew[] = { 1, 0, ~0u, 1 };
        Set.Remap(OldToNew, 2);
        ASSERT_EQ(Set.Targets[0].Frames[0].Vertices.Num(), 1);
        EXPECT_EQ(Set.Targets[0].Frames[0].Vertices[0], 1u);
        EXPECT_NEAR(Set.Targets[0].Frames[0].Unpack(0).Position.y, 1.0f, 1.0e-4f);
    }

    TEST(MorphTargets, TransformTurnsAndScalesPositionsButOnlyTurnsNormals)
    {
        FMorphTargetSet Set;
        Set.NumVertices = 1;
        Set.Targets.Add(MakeTarget("A", { { 0, FVector3(1.0f, 0.0f, 0.0f), FVector3(0.5f, 0.0f, 0.0f) } }));
        Set.Transform(Math::ToMatrix3(Math::AngleAxis(Math::HalfPi<float>(), FVector3(0.0f, 1.0f, 0.0f))) * 3.0f);

        const FMorphOffset Offset = Set.Targets[0].Frames[0].Unpack(0);
        EXPECT_NEAR(Math::Length(Offset.Position), 3.0f, 1.0e-3f);
        EXPECT_NEAR(Math::Abs(Offset.Position.z), 3.0f, 1.0e-3f);
        EXPECT_NEAR(Math::Length(Offset.Normal), 0.5f, 1.0e-3f);
        EXPECT_NEAR(Math::Dot(Math::Normalize(Offset.Position), Math::Normalize(Offset.Normal)), 1.0f, 1.0e-3f);
    }

    TEST(MorphTargets, UniqueNamesNumberTheTakenOnes)
    {
        FMorphTargetSet Set;
        EXPECT_EQ(Set.MakeUniqueName("Smile"), FName("Smile"));
        Set.Targets.Add(MakeTarget("Smile", {}));
        Set.Targets.Add(MakeTarget("Smile_2", {}));
        EXPECT_EQ(Set.MakeUniqueName("Smile"), FName("Smile_3"));
    }

    TEST(MorphTargets, EveryLevelsMeshletsDecodeToTheSourceShape)
    {
        const TUniquePtr<FMeshResource> Mesh = BuildSheet();
        const FMeshletData& MD = Mesh->MeshletData;
        const char* Reason = nullptr;
        ASSERT_TRUE(Mesh->Morphs.IsConsistent(MD, Reason)) << (Reason != nullptr ? Reason : "");
        ASSERT_EQ(Mesh->Morphs.Targets.Num(), 2);

        const FMorphGpuData Baked = BakeMorphTargets(Mesh->Morphs, MD);
        ASSERT_EQ(Baked.Ranges.Num(), MD.Meshlets.Num());

        int32 Raised = 0;
        for (int32 m = 0; m < MD.Meshlets.Num(); ++m)
        {
            const FMeshlet& Meshlet = MD.Meshlets[m];
            for (uint32 Local = 0; Local < Meshlet.VertexCount; ++Local)
            {
                const FVector3 At     = RestPosition(MD, static_cast<int32>(Meshlet.VertexOffset + Local));
                const float    Height = Math::Max(0.3f - Math::Length(At), 0.0f);
                const FVector3 Lean   = At.x > 1.0e-3f ? FVector3(0.1f, 0.0f, 0.05f) : FVector3(0.0f);
                EXPECT_NEAR(Math::Length(BakedOffset(Baked, m, Local, 0) - FVector3(0.0f, Height, 0.0f)), 0.0f, 1.0e-3f);
                EXPECT_NEAR(Math::Length(BakedOffset(Baked, m, Local, 1) - Lean), 0.0f, 1.0e-3f);
                Raised += Height > 0.0f ? 1 : 0;
            }
        }
        EXPECT_GT(Raised, 0);
    }

    TEST(MorphTargets, ImportFindsTheNormalsAFileLeftOut)
    {
        const TUniquePtr<FMeshResource> Mesh = BuildSheet();
        const FMorphFrame& Raise = Mesh->Morphs.Targets[Mesh->Morphs.Find("Raise")].Frames[0];

        float Largest = 0.0f;
        for (const FMorphOffset& Offset : Raise.UnpackAll())
        {
            const FVector3 Turned = FVector3(0.0f, 1.0f, 0.0f) + Offset.Normal;
            EXPECT_NEAR(Math::Length(Turned), 1.0f, 2.0e-2f);
            Largest = Math::Max(Largest, Math::Length(Offset.Normal));
        }
        // A cone as steep as this one turns the normals on its side by about 45 degrees.
        EXPECT_GT(Largest, 0.4f);
    }

    TEST(MorphTargets, NormalsStayJoinedAcrossASeam)
    {
        // Two squares side by side, whose shared edge an exporter's rounding left a hair apart.
        constexpr float  kHair       = 1.0e-9f;
        const FVector3   Positions[] = { { -1, 0, 0 }, { 0, 0, 0 }, { 0, 1, 0 }, { -1, 1, 0 }, { kHair, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { kHair, 1, 0 } };
        const uint32     Indices[]   = { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 };
        TVector<uint32>  Normals;
        Normals.Init(PackNormal(FVector3(0.0f, 0.0f, 1.0f)), static_cast<int32>(std::size(Positions)));

        TVector<FMorphOffset> Offsets = { { 0u, FVector3(0.0f, 0.0f, 1.0f), FVector3(0.0f) }, { 3u, FVector3(0.0f, 0.0f, 1.0f), FVector3(0.0f) } };
        FMorphNormalSolver(Positions, Normals, Indices).Solve(Offsets);

        const auto TurnOf = [&](uint32 Vertex)
        {
            const FMorphOffset* Found = Offsets.FindByPredicate([Vertex](const FMorphOffset& Offset) { return Offset.Vertex == Vertex; });
            return Found != nullptr ? Found->Normal : FVector3(0.0f);
        };
        EXPECT_GT(Math::Length(TurnOf(1u)), 0.1f);
        EXPECT_NEAR(Math::Length(TurnOf(1u) - TurnOf(4u)), 0.0f, 1.0e-6f);
        EXPECT_NEAR(Math::Length(TurnOf(2u) - TurnOf(7u)), 0.0f, 1.0e-6f);
    }

    TEST(MorphTargets, SurviveSavingWithTheirMesh)
    {
        const TUniquePtr<FMeshResource> Mesh = BuildSheet();
        TVector<uint8> Bytes;
        FMemoryWriter Writer(Bytes);
        Writer << *Mesh;

        FMeshResource Loaded;
        FMemoryReader Reader(Bytes);
        Reader << Loaded;

        ASSERT_EQ(Loaded.Morphs.Targets.Num(), 2);
        EXPECT_EQ(Loaded.Morphs.NumVertices, Mesh->Morphs.NumVertices);
        EXPECT_EQ(Loaded.Morphs.Targets[0].Name, Mesh->Morphs.Targets[0].Name);
        EXPECT_TRUE(Algo::Equal(Loaded.Morphs.Targets[0].Frames[0].Deltas, Mesh->Morphs.Targets[0].Frames[0].Deltas));
        EXPECT_TRUE(Algo::Equal(Loaded.MeshletData.MeshletSourceVertices, Mesh->MeshletData.MeshletSourceVertices));
    }

    TEST(MorphTargets, WeightsPackBehindTheirCount)
    {
        FMorphTargetSet Set;
        for (int32 i = 0; i < 9; ++i)
        {
            Set.Targets.Add(MakeTarget(FName(Format("T{}", i)), {}));
        }
        EXPECT_EQ(GetMorphWeightRecords(0), 0u);
        EXPECT_EQ(GetMorphWeightRecords(7), 1u);
        EXPECT_EQ(GetMorphWeightRecords(8), 2u);

        TVector<float> Weights(9, 0.0f);
        Weights[8] = 0.25f;
        Weights[1] = 40.0f;
        TVector<uint32> Words(static_cast<int32>(GetMorphWeightRecords(9) * kMorphWordsPerRecord), 0xFFFFFFFFu);
        PackMorphWeights(Set, Weights, Words.GetData());
        EXPECT_EQ(Words[0], 9u);
        EXPECT_FLOAT_EQ(std::bit_cast<float>(Words[9]), 0.25f);
        EXPECT_FLOAT_EQ(std::bit_cast<float>(Words[2]), kMaxMorphWeight);
        EXPECT_EQ(Words[1], 0u);
    }

    TEST(MorphTargets, HandSetWeightsWinOverAnimatedOnes)
    {
        SSkeletalMeshComponent Component;
        Component.SkeletalMesh = MakeSheetAsset();
        EXPECT_EQ(Component.SkeletalMesh->GetMorphTargetNames().Num(), 2);
        EXPECT_TRUE(Component.SkeletalMesh->HasMorphTarget("Raise"));

        Component.AnimatedMorphs = { 0.5f, 0.75f };
        Component.SetMorphWeight("Raise", 0.2f);
        EXPECT_FLOAT_EQ(Component.GetMorphWeight("Raise"), 0.2f);
        EXPECT_FLOAT_EQ(Component.GetMorphWeight("Lean"), 0.75f);
        EXPECT_FLOAT_EQ(Component.GetMorphWeight("Nothing"), 0.0f);

        Component.ClearMorphWeight("Raise");
        EXPECT_FLOAT_EQ(Component.GetMorphWeight("Raise"), 0.5f);

        SMorphPose Pose;
        Pose.Name = "Leaning";
        Pose.Weights.Set("Lean", 0.8f);
        Component.SkeletalMesh->MorphPoses.Add(Pose);
        EXPECT_TRUE(Component.ApplyMorphPose("Leaning", 0.5f));
        EXPECT_FALSE(Component.ApplyMorphPose("Unknown"));
        EXPECT_FLOAT_EQ(Component.GetMorphWeight("Lean"), 0.4f);
    }

    TEST(MorphTargets, AMeshImportedWithoutThemCanGainSome)
    {
        CSkeletalMesh* Mesh = MakeSheetAsset(false);
        const FMeshletData& MD = Mesh->GetMeshResource().MeshletData;
        EXPECT_TRUE(MD.MeshletSourceVertices.IsEmpty());

        TVector<uint32> SourceOf;
        FMorphTargetSet Added;
        Added.NumVertices = WeldMeshletVertices(MD, SourceOf);
        EXPECT_EQ(Added.NumVertices, static_cast<uint32>((kSheetSide + 1) * (kSheetSide + 1)));
        Added.Targets.Add(MakeTarget("New", { { SourceOf[0], FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f) } }));

        const SAABB Before = Mesh->GetCullBounds();
        Mesh->SetMorphTargets(FMorphTargetSet(Added));
        ASSERT_TRUE(Mesh->HasMorphTarget("New"));
        EXPECT_GT(Mesh->GetCullBounds().Max.y, Before.Max.y + 0.9f);

        // Deltas naming vertices the mesh has not got leave it as it was.
        FMorphTargetSet Wrong;
        Wrong.NumVertices = 3;
        Wrong.Targets.Add(MakeTarget("Wrong", { { 0, FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f) } }));
        Mesh->SetMorphTargets(Move(Wrong));
        EXPECT_TRUE(Mesh->HasMorphTarget("New"));
        EXPECT_FALSE(Mesh->HasMorphTarget("Wrong"));
    }

    TEST(MorphTargets, MergedMeshesShareTargetsByName)
    {
        CSkeletalMesh* First  = MakeSheetAsset();
        CSkeletalMesh* Second = MakeSheetAsset();
        Second->Skeleton = First->Skeleton;
        FMorphTargetSet Renamed = Second->GetMeshResource().Morphs;
        Renamed.Targets[Renamed.Find("Lean")].Name = "Other";
        Second->SetMorphTargets(Move(Renamed));

        CSkeletalMesh* const Meshes[] = { First, Second };
        const SkeletalMeshMerge::FResult Merged = SkeletalMeshMerge::Merge(TSpan<CSkeletalMesh* const>(Meshes, 2));
        ASSERT_TRUE(Merged.IsValid());

        const FMeshResource& Resource = Merged.Mesh->GetMeshResource();
        const char* Reason = nullptr;
        EXPECT_TRUE(Resource.Morphs.IsConsistent(Resource.MeshletData, Reason)) << (Reason != nullptr ? Reason : "");
        ASSERT_EQ(Resource.Morphs.Targets.Num(), 3);
        const int32 Raise = Resource.Morphs.Find("Raise");
        const FMeshResource& Alone = First->GetMeshResource();
        EXPECT_EQ(Resource.Morphs.Targets[Raise].Frames[0].Vertices.Num(), 2 * Alone.Morphs.Targets[Alone.Morphs.Find("Raise")].Frames[0].Vertices.Num());
    }

    TEST(MorphTargets, ClipCurvesPlayTheShapesTheyName)
    {
        CSkeletalMesh* Mesh = MakeSheetAsset();
        CAnimation*    Clip = NewObjectUnowned<CAnimation>();
        FAnimationResource& Resource = *Clip->GetAnimationResource();
        Resource.Duration = 1.0f;
        FAnimationCurve& Curve = Resource.Curves.AddDefaultedGetRef();
        Curve.Name = "Lean";
        for (const float Time : { 0.0f, 1.0f })
        {
            SCurveKey& Key = Curve.Curve.Keys.AddDefaultedGetRef();
            Key.Time  = Time;
            Key.Value = 0.6f;
        }

        RegisterPendingTypes();
        TStrongObjectPtr<CWorld> World = NewObject<CWorld>(nullptr, FName("MorphTargetTestWorld"), FGuid::New(), OF_Transient);
        World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World.Get());
        FWorldTestAccess::KeepOnlySystems(*World, { "CAnimationSystem" });

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        const ECS::FEntity Entity = Registry.Create();
        Registry.Emplace<STransformComponent>(Entity);
        SSkeletalMeshComponent& Skinned = Registry.Emplace<SSkeletalMeshComponent>(Entity);
        Skinned.SkeletalMesh = Mesh;
        Skinned.VisibilityBasedAnimTick = EAnimUpdateMode::AlwaysTickPose;
        Registry.Emplace<SSimpleAnimationComponent>(Entity).PlayAnimation(Clip, true, 1.0f);

        FWorldTestAccess::TickStage(*World, EUpdateStage::PrePhysics, 0.1);
        EXPECT_NEAR(Registry.Get<SSkeletalMeshComponent>(Entity).GetMorphWeight("Lean"), 0.6f, 1.0e-3f);
        EXPECT_NEAR(Registry.Get<SSkeletalMeshComponent>(Entity).GetMorphWeight("Raise"), 0.0f, 1.0e-6f);
    }
}
