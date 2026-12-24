#include "gtest/gtest.h"

#include "Renderer/MeshData.h"
#include "Tools/Import/ImportHelpers.h"
#include "Tools/Import/SourceScene.h"

namespace LuminaMeshImportMergeTests
{
    using namespace Lumina;
    using namespace Lumina::Import::Mesh;

    TUniquePtr<FMeshResource> MakeTrianglePiece(float OffsetX, int16 SourceMaterial)
    {
        TUniquePtr<FMeshResource> Piece = MakeUnique<FMeshResource>();
        Piece->ResizeVertices(3);
        Piece->Positions[0] = FVector3(OffsetX, 0.0f, 0.0f);
        Piece->Positions[1] = FVector3(OffsetX + 1.0f, 0.0f, 0.0f);
        Piece->Positions[2] = FVector3(OffsetX, 1.0f, 0.0f);
        for (int32 i = 0; i < 3; ++i)
        {
            Piece->Normals[i] = PackNormal(FVector3(0.0f, 0.0f, 1.0f));
        }
        Piece->Indices = { 0u, 1u, 2u };

        FGeometrySurface& Surface = Piece->GeometrySurfaces.EmplaceGetRef();
        Surface.IndexCount    = 3;
        Surface.MaterialIndex = SourceMaterial;
        return Piece;
    }

    // Two placements of one triangle, the second as World says.
    FMeshImportData PlaceTriangleTwice(const FMatrix4& World)
    {
        FMeshImportData Data;
        Data.Resources.Add(MakeTrianglePiece(0.0f, 0));
        Data.MeshSlots.Emplace(0, Constants::kIndexNone);
        Data.MeshInstances.Emplace(0u, 0u, FMatrix4(1.0f));
        Data.MeshInstances.Emplace(0u, 1u, World);
        return Data;
    }

    TEST(MeshImportMerge, PiecesSharingAMaterialShareOneSurface)
    {
        FMeshImportData Data;
        Data.Resources.Add(MakeTrianglePiece(0.0f, 0));
        Data.Resources.Add(MakeTrianglePiece(2.0f, 0));
        Data.Resources.Add(MakeTrianglePiece(4.0f, 1));
        Data.Resources.Add(MakeTrianglePiece(6.0f, 0));

        FString Error;
        ASSERT_TRUE(MergeMeshes(Data, Error)) << *Error;
        FMeshImportOptions Options;
        Options.bOptimize = false;
        FinalizeMeshImportData(Data, Options);

        ASSERT_EQ(Data.Resources.Num(), 1);
        const FMeshResource& Merged = *Data.Resources[0];
        ASSERT_EQ(Merged.GeometrySurfaces.Num(), 2);
        EXPECT_EQ(Merged.GeometrySurfaces[0].MaterialIndex, 0);
        EXPECT_EQ(Merged.GeometrySurfaces[0].IndexCount, 9u);
        EXPECT_EQ(Merged.GeometrySurfaces[1].MaterialIndex, 1);
        EXPECT_EQ(Merged.GeometrySurfaces[1].IndexCount, 3u);
    }

    TEST(MeshImportMerge, EveryPlacementLandsWhereTheSceneNodePutIt)
    {
        FMeshImportData Data = PlaceTriangleTwice(Math::Translate(FMatrix4(1.0f), FVector3(5.0f, 6.0f, 7.0f)));
        FString Error;
        ASSERT_TRUE(MergeMeshes(Data, Error)) << *Error;

        ASSERT_EQ(Data.Resources.Num(), 1);
        const FMeshResource& Merged = *Data.Resources[0];
        ASSERT_EQ(Merged.GetNumVertices(), 6);
        EXPECT_EQ(Merged.Positions[0], FVector3(0.0f, 0.0f, 0.0f));
        EXPECT_EQ(Merged.Positions[3], FVector3(5.0f, 6.0f, 7.0f));
        EXPECT_EQ(Merged.Positions[4], FVector3(6.0f, 6.0f, 7.0f));
        EXPECT_EQ(Merged.GeometrySurfaces[1].StartIndex, 3u);
        EXPECT_TRUE(Data.MeshInstances.IsEmpty());
    }

    TEST(MeshImportMerge, AMirroredPlacementStillFacesOutward)
    {
        FMeshImportData Data = PlaceTriangleTwice(Math::Scale(FMatrix4(1.0f), FVector3(-1.0f, 1.0f, 1.0f)));
        FString Error;
        ASSERT_TRUE(MergeMeshes(Data, Error)) << *Error;

        const FMeshResource& Merged = *Data.Resources[0];
        for (int32 Triangle = 0; Triangle < 2; ++Triangle)
        {
            const FVector3 A = Merged.Positions[(int32)Merged.Indices[Triangle * 3 + 0]];
            const FVector3 B = Merged.Positions[(int32)Merged.Indices[Triangle * 3 + 1]];
            const FVector3 C = Merged.Positions[(int32)Merged.Indices[Triangle * 3 + 2]];
            const FVector3 Normal = UnpackNormal(Merged.Normals[(int32)Merged.Indices[Triangle * 3]]);
            EXPECT_GT(Math::Dot(Math::Cross(B - A, C - A), Normal), 0.9f) << "triangle " << Triangle;
        }
    }
}
