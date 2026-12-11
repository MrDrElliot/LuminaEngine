#include "gtest/gtest.h"

#include <cfloat>
#include <cmath>

#include "Containers/Algorithm.h"
#include "Core/Math/Math.h"
#include "Modeling/ModelMeshBuild.h"
#include "Modeling/ModelPrimitives.h"
#include "Modeling/PolyGeometry.h"
#include "Modeling/PolyMesh.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/ModelComponent.h"

// Covers the model primitives and the polygon to render mesh build alone, so no world, ECS or renderer is involved.

using namespace Lumina;

namespace
{
    SModelPrimitive MakePrimitive(EModelShape Shape)
    {
        SModelPrimitive Out;
        Out.Shape = Shape;
        Out.Size = FVector3(2.0f, 3.0f, 4.0f);
        Out.Thickness = 0.25f;
        Out.RadialSegments = 12;
        Out.RingSegments = 6;
        Out.Steps = 5;
        return Out;
    }

    SPolyMesh BuildPoly(const SModelPrimitive& Primitive)
    {
        SPolyMesh Mesh;
        ModelPrimitives::Build(Primitive, 1.0f, Mesh);
        return Mesh;
    }

    FDynamicMeshBuildData BuildRender(const SPolyMesh& Mesh, float SmoothAngle = 50.0f)
    {
        FDynamicMeshBuildData Data;
        ModelMeshBuild::BuildRender(Mesh, SmoothAngle, 1.0f, Data);
        return Data;
    }

    const EModelShape AllShapes[] =
    {
        EModelShape::Box,
        EModelShape::Plane,
        EModelShape::Ramp,
        EModelShape::Stairs,
        EModelShape::Cylinder,
        EModelShape::Cone,
        EModelShape::Sphere,
        EModelShape::Capsule,
        EModelShape::Torus,
        EModelShape::Arch,
        EModelShape::Pipe,
    };

    const EModelShape ClosedShapes[] =
    {
        EModelShape::Box,
        EModelShape::Ramp,
        EModelShape::Stairs,
        EModelShape::Cylinder,
        EModelShape::Cone,
        EModelShape::Sphere,
        EModelShape::Capsule,
        EModelShape::Torus,
        EModelShape::Arch,
        EModelShape::Pipe,
    };

    // Positive only when the winding agrees with the right-hand rule the renderer culls against.
    double SignedVolume(const FDynamicMeshBuildData& Mesh)
    {
        double Volume = 0.0;
        for (int32 Index = 0; Index + 2 < Mesh.Indices.Num(); Index += 3)
        {
            const FVector3& A = Mesh.Positions[Mesh.Indices[Index]];
            const FVector3& B = Mesh.Positions[Mesh.Indices[Index + 1]];
            const FVector3& C = Mesh.Positions[Mesh.Indices[Index + 2]];
            Volume += (double)Math::Dot(A, Math::Cross(B, C));
        }
        return Volume / 6.0;
    }

    double SurfaceArea(const FDynamicMeshBuildData& Mesh)
    {
        double Area = 0.0;
        for (int32 Index = 0; Index + 2 < Mesh.Indices.Num(); Index += 3)
        {
            const FVector3& A = Mesh.Positions[Mesh.Indices[Index]];
            const FVector3& B = Mesh.Positions[Mesh.Indices[Index + 1]];
            const FVector3& C = Mesh.Positions[Mesh.Indices[Index + 2]];
            Area += 0.5 * (double)Math::Length(Math::Cross(B - A, C - A));
        }
        return Area;
    }

    // The fraction of triangles whose winding normal disagrees with the normals the shader will shade with.
    float DisagreeingNormalFraction(const FDynamicMeshBuildData& Mesh)
    {
        int32 Disagreeing = 0;
        int32 Total = 0;

        for (int32 Index = 0; Index + 2 < Mesh.Indices.Num(); Index += 3)
        {
            const uint32 I0 = Mesh.Indices[Index];
            const uint32 I1 = Mesh.Indices[Index + 1];
            const uint32 I2 = Mesh.Indices[Index + 2];

            const FVector3 Cross = Math::Cross(Mesh.Positions[I1] - Mesh.Positions[I0], Mesh.Positions[I2] - Mesh.Positions[I0]);
            if (Math::Length(Cross) < 1e-9f)
            {
                continue;
            }

            const FVector3 Shaded = Mesh.Normals[I0] + Mesh.Normals[I1] + Mesh.Normals[I2];
            ++Total;
            if (Math::Dot(Math::Normalize(Cross), Shaded) <= 0.0f)
            {
                ++Disagreeing;
            }
        }

        return Total == 0 ? 1.0f : float(Disagreeing) / float(Total);
    }
}

TEST(ModelPrimitives, EveryShapeGeneratesValidPolygons)
{
    for (EModelShape Shape : AllShapes)
    {
        const SPolyMesh Mesh = BuildPoly(MakePrimitive(Shape));
        EXPECT_FALSE(Mesh.IsEmpty()) << ModelPrimitives::GetShapeName(Shape);
        EXPECT_TRUE(Mesh.IsValid()) << ModelPrimitives::GetShapeName(Shape);

        const FDynamicMeshBuildData Render = BuildRender(Mesh);
        EXPECT_FALSE(Render.Indices.IsEmpty()) << ModelPrimitives::GetShapeName(Shape);
        EXPECT_EQ(Render.Positions.Num(), Render.Normals.Num()) << ModelPrimitives::GetShapeName(Shape);
        EXPECT_EQ(Render.Positions.Num(), Render.UVs.Num()) << ModelPrimitives::GetShapeName(Shape);
        EXPECT_EQ(Render.Indices.Num() % 3, 0) << ModelPrimitives::GetShapeName(Shape);
        for (uint32 Index : Render.Indices)
        {
            ASSERT_LT(Index, static_cast<uint32>(Render.Positions.Num())) << ModelPrimitives::GetShapeName(Shape);
        }
    }
}

TEST(ModelPrimitives, ClosedShapesAreManifoldWithConsistentWinding)
{
    for (EModelShape Shape : ClosedShapes)
    {
        const SPolyMesh Mesh = BuildPoly(MakePrimitive(Shape));
        FPolyTopology Topology;
        Topology.Build(Mesh);

        for (const FPolyTopology::FEdge& Edge : Topology.Edges)
        {
            ASSERT_EQ(Edge.FaceCount, 2) << ModelPrimitives::GetShapeName(Shape) << " edge " << Edge.A << "-" << Edge.B;
        }

        // Consistent winding walks every shared edge once in each direction.
        TVector<uint64> Directed;
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            const TSpan<const uint32> Loop = Mesh.FaceVertices(Face);
            for (int32 k = 0; k < Loop.Num(); ++k)
            {
                Directed.Add(((uint64)Loop[k] << 32) | Loop[(k + 1) % Loop.Num()]);
            }
        }
        Algo::Sort(Directed);
        for (int32 Index = 1; Index < Directed.Num(); ++Index)
        {
            ASSERT_NE(Directed[Index], Directed[Index - 1]) << ModelPrimitives::GetShapeName(Shape) << " repeats a directed edge";
        }
    }
}

TEST(ModelPrimitives, ClosedShapesWindOutward)
{
    for (EModelShape Shape : ClosedShapes)
    {
        EXPECT_GT(SignedVolume(BuildRender(BuildPoly(MakePrimitive(Shape)))), 0.0) << ModelPrimitives::GetShapeName(Shape);
    }
}

TEST(ModelPrimitives, WindingMatchesShadingNormals)
{
    for (EModelShape Shape : AllShapes)
    {
        EXPECT_LT(DisagreeingNormalFraction(BuildRender(BuildPoly(MakePrimitive(Shape)))), 0.02f) << ModelPrimitives::GetShapeName(Shape);
    }
}

TEST(ModelPrimitives, BoxVolumeMatchesItsSize)
{
    EXPECT_NEAR(SignedVolume(BuildRender(BuildPoly(MakePrimitive(EModelShape::Box)))), 2.0 * 3.0 * 4.0, 1e-3);
}

TEST(ModelPrimitives, StairsVolumeMatchesItsSteps)
{
    const SModelPrimitive Primitive = MakePrimitive(EModelShape::Stairs);
    const double Depth = 4.0 / 5.0;
    const double Rise = 3.0 / 5.0;
    double Expected = 0.0;
    for (int32 Step = 1; Step <= 5; ++Step)
    {
        Expected += 2.0 * Depth * Rise * Step;
    }
    EXPECT_NEAR(SignedVolume(BuildRender(BuildPoly(Primitive))), Expected, 1e-3);
}

TEST(ModelPrimitives, GeneratedPositionsStayInsideReportedBounds)
{
    for (EModelShape Shape : AllShapes)
    {
        for (EModelPivot Pivot : { EModelPivot::Base, EModelPivot::Center })
        {
            SModelPrimitive Primitive = MakePrimitive(Shape);
            Primitive.Pivot = Pivot;
            const SPolyMesh Mesh = BuildPoly(Primitive);

            FVector3 Min, Max;
            ModelPrimitives::GetLocalBounds(Primitive, Min, Max);
            for (const FVector3& Position : Mesh.Positions)
            {
                EXPECT_GE(Position.x, Min.x - 1e-3f) << ModelPrimitives::GetShapeName(Shape);
                EXPECT_GE(Position.y, Min.y - 1e-3f) << ModelPrimitives::GetShapeName(Shape);
                EXPECT_GE(Position.z, Min.z - 1e-3f) << ModelPrimitives::GetShapeName(Shape);
                EXPECT_LE(Position.x, Max.x + 1e-3f) << ModelPrimitives::GetShapeName(Shape);
                EXPECT_LE(Position.y, Max.y + 1e-3f) << ModelPrimitives::GetShapeName(Shape);
                EXPECT_LE(Position.z, Max.z + 1e-3f) << ModelPrimitives::GetShapeName(Shape);
            }
        }
    }
}

TEST(ModelPrimitives, CenterPivotHalvesTheHeight)
{
    SModelPrimitive Primitive = MakePrimitive(EModelShape::Box);
    Primitive.Pivot = EModelPivot::Center;

    FVector3 Min, Max;
    ASSERT_TRUE(BuildPoly(Primitive).ComputeBounds(Min, Max));
    EXPECT_NEAR(Min.y, -1.5f, 1e-4f);
    EXPECT_NEAR(Max.y, 1.5f, 1e-4f);
}

TEST(ModelPrimitives, HashTracksAuthoredFields)
{
    const SModelPrimitive Primitive = MakePrimitive(EModelShape::Box);
    const uint32 Baseline = ModelPrimitives::Hash(Primitive, 1.0f);

    SModelPrimitive Resized = Primitive;
    Resized.Size.y += 0.5f;
    EXPECT_NE(ModelPrimitives::Hash(Resized, 1.0f), Baseline);

    SModelPrimitive Restepped = Primitive;
    Restepped.Steps += 1;
    EXPECT_NE(ModelPrimitives::Hash(Restepped, 1.0f), Baseline);

    SModelPrimitive Repivoted = Primitive;
    Repivoted.Pivot = EModelPivot::Center;
    EXPECT_NE(ModelPrimitives::Hash(Repivoted, 1.0f), Baseline);

    EXPECT_NE(ModelPrimitives::Hash(Primitive, 2.0f), Baseline);
}

TEST(ModelPrimitives, DegenerateParametersStillBuild)
{
    SModelPrimitive Primitive = MakePrimitive(EModelShape::Box);
    Primitive.Size = FVector3(0.0f);
    Primitive.Thickness = 0.0f;
    Primitive.RadialSegments = 0;
    Primitive.RingSegments = 0;
    Primitive.Steps = 0;

    for (EModelShape Shape : AllShapes)
    {
        Primitive.Shape = Shape;
        SPolyMesh Mesh;
        ModelPrimitives::Build(Primitive, 0.0f, Mesh);
        EXPECT_TRUE(Mesh.IsValid()) << ModelPrimitives::GetShapeName(Shape);
        for (const FVector3& Position : Mesh.Positions)
        {
            EXPECT_TRUE(std::isfinite(Position.x) && std::isfinite(Position.y) && std::isfinite(Position.z)) << ModelPrimitives::GetShapeName(Shape);
        }
    }
}

TEST(ModelMeshBuild, BoxSplitsAtEveryHardCorner)
{
    const FDynamicMeshBuildData Render = BuildRender(BuildPoly(MakePrimitive(EModelShape::Box)));
    EXPECT_EQ(Render.Positions.Num(), 24) << "each of the 8 corners needs one vertex per face it touches";
    EXPECT_EQ(Render.Indices.Num(), 36);
}

TEST(ModelMeshBuild, SmoothSphereSharesNormalsAcrossFaces)
{
    SModelPrimitive Primitive = MakePrimitive(EModelShape::Sphere);
    Primitive.Size = FVector3(2.0f);
    Primitive.RadialSegments = 16;
    Primitive.RingSegments = 8;
    const SPolyMesh Mesh = BuildPoly(Primitive);
    const FDynamicMeshBuildData Render = BuildRender(Mesh);

    // Only the UV seam column and the pole fans split, so far fewer render vertices than face corners.
    EXPECT_LT(Render.Positions.Num(), Mesh.NumCorners() / 2);

    const FVector3 Center(0.0f, 1.0f, 0.0f);
    for (int32 Vertex = 0; Vertex < Render.Positions.Num(); ++Vertex)
    {
        const FVector3 Radial = Math::Normalize(Render.Positions[Vertex] - Center);
        EXPECT_GT(Math::Dot(Radial, Render.Normals[Vertex]), 0.97f) << "smooth normals should follow the sphere";
    }
}

TEST(ModelMeshBuild, MarkedHardEdgeSplitsAGentleBend)
{
    SPolyMesh Mesh;
    const uint32 A = Mesh.AddVertex(FVector3(0, 0, 0));
    const uint32 B = Mesh.AddVertex(FVector3(1, 0, 0));
    const uint32 C = Mesh.AddVertex(FVector3(1, 0, -1));
    const uint32 D = Mesh.AddVertex(FVector3(0, 0, -1));
    // Bent up 30 degrees, gentle enough to shade smooth under the 50 degree default.
    const uint32 E = Mesh.AddVertex(FVector3(1.8660254f, 0.5f, 0));
    const uint32 F = Mesh.AddVertex(FVector3(1.8660254f, 0.5f, -1));
    const uint32 FaceA[] = { A, B, C, D };
    const uint32 FaceB[] = { B, E, F, C };
    const FVector2 SharedUVs[] = { FVector2(0, 0), FVector2(1, 0), FVector2(1, 1), FVector2(0, 1) };
    Mesh.AddFace(FaceA, SharedUVs);
    const FVector2 NextUVs[] = { FVector2(1, 0), FVector2(2, 0), FVector2(2, 1), FVector2(1, 1) };
    Mesh.AddFace(FaceB, NextUVs);

    EXPECT_EQ(BuildRender(Mesh).Positions.Num(), 6) << "smooth neighbors with matching UVs weld";

    Mesh.SetHardEdge(B, C, true);
    EXPECT_TRUE(Mesh.IsHardEdge(C, B));
    EXPECT_EQ(BuildRender(Mesh).Positions.Num(), 8) << "a marked edge splits its two vertices";
    EXPECT_EQ(BuildRender(Mesh, 20.0f).Positions.Num(), 8);
}

TEST(ModelMeshBuild, SectionsFollowFaceMaterials)
{
    SPolyMesh Mesh = BuildPoly(MakePrimitive(EModelShape::Box));
    Mesh.FaceMaterials[0] = 2;
    Mesh.FaceMaterials[3] = 1;
    const FDynamicMeshBuildData Render = BuildRender(Mesh);

    ASSERT_EQ(Render.Sections.Num(), 3);
    EXPECT_EQ(Render.Sections[0].MaterialSlot, 0);
    EXPECT_EQ(Render.Sections[0].IndexCount, 24);
    EXPECT_EQ(Render.Sections[1].MaterialSlot, 1);
    EXPECT_EQ(Render.Sections[1].IndexCount, 6);
    EXPECT_EQ(Render.Sections[2].MaterialSlot, 2);
    EXPECT_EQ(Render.Sections[2].StartIndex, 30);
}

TEST(ModelMeshBuild, ConcaveNgonTriangulationKeepsItsArea)
{
    // An L shape, whose reflex corner breaks a plain fan.
    SPolyMesh Mesh;
    const FVector3 Points[] = { {0, 0, 0}, {2, 0, 0}, {2, 0, -1}, {1, 0, -1}, {1, 0, -2}, {0, 0, -2} };
    TVector<uint32> Loop;
    for (const FVector3& P : Points)
    {
        Loop.Add(Mesh.AddVertex(P));
    }
    Mesh.AddFace(Loop);

    const FDynamicMeshBuildData Render = BuildRender(Mesh);
    EXPECT_EQ(Render.Indices.Num(), 12);
    EXPECT_NEAR(SurfaceArea(Render), 3.0, 1e-4);
    for (const FVector3& Normal : Render.Normals)
    {
        EXPECT_GT(Normal.y, 0.99f);
    }
}

TEST(ModelMeshBuild, CollisionUsesSharedVertices)
{
    const SPolyMesh Mesh = BuildPoly(MakePrimitive(EModelShape::Box));
    TVector<FVector3> Positions;
    TVector<uint32> Indices;
    ModelMeshBuild::BuildCollision(Mesh, Positions, Indices);
    EXPECT_EQ(Positions.Num(), 8);
    EXPECT_EQ(Indices.Num(), 36);
}

TEST(PolyMesh, RemoveUnusedVerticesRenumbersCornersAndHardEdges)
{
    SPolyMesh Mesh;
    Mesh.AddVertex(FVector3(9.0f));
    const uint32 A = Mesh.AddVertex(FVector3(0, 0, 0));
    const uint32 B = Mesh.AddVertex(FVector3(1, 0, 0));
    const uint32 C = Mesh.AddVertex(FVector3(0, 0, -1));
    const uint32 Tri[] = { A, B, C };
    Mesh.AddFace(Tri);
    Mesh.SetHardEdge(A, B, true);

    Mesh.RemoveUnusedVertices();
    ASSERT_EQ(Mesh.NumVertices(), 3);
    EXPECT_EQ(Mesh.Corners[0], 0u);
    EXPECT_TRUE(Mesh.IsHardEdge(0, 1));
    EXPECT_TRUE(Mesh.IsValid());
}

TEST(ModelComponent, BuildHashFollowsTheMeshOnceEditable)
{
    SModelComponent Model;
    Model.SyncParametricMesh();
    const uint32 Parametric = Model.ComputeBuildHash();

    Model.bParametric = false;
    const uint32 Editable = Model.ComputeBuildHash();
    EXPECT_NE(Editable, Parametric);

    Model.Mesh.Positions[0].y += 0.25f;
    EXPECT_NE(Model.ComputeBuildHash(), Editable);

    Model.Primitive.Size.x += 1.0f;
    Model.Mesh.Positions[0].y -= 0.25f;
    EXPECT_EQ(Model.ComputeBuildHash(), Editable) << "an editable model ignores its old primitive";
}
