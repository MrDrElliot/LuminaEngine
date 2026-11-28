#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>

#include "Containers/Algorithm.h"
#include "Containers/Vector.h"
#include "Core/Math/Quat/Quat.h"
#include "Core/Math/SIMD/SIMD.h"
#include "Platform/Time/PlatformTime.h"

// Run with ./LuminaBuild.bat Test Runtime -Benchmarks -Filter="SIMDMathBench.*".

using namespace Lumina;

namespace
{
    constexpr int32 kElements = 1 << 17;
    constexpr int32 kRuns = 15;

    // Fastest of kRuns, since a single pass carries scheduler noise.
    template<typename TBody>
    double BestMs(TBody&& Body)
    {
        double Best = 1e30;
        for (int32 Run = 0; Run < kRuns; ++Run)
        {
            PlatformTime::FStopwatch Watch;
            Body();
            Best = Math::Min(Best, Watch.ElapsedMilliseconds());
        }
        return Best;
    }

    TVector<FQuat> MakeQuats()
    {
        TVector<FQuat> Quats((size_t)kElements);
        for (int32 i = 0; i < kElements; ++i)
        {
            const float T = (float)i;
            Quats[i] = Math::Normalize(FQuat(std::cos(T * 0.37f), std::sin(T * 0.91f), std::cos(T * 1.7f), std::sin(T * 0.23f)));
        }
        return Quats;
    }
}

TEST(SIMDMathBench, EulerAnglesAndCompaction)
{
    const TVector<FQuat> Quats = MakeQuats();
    TVector<float> Pitch((size_t)kElements), Yaw((size_t)kElements), Roll((size_t)kElements);

    const double ScalarEuler = BestMs([&]
    {
        for (int32 i = 0; i < kElements; ++i)
        {
            const FVector3 E = Math::EulerAngles(Quats[i]);
            Pitch[i] = E.x;
            Yaw[i] = E.y;
            Roll[i] = E.z;
        }
    });
    const double VectorEuler = BestMs([&]
    {
        for (int32 i = 0; i < kElements; i += 8)
        {
            SIMD::VFloat8 P, Y, R;
            SIMD::EulerAngles(SIMD::LoadQuat8(Quats.GetData() + i), P, Y, R);
            P.Store(Pitch.GetData() + i);
            Y.Store(Yaw.GetData() + i);
            R.Store(Roll.GetData() + i);
        }
    });

    TVector<uint8> Keep((size_t)kElements);
    uint32 Seed = 99u;
    for (int32 i = 0; i < kElements; ++i)
    {
        Seed ^= Seed << 13; Seed ^= Seed >> 17; Seed ^= Seed << 5;
        Keep[i] = (Seed & 1u) ? 1 : 0;
    }
    TVector<float> Source = Pitch;
    TVector<float> Work((size_t)kElements);
    int32 ScalarKept = 0;
    int32 VectorKept = 0;
    const double ScalarCompact = BestMs([&]
    {
        Algo::Copy(Source, Work.begin());
        int32 Out = 0;
        for (int32 i = 0; i < kElements; ++i)
        {
            if (Keep[i] != 0)
            {
                Work[Out++] = Work[i];
            }
        }
        ScalarKept = Out;
    });
    const double VectorCompact = BestMs([&]
    {
        Algo::Copy(Source, Work.begin());
        VectorKept = SIMD::CompactKept32(Work.GetData(), Keep.GetData(), kElements);
    });
    EXPECT_EQ(ScalarKept, VectorKept);

    std::printf("\n[simd %d elements, best of %d]\n", kElements, kRuns);
    std::printf("  euler angles  scalar %.3f ms  vector %.3f ms  (%.1fx)\n", ScalarEuler, VectorEuler, ScalarEuler / VectorEuler);
    std::printf("  compaction    scalar %.3f ms  vector %.3f ms  (%.1fx), a random half kept, both including the same copy in\n",
        ScalarCompact, VectorCompact, ScalarCompact / VectorCompact);
    std::fflush(stdout);
}
