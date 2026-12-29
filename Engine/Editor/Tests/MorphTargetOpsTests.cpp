#include <gtest/gtest.h>

#include "Containers/Algorithm.h"
#include "Core/Math/Intersect.h"
#include "MorphTestMesh.h"
#include "Renderer/MeshQuantization.h"
#include "UI/Tools/AssetEditors/MeshEditor/MorphTargetOps.h"

using namespace Lumina;
using namespace Lumina::TestUtil;

namespace LuminaMorphTargetOpsTests
{
    // The sheet with its surface, and one shape that lifts a spot beside the middle.
    struct FSheet
    {
        FSheet() : Resource(BuildSheet()), Surface(*Resource) { Surface.FindMirrorPoints(); }

        FMorphTarget Bump(const FVector3& Center) const
        {
            TVector<FMorphOffset> Offsets;
            for (uint32 v = 0; v < Surface.NumVertices(); ++v)
            {
                const float Height = 0.15f - Math::Length(Surface.Positions[v] - Center);
                if (Height > 0.0f)
                {
                    Offsets.Add({ v, FVector3(0.02f, Height, 0.0f), FVector3(0.0f) });
                }
            }
            return MakeTarget("Bump_L", Move(Offsets));
        }

        FVector3 OffsetAt(const FMorphFrame& Frame, const FVector3& Position) const
        {
            const int32 Vertex = Algo::IndexOf(Surface.Positions, Position, [](const FVector3& At) { return At; });
            const int32 Found  = Algo::IndexOf(Frame.Vertices, static_cast<uint32>(Vertex));
            return Found != Constants::kIndexNone ? Frame.Unpack(Found).Position : FVector3(0.0f);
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

        TUniquePtr<FMeshResource> Resource;
        FSkinnedSurface           Surface;
    };

    TVector<FVector3> AtRest(const FSkinnedSurface& Surface)
    {
        return TVector<FVector3>(static_cast<int32>(Surface.NumVertices()), FVector3(0.0f));
    }

    TEST(MorphTargetOps, TheSurfaceIsTheFinestLevel)
    {
        // A ball dense enough for coarser levels, whose simplified vertices do not stay where they were.
        constexpr int32 kAround = 96;
        constexpr int32 kDown   = 64;
        TUniquePtr<FMeshResource> Ball = MakeUnique<FMeshResource>();
        Ball->Name         = FName("Ball");
        Ball->bSkinnedMesh = true;
        Ball->ResizeVertices((kAround + 1) * (kDown + 1));
        for (int32 i = 0; i < Ball->Positions.Num(); ++i)
        {
            const float Turn = static_cast<float>(i % (kAround + 1)) / kAround * Math::TwoPi<float>();
            const float Fall = static_cast<float>(i / (kAround + 1)) / kDown * Math::Pi<float>();
            Ball->Positions[i]    = FVector3(std::sin(Fall) * std::sin(Turn), std::cos(Fall), std::sin(Fall) * std::cos(Turn));
            Ball->Normals[i]      = PackNormal(Ball->Positions[i]);
            Ball->JointWeights[i] = FU8Vector4(255, 0, 0, 0);
        }
        for (int32 i = 0; i < kAround * kDown; ++i)
        {
            const uint32 A = static_cast<uint32>(i / kAround * (kAround + 1) + i % kAround);
            const uint32 B = A + kAround + 1;
            Ball->Indices.Append({ A, B, A + 1u, A + 1u, B, B + 1u });
        }
        FGeometrySurface& Section = Ball->GeometrySurfaces.AddDefaultedGetRef();
        Section.ID         = FName("Ball");
        Section.IndexCount = static_cast<uint32>(Ball->Indices.Num());

        // Only a mesh with shapes remembers which source vertex each copy came from.
        Ball->Morphs.NumVertices = static_cast<uint32>(Ball->GetNumVertices());
        Ball->Morphs.Targets.Add(MakeTarget("Dent", { { kAround * kDown / 2u, FVector3(0.0f, 0.1f, 0.0f), FVector3(0.0f) } }));

        const TVector<FVector3> Source = Ball->Positions;
        const auto StandsApart = [&](const FVector3& At)
        {
            return !Algo::AnyOf(Source, [&](const FVector3& Original) { return Math::Length(Original - At) < 1.0e-4f; });
        };
        const TUniquePtr<FMeshResource> Built = BuildMesh(Move(Ball));
        const FMeshletData& MD = Built->MeshletData;
        ASSERT_TRUE(Algo::AnyOf(MD.MeshletSkinnedVertices, [&](const FMeshletSkinnedVertex& Vertex) { return StandsApart(DecodeMeshPosition(MD.PositionGrid, Vertex.Position)); }))
            << "simplifying moved nothing, so this would prove nothing";

        const FSkinnedSurface Surface(*Built);
        ASSERT_GT(Surface.Indices.Num(), 0);
        EXPECT_FALSE(Algo::AnyOf(Surface.Indices, [&](uint32 Vertex) { return StandsApart(Surface.Positions[Vertex]); }));
    }

    TEST(MorphTargetOps, SurfaceHoldsTheFinestLevelByVertex)
    {
        const FSheet Sheet;
        EXPECT_EQ(Sheet.Surface.NumVertices(), static_cast<uint32>((kSheetSide + 1) * (kSheetSide + 1)));
        EXPECT_EQ(Sheet.Surface.Indices.Num(), kSheetSide * kSheetSide * 6);
        EXPECT_EQ(Sheet.Surface.NumPoints(), Sheet.Surface.NumVertices());
        EXPECT_TRUE(Algo::AllOf(Sheet.Surface.MirrorPoint, [](uint32 Point) { return Point != FSkinnedSurface::kNoPoint; }));

        const uint32 Corner = Sheet.Surface.VertexPoint[Sheet.VertexNear(FVector3(0.5f, 0.0f, 0.5f))];
        EXPECT_NEAR(Sheet.Surface.PointPositions[Sheet.Surface.MirrorPoint[Corner]].x, -0.5f, 1.0e-3f);
        const uint32 Neighbors = Sheet.Surface.NeighborStart[Corner + 1u] - Sheet.Surface.NeighborStart[Corner];
        EXPECT_GE(Neighbors, 2u);
        EXPECT_LE(Neighbors, 3u);
    }

    TEST(MorphTargetOps, SurfaceMatchesAMeshImportedWithoutShapes)
    {
        const TUniquePtr<FMeshResource> Plain = BuildSheet(false);
        const FSkinnedSurface Surface(*Plain);
        TVector<uint32> SourceOf;
        ASSERT_EQ(WeldMeshletVertices(Plain->MeshletData, SourceOf), Surface.NumVertices());
        EXPECT_EQ(Surface.Indices.Num(), kSheetSide * kSheetSide * 6);
    }

    TEST(MorphTargetOps, MirrorTurnsAShapeOver)
    {
        const FSheet Sheet;
        const FMorphTarget Bump     = Sheet.Bump(FVector3(0.25f, 0.0f, 0.1f));
        const FMorphTarget Mirrored = MorphOps::Mirror(Bump, Sheet.Surface);
        ASSERT_EQ(Mirrored.Frames[0].Vertices.Num(), Bump.Frames[0].Vertices.Num());

        const uint32   Near = Sheet.VertexNear(FVector3(-0.25f, 0.0f, 0.1f));
        const FVector3 Moved = Sheet.OffsetAt(Mirrored.Frames[0], Sheet.Surface.Positions[Near]);
        EXPECT_NEAR(Moved.x, -0.02f, 1.0e-3f);
        EXPECT_GT(Moved.y, 0.1f);

        const FMorphTarget Back = MorphOps::Mirror(Mirrored, Sheet.Surface);
        EXPECT_TRUE(Algo::Equal(Back.Frames[0].Vertices, Bump.Frames[0].Vertices));
    }

    TEST(MorphTargetOps, BothSidesAddUpToTheWhole)
    {
        const FSheet Sheet;
        const FMorphTarget& Raise = Sheet.Resource->Morphs.Targets[0];
        FMorphTargetSet Halves;
        Halves.NumVertices = Sheet.Surface.NumVertices();
        Halves.Targets.Add(MorphOps::KeepSide(Raise, Sheet.Surface, MorphOps::ESide::Left, 0.1f));
        Halves.Targets.Add(MorphOps::KeepSide(Raise, Sheet.Surface, MorphOps::ESide::Right, 0.1f));

        const float Both[] = { 1.0f, 1.0f };
        const float Only[] = { 1.0f, 0.0f };
        TVector<FVector3> Sum   = AtRest(Sheet.Surface);
        TVector<FVector3> Left  = AtRest(Sheet.Surface);
        TVector<FVector3> Whole = AtRest(Sheet.Surface);
        MorphOps::SumOffsets(Halves, Both, Sum);
        MorphOps::SumOffsets(Halves, Only, Left);
        MorphOps::SumOffsets(Sheet.Resource->Morphs, Only, Whole);
        for (uint32 v = 0; v < Sheet.Surface.NumVertices(); ++v)
        {
            ASSERT_NEAR(Sum[v].y, Whole[v].y, 1.0e-3f);
            if (Sheet.Surface.Positions[v].x > 0.11f)
            {
                ASSERT_EQ(Left[v].y, 0.0f);
            }
        }
    }

    TEST(MorphTargetOps, CombineAndScaleMakeOneShape)
    {
        const FSheet Sheet;
        const float Weights[] = { 0.5f, 1.0f };
        FMorphTarget Mix;
        Mix.Frames.Add(MorphOps::Combine(Sheet.Resource->Morphs, Weights));
        const uint32 Vertex = Sheet.VertexNear(FVector3(0.04f, 0.0f, 0.0f));
        const FVector3 Before = Sheet.OffsetAt(Mix.Frames[0], Sheet.Surface.Positions[Vertex]);
        EXPECT_NEAR(Before.x, 0.1f, 1.0e-3f);
        EXPECT_GT(Before.y, 0.1f);

        MorphOps::Scale(Mix, 2.0f);
        EXPECT_NEAR(Sheet.OffsetAt(Mix.Frames[0], Sheet.Surface.Positions[Vertex]).y, 2.0f * Before.y, 1.0e-3f);
        EXPECT_NEAR(MorphOps::LargestMove(Mix.Frames[0]), 2.0f * Math::Length(FVector3(0.1f, 0.129f, 0.05f)), 2.0e-3f);
    }

    TEST(MorphTargetOps, AnInBetweenStartsWhereTheShapeAlreadyWas)
    {
        const FSheet Sheet;
        FMorphTarget Raise = Sheet.Resource->Morphs.Targets[0];
        EXPECT_FALSE(MorphOps::AddInBetween(Raise, 1.0f));
        EXPECT_FALSE(MorphOps::AddInBetween(Raise, 0.0f));
        ASSERT_TRUE(MorphOps::AddInBetween(Raise, 0.4f));
        ASSERT_EQ(Raise.Frames.Num(), 2);
        EXPECT_FLOAT_EQ(Raise.Frames[0].Weight, 0.4f);
        EXPECT_NEAR(MorphOps::LargestMove(Raise.Frames[0]), 0.4f * MorphOps::LargestMove(Raise.Frames[1]), 1.0e-3f);
    }

    TEST(MorphTargetOps, NamesSwapSidesAndGroupByTheirFirstWord)
    {
        EXPECT_EQ(MorphOps::OtherSide("EyeBlinkLeft"), FName("EyeBlinkRight"));
        EXPECT_EQ(MorphOps::OtherSide("mouthSmile_R"), FName("mouthSmile_L"));
        EXPECT_EQ(MorphOps::OtherSide("jawOpen"), FName("jawOpen"));
        EXPECT_EQ(MorphOps::OtherSide("_Lift"), FName("_Lift"));
        EXPECT_EQ(MorphOps::FirstWord("eyeBlinkLeft"), "eye");
        EXPECT_EQ(MorphOps::FirstWord("Brow_Down"), "Brow");
        EXPECT_EQ(MorphOps::FirstWord("AU12"), "AU12");
    }

    TEST(MorphTargetOps, GrabPullsBothSidesAndHoldsTheMiddle)
    {
        const FSheet Sheet;
        FMorphBrushSettings Settings;
        Settings.Radius = 0.1f;
        const FVector3 Center = Sheet.Surface.Positions[Sheet.VertexNear(FVector3(0.25f, 0.0f, 0.0f))];
        FMorphStroke Stroke(Sheet.Surface, FMorphFrame(), AtRest(Sheet.Surface), Settings, Center);
        Stroke.Drag(FVector3(0.05f, 0.1f, 0.0f));

        FMorphFrame Frame;
        Frame.Pack(Stroke.GetOffsets());
        const FVector3 Near   = Sheet.OffsetAt(Frame, Center);
        const FVector3 Across = Sheet.OffsetAt(Frame, Sheet.Surface.Positions[Sheet.VertexNear(FVector3(-0.25f, 0.0f, 0.0f))]);
        EXPECT_NEAR(Near.x, 0.05f, 1.0e-3f);
        EXPECT_NEAR(Near.y, 0.1f, 1.0e-3f);
        EXPECT_NEAR(Across.x, -0.05f, 1.0e-3f);
        EXPECT_NEAR(Across.y, 0.1f, 1.0e-3f);

        // On the middle line neither side may push the point off it or pull it twice as far.
        const FVector3 Middle = Sheet.Surface.Positions[Sheet.VertexNear(FVector3(0.0f))];
        FMorphStroke OnMiddle(Sheet.Surface, FMorphFrame(), AtRest(Sheet.Surface), Settings, Middle);
        OnMiddle.Drag(FVector3(0.05f, 0.1f, 0.0f));
        Frame.Pack(OnMiddle.GetOffsets());
        EXPECT_NEAR(Sheet.OffsetAt(Frame, Middle).x, 0.0f, 1.0e-3f);
        EXPECT_NEAR(Sheet.OffsetAt(Frame, Middle).y, 0.1f, 1.0e-3f);
    }

    TEST(MorphTargetOps, HeldBrushesInflateSmoothAndErase)
    {
        const FSheet Sheet;
        FMorphBrushSettings Settings;
        Settings.Radius     = 0.2f;
        Settings.Strength   = 1.0f;
        Settings.bSymmetric = false;
        const FVector3 Center = Sheet.Surface.Positions[Sheet.VertexNear(FVector3(0.0f))];
        const FMorphFrame& Raise = Sheet.Resource->Morphs.Targets[0].Frames[0];
        const float Before = Sheet.OffsetAt(Raise, Center).y;

        const auto After = [&](EMorphBrush Brush, bool bInvert)
        {
            Settings.Brush = Brush;
            FMorphStroke Stroke(Sheet.Surface, Raise, AtRest(Sheet.Surface), Settings, Center);
            Stroke.Dab(Center + FVector3(0.0f, Before, 0.0f), 0.05f, bInvert);
            FMorphFrame Frame;
            Frame.Pack(Stroke.GetOffsets());
            return Sheet.OffsetAt(Frame, Center).y;
        };
        EXPECT_GT(After(EMorphBrush::Inflate, false), Before + 1.0e-3f);
        EXPECT_LT(After(EMorphBrush::Inflate, true), Before - 1.0e-3f);
        EXPECT_LT(After(EMorphBrush::Smooth, false), Before);
        EXPECT_NEAR(After(EMorphBrush::Erase, false), Before * 0.7f, 1.0e-2f);
    }

    TEST(MorphTargetOps, PosingUndoesItselfThroughTheSkin)
    {
        const FSheet Sheet;
        const FMatrix4 Bones[] = { Math::Translate(FMatrix4(1.0f), FVector3(1.0f, 2.0f, 3.0f)) * Math::ToMatrix4(Math::AngleAxis(Math::HalfPi<float>(), FVector3(0.0f, 1.0f, 0.0f))) };
        TVector<FVector3> Posed;
        Sheet.Surface.Pose(Bones, AtRest(Sheet.Surface), Posed);
        const FVector3 Expected = FVector3(Bones[0] * FVector4(Sheet.Surface.Positions[7], 1.0f));
        EXPECT_NEAR(Math::Length(Posed[7] - Expected), 0.0f, 1.0e-5f);

        const FVector3 Seen(0.0f, 0.0f, 1.0f);
        const FVector3 Local = Math::Inverse(Sheet.Surface.SkinLinear(Bones, 7)) * Seen;
        EXPECT_NEAR(Math::Length(FMatrix3(Bones[0]) * Local - Seen), 0.0f, 1.0e-5f);
    }

    TEST(MorphTargetOps, RaysHitTrianglesFromEitherSide)
    {
        const FVector3 A(0.0f), B(1.0f, 0.0f, 0.0f), C(0.0f, 1.0f, 0.0f);
        Math::FTriangleHit Hit;
        ASSERT_TRUE(Math::RayTriangle(FVector3(0.25f, 0.5f, -2.0f), FVector3(0.0f, 0.0f, 1.0f), A, B, C, Hit));
        EXPECT_NEAR(Hit.Distance, 2.0f, 1.0e-5f);
        EXPECT_NEAR(Hit.U, 0.25f, 1.0e-5f);
        EXPECT_NEAR(Hit.V, 0.5f, 1.0e-5f);
        EXPECT_TRUE(Math::RayTriangle(FVector3(0.25f, 0.5f, 2.0f), FVector3(0.0f, 0.0f, -1.0f), A, B, C, Hit));
        EXPECT_FALSE(Math::RayTriangle(FVector3(0.75f, 0.5f, -2.0f), FVector3(0.0f, 0.0f, 1.0f), A, B, C, Hit));
    }
}
