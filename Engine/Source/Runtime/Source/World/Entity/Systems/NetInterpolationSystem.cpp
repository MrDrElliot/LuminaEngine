#include "World/Entity/Systems/NetInterpolationSystem.h"

#include "Core/Profiler/Profile.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Systems/AudioSystem.h"
#include "World/Entity/Systems/EntityScriptSystem.h"
#include "World/Entity/Systems/SystemContext.h"

namespace Lumina
{
    void CNetInterpolationSystem::Configure()
    {
        RequireUpdate(EUpdateStage::PostPhysics);
        // Remote entities are placed before anything reads where they are this frame.
        RunsBefore<CAudioSystem, CEntityScriptSystem>();
    }

    void CNetInterpolationSystem::OnUpdate(const SSystemContext& Context)
    {
        const SNetSmoothing Smoothing = Clock->Smoothing;

        // Tracks the offset with a gentle EMA so RenderTime stays behind the newest server time.
        FNetInterpClock& State = *Clock;
        const double Dt = Context.GetDeltaTime();
        if (!State.bInitialized)
        {
            State.ServerPlaybackTime = State.LatestServerTime;
            State.bInitialized       = true;
        }
        else
        {
            State.ServerPlaybackTime += Dt;
            const double Error = State.LatestServerTime - State.ServerPlaybackTime;
            if (Error > 0.5 || Error < -0.5)
            {
                State.ServerPlaybackTime = State.LatestServerTime; // join / big hitch -> resync
            }
            else
            {
                const double Rate = Dt * 4.0; // close drift over ~0.25s
                State.ServerPlaybackTime += Error * (Rate < 1.0 ? Rate : 1.0);
            }
        }

        // The per-entity interp delay is subtracted in the parallel body so each proxy stays behind its OWN rate.
        const double ServerRenderNow = State.ServerPlaybackTime;

        Proxies.ParallelForEach([&](ECS::FEntity Entity, ECS::TMut<FNetInterpolation> RemoteMut, ECS::TMut<STransformComponent> Transform)
        {
            const FNetInterpolation& Remote = RemoteMut.Get();
            if (Remote.Ring.Count == 0)
            {
                return;
            }

            // Eased over time, so a rate change ramps the delay rather than rewinding the render clock.
            const double TargetDelay = Math::Max(static_cast<double>(Smoothing.Delay), Smoothing.BufferIntervals * Remote.Ring.AverageInterval());
            RemoteMut.SetIfChanged(&FNetInterpolation::Delay, Remote.EasedDelay(TargetDelay, Dt));
            const double RenderTime = ServerRenderNow - Remote.Delay;

            FVector3 Pos;
            FQuat    Rot;
            FVector3 Velocity;
            Remote.Ring.Evaluate(RenderTime, Pos, Rot, Velocity, Smoothing.bExtrapolate, Smoothing.MaxExtrapolation, Smoothing.TeleportDistance);

            // The host's own motion and movement state at the rendered time, since a difference per physics step reads zero on a frame that steps twice.
            if (const SCharacterMovementComponent* Mover = Movers.TryGetUntracked<SCharacterMovementComponent>(Entity))
            {
                const uint8 MoveState = Remote.Ring.MoveStateAt(RenderTime);
                const bool  bCrouched = (MoveState & FNetCharacterMoveState::Crouched) != 0;
                const int32 JumpCount = FNetCharacterMoveState::JumpCountOf(MoveState);
                // The first state only primes the character, so a proxy that appears mid-jump raises nothing.
                const bool bJumped = Remote.bMoveStateApplied && JumpCount > Mover->JumpCount;
                RemoteMut.SetIfChanged(&FNetInterpolation::bMoveStateApplied, true);
                if (bJumped)
                {
                    FScopeLock Lock(MoveEventLock);
                    SCharacterJumpedEvent& Event = Jumps.EmplaceGetRef();
                    Event.Entity    = Entity;
                    Event.JumpCount = JumpCount;
                    Event.Velocity  = Velocity;
                }
                if (Mover->Velocity != Velocity || Mover->bWantsToCrouch != bCrouched || Mover->JumpCount != JumpCount)
                {
                    // Crouch is asked for rather than set, so the physics step resizes the capsule as it does on the host.
                    SCharacterMovementComponent& Movement = *Movers.TryGet<SCharacterMovementComponent>(Entity);
                    Movement.Velocity       = Velocity;
                    Movement.bWantsToCrouch = bCrouched;
                    Movement.JumpCount      = JumpCount;
                }
            }

            // Scale isn't interpolated; apply the latest replicated value, else keep the local scale.
            const STransformComponent& T = Transform.Get();
            const FVector3 Scale = Remote.Scale.IsSet() ? *Remote.Scale : T.GetScale();
            // A settled proxy would otherwise queue a transform resolve every frame for a pose that did not move.
            if (Pos == T.GetLocation() && Rot == T.GetRotation() && Scale == T.GetScale())
            {
                return;
            }
            Transform->SetLocation(Pos);
            Transform->SetRotation(Rot);
            Transform->SetScale(Scale);
        }, 16u);

        if (!Jumps.IsEmpty())
        {
            Jumped.Send(TSpan<const SCharacterJumpedEvent>(Jumps.GetData(), Jumps.Num()));
            Jumps.Reset();
        }
    }
}
