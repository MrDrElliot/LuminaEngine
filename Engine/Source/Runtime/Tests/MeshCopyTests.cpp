#include <gtest/gtest.h>

#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Tools/Import/ImportHelpers.h"

#include <algorithm>
#include <tuple>
#include <vector>

using namespace Lumina;

namespace
{
    constexpr int32 kSteps = 12;

    // A curved strip whose left half hangs on bone 0 and right half on bone 1, in two material slots.
    FMeshResource MakeStrip()
    {
        FMeshResource Mesh;
        Mesh.bSkinnedMesh = true;
        for (int32 Step = 0; Step <= kSteps; ++Step)
        {
            for (int32 Side = 0; Side < 2; ++Side)
            {
                FSourceSkinnedVertex Vertex{};
                Vertex.Position        = FVector3(static_cast<float>(Step), static_cast<float>(Side), static_cast<float>(Step * Step) * 0.05f);
                Vertex.JointIndices[0] = static_cast<uint16>(Step > kSteps / 2 ? 1 : 0);
                Vertex.JointWeights[0] = 255;
                Mesh.AppendVertex(Vertex);
            }
        }
        for (int32 Slot = 0; Slot < 2; ++Slot)
        {
            FGeometrySurface Surface;
            Surface.MaterialIndex = static_cast<int16>(Slot);
            Surface.StartIndex    = static_cast<uint32>(Mesh.Indices.Num());
            for (int32 Step = Slot * kSteps / 2; Step < (Slot + 1) * kSteps / 2; ++Step)
            {
                const uint32 First = static_cast<uint32>(Step) * 2;
                for (uint32 Index : { 0u, 2u, 1u, 1u, 2u, 3u })
                {
                    Mesh.Indices.Add(First + Index);
                }
            }
            Surface.IndexCount = static_cast<uint32>(Mesh.Indices.Num()) - Surface.StartIndex;
            Mesh.GeometrySurfaces.Add(Surface);
        }
        return Mesh;
    }

    using FCorner = std::tuple<int32, int32, int32, int32>;

    // Every triangle by slot, place and bone, so the order vertices are stored in does not matter.
    std::vector<std::pair<int32, std::vector<FCorner>>> TrianglesOf(const FMeshResource& Mesh)
    {
        const auto Rounded = [](float Value) { return static_cast<int32>(std::lround(Value * 100.0f)); };
        std::vector<std::pair<int32, std::vector<FCorner>>> Triangles;
        for (const FGeometrySurface& Surface : Mesh.GeometrySurfaces)
        {
            for (uint32 Index = 0; Index < Surface.IndexCount; Index += 3)
            {
                std::vector<FCorner> Corners;
                for (uint32 Corner = 0; Corner < 3; ++Corner)
                {
                    const uint32 Vertex = Mesh.Indices[Surface.StartIndex + Index + Corner];
                    const FVector3 At = Mesh.Positions[Vertex];
                    Corners.emplace_back(Rounded(At.x), Rounded(At.y), Rounded(At.z), Mesh.JointIndices[Vertex][0]);
                }
                std::sort(Corners.begin(), Corners.end());
                Triangles.emplace_back(Surface.MaterialIndex, Corners);
            }
        }
        std::sort(Triangles.begin(), Triangles.end());
        return Triangles;
    }
}

TEST(MeshCopy, FinestLevelComesBackFromAMeshThatOnlyKeptItsMeshlets)
{
    const FMeshResource Original = MakeStrip();
    FMeshResource Cooked = MakeStrip();
    Import::Mesh::GenerateMeshlets(Cooked);
    Cooked.ClearVertices();
    ASSERT_EQ(Cooked.GetNumVertices(), 0);

    const TUniquePtr<FMeshResource> Copy = CopyFinestLevel(Cooked);
    ASSERT_NE(Copy, nullptr);
    EXPECT_TRUE(Copy->bSkinnedMesh);
    EXPECT_TRUE(Copy->MeshletData.IsEmpty());
    EXPECT_EQ(TrianglesOf(*Copy), TrianglesOf(Original));
}

TEST(MeshCopy, NothingComesBackFromAnEmptyMesh)
{
    EXPECT_EQ(CopyFinestLevel(FMeshResource()), nullptr);
}
