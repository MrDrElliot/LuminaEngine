#include <gtest/gtest.h>

#include "Core/Math/SIMD/SIMD.h"
#include "Core/Math/SIMD/VTransform8.h"
#include "Core/Math/Quat/Quat.h"
#include "Containers/Vector.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

using namespace Lumina;
using namespace Lumina::SIMD;

namespace
{
    // Distance in representable floats, which treats -0 and +0 as equal and a NaN pair as a match.
    int64 UlpDistance(float A, float B)
    {
        if (std::isnan(A) || std::isnan(B))
        {
            return std::isnan(A) && std::isnan(B) ? 0 : INT64_MAX;
        }
        auto Ordered = [](float F)
        {
            int32 Bits;
            std::memcpy(&Bits, &F, sizeof(Bits));
            return Bits < 0 ? (int64)INT32_MIN - (int64)Bits : (int64)Bits;
        };
        const int64 D = Ordered(A) - Ordered(B);
        return D < 0 ? -D : D;
    }

    template<typename TVectorOp, typename TScalarOp>
    int64 WorstUlp(const TVector<float>& Inputs, TVectorOp&& VectorOp, TScalarOp&& ScalarOp)
    {
        int64 Worst = 0;
        for (int32 i = 0; i + 8 <= Inputs.Num(); i += 8)
        {
            LUMINA_SIMD_ALIGN32 float Out[8];
            VectorOp(VFloat8::Load(Inputs.GetData() + i)).Store(Out);
            for (int32 k = 0; k < 8; ++k)
            {
                const float Want = (float)ScalarOp((double)Inputs[i + k]);
                const int64 Ulp = UlpDistance(Out[k], Want);
                EXPECT_LE(Ulp, 4) << "input " << Inputs[i + k] << " gave " << Out[k] << " not " << Want;
                Worst = Ulp > Worst ? Ulp : Worst;
            }
        }
        return Worst;
    }

    TVector<float> Sweep(float Min, float Max, int32 Count)
    {
        TVector<float> Out;
        for (int32 i = 0; i < Count; ++i)
        {
            Out.Add(Min + (Max - Min) * ((float)i / (float)(Count - 1)));
        }
        return Out;
    }
}

TEST(SIMDInt8, ArithmeticComparesAndConverts)
{
    const VInt8 A(1, -2, 3, -4, 5, -6, 7, -8);
    const VInt8 B = VInt8::Broadcast(3);
    EXPECT_EQ((A + B)[1], 1);
    EXPECT_EQ((A * B)[3], -12);
    EXPECT_EQ(Abs(A)[7], 8);
    EXPECT_EQ(Max(A, B)[4], 5);
    EXPECT_EQ(MoveMask(CmpGt(A, B)), 0b01010000);
    EXPECT_EQ(ShiftRightArithmetic<1>(A)[3], -2);
    EXPECT_EQ(ShiftRightLogical(VInt8::Broadcast(0xF0), VInt8::LaneIndices())[4], 0xF);
    EXPECT_EQ(ToInt(VFloat8::Broadcast(-2.7f))[0], -2);
    EXPECT_EQ(RoundToInt(VFloat8::Broadcast(-2.7f))[0], -3);
    EXPECT_EQ(ToFloat(A)[5], -6.0f);
    EXPECT_EQ(Select(CmpLt(A, VInt8::Zero()), VInt8::Zero(), A)[2], 3);
}

TEST(SIMDInt8, StoreU16ClampsToItsRange)
{
    uint16 Out[8] = {};
    VInt8(0, 1, 65535, 65536, -1, 300, -70000, 1 << 30).StoreU16(Out);
    const uint16 Expected[8] = { 0, 1, 65535, 65535, 0, 300, 0, 65535 };
    for (int32 Lane = 0; Lane < 8; ++Lane)
    {
        EXPECT_EQ(Out[Lane], Expected[Lane]) << Lane;
    }
}

TEST(SIMDInt8, PermuteReordersLanes)
{
    const VFloat8 Values(10, 11, 12, 13, 14, 15, 16, 17);
    const VFloat8 Reversed = Permute(Values, VInt8(7, 6, 5, 4, 3, 2, 1, 0));
    for (int32 Lane = 0; Lane < 8; ++Lane)
    {
        EXPECT_EQ(Reversed[Lane], 17.0f - (float)Lane);
    }
    const VInt8 Broadcast = Permute(VInt8::LaneIndices(), VInt8::Broadcast(5));
    EXPECT_EQ(Broadcast[0], 5);
    EXPECT_EQ(Broadcast[7], 5);
}

// The bound is the ulp count the vector paths stay within against double libm rounded to float.
TEST(SIMDTrig, InverseTrigMatchesLibm)
{
    TVector<float> Wide = Sweep(-200.0f, 200.0f, 80000);
    for (float Tiny : { 1e-30f, -1e-30f, 1e-8f, -3e-6f, 0.41421f, 0.41422f, 2.41421f, 2.41422f, 1e30f, -1e30f, 0.0f, -0.0f })
    {
        Wide.Add(Tiny);
    }
    while (Wide.Num() % 8 != 0)
    {
        Wide.Add(0.5f);
    }
    const int64 AtanUlp = WorstUlp(Wide, [](VFloat8 X) { return Atan(X); }, [](double X) { return std::atan(X); });

    TVector<float> Unit = Sweep(-1.0f, 1.0f, 40000);
    Unit.Add(-1.0f);
    Unit.Add(1.0f);
    Unit.Add(-0.0f);
    Unit.Add(0.99999994f);
    Unit.Add(-0.99999994f);
    while (Unit.Num() % 8 != 0)
    {
        Unit.Add(0.25f);
    }
    const int64 AsinUlp = WorstUlp(Unit, [](VFloat8 X) { return Asin(X); }, [](double X) { return std::asin(X); });
    const int64 AcosUlp = WorstUlp(Unit, [](VFloat8 X) { return Acos(X); }, [](double X) { return std::acos(X); });

    std::printf("worst ulp atan %lld asin %lld acos %lld\n", (long long)AtanUlp, (long long)AsinUlp, (long long)AcosUlp);
}

TEST(SIMDTrig, Atan2MatchesLibmQuadrantsAndSpecialValues)
{
    const float Inf = std::numeric_limits<float>::infinity();
    const float Values[] = { 0.0f, -0.0f, 1.0f, -1.0f, 0.3f, -7.5f, 1e-20f, -1e20f, Inf, -Inf };
    TVector<float> Ys;
    TVector<float> Xs;
    for (float Y : Values)
    {
        for (float X : Values)
        {
            Ys.Add(Y);
            Xs.Add(X);
        }
    }
    for (int32 i = 0; i < 4096; ++i)
    {
        Ys.Add(std::sin((float)i * 0.731f) * (float)(i % 37));
        Xs.Add(std::cos((float)i * 1.313f) * (float)(i % 23));
    }
    while (Ys.Num() % 8 != 0)
    {
        Ys.Add(1.0f);
        Xs.Add(1.0f);
    }

    int64 Worst = 0;
    for (int32 i = 0; i < Ys.Num(); i += 8)
    {
        LUMINA_SIMD_ALIGN32 float Out[8];
        Atan2(VFloat8::Load(Ys.GetData() + i), VFloat8::Load(Xs.GetData() + i)).Store(Out);
        for (int32 k = 0; k < 8; ++k)
        {
            const float Want = (float)std::atan2((double)Ys[i + k], (double)Xs[i + k]);
            const int64 Ulp = UlpDistance(Out[k], Want);
            EXPECT_LE(Ulp, 4) << "atan2(" << Ys[i + k] << ", " << Xs[i + k] << ") gave " << Out[k] << " not " << Want;
            EXPECT_EQ(std::signbit(Out[k]), std::signbit(Want)) << "atan2(" << Ys[i + k] << ", " << Xs[i + k] << ") has the wrong sign";
            Worst = Ulp > Worst ? Ulp : Worst;
        }
    }
    std::printf("worst ulp atan2 %lld\n", (long long)Worst);

    LUMINA_SIMD_ALIGN32 float OutOfRange[8];
    Asin(VFloat8::Broadcast(1.5f)).Store(OutOfRange);
    EXPECT_TRUE(std::isnan(OutOfRange[0]));
}

TEST(SIMDQuat8, InterleavedLoadAndStoreRoundTrip)
{
    FQuat Quats[8];
    for (int32 i = 0; i < 8; ++i)
    {
        Quats[i] = FQuat((float)i + 0.4f, (float)i + 0.1f, (float)i + 0.2f, (float)i + 0.3f);
    }
    const VQuat8 Q = LoadQuat8(Quats);
    for (int32 i = 0; i < 8; ++i)
    {
        EXPECT_EQ(Q.X[i], Quats[i].x);
        EXPECT_EQ(Q.Y[i], Quats[i].y);
        EXPECT_EQ(Q.Z[i], Quats[i].z);
        EXPECT_EQ(Q.W[i], Quats[i].w);
    }

    FQuat Back[8];
    StoreQuat8(Back, Q);
    EXPECT_EQ(std::memcmp(Back, Quats, sizeof(Quats)), 0);
}

TEST(SIMDQuat8, EulerAnglesMatchTheScalarConversions)
{
    for (int32 Batch = 0; Batch < 64; ++Batch)
    {
        FQuat Quats[8];
        for (int32 i = 0; i < 8; ++i)
        {
            const float T = (float)(Batch * 8 + i);
            Quats[i] = Math::Normalize(FQuat(std::cos(T * 0.37f), std::sin(T * 0.91f), std::cos(T * 1.7f), std::sin(T * 0.23f)));
        }
        if (Batch == 0)
        {
            Quats[0] = Math::Normalize(FQuat(1.0f, 1.0f, 0.0f, 0.0f));
            Quats[1] = Math::Normalize(FQuat(1.0f, 0.0f, 1.0f, 0.0f));
        }

        const VQuat8 Q = LoadQuat8(Quats);
        VFloat8 Pitch, Yaw, Roll, YawFirstPitch, YawFirstYaw, YawFirstRoll;
        EulerAngles(Q, Pitch, Yaw, Roll);
        YawFirstEulerAngles(Q, YawFirstPitch, YawFirstYaw, YawFirstRoll);
        for (int32 i = 0; i < 8; ++i)
        {
            const FVector3 Want = Math::EulerAngles(Quats[i]);
            EXPECT_NEAR(Pitch[i], Want.x, 2e-5f);
            EXPECT_NEAR(Yaw[i], Want.y, 2e-5f);
            EXPECT_NEAR(Roll[i], Want.z, 2e-5f);
            const FVector3 WantYawFirst = Math::YawFirstEulerAngles(Quats[i]);
            EXPECT_NEAR(YawFirstPitch[i], WantYawFirst.x, 2e-5f);
            EXPECT_NEAR(YawFirstYaw[i], WantYawFirst.y, 2e-5f);
            EXPECT_NEAR(YawFirstRoll[i], WantYawFirst.z, 2e-5f);
        }
    }
}

TEST(SIMDArrayOps, CompactKept32MatchesScalarCompaction)
{
    uint32 Seed = 12345u;
    auto Next = [&]() { Seed ^= Seed << 13; Seed ^= Seed >> 17; Seed ^= Seed << 5; return Seed; };
    for (int32 Count : { 0, 1, 7, 8, 9, 16, 31, 64, 257, 1000 })
    {
        for (int32 Density : { 0, 13, 50, 87, 100 })
        {
            TVector<uint32> Data((size_t)Count);
            TVector<uint8> Mask((size_t)Count);
            TVector<uint32> Want;
            for (int32 i = 0; i < Count; ++i)
            {
                Data[i] = Next();
                Mask[i] = (int32)(Next() % 100) < Density ? (uint8)(1 + Next() % 255) : 0;
                if (Mask[i] != 0)
                {
                    Want.Add(Data[i]);
                }
            }
            const int32 Kept = CompactKept32(Data.GetData(), Mask.GetData(), Count);
            ASSERT_EQ(Kept, Want.Num()) << Count << " elements at " << Density << "%";
            for (int32 i = 0; i < Kept; ++i)
            {
                ASSERT_EQ(Data[i], Want[i]) << "element " << i << " of " << Count << " at " << Density << "%";
            }
        }
    }
}

TEST(SIMDQuat8, NlerpTakesTheShortArcAndStaysUnit)
{
    FQuat A[8];
    FQuat B[8];
    for (int32 i = 0; i < 8; ++i)
    {
        A[i] = Math::FromAxisAngle(Math::Normalize(FVector3(1.0f, 0.2f * (float)i, 0.4f)), 0.3f * (float)i);
        B[i] = Math::FromAxisAngle(Math::Normalize(FVector3(1.0f, 0.2f * (float)i, 0.4f)), 0.3f * (float)i + 0.1f);
        // The same rotation with its sign flipped, which a blend that ignores the hemisphere sends the long way round.
        B[i] = i % 2 == 0 ? B[i] : B[i] * -1.0f;
    }

    FQuat Out[8];
    StoreQuat8(Out, NlerpShortest(LoadQuat8(A), LoadQuat8(B), VFloat8(0.25f)));
    for (int32 i = 0; i < 8; ++i)
    {
        const FQuat Want = Math::Slerp(A[i], B[i], 0.25f);
        EXPECT_NEAR(std::abs(Math::Dot(Out[i], Want)), 1.0f, 1e-5f) << i;
        EXPECT_NEAR(Math::Dot(Out[i], Out[i]), 1.0f, 1e-5f) << i;
        EXPECT_GT(Math::Dot(Out[i], A[i]), 0.99f) << i;
    }
}

TEST(SIMDQuat8, RotatingEightVectorsMatchesTheScalarQuaternion)
{
    const FQuat Turn = Math::Normalize(FQuat(0.4f, -0.2f, 0.7f, 0.5f));
    const VVector8 Vectors{ VFloat8(1, 0, 0, -3, 4, 0.5f, -7, 100), VFloat8(0, 1, 0, 2, -5, 0.25f, 8, -200), VFloat8(0, 0, 1, 9, 6, -0.75f, 0, 300) };

    alignas(32) float In[3][8], Out[3][8];
    Vectors.X.StoreAligned(In[0]);
    Vectors.Y.StoreAligned(In[1]);
    Vectors.Z.StoreAligned(In[2]);
    const VVector8 Turned = Rotate(BroadcastQuat8(Turn), Vectors);
    Turned.X.StoreAligned(Out[0]);
    Turned.Y.StoreAligned(Out[1]);
    Turned.Z.StoreAligned(Out[2]);

    for (int32 Lane = 0; Lane < 8; ++Lane)
    {
        const FVector3 Vector(In[0][Lane], In[1][Lane], In[2][Lane]);
        const FVector3 Expected = Turn * Vector;
        const float Tolerance = 1e-6f * (1.0f + Math::Length(Vector));
        EXPECT_NEAR(Out[0][Lane], Expected.x, Tolerance) << "lane " << Lane;
        EXPECT_NEAR(Out[1][Lane], Expected.y, Tolerance) << "lane " << Lane;
        EXPECT_NEAR(Out[2][Lane], Expected.z, Tolerance) << "lane " << Lane;
    }
}
