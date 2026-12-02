#pragma once

#include "Core/Math/Math.h"
#include "Core/Serialization/NetQuantize.h"

namespace Lumina
{
    // A character's grounded and crouched flags and jump count, in the one byte its pose record carries.
    struct FNetCharacterMoveState
    {
        static constexpr uint8 Grounded     = 1 << 0;
        static constexpr uint8 Crouched     = 1 << 1;
        static constexpr int32 JumpShift    = 2;
        static constexpr int32 MaxJumpCount = 0xFF >> JumpShift;

        static uint8 Pack(bool bGrounded, bool bCrouched, int32 JumpCount)
        {
            const int32 Jumps = Math::Clamp(JumpCount, 0, MaxJumpCount);
            return static_cast<uint8>((bGrounded ? Grounded : 0) | (bCrouched ? Crouched : 0) | (Jumps << JumpShift));
        }

        static int32 JumpCountOf(uint8 State) { return State >> JumpShift; }
    };

    // One timestamped transform sample for client snapshot interpolation. Time is server time.
    struct FNetInterpSample
    {
        double   Time = 0.0;
        FVector3 Pos;
        FQuat    Rot;
        uint8    MoveState = 0;
    };

    // Per-entity ring of a SimulatedProxy's recent samples, rendered InterpDelay behind the newest server time.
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
            if (Count < Capacity)
            {
                Samples[(Head + Count) % Capacity] = { Time, Pos, Rot, MoveState };
                ++Count;
            }
            else
            {
                Samples[Head] = { Time, Pos, Rot, MoveState }; // overwrite oldest
                Head = (Head + 1) % Capacity;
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

    // Bumped each time the quantized pose or scale changes, so each client can compare against what it was last sent.
    struct FNetChangeSeq
    {
        uint32 Pose  = 0;
        uint32 Scale = 0;
    };

    // Transient, networking-only replicated transform.
    struct FRepTransform
    {
        // Mirror of SNetworkComponent::NetGUID, set on add. Lets the parallel interp pass avoid GuidTable.
        uint32 NetGUID = 0;

        //~ Send side quantized last-sent pose, where an integer compare drives change detection and the send reuses it verbatim.
        NetQuantize::FQuantizedVector LastSentPos;
        NetQuantize::FQuantizedQuat   LastSentRot;
        NetQuantize::FQuantizedVector LastSentScale;
        bool  bSendCacheValid   = false;
        float TimeSinceLastSend = 0.0f;

        // A character's view pitch as last sent, in the same steps the wire carries.
        int8  LastSentPitch     = 0;

        // A character's FNetCharacterMoveState as last sent.
        uint8 LastSentMoveState = 0;

        // Set once a sample's movement state reached the character, so the first one primes it instead of reading as a landing or a jump.
        bool bMoveStateApplied = false;

        FNetChangeSeq ChangeSeq;

        //~ Receive side. Timestamped sample ring for interpolation/extrapolation.
        FNetInterpState Ring;

        // Smoothed per-entity interpolation delay in seconds, eased so a rate change ramps instead of rewinding. Negative means uninitialized.
        double SmoothedInterpDelay = -1.0;

        // Per second, so a 60 fps tick eases the delay by the same 10% the old per-tick factor did.
        static constexpr float InterpDelayEaseRate = 6.32f;

        // The first sample snaps to TargetDelay so a new proxy does not ramp up from zero.
        double EasedInterpDelay(double TargetDelay, double DeltaTime) const
        {
            if (SmoothedInterpDelay < 0.0)
            {
                return TargetDelay;
            }
            return Math::Damp(static_cast<float>(SmoothedInterpDelay), static_cast<float>(TargetDelay), InterpDelayEaseRate,
                static_cast<float>(DeltaTime));
        }

        // Latest received scale (not interpolated; applied directly). Valid once bHasScale is set.
        NetQuantize::FQuantizedVector CurrentScaleQ;
        bool bHasScale = false;
    };
}
