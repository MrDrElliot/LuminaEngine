#include "Core/Math/Transform.h"
#include "Core/Math/SIMD/VQuat1.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/TransformInterpolationComponent.h"
#include "World/ECS/Registry.h"
#include "World/Entity/TransformBatch.h"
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
    Registry.Get<STransformComponent>(Entity).SetLocation(FVector3(4.0f, 0.0f, 0.0f));
    ECS::Utils::RecordInterpolatedTransforms(Registry);

    ECS::Utils::EaseInterpolatedTransforms(Registry, 0.25f);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocation().x, 1.0f);

    ECS::Utils::RestoreInterpolatedTransforms(Registry);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocation().x, 4.0f);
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
    Registry.Get<STransformComponent>(Entity).SetLocation(FVector3(4.0f, 0.0f, 0.0f));
    ECS::Utils::RecordInterpolatedTransforms(Registry);
    ECS::Utils::EaseInterpolatedTransforms(Registry, 0.5f);

    // A later stage's propagation moves the clock on before gameplay places the entity.
    ECS::Utils::PropagateTransforms(Registry);
    Registry.Get<STransformComponent>(Entity).SetLocation(FVector3(-9.0f, 0.0f, 0.0f));

    ECS::Utils::RestoreInterpolatedTransforms(Registry);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocation().x, -9.0f);

    ECS::Utils::RecordInterpolatedTransforms(Registry);
    ECS::Utils::EaseInterpolatedTransforms(Registry, 0.5f);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocation().x, -9.0f) << "the easing must restart from the teleport, not blend across it";
}

namespace
{
    using namespace Lumina;

    void MakeSpreadTransforms(ECS::FRegistry& Registry, TVector<ECS::FEntity>& Out, uint32 Count)
    {
        for (uint32 i = 0; i < Count; ++i)
        {
            FTransform T(FVector3((float)i, (float)i * 0.5f, -(float)i));
            T.SetRotation(Math::AngleAxis(0.01f * (float)i, FVector3(0.0f, 1.0f, 0.0f)));
            T.SetScale(FVector3(1.0f + (float)(i % 3)));
            Out.Add(Registry.Create());
            Registry.Emplace<STransformComponent>(Out.Last(), T);
        }
        ECS::Utils::PropagateTransforms(Registry);
    }
}

// Every size around the batch width, and one that spans payload pages and worker chunks, from an unaligned start.
TEST(TransformBatch, UpdatesExactlyTheRangeItIsGiven)
{
    for (const uint32 Count : { 1u, 7u, 8u, 9u, 23u, 1025u, 20'000u })
    {
        for (const uint32 Begin : { 0u, 3u })
        {
            ECS::FRegistry Registry{};
            TVector<ECS::FEntity> Entities;
            MakeSpreadTransforms(Registry, Entities, Count);
            const auto Storage = Registry.GetStorage<STransformComponent>();
            const uint32 End = Count > 8 ? Count - 2 : Count;
            const uint32 Since = ECS::FSparseSet::AdvanceChangeTick();

            TVector<FTransform> Expected;
            TVector<float> Lift;
            for (uint32 i = 0; i < Count; ++i)
            {
                FTransform T = Storage.Read(Entities[i]).Transform;
                Lift.Add(1.0f + (float)i);
                if (i >= Begin && i < End)
                {
                    T.Translate(FVector3(0.0f, Lift[i], 0.0f));
                    T.SetScale(T.GetScale() * 2.0f);
                }
                Expected.Add(T);
            }

            ECS::Utils::UpdateTransforms(Registry, Begin, End, [&](SIMD::VTransform8& T, const ECS::Utils::FTransformLanes& Lanes)
            {
                T.Location.Y += Lanes.Load(Lift.GetData());
                T.Scale = T.Scale * SIMD::VFloat8(2.0f);
            });

            for (uint32 i = 0; i < Count; ++i)
            {
                EXPECT_TRUE(Storage.Read(Entities[i]).Transform == Expected[i]) << "row " << i << " of " << Count << " from " << Begin;
                EXPECT_EQ(Storage.GetSet()->HasChangedSince(Entities[i], Since), i >= Begin && i < End) << "row " << i << " of " << Count;
            }
        }
    }
}

TEST(TransformBatch, StampsOnlyRowsWhoseValueChanged)
{
    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Entities;
    MakeSpreadTransforms(Registry, Entities, 100);
    const auto Storage = Registry.GetStorage<STransformComponent>();
    const uint32 Since = ECS::FSparseSet::AdvanceChangeTick();

    ECS::Utils::UpdateTransforms(Registry, 0, 100, [](SIMD::VPose8&, const ECS::Utils::FTransformLanes&) {});
    EXPECT_FALSE(Storage.GetSet()->HasAnyChangeSince(Since));
    EXPECT_FALSE(ECS::Utils::HasUnpropagatedTransforms(Registry));

    TVector<float> Lift;
    for (uint32 i = 0; i < 100; ++i)
    {
        Lift.Add(i % 3 == 0 ? 5.0f : 0.0f);
    }
    ECS::Utils::UpdateTransforms(Registry, 0, 100, [&](SIMD::VPose8& Pose, const ECS::Utils::FTransformLanes& Lanes) { Pose.Location.Y += Lanes.Load(Lift.GetData()); });
    for (uint32 i = 0; i < 100; ++i)
    {
        EXPECT_EQ(Storage.GetSet()->HasChangedSince(Entities[i], Since), i % 3 == 0) << i;
    }
}

// Items in an order of their own, some skipped, the way a physics step hands over its moved bodies.
TEST(TransformBatch, ScatteredItemsReachTheirRowsAndTheirChildren)
{
    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Entities;
    MakeSpreadTransforms(Registry, Entities, 300);
    const auto Storage = Registry.GetStorage<STransformComponent>();
    const ECS::FEntity Child = Registry.Create();
    Registry.Emplace<STransformComponent>(Child).SetLocation(FVector3(0.0f, 1.0f, 0.0f));
    Registry.AttachChild(Child, Entities[299]);
    ECS::Utils::PropagateTransforms(Registry);

    TVector<ECS::FEntity> Items;
    TVector<float> Height;
    for (int32 i = 299; i >= 0; --i)
    {
        Items.Add(Entities[i]);
        Height.Add(1000.0f + (float)i);
    }
    const auto RowOf = [&](uint32 Item) { return Item % 5 == 1 ? ECS::FSparseSet::InvalidDenseIndex : Storage.GetSet()->FindLiveDense(Items[Item]); };
    ECS::Utils::UpdateTransforms(Registry, 0, 300, RowOf, [&](SIMD::VPose8& Pose, const ECS::Utils::FTransformLanes& Lanes) { Pose.Location.Y = Lanes.Load(Height.GetData()); });

    for (uint32 Item = 0; Item < 300; ++Item)
    {
        const uint32 i = 299 - Item;
        const FTransform& T = Storage.Read(Items[Item]).Transform;
        EXPECT_EQ(T.GetLocation().y, Item % 5 == 1 ? (float)i * 0.5f : 1000.0f + (float)i) << Item;
        EXPECT_EQ(T.GetLocation().x, (float)i) << Item;
        EXPECT_EQ(T.GetScale().x, 1.0f + (float)(i % 3)) << Item;
    }

    ECS::Utils::PropagateTransforms(Registry);
    const FVector3 Expected = Storage.Read(Entities[299]).Transform.TransformPosition(FVector3(0.0f, 1.0f, 0.0f));
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(Child).GetLocation().y, Expected.y);
}

namespace
{
    enum class ETreeShape : uint8 { Forest, OneWideTree, Chains };

    struct FPropagationCase
    {
        ETreeShape Shape;
        uint32     Count;
        uint32     MovesPerPass;
    };
}

class TransformPropagation : public ::testing::TestWithParam<FPropagationCase> {};

// Against a plain top-down recompute, bit for bit, with nested moves and linked entities that hold no transform.
TEST_P(TransformPropagation, MatchesARecomputeOfEveryChain)
{
    const FPropagationCase& Case = GetParam();
    uint32 Seed = 0x2545F491u;
    const auto Random = [&](uint32 Limit)
    {
        Seed ^= Seed << 13; Seed ^= Seed >> 17; Seed ^= Seed << 5;
        return Seed % Limit;
    };
    const auto RandomTransform = [&]
    {
        FTransform T(FVector3((float)Random(64) - 32.0f, (float)Random(64) * 0.25f, (float)Random(64)));
        T.SetRotation(Math::AngleAxis(0.1f * (float)Random(60), Math::Normalize(FVector3(1.0f + (float)Random(4), (float)Random(4), 0.5f))));
        T.SetScale(FVector3(0.5f + 0.25f * (float)Random(5)));
        return T;
    };

    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Entities;
    TVector<int32> Parents;
    for (uint32 i = 0; i < Case.Count; ++i)
    {
        const ECS::FEntity Entity = Registry.Create();
        int32 Parent = -1;
        switch (Case.Shape)
        {
        case ETreeShape::Forest:      Parent = i > 0 && Random(4) != 0 ? (int32)(i - 1 - Random(Math::Min(i, 40u))) : -1; break;
        case ETreeShape::OneWideTree: Parent = i == 0 ? -1 : Random(3) != 0 ? 0 : (int32)Random(i); break;
        case ETreeShape::Chains:      Parent = i % 300 == 0 ? -1 : (int32)i - 1; break;
        }
        if (i == 0 || Random(50) != 0)
        {
            Registry.Emplace<STransformComponent>(Entity, RandomTransform());
        }
        if (Parent >= 0)
        {
            Registry.AttachChild(Entity, Entities[Parent]);
        }
        Entities.Add(Entity);
        Parents.Add(Parent);
    }

    const auto Locals  = Registry.GetStorage<STransformComponent>();
    const auto Globals = Registry.GetStorage<SGlobalTransformComponent>();
    TVector<FTransform> Previous;
    Previous.SetNum((int32)Case.Count);
    ECS::Utils::PropagateTransforms(Registry);

    for (int32 Pass = 0; Pass < 6; ++Pass)
    {
        const uint32 Since = ECS::FSparseSet::AdvanceChangeTick();
        if (Pass > 0)
        {
            // The last pass moves only the first root, whose whole tree has to follow.
            const uint32 Moves = Pass == 5 ? 1u : Case.MovesPerPass;
            for (uint32 Move = 0; Move < Moves; ++Move)
            {
                const ECS::FEntity Entity = Entities[Pass == 5 ? 0 : (int32)Random(Case.Count)];
                if (Locals.Contains(Entity))
                {
                    Locals.Get(Entity).Transform = RandomTransform();
                }
            }
            ECS::Utils::PropagateTransforms(Registry);
        }

        TVector<FTransform> Expected;
        uint32 NumWrong = 0;
        uint32 NumMisstamped = 0;
        for (uint32 i = 0; i < Case.Count; ++i)
        {
            const bool bHeld = Locals.Contains(Entities[i]);
            const bool bUnderTransform = Parents[i] >= 0 && Locals.Contains(Entities[Parents[i]]);
            const FTransform Local = bHeld ? Locals.Read(Entities[i]).Transform : FTransform();
            Expected.Add(bUnderTransform ? Expected[Parents[i]] * Local : Local);
            if (bHeld)
            {
                NumWrong += Globals.Read(Entities[i]).Transform == Expected[i] ? 0u : 1u;
                NumMisstamped += Pass > 0 && Globals.GetSet()->HasChangedSince(Entities[i], Since) != (Expected[i] != Previous[i]) ? 1u : 0u;
            }
        }
        EXPECT_EQ(NumWrong, 0u) << "pass " << Pass;
        EXPECT_EQ(NumMisstamped, 0u) << "pass " << Pass;
        Previous = Expected;
    }
}

// The pass number behind the moved marks is one byte, so it wraps while marks from its last use are still around.
TEST(TransformPropagationMarks, StaysCorrectAsThePassNumberWraps)
{
    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Entities;
    MakeSpreadTransforms(Registry, Entities, 200);
    for (uint32 i = 1; i < 200; ++i)
    {
        Registry.AttachChild(Entities[i], Entities[i - i % 2 - (i % 2 == 0 ? 2 : 0)]);
    }
    ECS::Utils::PropagateTransforms(Registry);

    const auto Locals  = Registry.GetStorage<STransformComponent>();
    const auto Globals = Registry.GetStorage<SGlobalTransformComponent>();
    for (uint32 Pass = 0; Pass < 600; ++Pass)
    {
        const uint32 Since = ECS::FSparseSet::AdvanceChangeTick();
        const ECS::FEntity Leaf = Entities[(Pass % 100) * 2 + 1];
        Locals.Get(Leaf).SetLocation(FVector3((float)Pass, 1.0f, 0.0f));
        ECS::Utils::PropagateTransforms(Registry);

        const FTransform& Parent = Globals.Read(Registry.GetHierarchy().GetParent(Leaf)).Transform;
        ASSERT_TRUE(Globals.Read(Leaf).Transform == Parent * Locals.Read(Leaf).Transform) << Pass;
        TVector<ECS::FEntity> Stamped;
        Globals.GetSet()->CollectChangedSince(Since, Stamped);
        ASSERT_EQ(Stamped.Num(), 1) << Pass;
    }
}

INSTANTIATE_TEST_SUITE_P(Shapes, TransformPropagation, ::testing::Values(
    FPropagationCase{ ETreeShape::Forest, 700, 40 },
    FPropagationCase{ ETreeShape::Forest, 20'000, 25 },
    FPropagationCase{ ETreeShape::Forest, 20'000, 9'000 },
    FPropagationCase{ ETreeShape::OneWideTree, 20'000, 25 },
    FPropagationCase{ ETreeShape::OneWideTree, 20'000, 9'000 },
    FPropagationCase{ ETreeShape::Chains, 9'000, 25 },
    FPropagationCase{ ETreeShape::Chains, 9'000, 4'000 }));
