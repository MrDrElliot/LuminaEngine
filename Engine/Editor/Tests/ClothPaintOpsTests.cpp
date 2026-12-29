#include <gtest/gtest.h>

#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Assets/AssetTypes/PhysicsAsset/PhysicsAsset.h"
#include "Containers/Algorithm.h"
#include "MorphTestMesh.h"
#include "Renderer/SkeletonResource.h"
#include "UI/Tools/AssetEditors/MeshEditor/ClothPaintOps.h"
#include "UI/Tools/AssetEditors/PhysicsAsset/PhysicsBodyDrawing.h"

using namespace Lumina;
using namespace Lumina::TestUtil;

namespace LuminaClothPaintOpsTests
{
    // The flat test sheet, one meter a side, as one piece that is loose all over.
    struct FFabric
    {
        explicit FFabric(TUniquePtr<FMeshResource> Mesh = BuildSheet(false)) : Resource(Move(Mesh)), Surface(*Resource)
        {
            Surface.FindMirrorPoints();
            Map.Resize(Surface.NumVertices());
            Map.Budgets.Add(uint16(400));
            Algo::Fill(Map.Pieces, uint8(0));
            Algo::Fill(Map.Looseness, uint8(255));
        }

        uint32 VertexNear(const FVector3& At) const
        {
            uint32 Nearest = 0;
            for (uint32 v = 0; v < Surface.NumVertices(); ++v)
            {
                Nearest = Math::Length(Surface.Positions[v] - At) < Math::Length(Surface.Positions[Nearest] - At) ? v : Nearest;
            }
            return Nearest;
        }

        uint8 LoosenessAt(const FVector3& At) const { return Map.Looseness[VertexNear(At)]; }
        uint8 PieceAt(const FVector3& At) const     { return Map.Pieces[VertexNear(At)]; }

        uint32 TriangleNear(const FVector3& At) const
        {
            const uint32 Vertex = VertexNear(At);
            return static_cast<uint32>(Algo::IndexOf(Surface.Indices, Vertex)) / 3u * 3u;
        }

        // Long enough to reach full strength in the middle of the brush.
        void Paint(EClothBrush Brush, const FVector3& At, uint32 Piece = 0, bool bSymmetric = false, float Radius = 0.15f)
        {
            FClothBrushSettings Settings;
            Settings.Brush      = Brush;
            Settings.Radius     = Radius;
            Settings.Strength   = 1.0f;
            Settings.bSymmetric = bSymmetric;
            FClothStroke Stroke(Surface, Map, Piece, Settings);
            for (int32 i = 0; i < 10; ++i)
            {
                Stroke.Dab(TriangleNear(At), At, 0.1f);
            }
            Stroke.Apply(Map);
        }

        TUniquePtr<FMeshResource> Resource;
        FSkinnedSurface           Surface;
        FClothMap                 Map;
    };

    // Two sheets one above the other, a hair apart like a skirt and the leg under it.
    TUniquePtr<FMeshResource> BuildLayers()
    {
        TUniquePtr<FMeshResource> Mesh = MakeSheet(false);
        const int32 NumVertices = Mesh->GetNumVertices();
        const int32 NumIndices  = Mesh->Indices.Num();
        for (int32 v = 0; v < NumVertices; ++v)
        {
            Mesh->Positions.Add(Mesh->Positions[v] + FVector3(0.0f, -0.02f, 0.0f));
            Mesh->Normals.Add(Mesh->Normals[v]);
            Mesh->Tangents.Add(Mesh->Tangents[v]);
            Mesh->UVs.Add(Mesh->UVs[v]);
            Mesh->UVs1.Add(Mesh->UVs1[v]);
            Mesh->Colors.Add(Mesh->Colors[v]);
            Mesh->JointIndices.Add(Mesh->JointIndices[v]);
            Mesh->JointWeights.Add(Mesh->JointWeights[v]);
        }
        for (int32 i = 0; i < NumIndices; ++i)
        {
            Mesh->Indices.Add(Mesh->Indices[i] + static_cast<uint32>(NumVertices));
        }
        Mesh->GeometrySurfaces[0].IndexCount = static_cast<uint32>(Mesh->Indices.Num());
        Mesh->Morphs.NumVertices             = static_cast<uint32>(Mesh->GetNumVertices());
        return BuildMesh(Move(Mesh));
    }

    TEST(ClothPaintOps, PinHoldsOnlyWhatTheBrushReaches)
    {
        FFabric Fabric;
        Fabric.Paint(EClothBrush::Pin, FVector3(0.25f, 0.0f, 0.0f));
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(0.25f, 0.0f, 0.0f)), 0);
        EXPECT_EQ(Fabric.PieceAt(FVector3(0.25f, 0.0f, 0.0f)), 0) << "Held cloth is still cloth";
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(-0.25f, 0.0f, 0.0f)), 255);

        Fabric.Paint(EClothBrush::Pin, FVector3(0.25f, 0.0f, 0.25f), 0, true);
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(-0.25f, 0.0f, 0.25f)), 0);
    }

    TEST(ClothPaintOps, ABrushStaysOnTheLayerItTouches)
    {
        FFabric Fabric(BuildLayers());
        Fabric.Paint(EClothBrush::Pin, FVector3(0.0f));
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(0.0f)), 0);
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(0.0f, -0.02f, 0.0f)), 255);
    }

    TEST(ClothPaintOps, EraseTakesBackHeldClothToo)
    {
        FFabric Fabric;
        Fabric.Paint(EClothBrush::Pin, FVector3(0.0f));
        Fabric.Paint(EClothBrush::Erase, FVector3(0.0f));
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(0.0f)), 0);
        EXPECT_EQ(Fabric.PieceAt(FVector3(0.0f)), FClothMap::kNoPiece);
        EXPECT_EQ(Fabric.PieceAt(FVector3(0.4f, 0.0f, 0.4f)), 0);
    }

    TEST(ClothPaintOps, OnlyLoosenTakesFromAnotherPiece)
    {
        FFabric Fabric;
        Fabric.Map.Budgets.Add(uint16(400));
        Fabric.Paint(EClothBrush::Pin, FVector3(0.0f), 1);
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(0.0f)), 255);
        EXPECT_EQ(Fabric.PieceAt(FVector3(0.0f)), 0);

        // Already as loose as it gets, so only the piece changes.
        Fabric.Paint(EClothBrush::Loosen, FVector3(0.0f), 1);
        EXPECT_EQ(Fabric.PieceAt(FVector3(0.0f)), 1);
        EXPECT_EQ(Fabric.PieceAt(FVector3(0.4f, 0.0f, 0.4f)), 0);
    }

    TEST(ClothPaintOps, HangingHoldsTheChosenEdgeOfEveryPatch)
    {
        FFabric Fabric;
        ClothOps::HangFrom(Fabric.Map, Fabric.Surface, 0, ClothOps::EEdge::Left, 0.1f, 0.4f);
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(-0.5f, 0.0f, 0.0f)), 0);
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(0.5f, 0.0f, 0.0f)), 255);
        const uint8 Between = Fabric.LoosenessAt(FVector3(-0.2f, 0.0f, 0.0f));
        EXPECT_GT(Between, 0);
        EXPECT_LT(Between, 255);

        // The held edge stays part of the piece, so hanging it from the other side lets it go again.
        ClothOps::HangFrom(Fabric.Map, Fabric.Surface, 0, ClothOps::EEdge::Right, 0.0f, 0.0f);
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(-0.5f, 0.0f, 0.0f)), 255);
        EXPECT_EQ(Fabric.LoosenessAt(FVector3(0.5f, 0.0f, 0.0f)), 0);

        FFabric Layers(BuildLayers());
        ClothOps::HangFrom(Layers.Map, Layers.Surface, 0, ClothOps::EEdge::Top, 0.0f, 0.0f);
        EXPECT_EQ(Layers.LoosenessAt(FVector3(0.0f)), 0);
        EXPECT_EQ(Layers.LoosenessAt(FVector3(0.0f, -0.02f, 0.0f)), 0) << "Each layer hangs by itself";
    }

    TEST(ClothPaintOps, AStaticMeshBecomesClothHungFromItsTop)
    {
        TUniquePtr<FMeshResource> Flag = MakeSheet(false);
        Flag->bSkinnedMesh = false;
        Flag->JointIndices.Reset();
        Flag->JointWeights.Reset();
        for (FVector3& At : Flag->Positions)
        {
            At = FVector3(At.x, At.z, 0.0f);
        }
        TStrongObjectPtr<CStaticMesh> Source = NewObjectUnowned<CStaticMesh>();
        Source->SetMeshResource(BuildMesh(Move(Flag)));

        TStrongObjectPtr<CSkeletalMesh> Mesh     = NewObjectUnowned<CSkeletalMesh>();
        TStrongObjectPtr<CSkeleton>     Skeleton = NewObjectUnowned<CSkeleton>();
        ASSERT_TRUE(ClothOps::BuildClothMesh(*Source, *Mesh, *Skeleton));
        ASSERT_TRUE(Mesh->GetMeshResource().bSkinnedMesh);
        EXPECT_EQ(Skeleton->GetSkeletonResource()->GetNumBones(), 1);
        EXPECT_EQ(Mesh->ClothPieces.Num(), 1);

        const FClothGpuData Cloth = BakeCloth(Mesh->GetMeshResource());
        ASSERT_EQ(Cloth.Pieces.Num(), 1);
        EXPECT_EQ(Cloth.NumUnpinned, 0u);
        EXPECT_GT(Cloth.Pieces[0].NumPinned, 0u);
        EXPECT_LT(Cloth.Pieces[0].NumPinned, Cloth.Pieces[0].NumParticles / 4u);
        for (uint32 p = 0; p < Cloth.Pieces[0].NumPinned; ++p)
        {
            EXPECT_GT(Cloth.Particles[p].Position.y, 0.4f);
        }
        EXPECT_FALSE(ClothOps::BuildClothMesh(*Mesh, *Mesh, *Skeleton)) << "Only a static mesh has no bones to lose";
    }

    TEST(ClothPaintOps, ABodyIsFittedToTheSkinEachBoneMoves)
    {
        // A slanted arm on a bone that sits elsewhere and faces another way, then a sleeve around it and a fingertip.
        const FVector3 Shoulder(0.5f, 1.4f, 0.1f);
        const FVector3 Along = Math::Normalize(FVector3(1.0f, -1.0f, 0.0f));
        const FVector3 Side(0.0f, 0.0f, 1.0f);
        const FVector3 Up = Math::Cross(Along, Side);
        constexpr float kLength = 0.6f, kRadius = 0.05f;

        FSkinnedSurface Surface;
        FClothMap       Map;
        const auto AddRing = [&](float Distance, float Radius, uint16 Bone, uint8 Piece)
        {
            for (int32 i = 0; i < 12; ++i)
            {
                const float Angle = Math::Radians(30.0f * static_cast<float>(i));
                Surface.Positions.Add(Shoulder + Along * Distance + (Side * Math::Cos(Angle) + Up * Math::Sin(Angle)) * Radius);
                Surface.Joints.Add(FU16Vector4(0, Bone, 0, 0));
                Surface.Weights.Add(FU8Vector4(60, 195, 0, 0));
                Map.Pieces.Add(Piece);
            }
        };
        for (int32 Ring = 0; Ring <= 10; ++Ring)
        {
            AddRing(kLength * static_cast<float>(Ring) / 10.0f, kRadius, 1, FClothMap::kNoPiece);
            AddRing(kLength * static_cast<float>(Ring) / 10.0f, kRadius * 4.0f, 1, 0);
        }
        AddRing(kLength, 0.001f, 2, FClothMap::kNoPiece);
        Surface.Size = 1.8f;

        FSkeletonResource Skeleton;
        const FMatrix4 Turned = Math::Translate(FMatrix4(1.0f), FVector3(0.2f, 1.0f, 0.0f)) * Math::ToMatrix4(Math::AngleAxis(Math::Radians(70.0f), FVector3(0.0f, 0.0f, 1.0f)));
        const char* const Names[] = { "Root", "Arm", "Finger" };
        for (int32 Bone = 0; Bone < 3; ++Bone)
        {
            Skeleton.Bones.Add({ FName(Names[Bone]), Bone - 1, Math::Inverse(Turned), Bone == 0 ? Turned : FMatrix4::Identity() });
            Skeleton.BindGlobalMatrices.Add(Turned);
        }

        const TVector<SPhysicsBodySetup> Bodies = ClothOps::FitBody(Surface, Map, Skeleton);
        ASSERT_EQ(Bodies.Num(), 1) << "The root moves no skin and the finger is too thin";
        const SPhysicsBodySetup& Arm = Bodies[0];
        EXPECT_EQ(Arm.BoneName, FName("Arm"));
        EXPECT_NEAR(Arm.Radius, kRadius, 1.0e-3f) << "The sleeve is cloth and does not count";
        EXPECT_NEAR(Arm.HalfHeight + Arm.Radius, kLength * 0.5f, 1.0e-3f);

        const FMatrix4 Placed = GetPhysicsBodyMatrix(Arm, Turned);
        EXPECT_LT(Math::Length(FVector3(Placed[3]) - (Shoulder + Along * kLength * 0.5f)), 1.0e-3f);
        EXPECT_GT(Math::Abs(Math::Dot(Math::Normalize(FVector3(Placed[1])), Along)), 0.9999f);
    }
}
