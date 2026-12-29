#include "gtest/gtest.h"

#include "Core/Math/Math.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Renderer/MeshData.h"
#include "Renderer/MeshDistanceField.h"
#include "Renderer/MeshQuantization.h"

// Fixtures hand GenerateMeshlets' output shape directly, so no importer is involved.

using namespace Lumina;

namespace
{
    // Triangles are packed exactly as GenerateMeshlets does, one dword per triangle.
    void AddMeshlet(FMeshResource& Resource, const TVector<FVector3>& Positions, const TVector<FUIntVector3>& Triangles)
    {
        const bool bSkinned = Resource.bSkinnedMesh;

        FMeshlet Meshlet{};
        Meshlet.TriangleOffset = (uint32)Resource.MeshletData.MeshletTriangles.Num();
        Meshlet.VertexCount    = (uint32)Positions.Num();
        Meshlet.TriangleCount  = (uint32)Triangles.Num();
        Meshlet.LODIndex       = 0;

        FMeshletData& Data = Resource.MeshletData;
        if (Data.Meshlets.IsEmpty())
        {
            const FVector3 GridBounds[2] = { FVector3(-256.0f), FVector3(256.0f) };
            Data.PositionGrid = ComputeMeshPositionGrid(GridBounds, 2);
        }

        // Whichever stream the resource declares, so a skinned fixture is genuinely populated.
        if (bSkinned)
        {
            Meshlet.VertexOffset = (uint32)Data.MeshletSkinnedVertices.Num();
            for (const FVector3& P : Positions)
            {
                FMeshletSkinnedVertex V{};
                V.Position = EncodeMeshPosition(Data.PositionGrid, P);
                Data.MeshletSkinnedVertices.Add(V);
            }
        }
        else
        {
            TVector<uint32> Indices;
            for (const FVector3& P : Positions)
            {
                Indices.Add((uint32)Data.VertexPositions.Num());
                Data.VertexPositions.Add(EncodeMeshPosition(Data.PositionGrid, P));
                Data.VertexAttributes.AddDefaulted();
            }
            AppendMeshletVertexRefs(Data, Meshlet, Indices.GetData(), (uint32)Indices.Num());
        }

        for (const FUIntVector3& T : Triangles)
        {
            Resource.MeshletData.MeshletTriangles.Add(T.x | (T.y << 8) | (T.z << 16));
        }

        FGeometrySurface Surface;
        Surface.NumLODs             = 1;
        Surface.LODMeshletOffset[0] = (uint32)Resource.MeshletData.Meshlets.Num();
        Surface.LODMeshletCount[0]  = 1;

        Resource.MeshletData.Meshlets.Add(Meshlet);
        Resource.MeshletData.MeshletSpheres.AddDefaulted();
        Resource.MeshletData.MeshletCones.AddDefaulted();
        Resource.GeometrySurfaces.Add(Surface);
    }

    /** Axis-aligned box centered on the origin, outward-facing (CCW seen from outside). */
    void BuildBox(FMeshResource& Resource, FVector3 HalfExtent)
    {
        const float X = HalfExtent.x;
        const float Y = HalfExtent.y;
        const float Z = HalfExtent.z;

        const TVector<FVector3> P = {
            FVector3(-X, -Y, -Z), FVector3( X, -Y, -Z), FVector3( X,  Y, -Z), FVector3(-X,  Y, -Z),
            FVector3(-X, -Y,  Z), FVector3( X, -Y,  Z), FVector3( X,  Y,  Z), FVector3(-X,  Y,  Z),
        };

        const TVector<FUIntVector3> T = {
            { 0, 2, 1 }, { 0, 3, 2 },   // -Z
            { 4, 5, 6 }, { 4, 6, 7 },   // +Z
            { 0, 1, 5 }, { 0, 5, 4 },   // -Y
            { 3, 7, 6 }, { 3, 6, 2 },   // +Y
            { 0, 4, 7 }, { 0, 7, 3 },   // -X
            { 1, 2, 6 }, { 1, 6, 5 },   // +X
        };

        AddMeshlet(Resource, P, T);
    }

    // A closed ring around Y, outward-facing like the box.
    void BuildTorus(FMeshResource& Resource, float Major, float Minor)
    {
        constexpr uint32 Around = 12;
        constexpr uint32 Tube   = 10;
        TVector<FVector3>     Positions;
        // Halves, since a meshlet's count has room for only 127 triangles.
        TVector<FUIntVector3> Triangles[2];
        for (uint32 i = 0; i < Around; ++i)
        {
            const float A = Math::Radians(360.0f * (float)i / (float)Around);
            for (uint32 j = 0; j < Tube; ++j)
            {
                const float B = Math::Radians(360.0f * (float)j / (float)Tube);
                const float R = Major + Minor * Math::Cos(B);
                Positions.Add(FVector3(R * Math::Cos(A), Minor * Math::Sin(B), R * Math::Sin(A)));

                const uint32 NextRing = (i + 1) % Around * Tube;
                const uint32 NextTube = (j + 1) % Tube;
                Triangles[i % 2].Add(FUIntVector3(i * Tube + j, i * Tube + NextTube, NextRing + j));
                Triangles[i % 2].Add(FUIntVector3(i * Tube + NextTube, NextRing + NextTube, NextRing + j));
            }
        }
        AddMeshlet(Resource, Positions, Triangles[0]);
        AddMeshlet(Resource, Positions, Triangles[1]);
    }

    // The nearer of the plane, where P projects inside, and the three edges, which is not how the builder finds it.
    float ExactTriangleDistance(const FVector3& P, const FVector3& A, const FVector3& B, const FVector3& C)
    {
        const auto EdgeDistance = [&P](const FVector3& From, const FVector3& To)
        {
            const FVector3 Edge = To - From;
            const float LengthSq = Math::Dot(Edge, Edge);
            const float Along = LengthSq > 0.0f ? Math::Clamp(Math::Dot(P - From, Edge) / LengthSq, 0.0f, 1.0f) : 0.0f;
            return Math::Length(P - (From + Edge * Along));
        };
        const float Edges = Math::Min(EdgeDistance(A, B), Math::Min(EdgeDistance(B, C), EdgeDistance(C, A)));

        const FVector3 Normal = Math::Cross(B - A, C - A);
        const float Length = Math::Length(Normal);
        const bool bInside = Length > 0.0f && Math::Dot(Math::Cross(B - A, P - A), Normal) >= 0.0f
            && Math::Dot(Math::Cross(C - B, P - B), Normal) >= 0.0f && Math::Dot(Math::Cross(A - C, P - C), Normal) >= 0.0f;
        return bInside ? Math::Abs(Math::Dot(P - A, Normal)) / Length : Edges;
    }

    // Three corners per triangle, as the builder decodes them.
    TVector<FVector3> GatherCorners(const FMeshResource& Resource)
    {
        TVector<FVector3> Corners;
        const FMeshletData& Data = Resource.MeshletData;
        for (const FMeshlet& Meshlet : Data.Meshlets)
        {
            for (uint32 Triangle = 0; Triangle < Meshlet.TriangleCount; ++Triangle)
            {
                const uint32 Packed = Data.MeshletTriangles[Meshlet.TriangleOffset + Triangle];
                for (uint32 Shift = 0; Shift < 24; Shift += 8)
                {
                    Corners.Add(GetMeshletVertexPosition(Data, Meshlet, (Packed >> Shift) & 0xFFu, false));
                }
            }
        }
        return Corners;
    }

    FVector3 VoxelCenter(const FDistanceFieldVolume& Volume, int32 Index)
    {
        const uint32 X = Index % Volume.Dimensions.x;
        const uint32 Y = Index / Volume.Dimensions.x % Volume.Dimensions.y;
        const uint32 Z = Index / (Volume.Dimensions.x * Volume.Dimensions.y);
        return Volume.VolumeMin + FVector3((float)X + 0.5f, (float)Y + 0.5f, (float)Z + 0.5f) * (Volume.VolumeSize / FVector3(Volume.Dimensions));
    }

    float StoredDistance(const FDistanceFieldVolume& Volume, int32 Index)
    {
        const float Encoded = (float)Volume.Distances[Index] / 255.0f;
        return (Volume.bTwoSided ? Encoded : Encoded * 2.0f - 1.0f) * Volume.MaxDistance;
    }

    // Voxels farther than one stored step from what a search of every triangle finds.
    int32 CountWrongDistances(const FDistanceFieldVolume& Volume, const TVector<FVector3>& Corners)
    {
        int32 Wrong = 0;
        for (int32 Index = 0; Index < Volume.Distances.Num(); ++Index)
        {
            const FVector3 P = VoxelCenter(Volume, Index);
            float Nearest = Volume.MaxDistance;
            for (int32 Corner = 0; Corner < Corners.Num(); Corner += 3)
            {
                Nearest = Math::Min(Nearest, ExactTriangleDistance(P, Corners[Corner], Corners[Corner + 1], Corners[Corner + 2]));
            }
            Wrong += Math::Abs(Math::Abs(StoredDistance(Volume, Index)) - Nearest) > Volume.MaxDistance / 250.0f ? 1 : 0;
        }
        return Wrong;
    }

    // Mirrors SampleDistanceFieldLocal, texel-center convention included.
    float SampleVolume(const FDistanceFieldVolume& Volume, FVector3 LocalPosition)
    {
        const FVector3 UVW = (LocalPosition - Volume.VolumeMin) / Volume.VolumeSize;
        const FVector3 Texel(
            UVW.x * Volume.Dimensions.x - 0.5f,
            UVW.y * Volume.Dimensions.y - 0.5f,
            UVW.z * Volume.Dimensions.z - 0.5f);

        auto Fetch = [&](int32 X, int32 Y, int32 Z) -> float
        {
            X = Math::Clamp(X, 0, (int32)Volume.Dimensions.x - 1);
            Y = Math::Clamp(Y, 0, (int32)Volume.Dimensions.y - 1);
            Z = Math::Clamp(Z, 0, (int32)Volume.Dimensions.z - 1);

            const uint32 Index = (Z * Volume.Dimensions.y + Y) * Volume.Dimensions.x + X;
            const float Encoded = Volume.Distances[Index] / 255.0f;
            return Volume.bTwoSided
                ? Encoded * Volume.MaxDistance
                : (Encoded * 2.0f - 1.0f) * Volume.MaxDistance;
        };

        const int32 X0 = (int32)Math::Floor(Texel.x);
        const int32 Y0 = (int32)Math::Floor(Texel.y);
        const int32 Z0 = (int32)Math::Floor(Texel.z);
        const float Fx = Texel.x - (float)X0;
        const float Fy = Texel.y - (float)Y0;
        const float Fz = Texel.z - (float)Z0;

        auto Lerp = [](float A, float B, float T) { return A + (B - A) * T; };

        const float C00 = Lerp(Fetch(X0, Y0, Z0),     Fetch(X0 + 1, Y0, Z0),     Fx);
        const float C10 = Lerp(Fetch(X0, Y0 + 1, Z0), Fetch(X0 + 1, Y0 + 1, Z0), Fx);
        const float C01 = Lerp(Fetch(X0, Y0, Z0 + 1),     Fetch(X0 + 1, Y0, Z0 + 1),     Fx);
        const float C11 = Lerp(Fetch(X0, Y0 + 1, Z0 + 1), Fetch(X0 + 1, Y0 + 1, Z0 + 1), Fx);

        return Lerp(Lerp(C00, C10, Fy), Lerp(C01, C11, Fy), Fz);
    }

    /** Exact signed distance to an origin-centered box; the analytic reference (Quilez). */
    float ExactBoxDistance(FVector3 P, FVector3 HalfExtent)
    {
        const FVector3 Q = Math::Abs(P) - HalfExtent;
        const FVector3 Outside = Math::Max(Q, FVector3(0.0f));
        return Math::Length(Outside) + Math::Min(Math::Max(Q.x, Math::Max(Q.y, Q.z)), 0.0f);
    }

    SDistanceFieldBuildSettings MakeSettings(uint32 Resolution = 48)
    {
        SDistanceFieldBuildSettings Settings;
        Settings.bEnabled        = true;
        Settings.Resolution      = Resolution;
        Settings.NarrowBandScale = 0.2f;
        Settings.bTwoSided       = false;
        return Settings;
    }
}

TEST(DistanceField, DisabledSettingsProduceNoField)
{
    FMeshResource Resource;
    BuildBox(Resource, FVector3(1.0f));

    SDistanceFieldBuildSettings Settings = MakeSettings();
    Settings.bEnabled = false;

    FDistanceFieldVolume Volume;
    EXPECT_FALSE(DistanceField::Build(Resource, Settings, Volume));
    EXPECT_FALSE(Volume.IsValid());
}

TEST(DistanceField, EmptyMeshProducesNoField)
{
    FMeshResource Resource;

    FDistanceFieldVolume Volume;
    EXPECT_FALSE(DistanceField::Build(Resource, MakeSettings(), Volume));
    EXPECT_FALSE(Volume.IsValid());
}

TEST(DistanceField, SkeletalMeshIsRefused)
{
    // A mesh-local field cannot follow skinning, so it must be refused outright.
    FMeshResource Resource;
    Resource.bSkinnedMesh = true;
    BuildBox(Resource, FVector3(1.0f));

    FDistanceFieldVolume Volume;
    EXPECT_FALSE(DistanceField::Build(Resource, MakeSettings(), Volume));
    EXPECT_FALSE(Volume.IsValid());
}

TEST(DistanceField, VolumeCoversPaddedBoundsWithCubicVoxels)
{
    FMeshResource Resource;
    BuildBox(Resource, FVector3(1.0f, 1.0f, 1.0f));

    FDistanceFieldVolume Volume;
    ASSERT_TRUE(DistanceField::Build(Resource, MakeSettings(32), Volume));
    ASSERT_TRUE(Volume.IsValid());

    // Cubic voxels mean the derived per-axis step must agree across all three.
    EXPECT_NEAR(Volume.MaxDistance, 0.4f, 1e-5f);

    const FVector3 Step(
        Volume.VolumeSize.x / (float)Volume.Dimensions.x,
        Volume.VolumeSize.y / (float)Volume.Dimensions.y,
        Volume.VolumeSize.z / (float)Volume.Dimensions.z);
    EXPECT_NEAR(Step.x, Step.y, 1e-5f);
    EXPECT_NEAR(Step.x, Step.z, 1e-5f);

    // It must contain the padded bounds, or outer voxels clamp and the gradient goes flat.
    EXPECT_LE(Volume.VolumeMin.x, -1.4f + 1e-4f);
    EXPECT_GE(Volume.VolumeMin.x + Volume.VolumeSize.x, 1.4f - 1e-4f);
}

TEST(DistanceField, SignIsNegativeInsideAndPositiveOutside)
{
    FMeshResource Resource;
    BuildBox(Resource, FVector3(1.0f, 1.0f, 1.0f));

    FDistanceFieldVolume Volume;
    ASSERT_TRUE(DistanceField::Build(Resource, MakeSettings(48), Volume));

    // Deep inside the band saturates, so only the SIGN is meaningful here.
    EXPECT_LT(SampleVolume(Volume, FVector3(0.0f, 0.0f, 0.0f)), 0.0f);
    EXPECT_LT(SampleVolume(Volume, FVector3(0.5f, -0.3f, 0.2f)), 0.0f);

    // Just outside each face.
    EXPECT_GT(SampleVolume(Volume, FVector3(1.2f, 0.0f, 0.0f)), 0.0f);
    EXPECT_GT(SampleVolume(Volume, FVector3(0.0f, -1.2f, 0.0f)), 0.0f);
    EXPECT_GT(SampleVolume(Volume, FVector3(0.0f, 0.0f, 1.2f)), 0.0f);
}

TEST(DistanceField, MatchesAnalyticBoxDistanceInsideTheBand)
{
    const FVector3 HalfExtent(1.0f, 1.0f, 1.0f);

    FMeshResource Resource;
    BuildBox(Resource, HalfExtent);

    FDistanceFieldVolume Volume;
    ASSERT_TRUE(DistanceField::Build(Resource, MakeSettings(64), Volume));

    // Points spread across the accurate band on both sides of the surface.
    const TVector<FVector3> Samples = {
        FVector3(1.1f, 0.0f, 0.0f),   FVector3(1.25f, 0.0f, 0.0f),
        FVector3(0.0f, 1.15f, 0.0f),  FVector3(0.0f, 0.0f, -1.2f),
        FVector3(0.9f, 0.0f, 0.0f),   FVector3(0.0f, -0.85f, 0.0f),
        FVector3(1.1f, 1.1f, 0.0f),   FVector3(1.05f, 1.05f, 1.05f),
    };

    // Tolerance is one voxel, about 0.044 here, which bounds reconstruction and quantization.
    const float VoxelSize = Volume.VolumeSize.x / (float)Volume.Dimensions.x;

    for (const FVector3& P : Samples)
    {
        const float Expected = ExactBoxDistance(P, HalfExtent);
        const float Actual   = SampleVolume(Volume, P);
        EXPECT_NEAR(Actual, Expected, VoxelSize) << "at (" << P.x << ", " << P.y << ", " << P.z << ")";
    }
}

TEST(DistanceField, LoneTrianglesMatchInEveryRegion)
{
    // Alone, so no neighbor sharing a corner or an edge covers for a region that is picked wrongly.
    const FVector3 Shapes[][3] =
    {
        { FVector3(-1.0f, 0.0f, -0.5f), FVector3(1.0f, 0.25f, -0.5f), FVector3(0.0f, 0.5f, 1.0f) },
        { FVector3(-1.0f, -0.5f, 0.0f), FVector3(1.0f, -0.5f, 0.25f), FVector3(0.75f, 0.5f, 0.0f) },
        { FVector3(0.0f, -1.0f, 0.0f), FVector3(0.125f, 1.0f, 0.0f), FVector3(0.0f, 0.0f, 0.25f) },
    };
    for (const auto& Shape : Shapes)
    {
        for (uint32 First = 0; First < 3; ++First)
        {
            FMeshResource Resource;
            AddMeshlet(Resource, { Shape[0], Shape[1], Shape[2] }, { FUIntVector3(First, (First + 1) % 3, (First + 2) % 3) });
            SDistanceFieldBuildSettings Settings = MakeSettings(24);
            Settings.NarrowBandScale = 0.5f;
            Settings.bTwoSided = true;

            FDistanceFieldVolume Volume;
            ASSERT_TRUE(DistanceField::Build(Resource, Settings, Volume));
            EXPECT_EQ(CountWrongDistances(Volume, GatherCorners(Resource)), 0) << "from corner " << First;
        }
    }
}

TEST(DistanceField, MatchesASearchOfEveryTriangle)
{
    constexpr float Major = 1.0f;
    constexpr float Minor = 0.35f;
    FMeshResource Resource;
    BuildTorus(Resource, Major, Minor);
    // Loose and collapsed triangles, which also leave the last leaf short.
    AddMeshlet(Resource, { FVector3(0.1f, 0.5f, 0.2f), FVector3(0.4f, 0.6f, -0.1f), FVector3(-0.2f, 0.7f, 0.1f) }, { { 0, 1, 2 }, { 0, 0, 1 }, { 2, 2, 2 } });
    const TVector<FVector3> Corners = GatherCorners(Resource);
    ASSERT_EQ(Corners.Num(), 243 * 3);

    SDistanceFieldBuildSettings Settings = MakeSettings(24);
    Settings.bTwoSided = true;
    FDistanceFieldVolume Volume;
    ASSERT_TRUE(DistanceField::Build(Resource, Settings, Volume));
    EXPECT_EQ(CountWrongDistances(Volume, Corners), 0);

    Settings.bTwoSided = false;
    ASSERT_TRUE(DistanceField::Build(Resource, Settings, Volume));
    EXPECT_EQ(CountWrongDistances(Volume, Corners), 0);
    for (int32 Index = 0; Index < Volume.Distances.Num(); ++Index)
    {
        // The facets cut inside the true torus, so only points clear of its surface have a certain side.
        const FVector3 P = VoxelCenter(Volume, Index);
        const float RingDistance = Math::Length(FVector2(Math::Length(FVector2(P.x, P.z)) - Major, P.y)) - Minor;
        if (Math::Abs(RingDistance) > 0.1f)
        {
            ASSERT_EQ(StoredDistance(Volume, Index) < 0.0f, RingDistance < 0.0f) << P.x << ", " << P.y << ", " << P.z;
        }
    }
}

TEST(DistanceField, TwoSidedFieldIsUnsigned)
{
    FMeshResource Resource;
    BuildBox(Resource, FVector3(1.0f));

    SDistanceFieldBuildSettings Settings = MakeSettings(32);
    Settings.bTwoSided = true;

    FDistanceFieldVolume Volume;
    ASSERT_TRUE(DistanceField::Build(Resource, Settings, Volume));
    EXPECT_TRUE(Volume.bTwoSided);

    // The two-sided encoding spends the whole byte on [0, MaxDistance], so the interior saturates.
    const float Interior = SampleVolume(Volume, FVector3(0.0f, 0.0f, 0.0f));
    EXPECT_NEAR(Interior, Volume.MaxDistance, Volume.MaxDistance * 0.02f);
    EXPECT_GT(SampleVolume(Volume, FVector3(1.2f, 0.0f, 0.0f)), 0.0f);

    // A point near the surface must read near zero from both sides.
    const float VoxelSize = Volume.VolumeSize.x / (float)Volume.Dimensions.x;
    EXPECT_NEAR(SampleVolume(Volume, FVector3(1.0f, 0.0f, 0.0f)), 0.0f, VoxelSize);
}

TEST(DistanceField, NonUniformBoundsKeepVoxelsCubic)
{
    // A long thin slab is where a bad axis-count derivation shows up as anisotropic voxels.
    FMeshResource Resource;
    BuildBox(Resource, FVector3(4.0f, 0.5f, 0.25f));

    FDistanceFieldVolume Volume;
    ASSERT_TRUE(DistanceField::Build(Resource, MakeSettings(48), Volume));

    const float StepX = Volume.VolumeSize.x / (float)Volume.Dimensions.x;
    const float StepY = Volume.VolumeSize.y / (float)Volume.Dimensions.y;
    const float StepZ = Volume.VolumeSize.z / (float)Volume.Dimensions.z;

    EXPECT_NEAR(StepX, StepY, 1e-4f);
    EXPECT_NEAR(StepX, StepZ, 1e-4f);
    EXPECT_LE(Volume.Dimensions.x, 48u);
    EXPECT_GE(Volume.Dimensions.x, Volume.Dimensions.y);
}

TEST(DistanceField, SerializationRoundTrips)
{
    FMeshResource Resource;
    BuildBox(Resource, FVector3(1.0f, 2.0f, 0.5f));

    FDistanceFieldVolume Volume;
    ASSERT_TRUE(DistanceField::Build(Resource, MakeSettings(16), Volume));

    TVector<uint8> Bytes;
    {
        FMemoryWriter Writer(Bytes);
        Writer << Volume;
    }

    FDistanceFieldVolume Restored;
    FMemoryReader Reader(Bytes);
    Reader << Restored;

    EXPECT_EQ(Restored.Dimensions.x, Volume.Dimensions.x);
    EXPECT_EQ(Restored.Dimensions.y, Volume.Dimensions.y);
    EXPECT_EQ(Restored.Dimensions.z, Volume.Dimensions.z);
    EXPECT_NEAR(Restored.MaxDistance, Volume.MaxDistance, 1e-6f);
    EXPECT_NEAR(Restored.VolumeMin.x, Volume.VolumeMin.x, 1e-6f);
    EXPECT_NEAR(Restored.VolumeSize.z, Volume.VolumeSize.z, 1e-6f);
    EXPECT_EQ(Restored.bTwoSided, Volume.bTwoSided);
    EXPECT_EQ(Restored.Distances, Volume.Distances);
    EXPECT_TRUE(Restored.IsValid());
}

// Transcribed from FMeshletHeader in Common.slang, which is hand-written; if one moves, check it.
TEST(DistanceField, MeshletHeaderMatchesGPUMirrorSize)
{
    EXPECT_EQ(sizeof(FMeshletHeaderGPU), 256u);

    EXPECT_EQ(offsetof(FMeshletHeaderGPU, MeshletsAddress), 0u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, SpheresAddress), 8u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, VerticesAddress), 16u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, TrianglesAddress), 24u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ConesAddress), 32u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, BonePalettesAddress), 40u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, BoneIndicesAddress), 48u);

    EXPECT_EQ(offsetof(FMeshletHeaderGPU, DistanceFieldIndex), 56u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, DistanceFieldFlags), 60u);

    EXPECT_EQ(offsetof(FMeshletHeaderGPU, DistanceFieldMinX), 64u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, DistanceFieldMinY), 68u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, DistanceFieldMinZ), 72u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, DistanceFieldSizeX), 76u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, DistanceFieldSizeY), 80u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, DistanceFieldSizeZ), 84u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, DistanceFieldMaxDistance), 88u);

    EXPECT_EQ(offsetof(FMeshletHeaderGPU, LocalMinX), 92u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, LocalMinY), 96u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, LocalMinZ), 100u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, LocalMaxX), 104u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, LocalMaxY), 108u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, LocalMaxZ), 112u);

    EXPECT_EQ(offsetof(FMeshletHeaderGPU, MeshletCount), 116u);

    EXPECT_EQ(offsetof(FMeshletHeaderGPU, BonePaletteCount), 120u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, VertexStreamFlags), 124u);

    EXPECT_EQ(offsetof(FMeshletHeaderGPU, PositionsAddress), 128u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, VertexRefsAddress), 136u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, VertexUV1sAddress), 144u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, VertexColorsAddress), 152u);

    // Read on the GPU as one int4, so it has to start on a 16-byte boundary.
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, PositionGridAnchorX), 160u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, PositionGridExponent), 172u);

    EXPECT_EQ(offsetof(FMeshletHeaderGPU, LODBoundsAddress), 176u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, Flags), 184u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ImpostorBaseColorIndex), 188u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ImpostorNormalDepthIndex), 192u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ImpostorFrames), 196u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ImpostorCenterX), 200u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ImpostorRadius), 212u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ImpostorFrameSize), 216u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ImpostorTransitionScale), 220u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ImpostorEmissiveIndex), 224u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ImpostorEmissiveScale), 228u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, MorphAddress), 232u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, ClothAddress), 240u);
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, Pad), 248u);

    // Every member is accounted for above, so a new one shows up here as a size mismatch.
    EXPECT_EQ(offsetof(FMeshletHeaderGPU, Pad) + sizeof(FMeshletHeaderGPU::Pad), sizeof(FMeshletHeaderGPU));
}
