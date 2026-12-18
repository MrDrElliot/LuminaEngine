#include <gtest/gtest.h>

#include "Animation/RootMotion.h"

using namespace Lumina;

namespace
{
    constexpr float kPinTolerance = 1e-4f;

    float AngleBetween(const FQuat& A, const FQuat& B)
    {
        return 2.0f * std::acos(Math::Min(std::abs(Math::Dot(A, B)), 1.0f));
    }
}

TEST(RootMotionPin, ABodyRootKeepsItsBindHeadingUnderAClipFromATurnedBody)
{
    const FVector3 BindT(0.0f, 1.0f, 0.0f);
    const FQuat    BindR = Math::AngleAxis(Math::Radians(90.0f), FVector3(1.0f, 0.0f, 0.0f));
    const FQuat    Turn  = Math::AngleAxis(Math::Radians(100.0f), FVector3(0.0f, 1.0f, 0.0f));

    FVector3 T(0.4f, 0.6f, -0.3f);
    FQuat    R = Turn * BindR;
    RootMotion::PinBodyRoot(BindT, BindR, T, R);

    EXPECT_NEAR(AngleBetween(R, BindR), 0.0f, kPinTolerance);
    EXPECT_NEAR(T.x, BindT.x, kPinTolerance);
    EXPECT_NEAR(T.y, 0.6f, kPinTolerance);
    EXPECT_NEAR(T.z, BindT.z, kPinTolerance);
}

TEST(RootMotionPin, ABodyRootKeepsTheClipsLean)
{
    const FQuat BindR = Math::AngleAxis(Math::Radians(90.0f), FVector3(1.0f, 0.0f, 0.0f));
    const FQuat Lean  = Math::AngleAxis(Math::Radians(20.0f), FVector3(1.0f, 0.0f, 0.0f));

    FVector3 T(0.0f, 1.0f, 0.0f);
    FQuat    R = Lean * BindR;
    RootMotion::PinBodyRoot(FVector3(0.0f, 1.0f, 0.0f), BindR, T, R);

    EXPECT_NEAR(AngleBetween(R, Lean * BindR), 0.0f, kPinTolerance);
}
