#include "RuntimePCH.h"
#include "SimpleAnimationComponent.h"

#include "Assets/AssetTypes/Mesh/Animation/Animation.h"

namespace Lumina
{
    bool SSimpleAnimationComponent::IsNotifyStateActive(const FName& NotifyName) const
    {
        if (!Animation.IsValid())
        {
            return false;
        }

        const TVector<FAnimationNotifyState>& States = Animation->GetNotifyStates();
        for (int32 Index : ActiveNotifyStates)
        {
            if (Index >= 0 && Index < States.Num() && States[Index].NotifyName == NotifyName)
            {
                return true;
            }
        }
        return false;
    }

    void SSimpleAnimationComponent::ShowRemotePlay(float BlendTime)
    {
        const bool bFirstSeen = !ShownClip.IsValid();
        const bool bFade = !bFirstSeen && Animation.IsValid();
        FadeFrom         = bFade ? ShownClip : TStrongObjectPtr<CAnimation>();
        FadeFromTime     = CurrentTime;
        bFadeFromLooping = true;
        FadeDuration     = bFade ? BlendTime : 0.0f;
        FadeElapsed      = 0.0f;
        CurrentTime      = bFirstSeen && bFinished && Animation.IsValid() ? Animation->GetDuration() : 0.0f;
        PreviousTime     = CurrentTime;
        bReachedEnd      = bFirstSeen && bFinished;
        ShownSerial      = PlaySerial;
        bDirty           = true;
        ActiveNotifyStates.Reset();
    }

    float SSimpleAnimationComponent::GetCurveValue(const FName& CurveName, float Default) const
    {
        return Animation.IsValid() ? Animation->EvaluateCurve(CurveName, CurrentTime, Default) : Default;
    }
}
