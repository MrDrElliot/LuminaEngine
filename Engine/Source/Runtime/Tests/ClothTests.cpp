#include <gtest/gtest.h>

#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Containers/Algorithm.h"
#include "Containers/HashTable.h"
#include "Core/Math/Intersect.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "MorphTestMesh.h"
#include "Renderer/Cloth.h"
#include "Renderer/MeshData.h"
#include "Renderer/MeshQuantization.h"
#include "Renderer/SkinnedSurface.h"

using namespace Lumina;
using namespace Lumina::TestUtil;

namespace LuminaClothTests
{
    // The sheet as cloth, held along one edge.
    struct FCurtain
    {
        explicit FCurtain(uint16 Budget) : Resource(BuildSheet())
        {
            if (Resource->MeshletData.MeshletSourceVertices.IsEmpty())
            {
                WeldMeshletVertices(Resource->MeshletData, Resource->MeshletData.MeshletSourceVertices);
            }
            Surface = FSkinnedSurface(*Resource);
            Resource->Cloth.Budgets.Add(Budget);
            Resource->Cloth.Resize(Surface.NumVertices());
            Algo::Fill(Resource->Cloth.Pieces, uint8(0));
            Paint([this](const FVector3& At) { return At.x > Surface.Bounds.Min.x + 1.0e-3f ? 255 : 0; });
        }

        void Paint(auto&& LoosenessAt)
        {
            for (uint32 v = 0; v < Surface.NumVertices(); ++v)
            {
                Resource->Cloth.Looseness[v] = static_cast<uint8>(LoosenessAt(Surface.Positions[v]));
            }
        }

        TUniquePtr<FMeshResource> Resource;
        FSkinnedSurface           Surface;
    };

    FVector3 Carried(const FClothGpuData& Cloth, const FClothBinding& Binding)
    {
        const float U = Binding.Weights[0] / 65535.0f;
        const float V = Binding.Weights[1] / 65535.0f;
        return Cloth.Particles[Binding.Particles[0]].Position * (1.0f - U - V) + Cloth.Particles[Binding.Particles[1]].Position * U
             + Cloth.Particles[Binding.Particles[2]].Position * V;
    }

    TEST(ClothBake, KeepsToItsBudgetAndPutsPinsFirst)
    {
        for (const uint16 Budget : { uint16(1024), uint16(200), uint16(40) })
        {
            FCurtain Curtain(Budget);
            const FClothGpuData Cloth = BakeCloth(*Curtain.Resource);
            ASSERT_EQ(Cloth.Pieces.Num(), 1) << Budget;
            const FClothPiece& Piece = Cloth.Pieces[0];
            EXPECT_LE(Piece.NumParticles, Budget);
            EXPECT_GT(Piece.NumParticles, Math::Min<uint32>(Budget, Curtain.Surface.NumPoints()) / 4u);
            EXPECT_GT(Piece.NumPinned, 1u);
            EXPECT_EQ(Cloth.NumUnpinned, 0u);
            for (uint32 p = 0; p < Piece.NumParticles; ++p)
            {
                EXPECT_EQ(Cloth.Particles[p].Looseness == 0.0f, p < Piece.NumPinned);
            }
        }
    }

    TEST(ClothBake, ABatchNeverMovesAParticleTwice)
    {
        FCurtain Curtain(300);
        const FClothGpuData Cloth = BakeCloth(*Curtain.Resource);
        ASSERT_EQ(Cloth.Pieces.Num(), 1);
        const FClothPiece& Piece = Cloth.Pieces[0];
        EXPECT_GT(Piece.NumStretchBatches, 0u);
        EXPECT_GT(Piece.NumBatches, Piece.NumStretchBatches);

        uint32 Total = 0;
        for (uint32 b = Piece.FirstBatch; b < Piece.FirstBatch + Piece.NumBatches; ++b)
        {
            THashSet<uint32> Moved;
            const FClothBatch& Batch = Cloth.Batches[b];
            Total += Batch.Count;
            for (uint32 c = Batch.First; c < Batch.First + Batch.Count; ++c)
            {
                const FClothConstraint& Constraint = Cloth.Constraints[c];
                EXPECT_NEAR(Constraint.Rest, Math::Length(Cloth.Particles[Constraint.A].Position - Cloth.Particles[Constraint.B].Position), 1.0e-5f);
                for (const uint32 Particle : { uint32(Constraint.A), uint32(Constraint.B) })
                {
                    ASSERT_LT(Particle, Piece.NumParticles);
                    EXPECT_TRUE(Particle < Piece.NumPinned || Moved.TryAdd(Particle)) << "batch " << b;
                }
            }
        }
        EXPECT_EQ(Total, static_cast<uint32>(Cloth.Constraints.Num()));
    }

    TEST(ClothBake, EveryLooseVertexHangsWhereItSits)
    {
        FCurtain Curtain(120);
        const FMeshletData& MD = Curtain.Resource->MeshletData;
        const FClothGpuData Cloth = BakeCloth(*Curtain.Resource);
        uint32 Bound = 0;
        for (int32 m = 0; m < MD.Meshlets.Num(); ++m)
        {
            const FClothRange& Range = Cloth.Ranges[m];
            for (uint32 Local = 0; Local < MD.Meshlets[m].VertexCount && Range.FirstBinding != FClothRange::kNone; ++Local)
            {
                const uint32 Copy = MD.Meshlets[m].VertexOffset + Local;
                const FClothBinding& Binding = Cloth.Bindings[Range.FirstBinding + Local];
                const bool bLoose = Curtain.Resource->Cloth.Looseness[MD.MeshletSourceVertices[Copy]] != 0;
                EXPECT_EQ(Binding.Particles[0] != FClothBinding::kNone, bLoose);
                if (bLoose)
                {
                    const FVector3 At = DecodeMeshPosition(MD.PositionGrid, MD.MeshletSkinnedVertices[Copy].Position);
                    // The sheet is flat, so only its rim can sit off the thinned triangles.
                    EXPECT_LT(Math::Length(Carried(Cloth, Binding) - At), Curtain.Surface.Size * 0.08f);
                    EXPECT_LE(Math::Length(Cloth.Particles[Binding.Particles[0]].Position - At), Range.Reach + 1.0e-5f);
                    ++Bound;
                }
            }
        }
        EXPECT_GT(Bound, 0u);
    }

    TEST(ClothBake, TethersReachThePinsAlongTheCloth)
    {
        FCurtain Curtain(1024);
        const FClothGpuData Cloth = BakeCloth(*Curtain.Resource);
        const FClothPiece& Piece = Cloth.Pieces[0];
        for (uint32 p = 0; p < Piece.NumParticles; ++p)
        {
            const FClothParticle& Particle = Cloth.Particles[p];
            ASSERT_LT(Particle.Tether, Piece.NumPinned);
            const float Straight = Math::Length(Particle.Position - Cloth.Particles[Particle.Tether].Position);
            EXPECT_GE(Particle.TetherLength, Straight - 1.0e-4f);
            EXPECT_LE(Particle.TetherLength, Straight * 1.5f + 1.0e-4f);
            EXPECT_GT(Particle.NumFans, 0u);
        }
        EXPECT_TRUE(Cloth.Bounds.IsValid());
        EXPECT_LE(Cloth.Bounds.Min.y, -Curtain.Surface.Bounds.GetSize().x * 0.9f);
    }

    TEST(ClothBake, ClothThatHangsFromNothingStaysWithTheBones)
    {
        FCurtain Curtain(200);
        Curtain.Paint([](const FVector3&) { return 255; });
        const FClothGpuData Cloth = BakeCloth(*Curtain.Resource);
        EXPECT_TRUE(Cloth.IsEmpty());
        EXPECT_EQ(Cloth.NumUnpinned, Curtain.Surface.NumVertices());
        EXPECT_TRUE(Algo::AllOf(Cloth.Ranges, [](const FClothRange& Range) { return Range.FirstBinding == FClothRange::kNone; }));
    }

    TEST(ClothBake, TwoPiecesKeepTheirParticlesApart)
    {
        FCurtain Curtain(200);
        const float Middle = Curtain.Surface.Bounds.GetCenter().x;
        const float Half   = Curtain.Surface.Bounds.GetSize().x * 0.5f;
        Curtain.Resource->Cloth.Budgets.Add(50);
        Curtain.Paint([&](const FVector3& At) { return Math::Abs(At.x - Middle) > Half * 0.2f ? 255 : 0; });
        for (uint32 v = 0; v < Curtain.Surface.NumVertices(); ++v)
        {
            Curtain.Resource->Cloth.Pieces[v] = Curtain.Surface.Positions[v].x > Middle ? 1 : 0;
        }

        const FClothGpuData Cloth = BakeCloth(*Curtain.Resource);
        ASSERT_EQ(Cloth.Pieces.Num(), 2);
        EXPECT_EQ(Cloth.Pieces[1].Slot, 1u);
        EXPECT_EQ(Cloth.Pieces[1].FirstParticle, Cloth.Pieces[0].NumParticles);
        EXPECT_LE(Cloth.Pieces[1].NumParticles, 50u);
        for (const FClothPiece& Piece : Cloth.Pieces)
        {
            for (uint32 p = Piece.FirstParticle; p < Piece.FirstParticle + Piece.NumParticles; ++p)
            {
                const float Side = Cloth.Particles[p].Position.x - Middle;
                EXPECT_TRUE(Piece.Slot == 1u ? Side > 0.0f : Side < 0.0f);
            }
        }
    }

    TEST(ClothMap, FollowsMergedAndMovedVertices)
    {
        FClothMap Map;
        Map.Budgets.Append({ uint16(100), uint16(200) });
        Map.Looseness = { 10, 20, 30, 40 };
        Map.Pieces    = { 0, 1, 0, 1 };

        const uint32 OldToNew[] = { 1, 1, ~0u, 0 };
        Map.Remap(OldToNew, 3);
        EXPECT_EQ(Map.NumVertices(), 3u);
        EXPECT_EQ(Map.Looseness[0], 40);
        EXPECT_EQ(Map.Looseness[1], 20);
        EXPECT_EQ(Map.Pieces[1], 1);
        EXPECT_EQ(Map.Looseness[2], 0);
        EXPECT_EQ(Map.Pieces[2], FClothMap::kNoPiece);

        FClothMap Both;
        Both.Append(Map, 5);
        Both.Append(Map, 8);
        EXPECT_EQ(Both.NumVertices(), 11u);
        EXPECT_EQ(Both.Budgets.Num(), 4);
        EXPECT_EQ(Both.Looseness[4], 0);
        EXPECT_EQ(Both.Looseness[5], 40);
        EXPECT_EQ(Both.Pieces[8], 3);

        FClothMap Many;
        for (uint32 i = 0; i <= kMaxClothPieces / 2; ++i)
        {
            Many.Append(Map, i * 3u);
        }
        EXPECT_EQ(Many.Budgets.Num(), static_cast<int32>(kMaxClothPieces));
        EXPECT_EQ(Many.NumVertices(), (kMaxClothPieces / 2u + 1u) * 3u);
        EXPECT_EQ(Many.Pieces.Last(), FClothMap::kNoPiece);

        Both.RemovePiece(1);
        EXPECT_EQ(Both.Budgets.Num(), 3);
        EXPECT_EQ(Both.Looseness[5], 0);
        EXPECT_EQ(Both.Pieces[8], 2);
    }

    TEST(ClothMap, SurvivesASaveAndARebuild)
    {
        FCurtain Curtain(200);
        TVector<uint8> Bytes;
        FMemoryWriter Writer(Bytes);
        Writer << *Curtain.Resource;
        FMemoryReader Reader(Bytes);
        FMeshResource Loaded;
        Reader << Loaded;
        EXPECT_EQ(Loaded.Cloth, Curtain.Resource->Cloth);
        EXPECT_EQ(BakeCloth(Loaded).Particles.Num(), BakeCloth(*Curtain.Resource).Particles.Num());
    }

    TEST(ClothMap, PaintMovesOntoTheMeshImportedAgain)
    {
        FCurtain Before(200);
        const TUniquePtr<FMeshResource> Again = BuildSheet();
        const FSkinnedSurface After(*Again);
        FClothMap Moved;
        EXPECT_EQ(Moved.Transfer(Before.Surface, Before.Resource->Cloth, After), 0u);
        ASSERT_EQ(Moved.NumVertices(), After.NumVertices());
        for (uint32 v = 0; v < After.NumVertices(); ++v)
        {
            EXPECT_EQ(Moved.Looseness[v] == 255, After.Positions[v].x > After.Bounds.Min.x + 1.0e-3f);
        }
    }

    TEST(SkeletalMesh, ANewSkeletonKeepsShapesAndCloth)
    {
        TStrongObjectPtr<CSkeletalMesh> Mesh  = MakeSheetAsset();
        TStrongObjectPtr<CSkeletalMesh> Other = MakeSheetAsset();
        Mesh->SetJointIndicesSkeleton(Mesh->Skeleton.Get());
        FClothMap Cloth;
        Cloth.Resize(FSkinnedSurface(Mesh->GetMeshResource()).NumVertices());
        Cloth.Looseness[0] = 255;
        Cloth.Pieces[0]    = 0;
        Mesh->SetClothPieces(Move(Cloth), { SClothSettings{} });
        ASSERT_FALSE(Mesh->GetMeshResource().Cloth.IsEmpty());
        const int32 NumShapes = Mesh->GetMorphTargetNames().Num();
        ASSERT_GT(NumShapes, 0);

        Mesh->Skeleton = Other->Skeleton;
        Mesh->RemapJointIndicesToSkeleton();
        EXPECT_EQ(Mesh->GetNewestMeshResource().Morphs.Targets.Num(), NumShapes);
        EXPECT_EQ(Mesh->GetNewestMeshResource().Cloth.Budgets.Num(), 1);
        EXPECT_EQ(Mesh->GetNewestMeshResource().Cloth.Looseness[0], 255);
    }

    TEST(Intersect, TheClosestPointOfATriangleIsNeverBeaten)
    {
        const FVector3 A(0.0f, 0.0f, 0.0f);
        const FVector3 B(2.0f, 0.0f, 0.5f);
        const FVector3 C(0.3f, 1.5f, -0.2f);
        for (int32 i = 0; i < 343; ++i)
        {
            const FVector3 At(i % 7 - 2.5f, i / 7 % 7 - 2.5f, i / 49 - 3.0f);
            float U = 0.0f;
            float V = 0.0f;
            const FVector3 On = Math::ClosestPointOnTriangle(At, A, B, C, U, V);
            EXPECT_NEAR(Math::Length(On - (A * (1.0f - U - V) + B * U + C * V)), 0.0f, 1.0e-5f);
            for (int32 s = 0; s <= 10; ++s)
            {
                for (int32 t = 0; t <= 10 - s; ++t)
                {
                    const FVector3 Other = A * (1.0f - (s + t) * 0.1f) + B * (s * 0.1f) + C * (t * 0.1f);
                    EXPECT_LE(Math::Length(On - At), Math::Length(Other - At) + 1.0e-5f);
                }
            }
        }
    }
}
