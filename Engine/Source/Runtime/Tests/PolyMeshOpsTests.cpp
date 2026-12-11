#include "gtest/gtest.h"

#include "Containers/HashTable.h"
#include "Core/Math/Math.h"
#include "Modeling/ModelPrimitives.h"
#include "Modeling/PolyBoolean.h"
#include "Modeling/PolyMesh.h"
#include "Modeling/PolyMeshOps.h"

using namespace Lumina;

namespace
{
    // A 2 m cube centered on the origin, six quads over eight shared corners.
    SPolyMesh MakeCube(const FVector3& Center = FVector3(0.0f), float Size = 2.0f)
    {
        SModelPrimitive Primitive;
        Primitive.Shape = EModelShape::Box;
        Primitive.Size = FVector3(Size);
        Primitive.Pivot = EModelPivot::Center;
        SPolyMesh Mesh;
        ModelPrimitives::Build(Primitive, 1.0f, Mesh);
        for (FVector3& P : Mesh.Positions)
        {
            P += Center;
        }
        return Mesh;
    }

    FMatrix4 Translation(const FVector3& Offset)
    {
        return Math::Translate(FMatrix4::Identity(), Offset);
    }

    // Closed and consistently wound means every directed edge appears once and its reverse once.
    bool IsWatertight(const SPolyMesh& Mesh)
    {
        THashMap<uint64, int32> Directed;
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            const TSpan<const uint32> Loop = Mesh.FaceVertices(Face);
            for (int32 k = 0; k < Loop.Num(); ++k)
            {
                ++Directed.FindOrAdd(((uint64)Loop[k] << 32) | Loop[(k + 1) % Loop.Num()]);
            }
        }
        for (const auto& [Key, Count] : Directed)
        {
            const uint64 Reverse = (Key << 32) | (Key >> 32);
            const int32* Opposite = Directed.Find(Reverse);
            if (Count != 1 || Opposite == nullptr || *Opposite != 1)
            {
                return false;
            }
        }
        return !Mesh.IsEmpty();
    }

    int32 FaceFacing(const SPolyMesh& Mesh, const FVector3& Direction)
    {
        const FPolySelection Selection = PolyOps::SelectByNormal(Mesh, Direction, 1.0f);
        return Selection.Faces.Num() == 1 ? Selection.Faces[0] : -1;
    }

    uint64 EdgeBetween(const SPolyMesh& Mesh, const FVector3& A, const FVector3& B)
    {
        uint32 IndexA = UINT32_MAX;
        uint32 IndexB = UINT32_MAX;
        for (int32 Vertex = 0; Vertex < Mesh.NumVertices(); ++Vertex)
        {
            if (Math::Length(Mesh.Positions[Vertex] - A) < 1e-4f)
            {
                IndexA = (uint32)Vertex;
            }
            if (Math::Length(Mesh.Positions[Vertex] - B) < 1e-4f)
            {
                IndexB = (uint32)Vertex;
            }
        }
        return SPolyMesh::EdgeKey(IndexA, IndexB);
    }

    constexpr double kVolumeTolerance = 1e-3;
}

TEST(PolyMeshOps, CubeStartsWatertight)
{
    const SPolyMesh Cube = MakeCube();
    EXPECT_EQ(Cube.NumFaces(), 6);
    EXPECT_EQ(Cube.NumVertices(), 8);
    EXPECT_TRUE(IsWatertight(Cube));
    EXPECT_TRUE(PolyOps::IsClosed(Cube));
    EXPECT_NEAR(PolyOps::Volume(Cube), 8.0, kVolumeTolerance);
}

TEST(PolyMeshOps, ExtrudeTopFaceGrowsTheBox)
{
    SPolyMesh Mesh = MakeCube();
    const int32 Top[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)) };
    const FPolySelection Result = PolyOps::ExtrudeFaces(Mesh, Top, 1.0f);

    EXPECT_EQ(Mesh.NumFaces(), 10);
    EXPECT_EQ(Mesh.NumVertices(), 12);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 12.0, kVolumeTolerance);
    ASSERT_EQ(Result.Faces.Num(), 1);
    EXPECT_NEAR(Mesh.FaceCenter(Result.Faces[0]).y, 2.0f, 1e-4f);
}

TEST(PolyMeshOps, ExtrudeIndividualFacesMovesEachAlongItsNormal)
{
    SPolyMesh Mesh = MakeCube();
    const int32 Faces[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)), FaceFacing(Mesh, FVector3(1.0f, 0.0f, 0.0f)) };
    const FPolySelection Result = PolyOps::ExtrudeFaces(Mesh, Faces, 1.0f, true);

    EXPECT_EQ(Mesh.NumFaces(), 14);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 16.0, kVolumeTolerance);
    EXPECT_EQ(Result.Faces.Num(), 2);
}

TEST(PolyMeshOps, ExtrudeRegionKeepsSharedEdgeTogether)
{
    SPolyMesh Mesh = MakeCube();
    const int32 Faces[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)), FaceFacing(Mesh, FVector3(1.0f, 0.0f, 0.0f)) };
    PolyOps::ExtrudeFaces(Mesh, Faces, 0.5f);

    EXPECT_EQ(Mesh.NumFaces(), 12);
    EXPECT_EQ(Mesh.NumVertices(), 14);
    EXPECT_TRUE(IsWatertight(Mesh));
}

TEST(PolyMeshOps, ExtrudeAlongFixedDirection)
{
    SPolyMesh Mesh = MakeCube();
    const int32 Top[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)) };
    PolyOps::ExtrudeFaces(Mesh, Top, 2.0f, false, FVector3(0.0f, 1.0f, 0.0f));
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 16.0, kVolumeTolerance);
}

TEST(PolyMeshOps, InsetKeepsVolumeAndShrinksTheFace)
{
    SPolyMesh Mesh = MakeCube();
    const int32 Top[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)) };
    const FPolySelection Result = PolyOps::InsetFaces(Mesh, Top, 0.25f);

    EXPECT_EQ(Mesh.NumFaces(), 10);
    EXPECT_EQ(Mesh.NumVertices(), 12);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 8.0, kVolumeTolerance);
    ASSERT_EQ(Result.Faces.Num(), 1);
    EXPECT_NEAR(Mesh.FaceArea(Result.Faces[0]), 2.25f, 1e-4f);
}

TEST(PolyMeshOps, InsetWithDepthCarvesIn)
{
    SPolyMesh Mesh = MakeCube();
    const int32 Top[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)) };
    PolyOps::InsetFaces(Mesh, Top, 0.25f, -0.5f);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_LT(PolyOps::Volume(Mesh), 8.0);
}

TEST(PolyMeshOps, BevelOneEdgeCutsAChamfer)
{
    SPolyMesh Mesh = MakeCube();
    const uint64 Edge[] = { EdgeBetween(Mesh, FVector3(-1.0f, 1.0f, 1.0f), FVector3(1.0f, 1.0f, 1.0f)) };
    const FPolySelection Result = PolyOps::BevelEdges(Mesh, Edge, 0.25f);

    EXPECT_EQ(Mesh.NumFaces(), 7);
    EXPECT_EQ(Mesh.NumVertices(), 10);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 8.0 - 0.0625, kVolumeTolerance);
    EXPECT_EQ(Result.Faces.Num(), 1);
}

TEST(PolyMeshOps, BevelWithSegmentsStaysClosed)
{
    SPolyMesh Mesh = MakeCube();
    const uint64 Edge[] = { EdgeBetween(Mesh, FVector3(-1.0f, 1.0f, 1.0f), FVector3(1.0f, 1.0f, 1.0f)) };
    PolyOps::BevelEdges(Mesh, Edge, 0.25f, 4);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_GT(PolyOps::Volume(Mesh), 8.0 - 0.0625);
    EXPECT_LT(PolyOps::Volume(Mesh), 8.0);
}

TEST(PolyMeshOps, BevelEveryEdgeFillsTheCorners)
{
    SPolyMesh Mesh = MakeCube();
    const TVector<uint64> Edges = PolyOps::AllEdges(Mesh);
    PolyOps::BevelEdges(Mesh, Edges, 0.2f);

    EXPECT_EQ(Mesh.NumFaces(), 26);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_LT(PolyOps::Volume(Mesh), 8.0);
    EXPECT_GT(PolyOps::Volume(Mesh), 7.0);
}

TEST(PolyMeshOps, BevelVertexCutsACorner)
{
    SPolyMesh Mesh = MakeCube();
    uint32 Corner = 0;
    for (int32 Vertex = 0; Vertex < Mesh.NumVertices(); ++Vertex)
    {
        if (Math::Length(Mesh.Positions[Vertex] - FVector3(1.0f)) < 1e-4f)
        {
            Corner = (uint32)Vertex;
        }
    }
    const uint32 Vertices[] = { Corner };
    PolyOps::BevelVertices(Mesh, Vertices, 0.5f);

    EXPECT_EQ(Mesh.NumFaces(), 7);
    EXPECT_EQ(Mesh.NumVertices(), 10);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 8.0 - 0.125 / 6.0, kVolumeTolerance);
}

TEST(PolyMeshOps, LoopCutRingsTheSides)
{
    SPolyMesh Mesh = MakeCube();
    const uint64 Edge = EdgeBetween(Mesh, FVector3(1.0f, -1.0f, 1.0f), FVector3(1.0f, 1.0f, 1.0f));
    const FPolySelection Result = PolyOps::LoopCut(Mesh, SPolyMesh::EdgeLow(Edge), SPolyMesh::EdgeHigh(Edge), 1);

    EXPECT_EQ(Mesh.NumFaces(), 10);
    EXPECT_EQ(Mesh.NumVertices(), 12);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 8.0, kVolumeTolerance);
    EXPECT_EQ(Result.Edges.Num(), 4);
}

TEST(PolyMeshOps, LoopCutSeveralCuts)
{
    SPolyMesh Mesh = MakeCube();
    const uint64 Edge = EdgeBetween(Mesh, FVector3(1.0f, -1.0f, 1.0f), FVector3(1.0f, 1.0f, 1.0f));
    PolyOps::LoopCut(Mesh, SPolyMesh::EdgeLow(Edge), SPolyMesh::EdgeHigh(Edge), 3, 0.5f);

    EXPECT_EQ(Mesh.NumFaces(), 18);
    EXPECT_EQ(Mesh.NumVertices(), 20);
    EXPECT_TRUE(IsWatertight(Mesh));
}

TEST(PolyMeshOps, EdgeLoopFollowsTheCut)
{
    SPolyMesh Mesh = MakeCube();
    const uint64 Edge = EdgeBetween(Mesh, FVector3(1.0f, -1.0f, 1.0f), FVector3(1.0f, 1.0f, 1.0f));
    const FPolySelection Cut = PolyOps::LoopCut(Mesh, SPolyMesh::EdgeLow(Edge), SPolyMesh::EdgeHigh(Edge), 1);
    ASSERT_FALSE(Cut.Edges.IsEmpty());

    const uint64 Start = Cut.Edges[0];
    const FPolySelection Loop = PolyOps::SelectEdgeLoop(Mesh, SPolyMesh::EdgeLow(Start), SPolyMesh::EdgeHigh(Start));
    EXPECT_EQ(Loop.Edges, Cut.Edges);
}

TEST(PolyMeshOps, EdgeRingCrossesTheQuads)
{
    const SPolyMesh Mesh = MakeCube();
    const uint64 Edge = EdgeBetween(Mesh, FVector3(1.0f, -1.0f, 1.0f), FVector3(1.0f, 1.0f, 1.0f));
    const FPolySelection Ring = PolyOps::SelectEdgeRing(Mesh, SPolyMesh::EdgeLow(Edge), SPolyMesh::EdgeHigh(Edge));
    EXPECT_EQ(Ring.Edges.Num(), 4);
}

TEST(PolyMeshOps, BisectSplitsTheSides)
{
    SPolyMesh Mesh = MakeCube();
    const FPolySelection Result = PolyOps::Bisect(Mesh, {}, FVector3(0.0f, 0.3f, 0.0f), FVector3(0.0f, 1.0f, 0.0f));

    EXPECT_EQ(Mesh.NumFaces(), 10);
    EXPECT_EQ(Mesh.NumVertices(), 12);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 8.0, kVolumeTolerance);
    EXPECT_EQ(Result.Edges.Num(), 4);
}

TEST(PolyMeshOps, ConnectVerticesSplitsAFace)
{
    SPolyMesh Mesh = MakeCube();
    const uint64 Diagonal = EdgeBetween(Mesh, FVector3(-1.0f, 1.0f, -1.0f), FVector3(1.0f, 1.0f, 1.0f));
    PolyOps::ConnectVertices(Mesh, SPolyMesh::EdgeLow(Diagonal), SPolyMesh::EdgeHigh(Diagonal));
    EXPECT_EQ(Mesh.NumFaces(), 7);
    EXPECT_TRUE(IsWatertight(Mesh));
}

TEST(PolyMeshOps, DeleteThenFillRestoresTheBox)
{
    SPolyMesh Mesh = MakeCube();
    const int32 Top[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)) };
    PolyOps::DeleteFaces(Mesh, Top);
    EXPECT_EQ(Mesh.NumFaces(), 5);
    EXPECT_FALSE(PolyOps::IsClosed(Mesh));

    const FPolySelection Filled = PolyOps::FillHoles(Mesh, PolyOps::AllEdges(Mesh));
    EXPECT_EQ(Filled.Faces.Num(), 1);
    EXPECT_EQ(Mesh.NumFaces(), 6);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 8.0, kVolumeTolerance);
}

TEST(PolyMeshOps, BridgeFacesJoinsTwoBoxes)
{
    SPolyMesh Mesh = MakeCube();
    PolyOps::Append(Mesh, MakeCube(), Translation(FVector3(4.0f, 0.0f, 0.0f)));
    int32 Facing = -1;
    int32 Back = -1;
    for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
    {
        const FVector3 Center = Mesh.FaceCenter(Face);
        Facing = Math::Abs(Center.x - 1.0f) < 1e-4f ? Face : Facing;
        Back = Math::Abs(Center.x - 3.0f) < 1e-4f ? Face : Back;
    }
    PolyOps::BridgeFaces(Mesh, Facing, Back);

    EXPECT_EQ(Mesh.NumFaces(), 14);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 24.0, kVolumeTolerance);
}

TEST(PolyMeshOps, MergeTopMakesAPyramid)
{
    SPolyMesh Mesh = MakeCube();
    const FPolySelection Top = PolyOps::ConvertSelection(Mesh, { {}, {}, { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)) } }, EPolyElement::Face, EPolyElement::Vertex);
    PolyOps::MergeVertices(Mesh, Top.Vertices);

    EXPECT_EQ(Mesh.NumFaces(), 5);
    EXPECT_EQ(Mesh.NumVertices(), 5);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 8.0 / 3.0, kVolumeTolerance);
}

TEST(PolyMeshOps, WeldJoinsCoincidentCorners)
{
    SPolyMesh Mesh;
    const uint32 A[] = { Mesh.AddVertex(FVector3(0.0f, 0.0f, 0.0f)), Mesh.AddVertex(FVector3(1.0f, 0.0f, 0.0f)), Mesh.AddVertex(FVector3(1.0f, 0.0f, 1.0f)), Mesh.AddVertex(FVector3(0.0f, 0.0f, 1.0f)) };
    const uint32 B[] = { Mesh.AddVertex(FVector3(1.0f, 0.0f, 0.0f)), Mesh.AddVertex(FVector3(2.0f, 0.0f, 0.0f)), Mesh.AddVertex(FVector3(2.0f, 0.0f, 1.0f)), Mesh.AddVertex(FVector3(1.0f, 0.0f, 1.0005f)) };
    Mesh.AddFace(A);
    Mesh.AddFace(B);

    EXPECT_EQ(PolyOps::WeldByDistance(Mesh, {}, 0.001f), 2);
    EXPECT_EQ(Mesh.NumVertices(), 6);
    EXPECT_EQ(Mesh.NumFaces(), 2);
}

TEST(PolyMeshOps, DissolveCutEdgesRestoresSixFaces)
{
    SPolyMesh Mesh = MakeCube();
    const uint64 Edge = EdgeBetween(Mesh, FVector3(1.0f, -1.0f, 1.0f), FVector3(1.0f, 1.0f, 1.0f));
    const FPolySelection Cut = PolyOps::LoopCut(Mesh, SPolyMesh::EdgeLow(Edge), SPolyMesh::EdgeHigh(Edge), 1);
    PolyOps::DissolveEdges(Mesh, Cut.Edges);

    EXPECT_EQ(Mesh.NumFaces(), 6);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 8.0, kVolumeTolerance);
}

TEST(PolyMeshOps, DissolveVertexMergesItsFaces)
{
    SPolyMesh Mesh = MakeCube();
    const int32 Top[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)) };
    PolyOps::Subdivide(Mesh, Top);
    uint32 Center = 0;
    for (int32 Vertex = 0; Vertex < Mesh.NumVertices(); ++Vertex)
    {
        if (Math::Length(Mesh.Positions[Vertex] - FVector3(0.0f, 1.0f, 0.0f)) < 1e-4f)
        {
            Center = (uint32)Vertex;
        }
    }
    const uint32 Vertices[] = { Center };
    PolyOps::DissolveVertices(Mesh, Vertices);

    EXPECT_EQ(Mesh.NumFaces(), 6);
    EXPECT_TRUE(IsWatertight(Mesh));
}

TEST(PolyMeshOps, CollapseEdgeMergesItsEnds)
{
    SPolyMesh Mesh = MakeCube();
    const uint64 Edge[] = { EdgeBetween(Mesh, FVector3(-1.0f, 1.0f, 1.0f), FVector3(1.0f, 1.0f, 1.0f)) };
    PolyOps::CollapseEdges(Mesh, Edge);
    EXPECT_EQ(Mesh.NumVertices(), 7);
    EXPECT_EQ(Mesh.NumFaces(), 6);
    EXPECT_TRUE(IsWatertight(Mesh));
}

TEST(PolyMeshOps, LinearSubdivideKeepsTheShape)
{
    SPolyMesh Mesh = MakeCube();
    PolyOps::Subdivide(Mesh, {});
    EXPECT_EQ(Mesh.NumFaces(), 24);
    EXPECT_EQ(Mesh.NumVertices(), 26);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 8.0, kVolumeTolerance);
}

TEST(PolyMeshOps, SmoothSubdivideRoundsTheBox)
{
    SPolyMesh Mesh = MakeCube();
    PolyOps::Subdivide(Mesh, {}, 2, true);
    EXPECT_EQ(Mesh.NumFaces(), 96);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_LT(PolyOps::Volume(Mesh), 8.0);
    EXPECT_GT(PolyOps::Volume(Mesh), 2.5);
}

TEST(PolyMeshOps, PartialSubdivideStaysConnected)
{
    SPolyMesh Mesh = MakeCube();
    const int32 Top[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)) };
    PolyOps::Subdivide(Mesh, Top);
    EXPECT_EQ(Mesh.NumFaces(), 9);
    EXPECT_TRUE(IsWatertight(Mesh));
}

TEST(PolyMeshOps, TriangulateThenQuadrangulate)
{
    SPolyMesh Mesh = MakeCube();
    PolyOps::Triangulate(Mesh, PolyOps::SelectAll(Mesh, EPolyElement::Face).Faces);
    EXPECT_EQ(Mesh.NumFaces(), 12);
    EXPECT_TRUE(IsWatertight(Mesh));

    PolyOps::Quadrangulate(Mesh, PolyOps::SelectAll(Mesh, EPolyElement::Face).Faces);
    EXPECT_EQ(Mesh.NumFaces(), 6);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 8.0, kVolumeTolerance);
}

TEST(PolyMeshOps, FlipTurnsInsideOut)
{
    SPolyMesh Mesh = MakeCube();
    PolyOps::FlipFaces(Mesh, PolyOps::SelectAll(Mesh, EPolyElement::Face).Faces);
    EXPECT_NEAR(PolyOps::Volume(Mesh), -8.0, kVolumeTolerance);
}

TEST(PolyMeshOps, MirrorWeldsTheSeam)
{
    SPolyMesh Mesh = MakeCube(FVector3(1.0f, 0.0f, 0.0f));
    PolyOps::Mirror(Mesh, FVector3(0.0f), FVector3(1.0f, 0.0f, 0.0f));
    EXPECT_EQ(Mesh.NumFaces(), 10);
    EXPECT_EQ(Mesh.NumVertices(), 12);
    EXPECT_TRUE(IsWatertight(Mesh));
    EXPECT_NEAR(PolyOps::Volume(Mesh), 16.0, kVolumeTolerance);
}

TEST(PolyMeshOps, DetachMovesFacesOut)
{
    SPolyMesh Mesh = MakeCube();
    SPolyMesh Detached;
    const int32 Top[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)) };
    PolyOps::Detach(Mesh, Top, Detached);
    EXPECT_EQ(Mesh.NumFaces(), 5);
    EXPECT_EQ(Detached.NumFaces(), 1);
    EXPECT_EQ(Detached.NumVertices(), 4);
}

TEST(PolyMeshOps, TransformWithFalloffBlendsNeighbors)
{
    SPolyMesh Mesh = MakeCube();
    PolyOps::Subdivide(Mesh, {}, 2);
    uint32 Center = 0;
    for (int32 Vertex = 0; Vertex < Mesh.NumVertices(); ++Vertex)
    {
        if (Math::Length(Mesh.Positions[Vertex] - FVector3(0.0f, 1.0f, 0.0f)) < 1e-4f)
        {
            Center = (uint32)Vertex;
        }
    }
    const FVector3 Before = Mesh.Positions[0];
    const uint32 Vertices[] = { Center };
    PolyOps::TransformVertices(Mesh, Vertices, Translation(FVector3(0.0f, 1.0f, 0.0f)), 1.0f);
    EXPECT_NEAR(Mesh.Positions[Center].y, 2.0f, 1e-5f);

    int32 Partial = 0;
    for (const FVector3& P : Mesh.Positions)
    {
        Partial += (P.y > 1.0f + 1e-4f && P.y < 2.0f - 1e-4f) ? 1 : 0;
    }
    EXPECT_GT(Partial, 0);
    EXPECT_EQ(Mesh.Positions[0], Before);
}

TEST(PolyMeshOps, SelectionGrowShrinkConvert)
{
    const SPolyMesh Mesh = MakeCube();
    FPolySelection Top;
    Top.Faces.Add(FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)));

    const FPolySelection Grown = PolyOps::GrowSelection(Mesh, Top, EPolyElement::Face);
    EXPECT_EQ(Grown.Faces.Num(), 5);
    EXPECT_EQ(PolyOps::ShrinkSelection(Mesh, Grown, EPolyElement::Face).Faces, Top.Faces);

    EXPECT_EQ(PolyOps::ConvertSelection(Mesh, Top, EPolyElement::Face, EPolyElement::Edge).Edges.Num(), 4);
    EXPECT_EQ(PolyOps::ConvertSelection(Mesh, Top, EPolyElement::Face, EPolyElement::Vertex).Vertices.Num(), 4);
    EXPECT_EQ(PolyOps::InvertSelection(Mesh, Top, EPolyElement::Face).Faces.Num(), 5);
    EXPECT_EQ(PolyOps::SelectConnected(Mesh, Top, EPolyElement::Face).Faces.Num(), 6);
}

TEST(PolyMeshOps, ProjectAndFitUVs)
{
    SPolyMesh Mesh = MakeCube();
    PolyOps::ProjectUVs(Mesh, {}, EPolyUVProjection::Box, 1.0f);
    for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
    {
        EXPECT_FALSE(Mesh.HasAutoUV(Face));
    }
    PolyOps::FitUVs(Mesh, {});
    for (const FVector2& UV : Mesh.CornerUVs)
    {
        EXPECT_GE(UV.x, -1e-5f);
        EXPECT_LE(UV.x, 1.0f + 1e-5f);
        EXPECT_GE(UV.y, -1e-5f);
        EXPECT_LE(UV.y, 1.0f + 1e-5f);
    }
    PolyOps::ResetUVs(Mesh, {});
    EXPECT_TRUE(Mesh.HasAutoUV(0));
}

TEST(PolyMeshOps, AuthoredUVsFollowAnInset)
{
    SPolyMesh Mesh = MakeCube();
    PolyOps::ProjectUVs(Mesh, {}, EPolyUVProjection::Planar, 1.0f);
    const int32 Top[] = { FaceFacing(Mesh, FVector3(0.0f, 1.0f, 0.0f)) };
    const FPolySelection Result = PolyOps::InsetFaces(Mesh, Top, 0.5f);
    ASSERT_EQ(Result.Faces.Num(), 1);

    // The planar projection maps the top face's x and z straight to UVs, so the inset corners keep that map.
    const int32 Face = Result.Faces[0];
    const TSpan<const uint32> Verts = Mesh.FaceVertices(Face);
    const TSpan<const FVector2> UVs = Mesh.FaceUVs(Face);
    for (int32 k = 0; k < Verts.Num(); ++k)
    {
        EXPECT_NEAR(Math::Abs(UVs[k].x), 0.5f, 1e-4f);
        EXPECT_NEAR(Math::Abs(UVs[k].y), 0.5f, 1e-4f);
    }
}

TEST(PolyMeshOps, ExtrudeEdgeAddsAQuad)
{
    SPolyMesh Mesh;
    const uint32 Verts[] = { Mesh.AddVertex(FVector3(0.0f)), Mesh.AddVertex(FVector3(0.0f, 0.0f, 1.0f)), Mesh.AddVertex(FVector3(1.0f, 0.0f, 1.0f)), Mesh.AddVertex(FVector3(1.0f, 0.0f, 0.0f)) };
    Mesh.AddFace(Verts);
    const uint64 Edge[] = { SPolyMesh::EdgeKey(Verts[2], Verts[3]) };
    const FPolySelection Result = PolyOps::ExtrudeEdges(Mesh, Edge, FVector3(1.0f, 0.0f, 0.0f));
    EXPECT_EQ(Mesh.NumFaces(), 2);
    EXPECT_EQ(Mesh.NumVertices(), 6);
    EXPECT_EQ(Result.Edges.Num(), 1);
    EXPECT_GT(Math::Dot(Mesh.FaceNormal(1), Mesh.FaceNormal(0)), 0.99f);
}

TEST(PolyBoolean, SubtractCornerLeavesSevenEighths)
{
    const SPolyMesh Cube = MakeCube();
    SPolyMesh Out;
    ASSERT_EQ(PolyBoolean::Apply(Cube, MakeCube(), Translation(FVector3(1.0f)), EPolyBooleanOp::Subtract, Out), EPolyBooleanResult::Success);
    EXPECT_TRUE(IsWatertight(Out));
    EXPECT_NEAR(PolyOps::Volume(Out), 7.0, kVolumeTolerance);
    EXPECT_EQ(Out.NumFaces(), 9);
}

TEST(PolyBoolean, UnionOverlappingBoxes)
{
    const SPolyMesh Cube = MakeCube();
    SPolyMesh Out;
    ASSERT_EQ(PolyBoolean::Apply(Cube, MakeCube(), Translation(FVector3(1.0f)), EPolyBooleanOp::Union, Out), EPolyBooleanResult::Success);
    EXPECT_TRUE(IsWatertight(Out));
    EXPECT_NEAR(PolyOps::Volume(Out), 15.0, kVolumeTolerance);
}

TEST(PolyBoolean, IntersectGivesTheOverlap)
{
    const SPolyMesh Cube = MakeCube();
    SPolyMesh Out;
    ASSERT_EQ(PolyBoolean::Apply(Cube, MakeCube(), Translation(FVector3(1.0f)), EPolyBooleanOp::Intersect, Out), EPolyBooleanResult::Success);
    EXPECT_TRUE(IsWatertight(Out));
    EXPECT_NEAR(PolyOps::Volume(Out), 1.0, kVolumeTolerance);
    EXPECT_EQ(Out.NumFaces(), 6);
    EXPECT_EQ(Out.NumVertices(), 8);
}

TEST(PolyBoolean, SubtractTunnelThroughTheBox)
{
    const SPolyMesh Cube = MakeCube();
    SModelPrimitive Bar;
    Bar.Shape = EModelShape::Box;
    Bar.Size = FVector3(1.0f, 4.0f, 1.0f);
    Bar.Pivot = EModelPivot::Center;
    SPolyMesh Cutter;
    ModelPrimitives::Build(Bar, 1.0f, Cutter);

    SPolyMesh Out;
    ASSERT_EQ(PolyBoolean::Apply(Cube, Cutter, FMatrix4::Identity(), EPolyBooleanOp::Subtract, Out), EPolyBooleanResult::Success);
    EXPECT_TRUE(IsWatertight(Out));
    EXPECT_NEAR(PolyOps::Volume(Out), 6.0, kVolumeTolerance);
}

TEST(PolyBoolean, UnionOfTouchingBoxesDropsTheSharedWall)
{
    const SPolyMesh Cube = MakeCube();
    SPolyMesh Out;
    ASSERT_EQ(PolyBoolean::Apply(Cube, MakeCube(), Translation(FVector3(2.0f, 0.0f, 0.0f)), EPolyBooleanOp::Union, Out), EPolyBooleanResult::Success);
    EXPECT_TRUE(IsWatertight(Out));
    EXPECT_NEAR(PolyOps::Volume(Out), 16.0, kVolumeTolerance);
}

TEST(PolyBoolean, SubtractWithoutOverlapKeepsTheBox)
{
    const SPolyMesh Cube = MakeCube();
    SPolyMesh Out;
    ASSERT_EQ(PolyBoolean::Apply(Cube, MakeCube(), Translation(FVector3(5.0f, 0.0f, 0.0f)), EPolyBooleanOp::Subtract, Out), EPolyBooleanResult::Success);
    EXPECT_EQ(Out.NumFaces(), 6);
    EXPECT_NEAR(PolyOps::Volume(Out), 8.0, kVolumeTolerance);
}

TEST(PolyBoolean, CutterMaterialOverride)
{
    const SPolyMesh Cube = MakeCube();
    SPolyMesh Out;
    FPolyBooleanOptions Options;
    Options.OtherMaterial = 3;
    ASSERT_EQ(PolyBoolean::Apply(Cube, MakeCube(), Translation(FVector3(1.0f)), EPolyBooleanOp::Subtract, Out, Options), EPolyBooleanResult::Success);
    int32 CutterFaces = 0;
    for (uint32 Material : Out.FaceMaterials)
    {
        CutterFaces += Material == 3 ? 1 : 0;
    }
    EXPECT_EQ(CutterFaces, 3);
}

TEST(PolyBoolean, OpenInputIsRefused)
{
    SPolyMesh Open = MakeCube();
    const int32 Top[] = { FaceFacing(Open, FVector3(0.0f, 1.0f, 0.0f)) };
    PolyOps::DeleteFaces(Open, Top);
    SPolyMesh Out;
    EXPECT_EQ(PolyBoolean::Apply(Open, MakeCube(), Translation(FVector3(1.0f)), EPolyBooleanOp::Subtract, Out), EPolyBooleanResult::OpenInput);
}

TEST(PolyBoolean, SubtractSphereFromBoxStaysClosed)
{
    const SPolyMesh Cube = MakeCube();
    SModelPrimitive Ball;
    Ball.Shape = EModelShape::Sphere;
    Ball.Size = FVector3(1.5f);
    Ball.Pivot = EModelPivot::Center;
    SPolyMesh Sphere;
    ModelPrimitives::Build(Ball, 1.0f, Sphere);

    SPolyMesh Out;
    ASSERT_EQ(PolyBoolean::Apply(Cube, Sphere, Translation(FVector3(1.0f, 1.0f, 0.0f)), EPolyBooleanOp::Subtract, Out), EPolyBooleanResult::Success);
    EXPECT_TRUE(IsWatertight(Out));
    EXPECT_LT(PolyOps::Volume(Out), 8.0);
    EXPECT_GT(PolyOps::Volume(Out), 7.0);
}

TEST(PolyBoolean, DoorwayThroughARecessedRoomStaysClosed)
{
    SModelPrimitive RoomShape;
    RoomShape.Shape = EModelShape::Box;
    RoomShape.Size = FVector3(3.0f, 2.4f, 3.0f);
    SPolyMesh Room;
    ModelPrimitives::Build(RoomShape, 1.0f, Room);
    const TVector<int32> Top = PolyOps::SelectByNormal(Room, FVector3(0.0f, 1.0f, 0.0f), 1.0f).Faces;
    const TVector<int32> Inner = PolyOps::InsetFaces(Room, Top, 0.3f, 0.0f, false).Faces;
    PolyOps::ExtrudeFaces(Room, Inner, -0.4f, false);
    ASSERT_TRUE(IsWatertight(Room));
    ASSERT_NEAR(PolyOps::Volume(Room), 19.296, kVolumeTolerance);

    SModelPrimitive DoorShape;
    DoorShape.Shape = EModelShape::Box;
    DoorShape.Size = FVector3(1.0f, 2.0f, 1.0f);
    SPolyMesh Door;
    ModelPrimitives::Build(DoorShape, 1.0f, Door);

    SPolyMesh Out;
    ASSERT_EQ(PolyBoolean::Apply(Room, Door, Translation(FVector3(0.0f, -0.1f, 1.5f)), EPolyBooleanOp::Subtract, Out), EPolyBooleanResult::Success);
    EXPECT_TRUE(IsWatertight(Out));
    EXPECT_TRUE(PolyOps::IsClosed(Out));
    EXPECT_NEAR(PolyOps::Volume(Out), 18.346, kVolumeTolerance);
}

TEST(PolyBoolean, DoorwayAfterLoweringAnInsetTopStaysClosed)
{
    SModelPrimitive RoomShape;
    RoomShape.Shape = EModelShape::Box;
    RoomShape.Size = FVector3(3.0f, 2.4f, 3.0f);
    SPolyMesh Room;
    ModelPrimitives::Build(RoomShape, 1.0f, Room);
    PolyOps::InsetFaces(Room, PolyOps::SelectByNormal(Room, FVector3(0.0f, 1.0f, 0.0f), 10.0f).Faces, 0.3f, 0.0f, false);
    PolyOps::ExtrudeFaces(Room, PolyOps::SelectByNormal(Room, FVector3(0.0f, 1.0f, 0.0f), 1.0f).Faces, -0.4f, false);
    ASSERT_TRUE(IsWatertight(Room));
    ASSERT_NEAR(PolyOps::Volume(Room), 18.0, kVolumeTolerance);

    SModelPrimitive DoorShape;
    DoorShape.Shape = EModelShape::Box;
    DoorShape.Size = FVector3(1.0f, 2.0f, 1.0f);
    SPolyMesh Door;
    ModelPrimitives::Build(DoorShape, 1.0f, Door);

    SPolyMesh Out;
    ASSERT_EQ(PolyBoolean::Apply(Room, Door, Translation(FVector3(0.0f, -0.1f, 1.5f)), EPolyBooleanOp::Subtract, Out), EPolyBooleanResult::Success);
    EXPECT_TRUE(IsWatertight(Out));
    EXPECT_TRUE(PolyOps::IsClosed(Out));
    EXPECT_NEAR(PolyOps::Volume(Out), 17.05, kVolumeTolerance);
}

TEST(PolyMeshOps, ExtrudingAWholeSideInwardPushesIt)
{
    SPolyMesh Cube = MakeCube();
    const int32 Top = FaceFacing(Cube, FVector3(0.0f, 1.0f, 0.0f));
    const TVector<int32> Faces = { Top };
    PolyOps::ExtrudeFaces(Cube, Faces, -0.5f);
    EXPECT_EQ(Cube.NumFaces(), 6);
    EXPECT_EQ(Cube.NumVertices(), 8);
    EXPECT_TRUE(IsWatertight(Cube));
    EXPECT_NEAR(PolyOps::Volume(Cube), 6.0, kVolumeTolerance);

    PolyOps::ExtrudeFaces(Cube, Faces, 0.5f);
    EXPECT_EQ(Cube.NumFaces(), 10);
    EXPECT_NEAR(PolyOps::Volume(Cube), 8.0, kVolumeTolerance);
}

TEST(PolyMeshOps, MergeCoplanarFacesRebuildsTheCube)
{
    SPolyMesh Cube = MakeCube();
    PolyOps::Triangulate(Cube, PolyOps::SelectAll(Cube, EPolyElement::Face).Faces);
    ASSERT_EQ(Cube.NumFaces(), 12);
    PolyOps::MergeCoplanarFaces(Cube, PolyOps::SelectAll(Cube, EPolyElement::Face).Faces);
    EXPECT_EQ(Cube.NumFaces(), 6);
    EXPECT_TRUE(IsWatertight(Cube));
    EXPECT_NEAR(PolyOps::Volume(Cube), 8.0, kVolumeTolerance);
}

TEST(PolyMeshOps, MergeCoplanarFacesUndoesAFlatInset)
{
    SPolyMesh Cube = MakeCube();
    const TVector<int32> Front = { FaceFacing(Cube, FVector3(0.0f, 0.0f, 1.0f)) };
    PolyOps::InsetFaces(Cube, Front, 0.4f, 0.0f, false);
    ASSERT_EQ(Cube.NumFaces(), 10);
    PolyOps::MergeCoplanarFaces(Cube, PolyOps::SelectAll(Cube, EPolyElement::Face).Faces);
    EXPECT_EQ(Cube.NumFaces(), 6);
    EXPECT_EQ(Cube.NumVertices(), 8);
    EXPECT_TRUE(IsWatertight(Cube));
}

TEST(PolyMeshOps, MergeCoplanarFacesAroundAHoleStaysClosed)
{
    SModelPrimitive Bar;
    Bar.Shape = EModelShape::Box;
    Bar.Size = FVector3(1.0f, 4.0f, 1.0f);
    Bar.Pivot = EModelPivot::Center;
    SPolyMesh Cutter;
    ModelPrimitives::Build(Bar, 1.0f, Cutter);
    SPolyMesh Tunnel;
    ASSERT_EQ(PolyBoolean::Apply(MakeCube(), Cutter, FMatrix4::Identity(), EPolyBooleanOp::Subtract, Tunnel), EPolyBooleanResult::Success);
    const int32 BooleanFaces = Tunnel.NumFaces();

    PolyOps::Triangulate(Tunnel, PolyOps::SelectAll(Tunnel, EPolyElement::Face).Faces);
    const int32 Triangles = Tunnel.NumFaces();
    ASSERT_GT(Triangles, BooleanFaces);
    PolyOps::MergeCoplanarFaces(Tunnel, PolyOps::SelectAll(Tunnel, EPolyElement::Face).Faces);
    EXPECT_LE(Tunnel.NumFaces(), Triangles / 2);
    EXPECT_TRUE(IsWatertight(Tunnel));
    EXPECT_NEAR(PolyOps::Volume(Tunnel), 6.0, kVolumeTolerance);
}
