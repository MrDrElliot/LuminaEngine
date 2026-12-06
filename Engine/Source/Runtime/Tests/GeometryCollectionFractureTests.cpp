#include <gtest/gtest.h>

#include "Assets/AssetTypes/GeometryCollection/GeometryCollection.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Physics/Physics.h"
#include "Renderer/MeshData.h"
#include "World/World.h"
#include "World/Entity/Components/DestructibleComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Scene/RenderScene/SceneMeshes.h"
#include "World/Subsystems/WorldSettings.h"

using namespace Lumina;

namespace
{
    template<typename TGenerate>
    CStaticMesh* MakePrimitiveMesh(TGenerate&& Generate)
    {
        TUniquePtr<FMeshResource> Resource = MakeUnique<FMeshResource>();
        TVector<FSourceVertex> Vertices;
        Generate(Vertices, Resource->Indices);
        Resource->ReserveVertices(Vertices.Num());
        for (const FSourceVertex& Vertex : Vertices)
        {
            Resource->AppendVertex(Vertex);
        }

        FGeometrySurface Surface;
        Surface.ID         = "Primitive";
        Surface.IndexCount = static_cast<uint32>(Resource->Indices.Num());
        Resource->GeometrySurfaces.Add(Surface);

        CStaticMesh* Mesh = NewObjectUnowned<CStaticMesh>();
        Mesh->SetMeshResource(Move(Resource));
        return Mesh;
    }

    // A box whose gridded top has its center sunk by less than the hull tolerance, listing the dented triangles before the flat ones.
    void GenerateDentedBox(TVector<FSourceVertex>& OutVertices, TVector<uint32>& OutIndices)
    {
        constexpr int32 GridSize = 5;
        constexpr uint32 CenterVertex = GridSize * GridSize / 2;
        constexpr float DentDepth = 0.002f;

        auto AddVertex = [&](float X, float Y, float Z)
        {
            FSourceVertex Vertex;
            Vertex.Position = FVector3(X, Y, Z);
            OutVertices.Add(Vertex);
            return static_cast<uint32>(OutVertices.Num() - 1);
        };

        for (int32 Row = 0; Row < GridSize; ++Row)
        {
            for (int32 Col = 0; Col < GridSize; ++Col)
            {
                const bool bCenter = static_cast<uint32>(Row * GridSize + Col) == CenterVertex;
                AddVertex(-1.0f + 0.5f * Col, -1.0f + 0.5f * Row, bCenter ? 1.0f - DentDepth : 1.0f);
            }
        }

        TVector<uint32> FlatIndices;
        auto AddTriangle = [&](uint32 A, uint32 B, uint32 C)
        {
            const bool bDented = A == CenterVertex || B == CenterVertex || C == CenterVertex;
            for (uint32 Index : { A, B, C })
            {
                (bDented ? OutIndices : FlatIndices).Add(Index);
            }
        };
        auto AddQuad = [&](uint32 A, uint32 B, uint32 C, uint32 D)
        {
            AddTriangle(A, B, C);
            AddTriangle(A, C, D);
        };
        for (int32 Row = 0; Row + 1 < GridSize; ++Row)
        {
            for (int32 Col = 0; Col + 1 < GridSize; ++Col)
            {
                const uint32 A = Row * GridSize + Col;
                const uint32 C = A + GridSize + 1;
                AddQuad(A, A + 1, C, C - 1);
            }
        }

        const uint32 Top[4] = { 0, GridSize - 1, GridSize * GridSize - 1, GridSize * (GridSize - 1) };
        const uint32 Bottom[4] = { AddVertex(-1, -1, 0), AddVertex(1, -1, 0), AddVertex(1, 1, 0), AddVertex(-1, 1, 0) };
        for (int32 Side = 0; Side < 4; ++Side)
        {
            const int32 Next = (Side + 1) % 4;
            AddQuad(Bottom[Side], Bottom[Next], Top[Next], Top[Side]);
        }
        AddQuad(Bottom[0], Bottom[3], Bottom[2], Bottom[1]);
        for (uint32 Index : FlatIndices)
        {
            OutIndices.Add(Index);
        }
    }

    struct FFractureResult
    {
        int32 Pieces = 0;
        int32 Triangles = 0;
    };

    FFractureResult FractureMesh(const CStaticMesh* Mesh)
    {
        FFractureSettings Settings;
        Settings.NumPieces = 12;
        Settings.Seed      = 1234u;

        TVector<FFracturePiece> Pieces;
        Fracture::GenerateConvexFracture(Mesh, Settings, Pieces);

        FFractureResult Result;
        Result.Pieces = Pieces.Num();
        for (const FFracturePiece& Piece : Pieces)
        {
            Result.Triangles += Piece.Indices.Num() / 3;
        }
        return Result;
    }
}

// Counts were recorded before coplanar triangles shared one hull plane scan, so any drift in the hull shows up here.
TEST(GeometryCollectionFracture, PieceAndTriangleCountsMatchTheBaseline)
{
    const FFractureResult Cube = FractureMesh(MakePrimitiveMesh(PrimitiveMeshes::GenerateCube));
    EXPECT_EQ(Cube.Pieces, 12);
    EXPECT_EQ(Cube.Triangles, 284);

    const FFractureResult Cylinder = FractureMesh(MakePrimitiveMesh([](auto& V, auto& I) { PrimitiveMeshes::GenerateCylinder(V, I); }));
    EXPECT_EQ(Cylinder.Pieces, 12);
    EXPECT_EQ(Cylinder.Triangles, 584);

    const FFractureResult Sphere = FractureMesh(MakePrimitiveMesh([](auto& V, auto& I) { PrimitiveMeshes::GenerateSphere(V, I); }));
    EXPECT_EQ(Sphere.Pieces, 12);
    EXPECT_EQ(Sphere.Triangles, 1508);

    const FFractureResult DenseSphere = FractureMesh(MakePrimitiveMesh([](auto& V, auto& I) { PrimitiveMeshes::GenerateSphere(V, I, 48, 96); }));
    EXPECT_EQ(DenseSphere.Pieces, 12);
    EXPECT_EQ(DenseSphere.Triangles, 7676);

    const FFractureResult DentedBox = FractureMesh(MakePrimitiveMesh(GenerateDentedBox));
    EXPECT_EQ(DentedBox.Pieces, 12);
    EXPECT_EQ(DentedBox.Triangles, 280);
}

namespace
{
    template<typename TGenerate>
    int32 CountHullPlanes(TGenerate&& Generate, const FVector3& Scale)
    {
        TVector<FSourceVertex> Vertices;
        TVector<uint32> Indices;
        Generate(Vertices, Indices);

        TVector<FVector3> Positions;
        for (const FSourceVertex& Vertex : Vertices)
        {
            Positions.Add(Vertex.Position * Scale);
        }
        TVector<FUIntVector3> Triangles;
        for (int32 Index = 0; Index + 2 < Indices.Num(); Index += 3)
        {
            Triangles.Emplace(Indices[Index], Indices[Index + 1], Indices[Index + 2]);
        }

        constexpr float HullTolerance = 0.003f;
        TVector<FVector4> HullPlanes;
        Fracture::ComputeHullPlanes(Positions, Triangles, HullTolerance, HullPlanes);
        return HullPlanes.Num();
    }
}

// The dented triangles are scanned first and are not hull faces, which must not hide the flat top plane they nearly match.
TEST(GeometryCollectionFracture, NonHullTrianglesDoNotHideANearlyCoplanarHullFace)
{
    EXPECT_EQ(CountHullPlanes(GenerateDentedBox, FVector3(1.0f)), 6);
}

// A slab thinner than the hull tolerance keeps both of its broad faces.
TEST(GeometryCollectionFracture, ThinSlabKeepsBothBroadFaces)
{
    EXPECT_EQ(CountHullPlanes(PrimitiveMeshes::GenerateCube, FVector3(1.0f, 0.0005f, 1.0f)), 6);
}

// Zero physics body headroom clamps MaxFragments to zero, so FractureEntity must fail and leave the entity untouched.
TEST(GeometryCollectionFracture, NoPhysicsHeadroomLeavesTheOriginalEntityIntact)
{
    RegisterPendingTypes();
    if (Physics::GetPhysicsContext() == nullptr)
    {
        Physics::Initialize();
    }

    TStrongObjectPtr<CWorld> WorldOwner = NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    CWorld* World = WorldOwner.Get();
    ECS::FRegistry& Registry = World->GetEntityRegistry();

    SDefaultWorldSettings& Settings = World->GetDefaultWorldSettings();
    const uint32 SavedCap = Settings.MaxPhysicsBodies;
    Settings.MaxPhysicsBodies = 16;
    World->EnsurePhysicsScene();
    Settings.MaxPhysicsBodies = SavedCap;

    CStaticMesh* Mesh = MakePrimitiveMesh(PrimitiveMeshes::GenerateCube);

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<STransformComponent>(Entity);
    Registry.Emplace<SStaticMeshComponent>(Entity).SetStaticMesh(Mesh);
    Registry.Emplace<SRigidBodyComponent>(Entity);
    Registry.Emplace<SBoxColliderComponent>(Entity).HalfExtent = FVector3(0.5f);
    Registry.Emplace<SDestructibleComponent>(Entity);

    EXPECT_FALSE(World->FractureEntity(Entity, FVector3(0.0f), 1.0f));
    EXPECT_FALSE(Registry.Get<SDestructibleComponent>(Entity).bFractured);
    EXPECT_NE(Registry.TryGet<SStaticMeshComponent>(Entity), nullptr);
    EXPECT_NE(Registry.TryGet<SRigidBodyComponent>(Entity), nullptr);
    EXPECT_NE(Registry.TryGet<SBoxColliderComponent>(Entity), nullptr);
}

namespace
{
    // One surface per range, with the second range drawn by material slot 1.
    CStaticMesh* MakeMesh(const TVector<FSourceVertex>& Vertices, const TVector<uint32>& Indices, uint32 SecondSurfaceStart = 0)
    {
        TUniquePtr<FMeshResource> Resource = MakeUnique<FMeshResource>();
        Resource->ReserveVertices(Vertices.Num());
        for (const FSourceVertex& Vertex : Vertices)
        {
            Resource->AppendVertex(Vertex);
        }
        Resource->Indices = Indices;

        const uint32 Split = SecondSurfaceStart == 0 ? (uint32)Indices.Num() : SecondSurfaceStart;
        FGeometrySurface First;
        First.ID = "First";
        First.IndexCount = Split;
        Resource->GeometrySurfaces.Add(First);
        if (Split < (uint32)Indices.Num())
        {
            FGeometrySurface Second;
            Second.ID = "Second";
            Second.StartIndex = Split;
            Second.IndexCount = (uint32)Indices.Num() - Split;
            Second.MaterialIndex = 1;
            Resource->GeometrySurfaces.Add(Second);
        }

        CStaticMesh* Mesh = NewObjectUnowned<CStaticMesh>();
        Mesh->Materials.SetNum(Split < (uint32)Indices.Num() ? 2 : 1);
        Mesh->SetMeshResource(Move(Resource));
        return Mesh;
    }

    // An L of three unit squares in XY, extruded one meter along Z, so its volume is 3 and its notch holds 1 more.
    void GenerateLBlock(TVector<FSourceVertex>& OutVertices, TVector<uint32>& OutIndices)
    {
        const FVector2 Outline[] = { {0, 0}, {2, 0}, {2, 1}, {1, 1}, {1, 2}, {0, 2} };
        constexpr int32 Count = 6;
        auto Add = [&](const FVector3& P)
        {
            FSourceVertex Vertex;
            Vertex.Position = P;
            OutVertices.Add(Vertex);
            return (uint32)OutVertices.Num() - 1;
        };

        for (int32 Cap = 0; Cap < 2; ++Cap)
        {
            uint32 Ring[Count];
            for (int32 k = 0; k < Count; ++k)
            {
                Ring[k] = Add(FVector3(Outline[k], (float)Cap));
            }
            for (int32 k = 1; k + 1 < Count; ++k)
            {
                OutIndices.Add(Ring[0]);
                OutIndices.Add(Cap == 1 ? Ring[k] : Ring[k + 1]);
                OutIndices.Add(Cap == 1 ? Ring[k + 1] : Ring[k]);
            }
        }
        for (int32 k = 0; k < Count; ++k)
        {
            const FVector2 A = Outline[k];
            const FVector2 B = Outline[(k + 1) % Count];
            const uint32 A0 = Add(FVector3(A, 0.0f));
            const uint32 B0 = Add(FVector3(B, 0.0f));
            const uint32 B1 = Add(FVector3(B, 1.0f));
            const uint32 A1 = Add(FVector3(A, 1.0f));
            OutIndices.Add(A0); OutIndices.Add(B0); OutIndices.Add(B1);
            OutIndices.Add(A0); OutIndices.Add(B1); OutIndices.Add(A1);
        }
    }

    float TotalVolume(const FFractureData& Data)
    {
        float Sum = 0.0f;
        for (const FFracturePiece& Piece : Data.Pieces)
        {
            Sum += Piece.Volume;
        }
        return Sum;
    }

    FFractureData FractureWith(CStaticMesh* Mesh, int32 Pieces, FFractureStats* Stats = nullptr, EFracturePattern Pattern = EFracturePattern::Uniform)
    {
        FFractureSettings Settings;
        Settings.NumPieces = Pieces;
        Settings.Seed = 77u;
        Settings.Pattern = Pattern;
        FFractureData Data;
        Fracture::GenerateFracture(Mesh, Settings, Data, Stats);
        return Data;
    }
}

// Pieces of a closed mesh fill it exactly, so their volumes add back to the source's.
TEST(GeometryCollectionFracture, SurfacePiecesOfACubeAddUpToTheCube)
{
    TVector<FSourceVertex> Vertices;
    TVector<uint32> Indices;
    PrimitiveMeshes::GenerateCube(Vertices, Indices);
    FFractureStats Stats;
    const FFractureData Data = FractureWith(MakeMesh(Vertices, Indices), 24, &Stats);

    EXPECT_EQ(Data.Mode, EFractureMode::Surface) << *Stats.Message;
    EXPECT_GE(Data.Pieces.Num(), 20);
    EXPECT_NEAR(TotalVolume(Data), 1.0f, 0.01f);
    for (const FFracturePiece& Piece : Data.Pieces)
    {
        EXPECT_GT(Piece.Volume, 0.0f);
        EXPECT_GE(Piece.HullPoints.Num(), 4);
        EXPECT_TRUE(Piece.Bounds.Min.x >= -0.501f && Piece.Bounds.Max.x <= 0.501f);
    }
}

// A concave source keeps its notch, where hull pieces would fill it in.
TEST(GeometryCollectionFracture, SurfacePiecesKeepAConcaveShape)
{
    TVector<FSourceVertex> Vertices;
    TVector<uint32> Indices;
    GenerateLBlock(Vertices, Indices);
    CStaticMesh* Mesh = MakeMesh(Vertices, Indices);

    const FFractureData Surface = FractureWith(Mesh, 16);
    EXPECT_EQ(Surface.Mode, EFractureMode::Surface);
    EXPECT_NEAR(TotalVolume(Surface), 3.0f, 0.03f);

    FFractureSettings HullSettings;
    HullSettings.NumPieces = 16;
    HullSettings.Seed = 77u;
    HullSettings.bPreserveSurface = false;
    FFractureData Hull;
    Fracture::GenerateFracture(Mesh, HullSettings, Hull);
    EXPECT_EQ(Hull.Mode, EFractureMode::Hull);
    EXPECT_GT(TotalVolume(Hull), TotalVolume(Surface) + 0.4f);
}

// A mesh with a missing face has no inside to cap, so it falls back to hull pieces and says why.
TEST(GeometryCollectionFracture, OpenMeshFallsBackToHullPieces)
{
    TVector<FSourceVertex> Vertices;
    TVector<uint32> Indices;
    PrimitiveMeshes::GenerateCube(Vertices, Indices);
    Indices.SetNum(Indices.Num() - 6);

    FFractureStats Stats;
    const FFractureData Data = FractureWith(MakeMesh(Vertices, Indices), 8, &Stats);
    EXPECT_EQ(Data.Mode, EFractureMode::Hull);
    EXPECT_FALSE(Stats.Message.IsEmpty());
    EXPECT_FALSE(Data.Pieces.IsEmpty());
}

// Each source material keeps its slot on the pieces, and cut faces take the slot after them.
TEST(GeometryCollectionFracture, PiecesKeepSourceMaterialSlots)
{
    TVector<FSourceVertex> Vertices;
    TVector<uint32> Indices;
    PrimitiveMeshes::GenerateCube(Vertices, Indices);
    const FFractureData Data = FractureWith(MakeMesh(Vertices, Indices, (uint32)Indices.Num() - 6), 12);

    ASSERT_EQ(Data.Mode, EFractureMode::Surface);
    EXPECT_EQ(Data.InteriorMaterialSlot, 2u);
    bool bSawSecond = false;
    bool bSawInterior = false;
    for (const FFracturePiece& Piece : Data.Pieces)
    {
        uint32 Covered = 0;
        for (const FFracturePieceSection& Section : Piece.Sections)
        {
            bSawSecond |= Section.MaterialIndex == 1;
            bSawInterior |= Section.MaterialIndex == 2;
            Covered += Section.IndexCount;
        }
        EXPECT_EQ(Covered, (uint32)Piece.Indices.Num());
    }
    EXPECT_TRUE(bSawSecond);
    EXPECT_TRUE(bSawInterior);
}

// Clustered pieces near the impact corner come out smaller than the ones far from it.
TEST(GeometryCollectionFracture, ClusteredPiecesShrinkTowardTheImpact)
{
    TVector<FSourceVertex> Vertices;
    TVector<uint32> Indices;
    PrimitiveMeshes::GenerateCube(Vertices, Indices);
    FFractureSettings Settings;
    Settings.NumPieces = 48;
    Settings.Seed = 9u;
    Settings.Pattern = EFracturePattern::Clustered;
    Settings.ImpactPoint = FVector3(0.0f);
    Settings.Clustering = 1.0f;
    FFractureData Data;
    Fracture::GenerateFracture(MakeMesh(Vertices, Indices), Settings, Data);

    float NearVolume = 0.0f, FarVolume = 0.0f;
    int32 NearCount = 0, FarCount = 0;
    for (const FFracturePiece& Piece : Data.Pieces)
    {
        const bool bNear = Math::Distance(Piece.Center, FVector3(-0.5f)) < 0.6f;
        (bNear ? NearVolume : FarVolume) += Piece.Volume;
        (bNear ? NearCount : FarCount) += 1;
    }
    ASSERT_GT(NearCount, 0);
    ASSERT_GT(FarCount, 0);
    EXPECT_LT(NearVolume / NearCount, FarVolume / FarCount);
}

// A piece mesh carries its own convex hull, so its body builds without waiting on the render upload.
TEST(GeometryCollectionFracture, PieceMeshCarriesItsHullCollision)
{
    TVector<FSourceVertex> Vertices;
    TVector<uint32> Indices;
    PrimitiveMeshes::GenerateCube(Vertices, Indices);
    const FFractureData Data = FractureWith(MakeMesh(Vertices, Indices), 6);
    ASSERT_FALSE(Data.Pieces.IsEmpty());

    TStrongObjectPtr<CStaticMesh> Piece = Fracture::BuildPieceMesh(Data.Pieces[0], {}, "TestPiece");
    ASSERT_NE(Piece, nullptr);
    const SMeshCollision* Collision = Piece->GetCollision();
    ASSERT_NE(Collision, nullptr);
    ASSERT_EQ(Collision->Primitives.Num(), 1);
    EXPECT_EQ(Collision->Primitives[0].Type, ECollisionPrimitiveType::ConvexHull);
    EXPECT_GE(Collision->Primitives[0].HullPoints.Num(), 4);
}

// Collections saved before material sections load as one-material pieces with a rebuilt hull.
TEST(GeometryCollectionFracture, LegacyCollectionDataStillLoads)
{
    TVector<FSourceVertex> Vertices;
    TVector<uint32> Indices;
    PrimitiveMeshes::GenerateCube(Vertices, Indices);

    TVector<uint8> Bytes;
    {
        FMemoryWriter Writer(Bytes);
        uint64 Count = 1;
        Writer << Count;
        FVector3 Center(0.0f);
        FVector3 Min(-0.5f);
        FVector3 Max(0.5f);
        Writer << Vertices;
        Writer << Indices;
        Writer << Center;
        Writer << Min;
        Writer << Max;
        Writer << Min;
        Writer << Max;
    }

    TStrongObjectPtr<CGeometryCollection> Collection = NewObject<CGeometryCollection>();
    FMemoryReader Reader(Bytes);
    Collection->SerializeFractureData(Reader);
    ASSERT_EQ(Collection->GetNumPieces(), 1);
    const FFracturePiece& Piece = Collection->GetPiece(0);
    ASSERT_EQ(Piece.Sections.Num(), 1);
    EXPECT_EQ(Piece.Sections[0].IndexCount, (uint32)Indices.Num());
    EXPECT_NEAR(Piece.Volume, 1.0f, 1e-3f);
    EXPECT_GE(Piece.HullPoints.Num(), 4);

    TVector<uint8> Saved;
    {
        FMemoryWriter Writer(Saved);
        Collection->SerializeFractureData(Writer);
    }
    TStrongObjectPtr<CGeometryCollection> Reloaded = NewObject<CGeometryCollection>();
    FMemoryReader SavedReader(Saved);
    Reloaded->SerializeFractureData(SavedReader);
    ASSERT_EQ(Reloaded->GetNumPieces(), 1);
    EXPECT_EQ(Reloaded->GetPiece(0).Indices.Num(), Piece.Indices.Num());
    EXPECT_EQ(Reloaded->GetPiece(0).HullPoints.Num(), Piece.HullPoints.Num());
}
