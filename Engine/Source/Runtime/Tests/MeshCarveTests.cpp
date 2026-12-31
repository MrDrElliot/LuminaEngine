#include <gtest/gtest.h>

#include "Core/Math/Math.h"
#include "Modeling/MeshCarve.h"
#include "World/Entity/Components/DynamicMeshComponent.h"

using namespace Lumina;

namespace
{
    // A closed box from the origin's corner out, every face its own two triangles.
    FDynamicMeshBuildData MakeSlab(const FVector3& Size)
    {
        FDynamicMeshBuildData Out;
        const auto Face = [&](const FVector3& Corner, const FVector3& U, const FVector3& V, const FVector3& Normal)
        {
            const uint32 Base = uint32(Out.Positions.Num());
            const bool bTurned = Math::Dot(Math::Cross(U, V), Normal) < 0.0f;
            for (const FVector3& P : { Corner, Corner + (bTurned ? V : U), Corner + U + V, Corner + (bTurned ? U : V) })
            {
                Out.Positions.Add(P);
                Out.Normals.Add(Normal);
                Out.UVs.Add(FVector2(P.x, P.y));
                Out.Colors.Add(0xFF8040FFu);
            }
            for (const uint32 Index : { 0u, 1u, 2u, 0u, 2u, 3u })
            {
                Out.Indices.Add(Base + Index);
            }
        };
        const FVector3 X(Size.x, 0.0f, 0.0f);
        const FVector3 Y(0.0f, Size.y, 0.0f);
        const FVector3 Z(0.0f, 0.0f, Size.z);
        Face(FVector3(0.0f), X, Y, FVector3(0.0f, 0.0f, -1.0f));
        Face(Z, X, Y, FVector3(0.0f, 0.0f, 1.0f));
        Face(FVector3(0.0f), X, Z, FVector3(0.0f, -1.0f, 0.0f));
        Face(Y, X, Z, FVector3(0.0f, 1.0f, 0.0f));
        Face(FVector3(0.0f), Y, Z, FVector3(-1.0f, 0.0f, 0.0f));
        Face(X, Y, Z, FVector3(1.0f, 0.0f, 0.0f));
        Out.Sections.Add(FDynamicMeshSection{ 0, 0, int32(Out.Indices.Num()) });
        return Out;
    }

    // The volume a closed mesh holds, which any gap or face turned the wrong way throws off.
    double VolumeOf(const TVector<FVector3>& Positions, const TVector<uint32>& Indices)
    {
        double Sum = 0.0;
        for (int32 Index = 0; Index + 2 < Indices.Num(); Index += 3)
        {
            Sum += double(Math::Dot(Positions[Indices[Index]], Math::Cross(Positions[Indices[Index + 1]], Positions[Indices[Index + 2]]))) / 6.0;
        }
        return Sum;
    }

    double AreaOf(const MeshCarve::FCut& Cut)
    {
        double Sum = 0.0;
        for (int32 Index = 0; Index < Cut.Reach.Num(); ++Index)
        {
            Sum += 0.5 * Cut.Reach[Index] * Cut.Reach[(Index + 1) % Cut.Reach.Num()] * std::sin(Math::TwoPi<double>() / Cut.Reach.Num());
        }
        return Sum;
    }

    MeshCarve::FCut JaggedCut(const FVector3& Center, float Depth)
    {
        MeshCarve::FCut Cut;
        Cut.Center = Center;
        Cut.To = Depth;
        Cut.Reach = { 0.3f, 0.21f, 0.34f, 0.25f, 0.31f, 0.2f, 0.33f, 0.24f, 0.29f };
        return Cut;
    }

    constexpr float kThick = 0.2f;
}

TEST(MeshCarve, SplittingChangesNothingButTheCut)
{
    FDynamicMeshBuildData Mesh = MakeSlab(FVector3(4.0f, 3.0f, kThick));
    MeshCarve::FCut Cut = JaggedCut(FVector3(1.7f, 1.4f, 0.0f), 0.1f);
    ASSERT_TRUE(MeshCarve::Cut(Mesh, Cut));

    MeshCarve::FLining Lining;
    Lining.Rings.Add(MeshCarve::FRing{ 0.0f, Cut.Reach });
    Lining.Rings.Add(MeshCarve::FRing{ 0.1f, Cut.Reach });
    Lining.FloorDepth = 0.1f;
    MeshCarve::Line(Mesh, Cut, Lining, 1, 2.0f);

    EXPECT_NEAR(VolumeOf(Mesh.Positions, Mesh.Indices), 4.0 * 3.0 * kThick - AreaOf(Cut) * 0.1, 2.0e-4);
    ASSERT_EQ(Mesh.Sections.Num(), 2);
    EXPECT_EQ(Mesh.Sections[1].MaterialSlot, 1);
    EXPECT_EQ(Mesh.Sections[0].IndexCount + Mesh.Sections[1].IndexCount, Mesh.Indices.Num());
    EXPECT_EQ(Mesh.Normals.Num(), Mesh.Positions.Num());
    EXPECT_EQ(Mesh.UVs.Num(), Mesh.Positions.Num());
    EXPECT_EQ(Mesh.Colors.Num(), Mesh.Positions.Num());
    for (const uint32 Color : Mesh.Colors)
    {
        EXPECT_TRUE(Color == 0xFF8040FFu || Color == 0xFFFFFFFFu);
    }
    for (int32 Index = 0; Index < Mesh.Sections[0].IndexCount; ++Index)
    {
        const uint32 Vertex = Mesh.Indices[Index];
        EXPECT_NEAR(Mesh.UVs[Vertex].x, Mesh.Positions[Vertex].x, 1.0e-4f);
        EXPECT_NEAR(Mesh.UVs[Vertex].y, Mesh.Positions[Vertex].y, 1.0e-4f);
    }
}

TEST(MeshCarve, HoleGoesRightThroughAndStaysClosed)
{
    FDynamicMeshBuildData Mesh = MakeSlab(FVector3(4.0f, 3.0f, kThick));
    TVector<FVector3> Positions = Mesh.Positions;
    TVector<uint32> Indices = Mesh.Indices;
    TVector<uint8> Tags;
    Tags.Init(uint8(3), Indices.Num() / 3);

    MeshCarve::FCut Cut = JaggedCut(FVector3(2.0f, 1.5f, 0.0f), kThick + 0.04f);
    const TOptional<float> Depth = MeshCarve::SolidDepth(Positions, Indices, Cut.Center, Cut.Into, 1.0f);
    ASSERT_TRUE(Depth.IsSet());
    EXPECT_NEAR(*Depth, kThick, 1.0e-4f);

    MeshCarve::FLining Lining;
    Lining.Rings.Add(MeshCarve::FRing{ 0.0f, Cut.Reach });
    Lining.Rings.Add(MeshCarve::FRing{ kThick, Cut.Reach });
    Lining.bFloor = false;
    ASSERT_TRUE(MeshCarve::Cut(Mesh, Cut));
    MeshCarve::Line(Mesh, Cut, Lining, 0, 2.0f);
    ASSERT_TRUE(MeshCarve::Cut(Positions, Indices, Tags, Cut));
    MeshCarve::Line(Positions, Indices, Tags, Cut, Lining, uint8(7));

    const double Left = 4.0 * 3.0 * kThick - AreaOf(Cut) * kThick;
    EXPECT_NEAR(VolumeOf(Mesh.Positions, Mesh.Indices), Left, 3.0e-4);
    EXPECT_NEAR(VolumeOf(Positions, Indices), Left, 3.0e-4);
    EXPECT_EQ(Tags.Num() * 3, Indices.Num());
    EXPECT_EQ(Tags.Last(), 7);
    EXPECT_EQ(Tags[0], 3);
    EXPECT_FALSE(MeshCarve::SolidDepth(Positions, Indices, Cut.Center, Cut.Into, 1.0f).IsSet());
}

TEST(MeshCarve, OutlineStopsAtTheEdgeOfItsSurface)
{
    const FDynamicMeshBuildData Mesh = MakeSlab(FVector3(4.0f, 3.0f, kThick));
    MeshCarve::FCut Cut = JaggedCut(FVector3(0.1f, 1.5f, 0.0f), 0.05f);
    MeshCarve::KeepOnSurface(Mesh.Positions, Mesh.Indices, Cut);
    for (int32 Index = 0; Index < Cut.Reach.Num(); ++Index)
    {
        EXPECT_GE(Cut.PointAt(Index, Cut.Reach[Index], 0.0f).x, -1.0e-4f);
    }
    EXPECT_GT(Cut.Widest(), 0.2f);
    EXPECT_LT(Cut.Mean(), 0.25f);
}

TEST(MeshCarve, MissLeavesTheMeshAsItWas)
{
    FDynamicMeshBuildData Mesh = MakeSlab(FVector3(4.0f, 3.0f, kThick));
    const int32 Corners = Mesh.Positions.Num();
    const int32 Indices = Mesh.Indices.Num();
    EXPECT_FALSE(MeshCarve::Cut(Mesh, JaggedCut(FVector3(2.0f, 1.5f, -1.0f), 0.2f)));
    EXPECT_FALSE(MeshCarve::Cut(Mesh, JaggedCut(FVector3(5.0f, 1.5f, 0.0f), 0.2f)));
    EXPECT_EQ(Mesh.Positions.Num(), Corners);
    EXPECT_EQ(Mesh.Indices.Num(), Indices);
}

TEST(MeshCarve, SectionsOfOneMaterialAreJoined)
{
    FDynamicMeshBuildData Mesh = MakeSlab(FVector3(4.0f, 3.0f, kThick));
    for (const float Along : { 1.0f, 2.0f, 3.0f })
    {
        const MeshCarve::FCut Cut = JaggedCut(FVector3(Along, 1.5f, 0.0f), 0.1f);
        MeshCarve::FLining Lining;
        Lining.Rings.Add(MeshCarve::FRing{ 0.0f, Cut.Reach });
        Lining.FloorDepth = 0.1f;
        ASSERT_TRUE(MeshCarve::Cut(Mesh, Cut));
        MeshCarve::Line(Mesh, Cut, Lining, Along > 2.5f ? 2 : 1, 2.0f);
    }
    const double Before = VolumeOf(Mesh.Positions, Mesh.Indices);
    const int32 Indices = Mesh.Indices.Num();
    ASSERT_EQ(Mesh.Sections.Num(), 4);
    MeshCarve::JoinSections(Mesh);
    ASSERT_EQ(Mesh.Sections.Num(), 3);
    EXPECT_EQ(Mesh.Indices.Num(), Indices);
    EXPECT_EQ(Mesh.Sections[0].IndexCount + Mesh.Sections[1].IndexCount + Mesh.Sections[2].IndexCount, Indices);
    EXPECT_NEAR(VolumeOf(Mesh.Positions, Mesh.Indices), Before, 1.0e-6);
}
