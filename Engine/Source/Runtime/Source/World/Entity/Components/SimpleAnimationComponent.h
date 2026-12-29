#pragma once
#include "Animation/AnimEvents.h"
#include "Animation/RootMotion.h"
#include "Animation/RootMotionTypes.h"
#include "Containers/Vector.h"
#include "Containers/Name.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "SimpleAnimationComponent.generated.h"

namespace Lumina
{
    class CAnimation;

    REFLECT(Component, Category = "Animation")
    struct RUNTIME_API SSimpleAnimationComponent
    {
        GENERATED_BODY()

        /** The animation asset to play on the skeletal mesh. */
        PROPERTY(Editable, Sync, Category = "Animation")
        TStrongObjectPtr<CAnimation> Animation;

        /** Current playback position within the animation (seconds). */
        PROPERTY(Editable, Category = "Animation")
        float CurrentTime = 0.0f;

        /** Playback rate multiplier (1.0 = normal speed, 2.0 = double speed). */
        PROPERTY(Editable, Sync, Category = "Animation")
        float PlaybackSpeed = 1.0f;

        /** When true, the animation restarts automatically upon completion. */
        PROPERTY(Editable, Sync, Category = "Animation")
        bool bLooping = true;

        /** When true, the animation is currently advancing. */
        PROPERTY(Editable, Sync, Category = "Animation")
        bool bPlaying = true;

        /** Overrides the active animation asset's root-motion lock for this entity (see ERootMotionLockMode). */
        PROPERTY(Editable, Category = "Animation")
        ERootMotionLockMode RootMotionLock = ERootMotionLockMode::FromAsset;

        // Root-motion delta extracted in the parallel pass and applied in the serial pass, since transform writes are not ParallelFor-safe. Transient.
        FRootMotionDelta PendingRootMotion;

        /**
         * Set by the animation system the frame after a non-looping animation
         * completes. Stays true until the next PlayAnimation() call. Lets game
         * code react to "the punch finished" without manually polling time.
         */
        PROPERTY(Hidden, Sync, Category = "Animation")
        bool bFinished = false;

        // Counts the plays, so a peer that is only told about them starts each one from its beginning.
        PROPERTY(Hidden, Sync, NoSerialize, Category = "Animation")
        uint8 PlaySerial = 0;

        // The play this peer is showing and whether it has got to the end of it, which another peer finishing first does not cut short.
        uint8 ShownSerial = 0;
        bool bReachedEnd = false;
        TStrongObjectPtr<CAnimation> ShownClip;

        // Forces a fresh pose sample even when not playing, cleared by the system after sampling.
        bool bDirty = true;

        // CurrentTime before this frame's advance, used to detect playhead crossings.
        float PreviousTime = 0.0f;

        // Set when CurrentTime advanced via playback, so Stop and seek do not re-fire point notifies and state ticks.
        bool bAdvancedThisFrame = false;

        // Indices into the active clip's NotifyStates under the playhead, diffed each frame and cleared on clip change.
        TVector<int32> ActiveNotifyStates;

        // Notify events that fired this frame, cleared every update. Transient.
        TVector<FAnimNotifyEvent> NotifyEvents;

        // The clip a blended PlayAnimation left, still sampled under the new one until the fade completes. Transient.
        TStrongObjectPtr<CAnimation> FadeFrom;
        float FadeFromTime = 0.0f;
        bool bFadeFromLooping = false;
        float FadeDuration = 0.0f;
        float FadeElapsed = 0.0f;

        bool IsFading() const { return FadeFrom.IsValid() && FadeElapsed < FadeDuration; }

        // How much of the playing clip shows over the one it is fading from, eased, and 1 when nothing is fading.
        float GetFadeAlpha() const
        {
            const float Elapsed = IsFading() ? FadeElapsed / FadeDuration : 1.0f;
            return Elapsed * Elapsed * (3.0f - 2.0f * Elapsed);
        }

        /** True if the named point notify fired this frame. */
        FUNCTION()
        bool WasNotifyTriggered(const FName& NotifyName) const
        {
            for (const FAnimNotifyEvent& Event : NotifyEvents)
            {
                if (Event.Name == NotifyName && Event.Type == EAnimNotifyEventType::Trigger)
                {
                    return true;
                }
            }
            return false;
        }

        /** True while the playhead is inside the named notify-state window. */
        FUNCTION()
        bool IsNotifyStateActive(const FName& NotifyName) const;

        /** Value of the active clip's named curve at the current playhead, or Default if it has none. */
        FUNCTION()
        float GetCurveValue(const FName& CurveName, float Default = 0.0f) const;

        /**
         * Fire-and-forget play. Resets time to 0, marks the clip dirty, and
         * starts advancing. Pass bLoop=false for one-shot animations -- the
         * system stops playback and sets bFinished=true on completion.
         *
         * Calling this with the same clip restarts it from the beginning;
         * passing nullptr stops playback and clears the active clip.
         */
        FUNCTION()
        void PlayAnimation(CAnimation* InAnimation, bool bLoop = false, float Speed = 1.0f, float BlendTime = 0.0f)
        {
            const bool bFade = BlendTime > 0.0f && Animation.IsValid() && InAnimation != nullptr;
            FadeFrom         = bFade ? Animation : TStrongObjectPtr<CAnimation>();
            FadeFromTime     = CurrentTime;
            bFadeFromLooping = bLooping;
            FadeDuration     = bFade ? BlendTime : 0.0f;
            FadeElapsed      = 0.0f;
            Animation       = InAnimation;
            CurrentTime     = 0.0f;
            PreviousTime    = 0.0f;
            PlaybackSpeed   = Speed;
            bLooping        = bLoop;
            bPlaying        = (InAnimation != nullptr);
            bFinished       = false;
            bReachedEnd     = false;
            ShownSerial     = ++PlaySerial;
            bDirty          = true;
            ActiveNotifyStates.Reset();
        }

        // Takes up a play that another peer started, blended in from whatever was showing, or already over when it ended before this peer saw any of it.
        void ShowRemotePlay(float BlendTime);

        // Still has some of the clip to go, though the peer that started it may be done with it.
        bool IsAdvancing() const { return bPlaying || (bFinished && !bReachedEnd); }

        /** Stop playback and freeze the pose at the current time. */
        FUNCTION()
        void Pause()
        {
            bPlaying = false;
        }

        /** Resume playback from the current time without resetting it. */
        FUNCTION()
        void Resume()
        {
            if (Animation.IsValid())
            {
                bPlaying  = true;
                bFinished = false;
            }
        }

        /**
         * Stop playback and snap back to time 0. Leaves the pose in its bind
         * pose on the next sample so the mesh visibly returns to rest.
         */
        FUNCTION()
        void Stop()
        {
            bPlaying    = false;
            CurrentTime = 0.0f;
            bFinished   = false;
            bDirty      = true;
        }

        /** True while a non-looping clip has run to completion. */
        FUNCTION()
        bool IsFinished() const { return bFinished; }

        /** True while the component is actively advancing the animation. */
        FUNCTION()
        bool IsPlaying() const { return bPlaying; }
    };
}
