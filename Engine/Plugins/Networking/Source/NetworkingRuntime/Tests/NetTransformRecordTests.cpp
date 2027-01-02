#include <gtest/gtest.h>
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Net/NetInterpolation.h"

#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "Core/Math/Random.h"
#include "Core/Serialization/NetArchive.h"
#include "Net/NetWorldState.h"
#include "Net/NetworkSystemInternal.h"
#include "Systems/NetworkSystem.h"

using namespace Lumina;
using namespace Lumina::NetworkSystemInternal;

namespace
{
    constexpr uint32 Guid = NetGUID_DynamicStart + 1;

    struct FReadBack
    {
        uint32           Guid = 0;
        FNetReceivedPose Pose;
    };

    TVector<FReadBack> RoundTrip(const TVector<FTransformSendRecord>& Records, ENetLODTier Tier)
    {
        TVector<uint8>       Bytes;
        TVector<FNetPoseRun> Runs;
        WritePoseRuns(Records, Tier, Bytes, Runs);
        EXPECT_EQ(Runs.Last().End, Bytes.Num());

        TVector<FReadBack> Out;
        FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
        EXPECT_TRUE(ReadPoseRuns(Reader, [&](uint32 Guid, FNetReceivedPose& Pose) { Out.Emplace(Guid, Pose); }));
        return Out;
    }

    FTransformSendRecord MakeRecord(const FQuat& Rot)
    {
        FTransformSendRecord Record;
        Record.Guid = Guid;
        Record.Pos  = FVector3(3.0f, 1.0f, -2.0f);
        Record.Rot  = Rot;
        return Record;
    }

    FQuat RoundTrip(ENetLODTier Tier, const FQuat& Rot)
    {
        return RoundTrip({ MakeRecord(Rot) }, Tier)[0].Pose.Sample.Rot;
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

TEST(NetTransformRecord, ACharacterCarriesItsMoveStateAndPitch)
{
    FTransformSendRecord Record = MakeRecord(YawQuat(30.0f));
    Record.bCharacter = true;
    Record.Pitch      = QuantizeViewPitch(20.0f);
    Record.MoveState  = FNetCharacterMoveState::Pack(true, 2);
    const FNetReceivedPose Walking = RoundTrip({ Record }, ENetLODTier::Near)[0].Pose;
    EXPECT_EQ(Walking.Sample.MoveState, Record.MoveState);
    ASSERT_TRUE(Walking.Pitch.IsSet());
    EXPECT_EQ(*Walking.Pitch, Record.Pitch);

    Record.bCharacter = false;
    const FNetReceivedPose Crate = RoundTrip({ Record }, ENetLODTier::Near)[0].Pose;
    EXPECT_EQ(Crate.Sample.MoveState, 0) << "a record that is not a character's carries no movement state";
    EXPECT_FALSE(Crate.Pitch.IsSet());
}

// What a crowd shares is written once, so one odd pose among them must not cost the others theirs.
TEST(NetTransformRecord, ACrowdOfEveryKindComesBackInOrderAndInPlace)
{
    FRandomStream Rng(5);
    for (const ENetLODTier Tier : { ENetLODTier::Near, ENetLODTier::Mid, ENetLODTier::Far })
    {
        TVector<FTransformSendRecord> Crowd;
        for (uint32 Index = 0; Index < 200; ++Index)
        {
            const float Yaw = Rng.RandRange(-180.0f, 180.0f);
            FTransformSendRecord& Record = Crowd.AddGetRef(MakeRecord(Index % 7 == 0 ? Math::FromAxisAngle(Math::Normalize(FVector3(1.0f, 2.0f, -0.5f)), 1.1f) : YawQuat(Yaw)));
            Record.Guid       = (Index < 60 ? 5u : NetGUID_DynamicStart) + Index * 3;
            Record.Pos        = FVector3(Rng.RandRange(-4010.0f, -3990.0f), Rng.RandRange(-2.0f, 30.0f), Rng.RandRange(8.0f, 24.0f));
            Record.bLocal     = Index % 11 == 3;
            Record.bScale     = Index % 5 == 1;
            Record.Scale      = FVector3(Index % 10 == 1 ? 1.0f : 2.5f);
            Record.bCharacter = Index % 3 == 0;
            Record.MoveState  = static_cast<uint8>(Index % 6);
            if (Record.bLocal) { Record.Pos = FVector3(0.25f, 1.0f, -900.0f); }
        }
        Crowd[40].Pos.x = std::numeric_limits<float>::quiet_NaN();

        const TVector<FReadBack> Back = RoundTrip(Crowd, Tier);
        ASSERT_EQ(Back.Num(), Crowd.Num());
        const float Error = Tier == ENetLODTier::Near ? 0.0021f : Tier == ENetLODTier::Mid ? 0.006f : 0.051f;
        for (int32 Index = 0; Index < Crowd.Num(); ++Index)
        {
            EXPECT_EQ(Back[Index].Guid, Crowd[Index].Guid);
            if (Index != 40) { EXPECT_LT(Math::Distance(Back[Index].Pose.Sample.Pos, Crowd[Index].Pos), Error * 1.8f) << "pose " << Index; }
            EXPECT_EQ(Back[Index].Pose.Scale.IsSet(), Crowd[Index].bScale);
            if (Crowd[Index].bScale) { EXPECT_NEAR(Back[Index].Pose.Scale->x, Crowd[Index].Scale.x, 0.01f); }
            EXPECT_EQ(Back[Index].Pose.Pitch.IsSet(), Crowd[Index].bCharacter);
        }
    }
}

TEST(NetTransformRecord, LevelStandingCharactersCostNothingForIt)
{
    const auto BytesFor = [](bool bCharacter, int8 Pitch)
    {
        TVector<FTransformSendRecord> Records;
        for (uint32 Index = 0; Index < 32; ++Index)
        {
            FTransformSendRecord& Record = Records.AddGetRef(MakeRecord(YawQuat(static_cast<float>(Index))));
            Record.Guid       = Guid + Index;
            Record.bCharacter = bCharacter;
            Record.Pitch      = Index == 7 ? Pitch : int8(0);
        }
        TVector<uint8>       Bytes;
        TVector<FNetPoseRun> Runs;
        WritePoseRuns(Records, ENetLODTier::Near, Bytes, Runs);
        return Bytes.Num();
    };
    EXPECT_LE(BytesFor(true, 0), BytesFor(false, 0) + 4);
    EXPECT_LE(BytesFor(true, 20), BytesFor(true, 0) + 6) << "one that looks up costs a bit for each of the others";
}

// A peer can send anything at all.
TEST(NetTransformRecord, BytesThatAreNoPosesEndTheReadingWithoutHarm)
{
    TVector<FTransformSendRecord> Records;
    for (uint32 Index = 0; Index < 40; ++Index)
    {
        Records.AddGetRef(MakeRecord(YawQuat(static_cast<float>(Index)))).Guid = Guid + Index;
    }
    TVector<uint8>       Bytes;
    TVector<FNetPoseRun> Runs;
    WritePoseRuns(Records, ENetLODTier::Near, Bytes, Runs);
    const auto Read = [](const TVector<uint8>& From, int32 Size)
    {
        int32 Poses = 0;
        FNetArchive Reader(From.GetData(), static_cast<SIZE_T>(Size));
        ReadPoseRuns(Reader, [&](uint32, FNetReceivedPose&) { ++Poses; });
        return Poses;
    };
    for (int32 Size = 0; Size < Bytes.Num(); ++Size) { EXPECT_LE(Read(Bytes, Size), Records.Num()); }

    FRandomStream Rng(9);
    for (int32 Round = 0; Round < 2000; ++Round)
    {
        TVector<uint8> Noise;
        for (int32 Index = 0; Index < 100; ++Index) { Noise.Add(static_cast<uint8>(Rng.RandRange(0, 255))); }
        EXPECT_LE(Read(Noise, Noise.Num()), 100 * 8);
    }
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

    DropFollowedPoses(Registry);
    EXPECT_TRUE(Registry.HasAll<FNetInterpolation>(Entity)) << "a remote entity keeps following the host";

    Registry.Get<SNetworkComponent>(Entity).LocalRole = ENetRole::AutonomousProxy;
    DropFollowedPoses(Registry);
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
    Net.bOwnerMoves        = true;
    Registry.Emplace<SCharacterControllerComponent>(Rider);
    Registry.Emplace<FNetInterpolation>(Rider);

    DropFollowedPoses(Registry);
    EXPECT_TRUE(Registry.HasAll<FNetInterpolation>(Rider)) << "without a body its owner says where it is";

    Registry.Emplace<SCharacterPhysicsComponent>(Rider);
    Registry.Emplace<SCharacterMovementComponent>(Rider);
    DropFollowedPoses(Registry);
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
    Net.bOwnerMoves        = true;
    Registry.Emplace<FNetInterpolation>(Crate);

    DropFollowedPoses(Registry);
    EXPECT_TRUE(Registry.HasAll<FNetInterpolation>(Crate));

    Registry.Get<SNetworkComponent>(Crate).OwningConnectionId = 0;
    DropFollowedPoses(Registry);
    EXPECT_FALSE(Registry.HasAll<FNetInterpolation>(Crate));
}
