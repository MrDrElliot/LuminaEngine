#include <gtest/gtest.h>
#include "Core/Math/Math.h"
#include "Containers/Algorithm.h"
#include "Containers/Vector.h"

using namespace Lumina::Math;

TEST(MathTests, NextPowerOfTwo_Basic)
{
    EXPECT_EQ(NextPowerOfTwo(1), 1);
    EXPECT_EQ(NextPowerOfTwo(2), 2);
    EXPECT_EQ(NextPowerOfTwo(3), 4);
    EXPECT_EQ(NextPowerOfTwo(4), 4);
    EXPECT_EQ(NextPowerOfTwo(5), 8);
    EXPECT_EQ(NextPowerOfTwo(16), 16);
    EXPECT_EQ(NextPowerOfTwo(17), 32);
}

TEST(MathTests, AlignUp_PowerOfTwoAlignment)
{
    EXPECT_EQ(AlignUp<uint64>(0, 16), 0);
    EXPECT_EQ(AlignUp<uint64>(1, 16), 16);
    EXPECT_EQ(AlignUp<uint64>(15, 16), 16);
    EXPECT_EQ(AlignUp<uint64>(16, 16), 16);
    EXPECT_EQ(AlignUp<uint64>(17, 16), 32);
    EXPECT_EQ(AlignUp<uint64>(31, 16), 32);
}

TEST(MathTests, Max_Min)
{
    EXPECT_EQ(Max(1, 2), 2);
    EXPECT_EQ(Max(5, 2), 5);
    EXPECT_EQ(Min(1, 2), 1);
    EXPECT_EQ(Min(5, 2), 2);
}

TEST(MathTests, Clamp_Basic)
{
    EXPECT_EQ(Clamp(5, 1, 10), 5);
    EXPECT_EQ(Clamp(0, 1, 10), 1);
    EXPECT_EQ(Clamp(20, 1, 10), 10);
}

TEST(MathTests, Abs_Basic)
{
    EXPECT_EQ(Abs(-5), 5);
    EXPECT_EQ(Abs(5), 5);
    EXPECT_EQ(Abs(0), 0);
}

TEST(MathTests, Floor_Float)
{
    EXPECT_FLOAT_EQ(Floor(1.9f), 1.0f);
    EXPECT_FLOAT_EQ(Floor(-1.1f), -2.0f);
    EXPECT_FLOAT_EQ(Floor(2.0f), 2.0f);
}

TEST(MathTests, Pow_Basic)
{
    EXPECT_FLOAT_EQ(Pow(2.0f, 3.0f), 8.0f);
    EXPECT_FLOAT_EQ(Pow(4.0f, 0.5f), 2.0f);
}

TEST(MathTests, Lerp_Basic)
{
    EXPECT_FLOAT_EQ(Lerp(0.0f, 10.0f, 0.0f), 0.0f);
    EXPECT_FLOAT_EQ(Lerp(0.0f, 10.0f, 1.0f), 10.0f);
    EXPECT_FLOAT_EQ(Lerp(0.0f, 10.0f, 0.5f), 5.0f);
}

TEST(MathTests, Lerp_Vector)
{
    const Lumina::FVector3 Mid = Lerp(Lumina::FVector3(0.0f), Lumina::FVector3(2.0f, 4.0f, 6.0f), 0.5f);
    EXPECT_FLOAT_EQ(Mid.y, 2.0f);

    const Lumina::FDVector3 Wide = Lerp(Lumina::FDVector3(0.0), Lumina::FDVector3(4.0), 0.25f);
    EXPECT_DOUBLE_EQ(Wide.x, 1.0);
}

TEST(MathTests, IsNearlyEqual_Basic)
{
    EXPECT_TRUE(IsNearlyEqual(1.0f, 1.0f, 0.0001f));
    EXPECT_TRUE(IsNearlyEqual(1.0f, 1.00001f, 0.001f));
    EXPECT_FALSE(IsNearlyEqual(1.0f, 1.1f, 0.001f));
}

TEST(MathTests, CountTrailingZeros64_Basic)
{
    EXPECT_EQ(CountTrailingZeros64(0), 64);
    EXPECT_EQ(CountTrailingZeros64(1), 0);
    EXPECT_EQ(CountTrailingZeros64(2), 1);
    EXPECT_EQ(CountTrailingZeros64(4), 2);
    EXPECT_EQ(CountTrailingZeros64(8), 3);
    EXPECT_EQ(CountTrailingZeros64(16), 4);
}

TEST(MathTests, RandRange_IsInBounds)
{
    for (int i = 0; i < 1000; ++i)
    {
        uint32 v = RandRange<uint32>(10, 20);
        EXPECT_GE(v, 10u);
        EXPECT_LE(v, 20u);
    }
}

TEST(MathTests, RandRange_SwapsBounds)
{
    for (int i = 0; i < 100; ++i)
    {
        uint32 v = RandRange<uint32>(20, 10);
        EXPECT_GE(v, 10u);
        EXPECT_LE(v, 20u);
    }
}

TEST(MathTests, RandRange_FloatIsInBounds)
{
    for (int i = 0; i < 1000; ++i)
    {
        const float v = RandRange(-2.5f, 7.5f);
        EXPECT_GE(v, -2.5f);
        EXPECT_LE(v, 7.5f);
    }
}

TEST(MathTests, RandomStream_SameSeedSameSequence)
{
    Lumina::FRandomStream A(12345u);
    Lumina::FRandomStream B(12345u);

    for (int i = 0; i < 256; ++i)
    {
        EXPECT_EQ(A.NextUInt32(), B.NextUInt32());
    }
}

TEST(MathTests, RandomStream_DifferentSequencesDiverge)
{
    Lumina::FRandomStream A(12345u, 1u);
    Lumina::FRandomStream B(12345u, 2u);

    int Differences = 0;
    for (int i = 0; i < 256; ++i)
    {
        Differences += (A.NextUInt32() != B.NextUInt32()) ? 1 : 0;
    }

    // Same seed, different stream selector, so the two must not walk the same sequence.
    EXPECT_GT(Differences, 250);
}

TEST(MathTests, RandomStream_NextFloatIsUnitInterval)
{
    Lumina::FRandomStream Stream(9876u);
    for (int i = 0; i < 4096; ++i)
    {
        const float v = Stream.NextFloat();
        EXPECT_GE(v, 0.0f);
        EXPECT_LT(v, 1.0f);
    }
}

TEST(MathTests, RandomStream_PickReachesEveryElement)
{
    Lumina::FRandomStream Stream(77u);
    const Lumina::TVector<Lumina::int32> Items = { 3, 5, 9 };
    Lumina::int32 Seen = 0;
    for (int Draw = 0; Draw < 200; ++Draw)
    {
        Seen |= Stream.Pick(Items);
    }
    EXPECT_EQ(Seen, 3 | 5 | 9);
    EXPECT_NE(Lumina::Algo::IndexOf(Items, Lumina::Math::Pick(Items)), Lumina::Constants::kIndexNone);
}

TEST(MathTests, RandomStream_SignedRangeSpanningZero)
{
    Lumina::FRandomStream Stream(555u);

    bool bSawNegative = false;
    bool bSawPositive = false;
    for (int i = 0; i < 2000; ++i)
    {
        const int32 v = Stream.RandRange<int32>(-10, 10);
        ASSERT_GE(v, -10);
        ASSERT_LE(v, 10);
        bSawNegative |= (v < 0);
        bSawPositive |= (v > 0);
    }

    // The unsigned span arithmetic has to survive a range straddling zero.
    EXPECT_TRUE(bSawNegative);
    EXPECT_TRUE(bSawPositive);
}

TEST(MathTests, RandomStream_FullWidthRangeDoesNotDegenerate)
{
    Lumina::FRandomStream Stream(31337u);

    // Span+1 overflows 32 bits here, which is the branch that has to fall back to the 64-bit path.
    bool bSawDistinct = false;
    const uint64 First = Stream.RandRange<uint64>(0u, UINT64_MAX);
    for (int i = 0; i < 64 && !bSawDistinct; ++i)
    {
        bSawDistinct = (Stream.RandRange<uint64>(0u, UINT64_MAX) != First);
    }

    EXPECT_TRUE(bSawDistinct);
}

TEST(MathTests, RandomStream_BoundedDrawCoversWholeRange)
{
    Lumina::FRandomStream Stream(4242u);

    // Every value in a small inclusive range must be reachable, catching a Lemire off-by-one.
    bool bSeen[5] = {};
    for (int i = 0; i < 4000; ++i)
    {
        const uint32 v = Stream.RandRange<uint32>(0u, 4u);
        ASSERT_LE(v, 4u);
        bSeen[v] = true;
    }

    for (const bool bValue : bSeen)
    {
        EXPECT_TRUE(bValue);
    }
}

// Headings along and past a world axis are where the pitch-first Euler pair flips a camera upside down.
TEST(MathTests, YawFirstEuler_RoundTripsEveryHeading)
{
    const float Headings[] = { 0.0f, 45.0f, 89.9f, 90.0f, 90.1f, 135.0f, 179.0f, 180.0f, -90.0f, -135.0f };
    const float Pitches[]  = { -60.0f, -10.0f, 0.0f, 25.0f, 80.0f };
    for (float Yaw : Headings)
    {
        for (float Pitch : Pitches)
        {
            const Lumina::FVector3 Euler(Radians(Pitch), Radians(Yaw), Radians(15.0f));
            const Lumina::FQuat    Q    = FromYawFirstEuler(Euler);
            const Lumina::FQuat    Back = FromYawFirstEuler(YawFirstEulerAngles(Q));
            EXPECT_TRUE(IsSameRotation(Q, Back, 1e-5f)) << "yaw " << Yaw << " pitch " << Pitch;
        }
    }
}

TEST(MathTests, YawFirstEuler_KeepsTheHeadingOutOfPitchAndRoll)
{
    const Lumina::FVector3 Euler = YawFirstEulerAngles(FromYawFirstEuler(Lumina::FVector3(Radians(10.0f), Radians(150.0f), 0.0f)));
    EXPECT_NEAR(Degrees(Euler.x), 10.0f, 1e-3f);
    EXPECT_NEAR(Degrees(Euler.y), 150.0f, 1e-3f);
    EXPECT_NEAR(Degrees(Euler.z), 0.0f, 1e-3f);
}

namespace
{
    constexpr Lumina::FVector3 AxisX(1.0f, 0.0f, 0.0f);
    constexpr Lumina::FVector3 AxisY(0.0f, 1.0f, 0.0f);
    constexpr Lumina::FVector3 AxisZ(0.0f, 0.0f, 1.0f);
}

TEST(MathTests, FindLookAtRotation_AimsTrueAllTheWayToStraightUpAndDown)
{
    const Lumina::FVector3 From(12.0f, -3.0f, 40.0f);
    for (const float Height : { -6.6f, 6.6f })
    {
        for (const float Off : { 0.0f, 1e-5f, 1e-4f, 1e-3f, 0.01f, 0.03f, 0.1f, 1.0f })
        {
            for (float Yaw = 0.0f; Yaw < 360.0f; Yaw += 30.0f)
            {
                const Lumina::FVector3 Target = From + Lumina::FVector3(Sin(Radians(Yaw)) * Off, Height, Cos(Radians(Yaw)) * Off);
                const Lumina::FQuat    Look   = FindLookAtRotation(Target, From);
                const Lumina::FVector3 Right  = Look * AxisX;
                EXPECT_NEAR(Length(Look), 1.0f, 1e-5f) << Height << " " << Off << " " << Yaw;
                EXPECT_LT(Distance(Look * AxisZ, Normalize(Target - From)), 1e-5f) << Height << " " << Off << " " << Yaw;
                EXPECT_NEAR(Right.y, 0.0f, 1e-4f) << Height << " " << Off << " " << Yaw;
            }
        }
    }
}

TEST(MathTests, FindLookAtRotation_KeepsTheHeadingJustOffVertical)
{
    for (float Yaw = 0.0f; Yaw < 360.0f; Yaw += 30.0f)
    {
        const Lumina::FVector3 Heading(Sin(Radians(Yaw)), 0.0f, Cos(Radians(Yaw)));
        for (const float Height : { -5.0f, 5.0f })
        {
            const Lumina::FQuat Look = FindLookAtRotation(Heading * 0.002f + AxisY * Height, Lumina::FVector3(0.0f));
            EXPECT_GT(Dot(Look * AxisX, Cross(AxisY, Heading)), 0.9999f) << Height << " " << Yaw;
        }
    }
}

// Straight up and down has no heading of its own, so it is the pitch alone.
TEST(MathTests, FindLookAtRotation_StraightUpAndDownHasNoYawOrRoll)
{
    const Lumina::FQuat Down = FindLookAtRotation(Lumina::FVector3(0.0f), AxisY * 10.0f);
    const Lumina::FQuat Up   = FindLookAtRotation(AxisY * 10.0f, Lumina::FVector3(0.0f));
    EXPECT_TRUE(IsSameRotation(Down, FromYawFirstEuler(Lumina::FVector3(Radians(90.0f), 0.0f, 0.0f)), 1e-5f));
    EXPECT_TRUE(IsSameRotation(Up, FromYawFirstEuler(Lumina::FVector3(Radians(-90.0f), 0.0f, 0.0f)), 1e-5f));
}

TEST(MathTests, FindLookAtRotation_FromThePointItselfIsIdentity)
{
    const Lumina::FVector3 Point(3.0f, 4.0f, 5.0f);
    EXPECT_EQ(FindLookAtRotation(Point, Point), Lumina::FQuat::Identity());
}

TEST(MathTests, QuatLookAt_AlongItsOwnUpStaysARotation)
{
    for (const Lumina::FVector3& Up : { AxisX, AxisY, AxisZ, Normalize(Lumina::FVector3(1.0f, 2.0f, 3.0f)) })
    {
        for (const float Off : { 0.0f, 5e-5f, 1.5e-4f, 1e-3f, 0.01f })
        {
            for (const float Side : { -1.0f, 1.0f })
            {
                const Lumina::FVector3 Direction = Normalize(Up * Side + Lumina::FVector3(Off, -Off, Off));
                const Lumina::FQuat    Look      = QuatLookAt(Direction, Up);
                EXPECT_NEAR(Length(Look), 1.0f, 1e-3f) << Up.x << " " << Up.y << " " << Up.z << " " << Off;
                EXPECT_LT(Distance(Normalize(Look) * AxisZ, Direction), 1e-3f) << Up.x << " " << Up.y << " " << Up.z << " " << Off;
            }
        }
    }
}

TEST(MathTests, TransformPointMovesAndTransformVectorOnlyTurnsAndScales)
{
    using namespace Lumina;
    const FMatrix4 M = Scale(Translate(FMatrix4(1.0f), FVector3(1.0f, 2.0f, 3.0f)), FVector3(2.0f));
    EXPECT_EQ(TransformPoint(M, FVector3(1.0f, 0.0f, 0.0f)), FVector3(3.0f, 2.0f, 3.0f));
    EXPECT_EQ(TransformVector(M, FVector3(1.0f, 0.0f, 0.0f)), FVector3(2.0f, 0.0f, 0.0f));
    EXPECT_EQ(Row(M, 1), FVector4(0.0f, 2.0f, 0.0f, 2.0f));
}
