#include "gtest/gtest.h"

#include <cmath>

#include "Renderer/MeshData.h"
#include "Tools/Import/ImportHelpers.h"
#include "World/Entity/Components/DynamicMeshComponent.h"

using namespace Lumina;

namespace
{
    // A capped trunk, the shape a chopped tree commits, with a UV seam column like a real bark mesh.
    FDynamicMeshBuildData MakeTrunk(uint32 Sides, uint32 Rings)
    {
        FDynamicMeshBuildData Data;
        const uint32 Columns = Sides + 1;
        for (uint32 Ring = 0; Ring <= Rings; ++Ring)
        {
            const float V = (float)Ring / (float)Rings;
            for (uint32 Column = 0; Column < Columns; ++Column)
            {
                const float U = (float)Column / (float)Sides;
                const float Angle = U * 6.2831853f;
                Data.Positions.Emplace(0.5f * std::cos(Angle), V * 10.0f, 0.5f * std::sin(Angle));
                Data.UVs.Emplace(U, V * 4.0f);
            }
        }
        for (uint32 Ring = 0; Ring < Rings; ++Ring)
        {
            for (uint32 Column = 0; Column < Sides; ++Column)
            {
                const uint32 A = Ring * Columns + Column;
                const uint32 B = A + 1;
                const uint32 C = A + Columns;
                const uint32 D = C + 1;
                Data.Indices.Append({ A, C, B, B, C, D });
            }
        }
        return Data;
    }
}

// Large enough to take the chunked scan build and the parallel pack, which must still tile every triangle exactly once.
TEST(DynamicMeshCommit, ChunkedBuildCoversEveryTriangle)
{
    FDynamicMeshBuildData Data = MakeTrunk(64, 512);
    const size_t SourceTriangles = Data.Indices.Num() / 3;

    FMeshBuildOptions Options;
    Options.bGenerateTangents = true;
    TUniquePtr<FMeshResource> Resource = BuildMeshResource(Data, Options);
    Import::Mesh::GenerateMeshlets(*Resource);

    const FMeshletData& Meshlets = Resource->MeshletData;
    ASSERT_EQ(Resource->GeometrySurfaces.Num(), 1);
    const FGeometrySurface& Surface = Resource->GeometrySurfaces[0];
    EXPECT_EQ(Surface.LODMeshletOffset[0], 0u);
    EXPECT_EQ(Surface.LODMeshletCount[0], (uint32)Meshlets.Meshlets.Num());
    EXPECT_EQ(Meshlets.MeshletSpheres.Num(), Meshlets.Meshlets.Num());
    EXPECT_EQ(Meshlets.MeshletCones.Num(), Meshlets.Meshlets.Num());

    size_t Triangles   = 0;
    uint32 NextRefWord = 0;
    uint32 NextTriangle = 0;
    for (const FMeshlet& M : Meshlets.Meshlets)
    {
        EXPECT_EQ(M.VertexOffset, NextRefWord);
        EXPECT_EQ(M.TriangleOffset, NextTriangle);
        for (uint32 t = 0; t < M.TriangleCount; ++t)
        {
            const uint32 Packed = Meshlets.MeshletTriangles[M.TriangleOffset + t];
            EXPECT_LT(Packed & 0xFFu, M.VertexCount);
            EXPECT_LT((Packed >> 8) & 0xFFu, M.VertexCount);
            EXPECT_LT((Packed >> 16) & 0xFFu, M.VertexCount);
        }
        NextRefWord  += M.HasShortVertexRefs() ? (M.VertexCount + 1u) / 2u : M.VertexCount;
        NextTriangle += M.TriangleCount;
        Triangles    += M.TriangleCount;
    }
    EXPECT_EQ(Triangles, SourceTriangles);
    EXPECT_EQ(NextRefWord, static_cast<uint32>(Meshlets.MeshletVertexRefs.Num()));
    EXPECT_EQ(NextTriangle, static_cast<uint32>(Meshlets.MeshletTriangles.Num()));
}
