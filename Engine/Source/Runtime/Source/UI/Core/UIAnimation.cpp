#include "UIAnimation.h"

#include "Containers/Algorithm.h"
#include "UI/Core/UIContext.h"

namespace Lumina
{
    float FUITrack::Progress(int32& OutFrom, int32& OutTo) const
    {
        const float At = bReversed ? Duration - Elapsed : Elapsed;
        const int32 Found = Keys.IndexOfByPredicate([&](const FUIKey& Key) { return Key.Time >= At; });
        OutTo = Found >= 0 ? Found : Keys.Num() - 1;
        OutFrom = Math::Max(OutTo - 1, 0);
        constexpr float kShortestSpan = 1e-3f;
        const float Span = Keys[OutTo].Time - Keys[OutFrom].Time;
        return Keys[OutTo].Tween(Span > kShortestSpan ? Math::Clamp((At - Keys[OutFrom].Time) / Span, 0.0f, 1.0f) : 0.0f);
    }

    bool FUITrack::Advance(double Time, const FUIUnits& Units)
    {
        // A long hitch must not swallow a whole animation.
        constexpr float kLongestStep = 0.1f;
        const float Step = Math::Min(float(Time - LastTime), kLongestStep);
        if (Step <= 0.0f || Keys.Num() < 2)
        {
            return false;
        }
        LastTime = Time;
        Elapsed += Step;
        bool bDone = false;
        if (Elapsed >= Duration)
        {
            ++Iteration;
            bDone = Iterations >= 0 && Iteration >= Iterations;
            Elapsed = bDone ? Duration : Elapsed - Duration;
            bReversed ^= !bDone && bAlternate;
        }
        int32 From = 0;
        int32 To = 0;
        const float T = Progress(From, To);
        if (bDone)
        {
            Current = (bReversed ? Keys[0] : Keys.Last()).Value;
        }
        else if (!UIStyle::Interpolate(Prop, Keys[From].Value, Keys[To].Value, T, Units, Current))
        {
            Current = Keys[T < 0.5f ? From : To].Value;
        }
        return bDone;
    }

    void FUIAnimationState::Transition(const FUITransition& Transition, EUIProp Prop, const FUIValue& From, const FUIValue& To, double Time)
    {
        const int32 Index = Tracks.IndexOfByPredicate([&](const FUITrack& Track) { return Track.Prop == Prop; });
        if (Index >= 0 && !Tracks[Index].bTransition)
        {
            return;
        }
        float Duration = Transition.Duration;
        if (Index >= 0)
        {
            int32 First = 0;
            int32 Second = 0;
            Duration *= 1.0f - (1.0f - Tracks[Index].Progress(First, Second)) * Transition.ReverseAdjustment;
        }
        FUITrack& Track = Index >= 0 ? Tracks[Index] : Tracks.AddDefaultedGetRef();
        Track = FUITrack();
        Track.Prop = Prop;
        Track.Keys.Add({ 0.0f, From, {} });
        Track.Keys.Add({ Duration, To, Transition.Tween });
        Track.Current = From;
        Track.LastTime = Time + double(Transition.Delay);
        Track.Duration = Duration;
        Track.bTransition = true;
    }

    void FUIAnimationState::KeepTransitions(const FUITransitionList* List)
    {
        Tracks.RemoveAll([&](const FUITrack& Track) { return Track.bTransition && (!List || !List->Find(Track.Prop)); });
    }

    void FUIAnimationState::Animate(const FUIAnimationList* List, const FUIStyleSet& Styles, const FUIComputedStyle& Style, const FUIVariables* Variables, double Time)
    {
        Tracks.RemoveAll([](const FUITrack& Track) { return !Track.bTransition && !Track.bKeep; });
        if (!List)
        {
            return;
        }
        for (const FUIAnimationDesc& Desc : List->Animations)
        {
            const FUIKeyframes* Keyframes = Styles.FindKeyframes(Desc.Name);
            if (!Keyframes || Desc.bPaused || Keyframes->Frames.IsEmpty())
            {
                continue;
            }
            for (const EUIProp Prop : Keyframes->Props)
            {
                if (Tracks.ContainsByPredicate([&](const FUITrack& Track) { return Track.Prop == Prop; }))
                {
                    continue;
                }
                FUITrack& Track = Tracks.AddDefaultedGetRef();
                Track.Prop = Prop;
                Track.LastTime = Time + double(Desc.Delay);
                Track.Duration = Desc.Duration;
                Track.Iterations = Desc.Iterations;
                Track.bAlternate = Desc.bAlternate;
                for (const FUIKeyframe& Frame : Keyframes->Frames)
                {
                    const int32 Found = Frame.Decls.IndexOfByPredicate([&](const FUIPropertyDecl& Decl) { return Decl.Prop == Prop; });
                    FUIPropertyDecl Decl = Found >= 0 ? Frame.Decls[Found] : FUIPropertyDecl();
                    if (Found < 0 || (Decl.Value.Unit == EUIUnit::Pending && !UIStyle::ReadPending(Frame.Decls[Found], Variables, Decl)))
                    {
                        continue;
                    }
                    Decl.Value = Decl.Value.Unit == EUIUnit::CurrentColor ? FUIValue::MakeColor(Style.Ink.Color) : Decl.Value;
                    Track.Keys.Add({ Frame.At * Desc.Duration, Decl.Value, Desc.Tween });
                }
                if (Track.Keys.IsEmpty())
                {
                    Tracks.Pop();
                    continue;
                }
                // Without a value at either end the property starts from and returns to what it is anyway.
                if (Track.Keys[0].Time > 0.0f)
                {
                    Track.Keys.Insert({ 0.0f, UIStyle::Read(Style, Prop), Desc.Tween }, 0);
                }
                if (Track.Keys.Last().Time < Desc.Duration)
                {
                    Track.Keys.Add({ Desc.Duration, UIStyle::Read(Style, Prop), Desc.Tween });
                }
                // Shows from the very frame it starts in, or the element would flash up first.
                if (Desc.Delay <= 0.0f)
                {
                    Track.Current = Track.Keys[0].Value;
                }
            }
        }
    }

    void FUIAnimationState::Move(EUIProp Prop, const FUIValue& From, const FUIValue& To, const FUITransition& Way, int32 Iterations, bool bAlternate, double Time)
    {
        Tracks.RemoveAll([&](const FUITrack& Track) { return Track.Prop == Prop; });
        FUITrack& Track = Tracks.AddDefaultedGetRef();
        Track.Prop = Prop;
        Track.Keys.Add({ 0.0f, From, {} });
        Track.Keys.Add({ Way.Duration, To, Way.Tween });
        Track.Current = From;
        Track.LastTime = Time + double(Way.Delay);
        Track.Duration = Way.Duration;
        Track.Iterations = Iterations;
        Track.bAlternate = bAlternate;
        Track.bKeep = true;
    }

    void UIAnimation::Advance(FUIDocument& Document)
    {
        FUIContext& Context = Document.Context;
        for (int32 Index = 0; Index < Document.Animated.Num();)
        {
            FUIElement& Element = *Document.Animated[Index];
            TVector<FUITrack>& Tracks = Element.Animation->Tracks;
            if (Element.IsShown())
            {
                const FUIUnits Units = Element.Units();
                if (!Tracks.IsEmpty())
                {
                    Element.Note(EUIChange::Animated, UIStyle::PropertyName(Tracks[0].Prop));
                }
                for (int32 Slot = 0; Slot < Tracks.Num();)
                {
                    FUITrack& Track = Tracks[Slot];
                    if (!Track.Advance(Context.Time, Units))
                    {
                        ++Slot;
                        continue;
                    }
                    FUIElementEvent Event;
                    Event.Id = Track.bTransition ? EUIEvent::TransitionEnd : EUIEvent::AnimationEnd;
                    Event.Text = FString(UIStyle::PropertyName(Track.Prop));
                    Context.Queue(Element, Event);
                    if (Track.bKeep)
                    {
                        Element.SetProperty(Track.Prop, Track.Current);
                    }
                    Tracks.RemoveAt(Slot);
                }
                Element.DirtyCompute();
                Context.RequestUpdate();
            }
            if (Tracks.IsEmpty())
            {
                Element.Animation.Reset();
                Document.Animated.RemoveAtSwap(Index);
                continue;
            }
            ++Index;
        }
    }
}
