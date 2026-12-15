#pragma once

#include "Core/Math/Easing.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "Core/Object/ObjectMacros.h"
#include "Scripting/ScriptCallback.h"
#include "Containers/String.h"
#include "World/ECS/Entity.h"
#include "World/Subsystems/TweenManager.h"
#include "World/Subsystems/TweenTypes.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "TweenSubsystem.generated.h"

namespace Lumina
{
    class CCurveAsset;

    // Script tweens, built step by step on a handle from CreateHandle.
    REFLECT()
    class RUNTIME_API CTweenSubsystem : public CWorldSubsystem
    {
        GENERATED_BODY()

    public:

        /** Starts an empty tween. Owner ties its lifetime to that entity. */
        FUNCTION()
        STweenHandle CreateHandle(ECS::FEntity Owner);

        FUNCTION()
        void MoveTo(STweenHandle Tween, ECS::FEntity Target, FVector3 Destination, float Duration);

        FUNCTION()
        void RotateTo(STweenHandle Tween, ECS::FEntity Target, FQuat Destination, float Duration);

        FUNCTION()
        void ScaleTo(STweenHandle Tween, ECS::FEntity Target, FVector3 Destination, float Duration);

        // Relative to wherever Target is when the step begins. ScaleBy multiplies, so a factor of two doubles.
        FUNCTION()
        void MoveBy(STweenHandle Tween, ECS::FEntity Target, FVector3 Offset, float Duration);

        FUNCTION()
        void RotateBy(STweenHandle Tween, ECS::FEntity Target, FQuat Delta, float Duration);

        FUNCTION()
        void ScaleBy(STweenHandle Tween, ECS::FEntity Target, FVector3 Factor, float Duration);

        // A kick toward Punch that swings back and settles, rotation in degrees. Vibrato counts the swings.
        FUNCTION()
        void Punch(STweenHandle Tween, ECS::FEntity Target, ETweenTransformChannel Channel, FVector3 Punch, float Duration, int32 Vibrato, float Elasticity);

        // A decaying random wobble of up to Strength on each axis, rotation in degrees.
        FUNCTION()
        void Shake(STweenHandle Tween, ECS::FEntity Target, ETweenTransformChannel Channel, FVector3 Strength, float Duration, int32 Vibrato);

        /** Interpolates a bare number, reporting each value to OnValue until the tween is destroyed. */
        FUNCTION(CallbackArg = float)
        void ValueTo(STweenHandle Tween, float From, float To, float Duration, SScriptCallback OnValue);

        // The payload is the address of the value, read by the callback before it returns.
        FUNCTION(CallbackArg = FVector2)
        void ValueToVector2(STweenHandle Tween, FVector2 From, FVector2 To, float Duration, SScriptCallback OnValue);

        FUNCTION(CallbackArg = FVector3)
        void ValueToVector3(STweenHandle Tween, FVector3 From, FVector3 To, float Duration, SScriptCallback OnValue);

        FUNCTION(CallbackArg = FVector4)
        void ValueToVector4(STweenHandle Tween, FVector4 From, FVector4 To, float Duration, SScriptCallback OnValue);

        // Slerps, so a wide turn follows the arc.
        FUNCTION(CallbackArg = FQuat)
        void ValueToQuat(STweenHandle Tween, FQuat From, FQuat To, float Duration, SScriptCallback OnValue);

        // Drives a reflected property on Target's component, named by type and a dotted path, with no script call per frame.
        FUNCTION()
        void PropertyToFloat(STweenHandle Tween, ECS::FEntity Target, const FString& Component, const FString& Path, float To, float Duration);

        FUNCTION()
        void PropertyToVector2(STweenHandle Tween, ECS::FEntity Target, const FString& Component, const FString& Path, FVector2 To, float Duration);

        FUNCTION()
        void PropertyToVector3(STweenHandle Tween, ECS::FEntity Target, const FString& Component, const FString& Path, FVector3 To, float Duration);

        FUNCTION()
        void PropertyToVector4(STweenHandle Tween, ECS::FEntity Target, const FString& Component, const FString& Path, FVector4 To, float Duration);

        FUNCTION()
        void PropertyToQuat(STweenHandle Tween, ECS::FEntity Target, const FString& Component, const FString& Path, FQuat To, float Duration);

        /** Dead time, for spacing steps apart. */
        FUNCTION()
        void Interval(STweenHandle Tween, float Duration);

        /** Runs OnCall when the sequence reaches this step. */
        FUNCTION()
        void Call(STweenHandle Tween, SScriptCallback OnCall);

        /** Runs OnFinished after the last step, including after the final loop. */
        FUNCTION()
        void OnFinished(STweenHandle Tween, SScriptCallback OnFinished);

        // Runs as each pass ends and another begins, with the passes completed so far as the payload.
        FUNCTION(CallbackArg = int)
        void OnLoop(STweenHandle Tween, SScriptCallback OnLoop);

        // Runs as each step ends, with that step's index as the payload.
        FUNCTION(CallbackArg = int)
        void OnStep(STweenHandle Tween, SScriptCallback OnStep);

        /** Transition, Ease and Delay all apply to the step that was added last. */
        FUNCTION()
        void Trans(STweenHandle Tween, EEaseTransition Transition);

        FUNCTION()
        void Ease(STweenHandle Tween, EEaseType Ease);

        // Shapes the last step with the curve over its keyed time range, replacing Trans and Ease.
        FUNCTION()
        void EaseCurve(STweenHandle Tween, CCurveAsset* Curve);

        FUNCTION()
        void Delay(STweenHandle Tween, float Seconds);

        /** Runs the last step alongside the one before it rather than after it. */
        FUNCTION()
        void Parallel(STweenHandle Tween);

        /** Zero or less loops forever. */
        FUNCTION()
        void SetLoops(STweenHandle Tween, int32 Count);

        FUNCTION()
        void SetLoopMode(STweenHandle Tween, ETweenLoopMode Mode);

        FUNCTION()
        void SetSpeedScale(STweenHandle Tween, float Scale);

        // Runs on real time, through world pause and time dilation.
        FUNCTION()
        void SetIgnoreTimeScale(STweenHandle Tween, bool bIgnore);

        FUNCTION()
        void SetPaused(STweenHandle Tween, bool bPaused);

        /** Stops where it is; whatever it was driving keeps its current value. */
        FUNCTION()
        void Kill(STweenHandle Tween);

        // Jumps to the end of the current pass, running every step and OnFinished on the way.
        FUNCTION()
        void Complete(STweenHandle Tween);

        FUNCTION()
        bool IsRunning(STweenHandle Tween);

        // Seconds into the current pass.
        FUNCTION()
        float GetElapsed(STweenHandle Tween);

        // The length of one pass.
        FUNCTION()
        float GetDuration(STweenHandle Tween);

        FUNCTION()
        float GetProgress(STweenHandle Tween);

        FUNCTION()
        int32 GetCompletedLoops(STweenHandle Tween);

        void OnTeardown() override;

        // The world's resource, so CTweenSystem and this subsystem share one instance.
        FTweenManager& GetTweenManager() { return *EnsureTweenManager(); }

    private:

        // Rebuilt per call, since the builder is just the manager plus a generational handle.
        FTween Resolve(STweenHandle Tween);

        FTweenManager* EnsureTweenManager() const;
    };
}
