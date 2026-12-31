#pragma once

#include "UI/Core/UIElement.h"

namespace Lumina
{
    class FUIStyleSet;

    struct FUIKey
    {
        float    Time = 0.0f;
        FUIValue Value;
        FUITween Tween;
    };

    // One property on its way through a list of values.
    struct FUITrack
    {
        EUIProp            Prop = EUIProp::Count;
        TVector<FUIKey, 2> Keys;
        FUIValue           Current;
        double             LastTime = 0.0;
        float              Duration = 0.0f;
        float              Elapsed = 0.0f;
        int32              Iterations = 1;
        int32              Iteration = 0;
        bool               bTransition = false;
        // Asked for by a script, so the value stays once the track is done.
        bool               bKeep = false;
        bool               bAlternate = false;
        bool               bReversed = false;

        // Sets Current and returns whether the track has come to its end.
        bool Advance(double Time, const FUIUnits& Units);
        // How far the track is between its two keys, after easing.
        NODISCARD float Progress(int32& OutFrom, int32& OutTo) const;
    };

    struct FUIAnimationState
    {
        TVector<FUITrack> Tracks;

        void Transition(const FUITransition& Transition, EUIProp Prop, const FUIValue& From, const FUIValue& To, double Time);
        // Drops transitions the element no longer asks for.
        void KeepTransitions(const FUITransitionList* List);
        void Animate(const FUIAnimationList* List, const FUIStyleSet& Styles, const FUIComputedStyle& Style, const FUIVariables* Variables, double Time);
        // Moves one property to a value from wherever it is, for changes a script asks for.
        void Move(EUIProp Prop, const FUIValue& From, const FUIValue& To, const FUITransition& Way, int32 Iterations, bool bAlternate, double Time);
    };

    namespace UIAnimation
    {
        // Moves every animated element of a page forward, dropping what is finished.
        void Advance(FUIDocument& Document);
    }
}
