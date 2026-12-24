#include <gtest/gtest.h>

#include "Containers/Algorithm.h"
#include "Core/Math/Transform.h"
#include "Renderer/ViewVolume.h"
#include "World/Scene/RenderScene/SceneCullMath.h"

#include <random>

using namespace Lumina;

namespace
{
    constexpr uint32 kActiveBit = (uint32)EInstanceFlags::Active << 16;

    TVector<FInstanceCullEntry> MakeEntries(uint32 Count, uint32 Seed)
    {
        std::mt19937 Rng(Seed);
        std::uniform_real_distribution<float> Position(-500.0f, 500.0f);
        std::uniform_real_distribution<float> Radius(0.1f, 20.0f);
        std::uniform_real_distribution<float> Distance(-10.0f, 400.0f);

        TVector<FInstanceCullEntry> Entries(Count);
        for (FInstanceCullEntry& Entry : Entries)
        {
            Entry.SphereBounds    = FVector4(Position(Rng), Position(Rng), Position(Rng), Radius(Rng));
            Entry.DrawIDAndFlags  = (Rng() % 5u) != 0u ? kActiveBit : 0u;
            Entry.MaxDrawDistance = Distance(Rng);
        }
        return Entries;
    }

    FInstanceBlockBounds ScalarBlockBounds(const FInstanceCullEntry* Entries, uint32 First, uint32 End)
    {
        FVector3 Lo(std::numeric_limits<float>::max());
        FVector3 Hi(-std::numeric_limits<float>::max());
        float Reach = -1.0f;
        bool bUnbounded = false;
        for (uint32 Slot = First; Slot < End; ++Slot)
        {
            const FInstanceCullEntry& Entry = Entries[Slot];
            if ((Entry.DrawIDAndFlags & kActiveBit) == 0u)
            {
                continue;
            }
            bUnbounded = bUnbounded || Entry.MaxDrawDistance <= 0.0f;
            const FVector3 Center(Entry.SphereBounds);
            Lo = Math::Min(Lo, Center - FVector3(Entry.SphereBounds.w));
            Hi = Math::Max(Hi, Center + FVector3(Entry.SphereBounds.w));
            Reach = Math::Max(Reach, Entry.MaxDrawDistance);
        }

        FInstanceBlockBounds Out;
        Out.bAlwaysScan = bUnbounded ? 1u : 0u;
        Out.Reach = Reach;
        Out.Min = Reach < 0.0f ? FVector3(0.0f) : Lo;
        Out.Max = Reach < 0.0f ? FVector3(0.0f) : Hi;
        return Out;
    }

    FMatrix4 MakeTransform(std::mt19937& Rng)
    {
        std::uniform_real_distribution<float> Unit(-1.0f, 1.0f);
        std::uniform_real_distribution<float> Scale(0.2f, 3.0f);
        FTransform Transform;
        Transform.SetLocation(FVector3(Unit(Rng), Unit(Rng), Unit(Rng)) * 200.0f);
        Transform.SetRotation(Math::Normalize(FQuat(Unit(Rng), Unit(Rng), Unit(Rng), Unit(Rng))));
        Transform.SetScale(FVector3(Scale(Rng), Scale(Rng), Scale(Rng)));
        return Transform.GetMatrix();
    }

    FCullView MakeCameraCullView(const FVector3& Position, const FVector3& Facing)
    {
        FViewVolume Volume;
        Volume.SetView(Position, Facing, FVector3(0.0f, 1.0f, 0.0f));
        const FFrustum Frustum = FFrustum::FromViewProjection(Volume.GetViewProjectionMatrix());

        FCullView View = {};
        for (int32 Plane = 0; Plane < FFrustum::NUM; ++Plane)
        {
            View.FrustumPlanes[Plane] = Frustum.Planes[Plane];
        }
        View.ViewOriginAndFlags = FVector4(Position, 0.0f);
        return View;
    }

    FVector3 FacingAtYaw(float Degrees)
    {
        const float Radians = Math::Radians(Degrees);
        return FVector3(Math::Sin(Radians), 0.0f, -Math::Cos(Radians));
    }
}

TEST(SceneCullMath, CameraCutCatchesARotationInPlace)
{
    const FVector3 Position(3.0f, 2.0f, -7.0f);
    const FCullView Before = MakeCameraCullView(Position, FacingAtYaw(0.0f));

    EXPECT_FALSE(SceneCull::IsCameraCut(Before, MakeCameraCullView(Position, FacingAtYaw(0.0f))));
    EXPECT_FALSE(SceneCull::IsCameraCut(Before, MakeCameraCullView(Position, FacingAtYaw(30.0f))));
    EXPECT_FALSE(SceneCull::IsCameraCut(Before, MakeCameraCullView(Position + FVector3(5.0f, 0.0f, 0.0f), FacingAtYaw(0.0f))));

    EXPECT_TRUE(SceneCull::IsCameraCut(Before, MakeCameraCullView(Position, FacingAtYaw(90.0f))));
    EXPECT_TRUE(SceneCull::IsCameraCut(Before, MakeCameraCullView(Position, FacingAtYaw(180.0f))));
    EXPECT_TRUE(SceneCull::IsCameraCut(Before, MakeCameraCullView(Position + FVector3(0.0f, 0.0f, 20.0f), FacingAtYaw(0.0f))));
}

TEST(SceneCullMath, BlockBoundsMatchTheScalarLoopExactly)
{
    const TVector<FInstanceCullEntry> Entries = MakeEntries(64 * 40 + 13, 7);
    for (int32 First = 0; First < Entries.Num(); First += 64)
    {
        const uint32 End = Math::Min(First + 64u, (uint32)Entries.Num());
        const FInstanceBlockBounds Simd   = SceneCull::ComputeInstanceBlockBounds(Entries.GetData(), First, End, false);
        const FInstanceBlockBounds Scalar = ScalarBlockBounds(Entries.GetData(), First, End);

        EXPECT_EQ(Simd.Min, Scalar.Min);
        EXPECT_EQ(Simd.Max, Scalar.Max);
        EXPECT_EQ(Simd.Reach, Scalar.Reach);
        EXPECT_EQ(Simd.bAlwaysScan, Scalar.bAlwaysScan);
    }
}

TEST(SceneCullMath, AnEmptyBlockIsUnreachable)
{
    TVector<FInstanceCullEntry> Entries = MakeEntries(64, 3);
    for (FInstanceCullEntry& Entry : Entries)
    {
        Entry.DrawIDAndFlags = 0u;
    }
    const FInstanceBlockBounds Bounds = SceneCull::ComputeInstanceBlockBounds(Entries.GetData(), 0, 64, false);
    EXPECT_LT(Bounds.Reach, 0.0f);
    EXPECT_EQ(Bounds.Min, FVector3(0.0f));
    EXPECT_EQ(Bounds.Max, FVector3(0.0f));
}

TEST(SceneCullMath, PackTransformIsTheExactTranspose)
{
    std::mt19937 Rng(11);
    for (int32 i = 0; i < 64; ++i)
    {
        const FMatrix4 M = MakeTransform(Rng);
        const FTransform3x4 Packed = PackTransform3x4(M);
        for (int32 Column = 0; Column < 4; ++Column)
        {
            EXPECT_EQ(Packed.Row0[Column], M[Column][0]);
            EXPECT_EQ(Packed.Row1[Column], M[Column][1]);
            EXPECT_EQ(Packed.Row2[Column], M[Column][2]);
        }
    }
}

TEST(SceneCullMath, TransformSphereMatchesTheScalarFormula)
{
    std::mt19937 Rng(23);
    std::uniform_real_distribution<float> Unit(-1.0f, 1.0f);
    for (int32 i = 0; i < 256; ++i)
    {
        const FMatrix4 M = MakeTransform(Rng);
        const FVector3 LocalCenter(Unit(Rng) * 5.0f, Unit(Rng) * 5.0f, Unit(Rng) * 5.0f);
        const float LocalRadius = 1.0f + Unit(Rng) * 0.5f;

        const FVector3 Center = FVector3(M[0]) * LocalCenter.x + FVector3(M[1]) * LocalCenter.y + FVector3(M[2]) * LocalCenter.z + FVector3(M[3]);
        const float ScaleSq = Math::Max(Math::Max(Math::Dot(FVector3(M[0]), FVector3(M[0])), Math::Dot(FVector3(M[1]), FVector3(M[1]))),
                                        Math::Dot(FVector3(M[2]), FVector3(M[2])));

        const FVector4 Sphere = SceneCull::TransformSphere(M, LocalCenter, LocalRadius);
        EXPECT_NEAR(Sphere.x, Center.x, 1e-3f);
        EXPECT_NEAR(Sphere.y, Center.y, 1e-3f);
        EXPECT_NEAR(Sphere.z, Center.z, 1e-3f);
        EXPECT_NEAR(Sphere.w, LocalRadius * Math::Sqrt(ScaleSq), 1e-4f);
    }
}

TEST(SceneCullMath, FlagsAndThinningRoundTrip)
{
    EXPECT_EQ(PackFlagsAndThinning(0.0f), 0u);

    const uint32 Packed = PackFlagsAndThinning(30.0f);
    EXPECT_NEAR((float)FHalf::FromBits((uint16)(Packed >> 16)), 30.0f, 0.05f);

    // Negative distances mean off, and absurd ones clamp instead of overflowing the half.
    EXPECT_EQ(PackFlagsAndThinning(-5.0f), 0u);
    EXPECT_LT((float)FHalf::FromBits((uint16)(PackFlagsAndThinning(1e9f) >> 16)), 65504.5f);
}

TEST(SceneCullMath, CustomDepthWordSurvivesItsNeighbors)
{
    EXPECT_EQ(PackCustomDepthStencil(false, 200), 0u);

    const uint32 Word   = PackCustomDepthStencil(true, 255);
    const uint32 Packed = PackFlagsAndThinning(65000.0f, RENDER_LAYER_FOREGROUND_MASK, Word);

    EXPECT_EQ((Packed >> INSTANCE_CUSTOM_DEPTH_SHIFT) & CUSTOM_DEPTH_WORD_MASK, Word);
    EXPECT_NE(Packed & INSTANCE_CUSTOM_LAYERS_BIT, 0u);
    EXPECT_NEAR((float)FHalf::FromBits((uint16)(Packed >> 16)), 65000.0f, 32.0f);

    // A stencil of zero still draws, so the enable bit alone has to carry it.
    EXPECT_NE((PackFlagsAndThinning(0.0f, RENDER_LAYER_DEFAULT_MASK, PackCustomDepthStencil(true, 0)) >> INSTANCE_CUSTOM_DEPTH_SHIFT) & CUSTOM_DEPTH_ENABLED_BIT, 0u);
}

TEST(SceneCullMath, BlockHasDistanceFieldCasterNeedsEveryFlag)
{
    constexpr uint32 Active = (uint32)EInstanceFlags::Active << 16;
    constexpr uint32 Caster = (uint32)EInstanceFlags::CastShadow << 16;
    constexpr uint32 Field  = (uint32)EInstanceFlags::HasDistanceField << 16;

    TVector<FInstanceCullEntry> Entries(64);
    for (FInstanceCullEntry& Entry : Entries)
    {
        Entry.DrawIDAndFlags = Active | Caster;
    }
    EXPECT_FALSE(SceneCull::BlockHasDistanceFieldCaster(Entries.GetData(), 0u, 64u));

    Entries[40].DrawIDAndFlags = Caster | Field;
    EXPECT_FALSE(SceneCull::BlockHasDistanceFieldCaster(Entries.GetData(), 0u, 64u));

    Entries[40].DrawIDAndFlags = Active | Caster | Field;
    EXPECT_TRUE(SceneCull::BlockHasDistanceFieldCaster(Entries.GetData(), 0u, 64u));
    EXPECT_FALSE(SceneCull::BlockHasDistanceFieldCaster(Entries.GetData(), 41u, 64u));
}

// The 8-wide pack writes the same bits as the scalar one, including ties between components and negative largest ones.
TEST(SceneCullMath, PackImpostorRotation8IsBitIdentical)
{
    std::mt19937 Rng(21);
    std::uniform_real_distribution<float> Unit(-1.0f, 1.0f);
    for (int32 Batch = 0; Batch < 512; ++Batch)
    {
        FQuat Quats[8];
        for (int32 i = 0; i < 8; ++i)
        {
            Quats[i] = Math::Normalize(FQuat(Unit(Rng), Unit(Rng), Unit(Rng), Unit(Rng)));
        }
        if (Batch == 0)
        {
            Quats[0] = FQuat::Identity();
            Quats[1] = Math::Normalize(FQuat(-1.0f, 0.0f, 0.0f, 0.0f));
            Quats[2] = Math::Normalize(FQuat(0.5f, 0.5f, -0.5f, 0.5f));
            Quats[3] = Math::Normalize(FQuat(0.0f, -0.7f, 0.7f, 0.0f));
        }
        alignas(32) int32 Packed[8];
        SceneCull::PackImpostorRotation8(SIMD::LoadQuat8(Quats)).StoreAligned(Packed);
        for (int32 i = 0; i < 8; ++i)
        {
            EXPECT_EQ((uint32)Packed[i], PackImpostorRotation(Quats[i])) << "batch " << Batch << " lane " << i;
        }
    }
}

TEST(SceneCullMath, HullTestMatchesTheScalarPlaneLoop)
{
    const FMatrix4 View = Math::LookAt(FVector3(3.0f, 2.0f, -5.0f), FVector3(0.0f, 1.0f, 4.0f), FVector3(0.0f, 1.0f, 0.0f));
    const FFrustum Frustum = FFrustum::FromViewProjection(Math::Perspective(Math::Radians(60.0f), 1.6f, 0.1f, 60.0f) * View);

    std::mt19937 Random(7);
    std::uniform_real_distribution<float> Place(-60.0f, 60.0f);
    std::uniform_real_distribution<float> Spread(-15.0f, 15.0f);
    int32 NumPassed = 0;
    constexpr int32 NumHulls = 20000;
    for (int32 Case = 0; Case < NumHulls; ++Case)
    {
        const FVector3 Center(Place(Random), Place(Random), Place(Random));
        FVector3 Hull[5];
        for (FVector3& Point : Hull)
        {
            Point = Center + FVector3(Spread(Random), Spread(Random), Spread(Random));
        }

        const bool bSeparated = Algo::AnyOf(Frustum.Planes, [&Hull](const FVector4& Plane)
        {
            return Algo::AllOf(Hull, [&Plane](const FVector3& Point) { return Math::Dot(FVector3(Plane), Point) + Plane.w < 0.0f; });
        });
        ASSERT_EQ(Frustum.IntersectsHull(Hull), !bSeparated) << Case;
        NumPassed += bSeparated ? 0 : 1;
    }
    EXPECT_GT(NumPassed, NumHulls / 50);
    EXPECT_LT(NumPassed, NumHulls);
}
