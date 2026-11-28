#include "Core/Math/Transform.h"
#include "Core/Math/SIMD/VQuat1.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/TransformInterpolationComponent.h"
#include "World/ECS/Registry.h"
#include "World/Entity/TransformUtils.h"
#include <gtest/gtest.h>

TEST(TransformTests, DefaultTransformIsIdentity)
{
    Lumina::FTransform Transform{};

    EXPECT_FLOAT_EQ(Transform.GetLocation().x, 0.0f);
    EXPECT_FLOAT_EQ(Transform.GetLocation().y, 0.0f);
    EXPECT_FLOAT_EQ(Transform.GetLocation().z, 0.0f);

    EXPECT_FLOAT_EQ(Transform.GetScale().x, 1.0f);
    EXPECT_FLOAT_EQ(Transform.GetScale().y, 1.0f);
    EXPECT_FLOAT_EQ(Transform.GetScale().z, 1.0f);
}

// The single-quat SSE kernels must match the scalar FQuat math lane for lane.
TEST(SIMDQuat, MatchesScalarQuat)
{
    using namespace Lumina;

    auto MakeQ = [](float Deg, FVector3 Axis)
    {
        return Math::FromAxisAngle(Math::Normalize(Axis), Math::Radians(Deg));
    };

    const FQuat Qs[] = {
        MakeQ(37.0f,  FVector3(0.2f, 1.0f, 0.3f)),
        MakeQ(-64.0f, FVector3(1.0f, 0.1f, -0.5f)),
        MakeQ(180.0f, FVector3(0.0f, 0.0f, 1.0f)),
        FQuat(1.0f, 0.0f, 0.0f, 0.0f), // identity (w,x,y,z ctor)
    };
    const FVector3 Vs[] = { {1.5f, -2.0f, 0.7f}, {0.0f, 0.0f, 1.0f}, {-3.0f, 4.0f, 0.0f} };

    auto Extract = [](SIMD::VFloat4 V)
    {
        alignas(16) float B[4];
        V.StoreAligned(B);
        return FQuat(B[3], B[0], B[1], B[2]); // (w,x,y,z) ctor; lanes are x,y,z,w
    };

    for (const FQuat& A : Qs)
    {
        for (const FQuat& Bq : Qs)
        {
            // Hamilton product.
            const FQuat Ref  = A * Bq;
            const FQuat Simd = Extract(SIMD::QuatMul(SIMD::LoadQuat(A), SIMD::LoadQuat(Bq)));
            EXPECT_NEAR(Simd.x, Ref.x, 1e-5f);
            EXPECT_NEAR(Simd.y, Ref.y, 1e-5f);
            EXPECT_NEAR(Simd.z, Ref.z, 1e-5f);
            EXPECT_NEAR(Simd.w, Ref.w, 1e-5f);
        }

        // Conjugate.
        const FQuat ConjRef  = Math::Conjugate(A);
        const FQuat ConjSimd = Extract(SIMD::QuatConjugate(SIMD::LoadQuat(A)));
        EXPECT_NEAR(ConjSimd.x, ConjRef.x, 1e-5f);
        EXPECT_NEAR(ConjSimd.w, ConjRef.w, 1e-5f);

        // Rotate a vector.
        for (const FVector3& V : Vs)
        {
            const FVector3 Ref = A * V; // FQuat * FVector3 rotate
            alignas(16) float B[4];
            SIMD::QuatRotate(SIMD::LoadQuat(A), SIMD::VFloat4(V.x, V.y, V.z, 0.0f)).StoreAligned(B);
            EXPECT_NEAR(B[0], Ref.x, 1e-5f);
            EXPECT_NEAR(B[1], Ref.y, 1e-5f);
            EXPECT_NEAR(B[2], Ref.z, 1e-5f);
        }

        // Axis-angle quat (the in-register AddYaw/Pitch/Roll core) must match scalar Math::AngleAxis.
        for (const FVector3& V : Vs)
        {
            const FVector3 Axis = Math::Normalize(V);
            const FQuat RefQ  = Math::AngleAxis(0.6f, Axis);
            const FQuat SimdQ = Extract(SIMD::QuatAngleAxis(SIMD::VFloat4(Axis.x, Axis.y, Axis.z, 0.0f), 0.6f));
            EXPECT_NEAR(SimdQ.x, RefQ.x, 1e-5f);
            EXPECT_NEAR(SimdQ.y, RefQ.y, 1e-5f);
            EXPECT_NEAR(SimdQ.z, RefQ.z, 1e-5f);
            EXPECT_NEAR(SimdQ.w, RefQ.w, 1e-5f);
        }

        // Quat -> rotation-matrix columns must match scalar ToMatrix3 (the SIMD core of GetMatrix).
        {
            const FMatrix3 RefM = Math::ToMatrix3(A);
            SIMD::VFloat4 C0, C1, C2;
            SIMD::QuatToColumns(SIMD::LoadQuat(A), C0, C1, C2);
            alignas(16) float Cb[3][4];
            C0.StoreAligned(Cb[0]); C1.StoreAligned(Cb[1]); C2.StoreAligned(Cb[2]);
            for (int Col = 0; Col < 3; ++Col)
            {
                for (int Row = 0; Row < 3; ++Row)
                {
                    EXPECT_NEAR(Cb[Col][Row], RefM[Col][Row], 1e-5f);
                }
                EXPECT_NEAR(Cb[Col][3], 0.0f, 1e-6f); // w lane padded to 0
            }
        }
    }
}

// The point helpers agree with the matrix and with each other's inverses under rotation and non-uniform scale.
TEST(TransformTests, PointHelpersMatchTheMatrixAndInvert)
{
    using namespace Lumina;
    FTransform T;
    T.SetLocation(FVector3(3.0f, -2.0f, 7.5f));
    T.SetRotation(Math::Normalize(FQuat(0.8f, 0.3f, -0.4f, 0.2f)));
    T.SetScale(FVector3(2.0f, 0.5f, 1.5f));
    const FMatrix4 M = T.GetMatrix();

    for (const FVector3& P : { FVector3(1.0f, 2.0f, 3.0f), FVector3(-4.0f, 0.25f, 9.0f), FVector3(0.0f) })
    {
        const FVector3 ViaMatrix = FVector3(M * FVector4(P, 1.0f));
        const FVector3 Position = T.TransformPosition(P);
        EXPECT_NEAR(Math::Length(Position - ViaMatrix), 0.0f, 1e-4f);
        EXPECT_NEAR(Math::Length(T.TransformVector(P) - FVector3(M * FVector4(P, 0.0f))), 0.0f, 1e-4f);
        EXPECT_NEAR(Math::Length(T.TransformDirection(P) - Math::Rotate(T.GetRotation(), P)), 0.0f, 1e-4f);

        EXPECT_NEAR(Math::Length(T.InverseTransformPosition(Position) - P), 0.0f, 1e-4f);
        EXPECT_NEAR(Math::Length(T.InverseTransformVector(T.TransformVector(P)) - P), 0.0f, 1e-4f);
        EXPECT_NEAR(Math::Length(T.InverseTransformDirection(T.TransformDirection(P)) - P), 0.0f, 1e-4f);
    }

    FTransform Parent;
    Parent.SetLocation(FVector3(-1.0f, 4.0f, 2.0f));
    Parent.SetRotation(Math::Normalize(FQuat(0.5f, -0.5f, 0.5f, 0.5f)));
    Parent.SetScale(FVector3(3.0f, 0.75f, 1.25f));
    const FTransform Relative = T.GetRelativeTo(Parent);
    const FTransform Back = Parent * Relative;
    EXPECT_NEAR(Math::Length(Back.GetLocation() - T.GetLocation()), 0.0f, 1e-4f);
    EXPECT_NEAR(Math::Length(Back.GetScale() - T.GetScale()), 0.0f, 1e-5f);
    EXPECT_TRUE(Math::IsSameRotation(Back.GetRotation(), T.GetRotation(), 1e-5f));
    EXPECT_TRUE(Math::IsSameRotation(Parent.TransformRotation(Parent.InverseTransformRotation(T.GetRotation())), T.GetRotation(), 1e-5f));
}

// The component's world-space wrappers read the same pose the FTransform helpers do.
TEST(TransformTests, ComponentWrappersMatchTheTransformHelpers)
{
    using namespace Lumina;
    SGlobalTransformComponent Component;
    Component.Transform.SetLocation(FVector3(1.0f, 2.0f, 3.0f));
    Component.Transform.SetRotation(Math::Normalize(FQuat(0.6f, -0.2f, 0.5f, 0.1f)));
    Component.Transform.SetScale(FVector3(1.5f, 2.0f, 0.5f));
    const FTransform& World = Component.Transform;

    const FVector3 P(0.5f, -2.0f, 4.0f);
    EXPECT_EQ(Component.TransformPosition(P), World.TransformPosition(P));
    EXPECT_EQ(Component.TransformVector(P), World.TransformVector(P));
    EXPECT_EQ(Component.TransformDirection(P), World.TransformDirection(P));
    EXPECT_EQ(Component.InverseTransformPosition(P), World.InverseTransformPosition(P));
    EXPECT_EQ(Component.InverseTransformVector(P), World.InverseTransformVector(P));
    EXPECT_EQ(Component.InverseTransformDirection(P), World.InverseTransformDirection(P));
    EXPECT_EQ(Component.GetForward(), World.GetForward());
    EXPECT_TRUE(Math::IsSameRotation(Component.InverseTransformRotation(Component.TransformRotation(FQuat::Identity())), FQuat::Identity(), 1e-6f));
}

// Bevy's transform interpolation, eased between the last two fixed poses and restored before the next steps.
TEST(TransformInterpolation, EasesBetweenFixedPosesAndRestoresTheLastOne)
{
    using namespace Lumina;
    ECS::FRegistry Registry{};
    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<STransformComponent>(Entity);
    Registry.Emplace<STransformInterpolationComponent>(Entity);
    ECS::Utils::RecordInterpolatedTransforms(Registry);

    // What a FixedUpdate step moving the entity leaves behind.
    Registry.Get<STransformComponent>(Entity).SetLocalLocation(FVector3(4.0f, 0.0f, 0.0f));
    ECS::Utils::RecordInterpolatedTransforms(Registry);

    ECS::Utils::EaseInterpolatedTransforms(Registry, 0.25f);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocalLocation().x, 1.0f);

    ECS::Utils::RestoreInterpolatedTransforms(Registry);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocalLocation().x, 4.0f);
}

// A write since the last ease is a teleport, so the restore leaves it and the easing starts over from there.
TEST(TransformInterpolation, AWriteBetweenFramesIsATeleport)
{
    using namespace Lumina;
    ECS::FRegistry Registry{};
    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<STransformComponent>(Entity);
    Registry.Emplace<STransformInterpolationComponent>(Entity);
    ECS::Utils::RecordInterpolatedTransforms(Registry);
    Registry.Get<STransformComponent>(Entity).SetLocalLocation(FVector3(4.0f, 0.0f, 0.0f));
    ECS::Utils::RecordInterpolatedTransforms(Registry);
    ECS::Utils::EaseInterpolatedTransforms(Registry, 0.5f);

    // A later stage's propagation moves the clock on before gameplay places the entity.
    ECS::Utils::PropagateTransforms(Registry);
    Registry.Get<STransformComponent>(Entity).SetLocalLocation(FVector3(-9.0f, 0.0f, 0.0f));

    ECS::Utils::RestoreInterpolatedTransforms(Registry);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocalLocation().x, -9.0f);

    ECS::Utils::RecordInterpolatedTransforms(Registry);
    ECS::Utils::EaseInterpolatedTransforms(Registry, 0.5f);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocalLocation().x, -9.0f) << "the easing must restart from the teleport, not blend across it";
}
