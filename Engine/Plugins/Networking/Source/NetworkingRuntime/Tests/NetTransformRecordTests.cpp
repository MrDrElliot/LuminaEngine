#include <gtest/gtest.h>
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Net/NetInterpolation.h"

#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "Core/Serialization/NetArchive.h"
#include "Net/NetWorldState.h"
#include "Net/NetworkSystemInternal.h"
#include "Systems/NetworkSystem.h"

using namespace Lumina;
using namespace Lumina::NetworkSystemInternal;

namespace
{
    constexpr uint32 Guid = NetGUID_DynamicStart + 1;

    FNetInterpSample RoundTrip(const FTransformSendRecord& Record)
    {
        ECS::FRegistry Registry;
        FNetWorldState& State = Registry.Ctx().Emplace<FNetWorldState>();
        const ECS::FEntity Entity = Registry.Create();
        Registry.Emplace<STransformComponent>(Entity);
        State.GuidTable.Register(SNetGUID{ Guid }, Entity);

        TVector<uint8> Buffer;
        FNetArchive Writer(Buffer);
        WriteTransformRecord(Writer, Record, FVector3(0.0f));

        FNetArchive Reader(Buffer.GetData(), static_cast<SIZE_T>(Buffer.Num()));
        EXPECT_TRUE(ReadTransformIntoRing(Registry, State, Reader, 1.0, false, 0, FVector3(0.0f)));
        const FNetInterpolation* Remote = Registry.TryGet<ECS::Read<FNetInterpolation>>(Entity);
        return Remote != nullptr && Remote->Ring.Count == 1 ? Remote->Ring.Newest() : FNetInterpSample();
    }

    FTransformSendRecord MakeRecord(ENetLODTier Tier, const FQuat& Rot)
    {
        FTransformSendRecord Record;
        Record.Guid = Guid;
        Record.Tier = Tier;
        Record.Pos  = FVector3(3.0f, 1.0f, -2.0f);
        Record.Rot  = Rot;
        return Record;
    }

    FQuat RoundTrip(ENetLODTier Tier, const FQuat& Rot)
    {
        return RoundTrip(MakeRecord(Tier, Rot)).Rot;
    }

    FQuat YawQuat(float Degrees)
    {
        return Math::FromAxisAngle(FVector3(0.0f, 1.0f, 0.0f), Math::Radians(Degrees));
    }
}

TEST(NetTransformRecord, AFarRecordKeepsTheHeadingAroundTheWholeCircle)
{
    constexpr float FarYawStepDegrees = 360.0f / 256.0f;
    for (const float Degrees : { -170.0f, -135.0f, -90.0f, 0.0f, 45.0f, 135.0f, 170.0f })
    {
        const float Decoded = Math::Degrees(Math::YawFirstEulerAngles(RoundTrip(ENetLODTier::Far, YawQuat(Degrees))).y);
        const float Error = std::fmod(Decoded - Degrees + 540.0f, 360.0f) - 180.0f;
        EXPECT_LE(Math::Abs(Error), FarYawStepDegrees) << "yaw " << Degrees << " decoded as " << Decoded;
    }
}

TEST(NetTransformRecord, NearAndMidRecordsRoundTripYawOnlyAndFullRotations)
{
    const FQuat Tilted = Math::FromAxisAngle(Math::Normalize(FVector3(1.0f, 2.0f, -0.5f)), 2.3f);
    for (const ENetLODTier Tier : { ENetLODTier::Near, ENetLODTier::Mid })
    {
        for (const FQuat& Rot : { YawQuat(135.0f), YawQuat(-135.0f), Tilted })
        {
            EXPECT_TRUE(Math::IsSameRotation(RoundTrip(Tier, Rot), Rot, 1.0e-4f)) << "tier " << static_cast<int>(Tier);
        }
    }
}

TEST(NetTransformRecord, ACharacterRecordCarriesItsMoveStateIntoTheRing)
{
    FTransformSendRecord Record = MakeRecord(ENetLODTier::Near, YawQuat(30.0f));
    Record.bCharacter = true;
    Record.Pitch      = QuantizeViewPitch(20.0f);
    Record.MoveState  = FNetCharacterMoveState::Pack(true, 2);
    EXPECT_EQ(RoundTrip(Record).MoveState, Record.MoveState);

    Record.bCharacter = false;
    EXPECT_EQ(RoundTrip(Record).MoveState, 0) << "a record that is not a character's carries no movement state";
}

// A player handed an entity carries on from where it stands, so poses still queued from the host must not pull it back.
TEST(NetTransformRecord, TakingAnEntityOverDropsThePosesItWasFollowing)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<STransformComponent>(Entity);
    SNetworkComponent& Net = Registry.Emplace<SNetworkComponent>(Entity);
    Net.NetGUID   = SNetGUID{ Guid };
    Net.LocalRole = ENetRole::SimulatedProxy;
    Registry.Emplace<FNetInterpolation>(Entity);

    EnsureRepTransforms(Registry);
    EXPECT_TRUE(Registry.HasAll<FRepTransform>(Entity));
    EXPECT_TRUE(Registry.HasAll<FNetInterpolation>(Entity)) << "a remote entity keeps following the host";

    Registry.Get<SNetworkComponent>(Entity).LocalRole = ENetRole::AutonomousProxy;
    EnsureRepTransforms(Registry);
    EXPECT_TRUE(Registry.HasAll<FRepTransform>(Entity)) << "its own moves still go up";
    EXPECT_FALSE(Registry.HasAll<FNetInterpolation>(Entity));
}

// A rider's own machine places it in the seat, and that last pose must not hold it there once it walks again.
TEST(NetTransformRecord, ThePlayerStandingUpAgainDropsTheSeatItStreamed)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Rider = Registry.Create();
    Registry.Emplace<STransformComponent>(Rider);
    SNetworkComponent& Net = Registry.Emplace<SNetworkComponent>(Rider);
    Net.NetGUID            = SNetGUID{ Guid };
    Net.LocalRole          = ENetRole::Authority;
    Net.OwningConnectionId = 2;
    Registry.Emplace<SCharacterControllerComponent>(Rider);
    Registry.Emplace<FNetInterpolation>(Rider);

    EnsureRepTransforms(Registry);
    EXPECT_TRUE(Registry.HasAll<FNetInterpolation>(Rider)) << "without a body its owner says where it is";

    Registry.Emplace<SCharacterPhysicsComponent>(Rider);
    Registry.Emplace<SCharacterMovementComponent>(Rider);
    EnsureRepTransforms(Registry);
    EXPECT_FALSE(Registry.HasAll<FNetInterpolation>(Rider)) << "the host simulates it again";
}

TEST(NetTransformRecord, TheHostTakingAnEntityBackDropsItsOldOwnersPoses)
{
    ECS::FRegistry Registry;
    const ECS::FEntity Crate = Registry.Create();
    Registry.Emplace<STransformComponent>(Crate);
    SNetworkComponent& Net = Registry.Emplace<SNetworkComponent>(Crate);
    Net.NetGUID            = SNetGUID{ Guid };
    Net.LocalRole          = ENetRole::Authority;
    Net.OwningConnectionId = 2;
    Registry.Emplace<FNetInterpolation>(Crate);

    EnsureRepTransforms(Registry);
    EXPECT_TRUE(Registry.HasAll<FNetInterpolation>(Crate));

    Registry.Get<SNetworkComponent>(Crate).OwningConnectionId = 0;
    EnsureRepTransforms(Registry);
    EXPECT_FALSE(Registry.HasAll<FNetInterpolation>(Crate));
}
