#include <gtest/gtest.h>

#include "World/Entity/Components/CameraComponent.h"

using namespace Lumina;

TEST(CameraForeground, APointInTheForegroundIsSeenWhereTheWorldHasIt)
{
    SCameraComponent Lens;
    Lens.FOV = 90.0f;
    Lens.ForegroundFOV = 60.0f;
    const FTransform Eye(FVector3(3.0f, 2.0f, -1.0f));
    const FVector3 Seen = Eye.InverseTransformPosition(Lens.ForegroundToWorld(Eye, Eye.TransformPosition(FVector3(2.0f, 0.5f, 4.0f))));
    EXPECT_FLOAT_EQ(Seen.z, 4.0f);
    const float Foreground = 2.0f / (4.0f * Math::Tan(Math::Radians(60.0f) * 0.5f));
    const float World = Seen.x / (Seen.z * Math::Tan(Math::Radians(90.0f) * 0.5f));
    EXPECT_NEAR(World, Foreground, 1e-5f);

    Lens.ForegroundFOV = 0.0f;
    EXPECT_EQ(Lens.ForegroundToWorld(Eye, FVector3(1.0f, 2.0f, 3.0f)), FVector3(1.0f, 2.0f, 3.0f)) << "no lens of its own changes nothing";
}
