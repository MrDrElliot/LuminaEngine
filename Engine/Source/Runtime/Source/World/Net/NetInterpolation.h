#pragma once

#include "Containers/Optional.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "Physics/PhysicsTypes.h"
#include "World/ECS/Entity.h"
#include "World/Entity/Systems/SystemResources.h"
#include "NetInterpolation.generated.h"

namespace Lumina
{
    class CWorld;

    namespace Physics
    {
        class IPhysicsScene;
    }

    // How smoothly, and how far behind, a world draws the entities other peers move.
    REFLECT()
    struct RUNTIME_API SNetSmoothing
    {
        GENERATED_BODY()

        // The least time an entity is drawn behind the newest pose, in seconds. More rides out a worse connection.
        PROPERTY(Hidden)
        float Delay = 0.04f;

        // That delay for an entity sent rarely, in multiples of the time between its poses.
        PROPERTY(Hidden)
        float BufferIntervals = 1.5f;

        // A move longer than this between two poses lands at once instead of sliding. Zero always slides.
        PROPERTY(Hidden)
        float TeleportDistance = 3.0f;

        // Carries an entity on at its last speed when its next pose is late, rather than holding it still.
        PROPERTY(Hidden)
        bool bExtrapolate = false;

        // Most seconds it is carried on for.
        PROPERTY(Hidden)
        float MaxExtrapolation = 0.25f;
    };

    // A character's crouched flag and jump count, in the one byte its pose record carries, since the client finds its own ground.
    struct FNetCharacterMoveState
    {
        static constexpr uint8 Crouched     = 1 << 0;
        static constexpr int32 JumpShift    = 1;
        static constexpr int32 MaxJumpCount = 0xFF >> JumpShift;

        static uint8 Pack(bool bCrouched, int32 JumpCount)
        {
            const int32 Jumps = Math::Clamp(JumpCount, 0, MaxJumpCount);
            return static_cast<uint8>((bCrouched ? Crouched : 0) | (Jumps << JumpShift));
        }

        static int32 JumpCountOf(uint8 State) { return State >> JumpShift; }
    };

    // A pose another peer reported, at a time on the clock that peer and this one share.
    struct FNetInterpSample
    {
        double   Time = 0.0;
        FVector3 Pos;
        FQuat    Rot;
        uint8    MoveState = 0;
    };

    // The recent samples of one entity another peer moves, oldest first.
    struct FNetInterpState
    {
        static constexpr int Capacity = 12;
        FNetInterpSample Samples[Capacity];
        int Count = 0; // valid samples
        int Head  = 0; // physical index of the oldest

        const FNetInterpSample& Logical(int Index) const { return Samples[(Head + Index) % Capacity]; }
        const FNetInterpSample& Newest() const { return Samples[(Head + Count - 1) % Capacity]; }

        // Effective send interval in seconds, so low-rate proxies buffer enough to interpolate instead of extrapolate.
        double AverageInterval() const
        {
            if (Count < 2)
            {
                return 0.0;
            }
            const double Oldest = Samples[Head % Capacity].Time;
            const double NewestT = Samples[(Head + Count - 1) % Capacity].Time;
            return (NewestT - Oldest) / static_cast<double>(Count - 1);
        }

        void Push(double Time, const FVector3& Pos, const FQuat& Rot, uint8 MoveState = 0)
        {
            Push({ Time, Pos, Rot, MoveState });
        }

        void Push(const FNetInterpSample& Sample)
        {
            RestartAfterSilence(Sample.Time);
            if (Count < Capacity)
            {
                Samples[(Head + Count) % Capacity] = Sample;
                ++Count;
            }
            else
            {
                Samples[Head] = Sample; // overwrite oldest
                Head = (Head + 1) % Capacity;
            }
        }

        // An entity that rests is not sent, so a long silence says nothing about how often it is sent while it moves.
        void RestartAfterSilence(double Now)
        {
            constexpr double kUsualInterval = 1.0 / 30.0;
            constexpr double kLongSilence   = 2.0;

            if (Count == 0)
            {
                return;
            }
            FNetInterpSample Last = Newest();
            const double Interval = Count > 1 ? AverageInterval() : kUsualInterval;
            const bool bAtRest    = Count > 1 && Last.Pos == Logical(Count - 2).Pos && Last.Rot == Logical(Count - 2).Rot;
            if (Now - Last.Time > (bAtRest ? 2.0 * Interval : kLongSilence))
            {
                // It stood there until about one interval ago, so it moves off from there now rather than having drifted all along.
                Last.Time = Now - Interval;
                Samples[0] = Last;
                Head  = 0;
                Count = 1;
            }
        }

        // The movement state of the newest sample at or before RenderTime, held rather than blended, so a landing shows when the pose lands.
        uint8 MoveStateAt(double RenderTime) const
        {
            uint8 State = Count > 0 ? Logical(0).MoveState : 0;
            for (int i = 1; i < Count && Logical(i).Time <= RenderTime; ++i)
            {
                State = Logical(i).MoveState;
            }
            return State;
        }

        // A jump this far was a teleport, so it lands at B's time instead of sliding or extrapolating along it.
        static bool IsTeleport(const FNetInterpSample& A, const FNetInterpSample& B, float TeleportDistance)
        {
            return TeleportDistance > 0.0f && Math::Length(B.Pos - A.Pos) > TeleportDistance;
        }

        // Pose at RenderTime, held at either end, lerped between samples, or extrapolated past the newest, with the velocity it moves at there.
        void Evaluate(double RenderTime, FVector3& OutPos, FQuat& OutRot, FVector3& OutVelocity, bool bExtrapolate, double MaxExtrapolation,
            float TeleportDistance = 0.0f) const
        {
            if (Count == 0)
            {
                return;
            }
            OutVelocity = FVector3(0.0f);
            if (Count == 1 || RenderTime <= Logical(0).Time)
            {
                OutPos = Logical(0).Pos; OutRot = Logical(0).Rot; return;
            }
            if (RenderTime >= Logical(Count - 1).Time)
            {
                const FNetInterpSample& Last = Logical(Count - 1);
                const FNetInterpSample& Prev = Logical(Count - 2);
                if (bExtrapolate && !IsTeleport(Prev, Last, TeleportDistance))
                {
                    const double Span = Last.Time - Prev.Time;
                    if (Span > 1e-9)
                    {
                        double Dt = RenderTime - Last.Time;
                        const bool bCapped = Dt >= MaxExtrapolation;
                        if (bCapped) { Dt = MaxExtrapolation; }
                        OutPos = Last.Pos + (Last.Pos - Prev.Pos) * static_cast<float>(Dt / Span);
                        OutRot = Last.Rot; // angular extrapolation overshoots/jitters; hold instead
                        OutVelocity = bCapped ? FVector3(0.0f) : (Last.Pos - Prev.Pos) / static_cast<float>(Span);
                        return;
                    }
                }
                OutPos = Last.Pos; OutRot = Last.Rot; return;
            }
            for (int i = 0; i < Count - 1; ++i)
            {
                const FNetInterpSample& A = Logical(i);
                const FNetInterpSample& B = Logical(i + 1);
                if (RenderTime >= A.Time && RenderTime <= B.Time)
                {
                    if (IsTeleport(A, B, TeleportDistance))
                    {
                        OutPos = A.Pos; OutRot = A.Rot; return;
                    }
                    const double Span = B.Time - A.Time;
                    const float  T    = (Span > 1e-9) ? static_cast<float>((RenderTime - A.Time) / Span) : 0.0f;
                    OutPos = Math::Mix(A.Pos, B.Pos, T);
                    OutRot = Math::Slerp(A.Rot, B.Rot, T);
                    OutVelocity = (Span > 1e-9) ? (B.Pos - A.Pos) / static_cast<float>(Span) : FVector3(0.0f);
                    return;
                }
            }
            OutPos = Logical(Count - 1).Pos; OutRot = Logical(Count - 1).Rot;
        }
    };

    // On an entity another peer moves, with the poses it sent and how this peer is drawing them. Never saved.
    struct FNetInterpolation
    {
        // Per second, so the delay eases the same at any frame rate.
        static constexpr float DelayEaseRate = 6.32f;

        FNetInterpState Ring;

        // Seconds behind the newest pose, eased so a rate change ramps instead of rewinding. Negative until the first frame it is drawn.
        double Delay = -1.0;

        // Applied as it arrives, since scale is not smoothed. Unset leaves the entity's own.
        TOptional<FVector3> Scale;

        // Set once a sample's movement state reached the character, so the first one primes it instead of reading as a jump.
        bool bMoveStateApplied = false;

        // The first sample snaps to TargetDelay so a new entity does not ramp up from zero.
        double EasedDelay(double TargetDelay, double DeltaTime) const
        {
            if (Delay < 0.0)
            {
                return TargetDelay;
            }
            return Math::Damp(static_cast<float>(Delay), static_cast<float>(TargetDelay), DelayEaseRate, static_cast<float>(DeltaTime));
        }
    };

    // The clock remote poses are drawn against, which follows the newest time received.
    struct FNetInterpClock : ECS::FResource
    {
        SNetSmoothing Smoothing;
        double        LatestServerTime   = 0.0;
        double        ServerPlaybackTime = 0.0;
        bool          bInitialized       = false;
    };

    // Hands an entity's physics over to the poses another peer sends, for netcode that has no scheme of its own.
    namespace NetInterpolation
    {
        // Local movement leaves the entity alone from here on, and its physics follows its transform once the body exists.
        RUNTIME_API void Follow(CWorld& World, ECS::FEntity Entity);

        // This peer moves the entity again, its body back to the motion it was authored with.
        RUNTIME_API void Release(CWorld& World, ECS::FEntity Entity);

        // Finishes any Follow whose body did not exist yet.
        void SettleFollowed(CWorld& World);

        // Makes a solver body kinematic, writing down what it was. False while the body is still being made.
        RUNTIME_API bool FreezeBody(ECS::FRegistry& Registry, Physics::IPhysicsScene& Scene, ECS::FEntity Entity, TOptional<EBodyType>& OutAuthored);
        RUNTIME_API void ThawBody(ECS::FRegistry& Registry, Physics::IPhysicsScene* Scene, ECS::FEntity Entity, const TOptional<EBodyType>& Authored);
    }
}
