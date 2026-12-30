#include <gtest/gtest.h>

#include "World/Net/NetInterpolation.h"

using namespace Lumina;

namespace
{
    constexpr double Interval         = 0.05;
    constexpr double MaxExtrapolation = 0.25;
    constexpr float  TeleportDistance = 3.0f;

    FNetInterpState MakeRing(std::initializer_list<float> Xs)
    {
        FNetInterpState Ring;
        double Time = 0.0;
        for (float X : Xs)
        {
            Ring.Push(Time, FVector3(X, 0.0f, 0.0f), FQuat(1.0f, 0.0f, 0.0f, 0.0f));
            Time += Interval;
        }
        return Ring;
    }

    float EvaluateX(const FNetInterpState& Ring, double RenderTime, float Teleport = TeleportDistance)
    {
        FVector3 Pos(-1.0f);
        FQuat Rot;
        FVector3 Velocity;
        Ring.Evaluate(RenderTime, Pos, Rot, Velocity, true, MaxExtrapolation, Teleport);
        return Pos.x;
    }

    float VelocityX(const FNetInterpState& Ring, double RenderTime)
    {
        FVector3 Pos;
        FQuat Rot;
        FVector3 Velocity(-1.0f);
        Ring.Evaluate(RenderTime, Pos, Rot, Velocity, true, MaxExtrapolation, TeleportDistance);
        return Velocity.x;
    }

    double EaseDelayFor(int StepsPerSecond, double Seconds, double OldPerTickFactor = 0.0)
    {
        FNetInterpolation Remote;
        Remote.Delay = Remote.EasedDelay(0.1, 0.0);
        const double Dt = 1.0 / StepsPerSecond;
        for (int Step = 0; Step < static_cast<int>(Seconds * StepsPerSecond + 0.5); ++Step)
        {
            Remote.Delay = OldPerTickFactor > 0.0
                ? Remote.Delay + (0.3 - Remote.Delay) * OldPerTickFactor
                : Remote.EasedDelay(0.3, Dt);
        }
        return Remote.Delay;
    }
}

TEST(NetInterpState, InterpDelaySnapsToFirstTarget)
{
    FNetInterpolation Remote;
    EXPECT_DOUBLE_EQ(Remote.EasedDelay(0.25, 1.0 / 60.0), 0.25);
}

TEST(NetInterpState, InterpDelayEasesTheSameAtAnyStepRate)
{
    const double At60 = EaseDelayFor(60, 0.2);
    EXPECT_NEAR(EaseDelayFor(30, 0.2), At60, 1e-5);
    EXPECT_NEAR(EaseDelayFor(240, 0.2), At60, 1e-5);
    EXPECT_GT(At60, 0.15);
    EXPECT_LT(At60, 0.25);
}

TEST(NetInterpState, InterpDelayAt60MatchesTheOldPerTickFactor)
{
    const double OldAt60 = EaseDelayFor(60, 0.2, 0.1);
    EXPECT_NEAR(EaseDelayFor(60, 0.2) - 0.1, OldAt60 - 0.1, (OldAt60 - 0.1) * 0.01);
}

TEST(NetInterpState, StallAfterTeleportHoldsNewestSample)
{
    const FNetInterpState Ring = MakeRing({ 0.0f, 100.0f });
    EXPECT_FLOAT_EQ(EvaluateX(Ring, Interval + 0.2), 100.0f);
}

TEST(NetInterpState, LargeJumpStillExtrapolatesWithoutTeleportDistance)
{
    const FNetInterpState Ring = MakeRing({ 0.0f, 100.0f });
    EXPECT_NEAR(EvaluateX(Ring, Interval + 0.05, 0.0f), 200.0f, 1e-3f);
}

TEST(NetInterpState, NormalSpeedExtrapolatesAndCapsAtMaxExtrapolation)
{
    const FNetInterpState Ring = MakeRing({ 0.0f, 0.1f });
    EXPECT_NEAR(EvaluateX(Ring, Interval + 0.05), 0.2f, 1e-5f);
    EXPECT_NEAR(EvaluateX(Ring, Interval + 1.0), 0.1f + 0.1f * static_cast<float>(MaxExtrapolation / Interval), 1e-5f);
}

TEST(NetInterpState, BracketingTeleportHoldsEarlierSample)
{
    const FNetInterpState Ring = MakeRing({ 0.0f, 100.0f, 100.1f });
    EXPECT_FLOAT_EQ(EvaluateX(Ring, Interval * 0.5), 0.0f);
    EXPECT_NEAR(EvaluateX(Ring, Interval * 1.5), 100.05f, 1e-3f);
}

TEST(NetInterpState, EmptyRingLeavesOutputAndSingleSampleHolds)
{
    EXPECT_FLOAT_EQ(EvaluateX(FNetInterpState(), 1.0), -1.0f);
    EXPECT_FLOAT_EQ(EvaluateX(MakeRing({ 7.0f }), 1.0), 7.0f);
}

// The segment's speed wherever the render time falls in it, so a proxy reads the same velocity however many physics steps a frame runs.
TEST(NetInterpState, VelocityIsTheBracketingSegmentsSpeed)
{
    const FNetInterpState Ring = MakeRing({ 0.0f, 0.1f, 0.3f });
    EXPECT_NEAR(VelocityX(Ring, Interval * 0.25), 2.0f, 1e-4f);
    EXPECT_NEAR(VelocityX(Ring, Interval * 0.75), 2.0f, 1e-4f);
    EXPECT_NEAR(VelocityX(Ring, Interval * 1.5), 4.0f, 1e-4f);
}

TEST(NetInterpState, VelocityIsZeroWhereThePoseHolds)
{
    EXPECT_FLOAT_EQ(VelocityX(MakeRing({ 7.0f }), 1.0), 0.0f);
    EXPECT_FLOAT_EQ(VelocityX(MakeRing({ 0.0f, 0.1f }), -1.0), 0.0f);
    EXPECT_FLOAT_EQ(VelocityX(MakeRing({ 0.0f, 100.0f, 100.1f }), Interval * 0.5), 0.0f);
    EXPECT_FLOAT_EQ(VelocityX(MakeRing({ 0.0f, 100.0f }), Interval + 0.05), 0.0f);
}

TEST(NetInterpState, ExtrapolationKeepsTheLastSpeedUntilItCaps)
{
    const FNetInterpState Ring = MakeRing({ 0.0f, 0.1f });
    EXPECT_NEAR(VelocityX(Ring, Interval + 0.05), 2.0f, 1e-4f);
    EXPECT_FLOAT_EQ(VelocityX(Ring, Interval + 1.0), 0.0f);
}

TEST(NetInterpState, MoveStateHoldsTheSampleAtOrBeforeRenderTime)
{
    FNetInterpState Ring;
    for (int32 Sample = 0; Sample < 3; ++Sample)
    {
        Ring.Push(Sample * Interval, FVector3(0.0f), FQuat(1.0f, 0.0f, 0.0f, 0.0f), static_cast<uint8>(Sample + 1));
    }
    EXPECT_EQ(Ring.MoveStateAt(-1.0), 1);
    EXPECT_EQ(Ring.MoveStateAt(Interval * 0.5), 1);
    EXPECT_EQ(Ring.MoveStateAt(Interval), 2);
    EXPECT_EQ(Ring.MoveStateAt(Interval * 5.0), 3);
}

TEST(NetInterpState, MoveStatePacksCrouchAndClampsTheJumpCount)
{
    const uint8 Standing = FNetCharacterMoveState::Pack(false, 1000);
    EXPECT_EQ(Standing & FNetCharacterMoveState::Crouched, 0);
    EXPECT_EQ(FNetCharacterMoveState::JumpCountOf(Standing), FNetCharacterMoveState::MaxJumpCount);

    const uint8 Crouched = FNetCharacterMoveState::Pack(true, -3);
    EXPECT_NE(Crouched & FNetCharacterMoveState::Crouched, 0);
    EXPECT_EQ(FNetCharacterMoveState::JumpCountOf(Crouched), 0);

    EXPECT_EQ(FNetCharacterMoveState::JumpCountOf(FNetCharacterMoveState::Pack(true, 5)), 5);
}

TEST(NetInterpState, MovingOffAfterARestStartsThenRatherThanWhenItLastMoved)
{
    FNetInterpState Ring = MakeRing({ 0.0f, 1.0f, 2.0f, 2.0f });
    const double Moves = 60.0;
    Ring.Push(Moves, FVector3(3.0f, 0.0f, 0.0f), FQuat(1.0f, 0.0f, 0.0f, 0.0f));
    EXPECT_NEAR(Ring.AverageInterval(), Interval, 1e-6) << "the minute it stood there is not how often it is sent";
    EXPECT_FLOAT_EQ(EvaluateX(Ring, Moves - 2.0 * Interval), 2.0f);
    EXPECT_NEAR(EvaluateX(Ring, Moves - 0.5 * Interval), 2.5f, 1e-3f);
}

TEST(NetInterpState, ALostPacketIsNotARest)
{
    FNetInterpState Ring = MakeRing({ 0.0f, 1.0f, 2.0f });
    Ring.Push(6.0 * Interval, FVector3(6.0f, 0.0f, 0.0f), FQuat(1.0f, 0.0f, 0.0f, 0.0f));
    EXPECT_EQ(Ring.Count, 4);
    EXPECT_NEAR(EvaluateX(Ring, 4.0 * Interval, 0.0f), 4.0f, 1e-3f);
}
