#include "RuntimePCH.h"
#include "DynamicResolution.h"

namespace Lumina
{
    namespace
    {
        // The GPU misses a refresh when it finishes just after it, so the budget stops short of the whole frame.
        constexpr float kBudgetShare      = 0.95f;
        constexpr float kWellOverShare    = 1.25f;
        constexpr int32 kFramesToLower    = 4;
        constexpr int32 kFramesToRaise    = 32;
        constexpr int32 kLongestWait      = 1024;
        constexpr float kAverageWeight    = 0.125f;

        // A raise is only worth trying when it should still leave this much of the budget.
        constexpr float kRoomShare        = 0.92f;

        // With this much to spare the load has clearly changed, so a step refused before is worth taking again.
        constexpr float kPlentyShare      = 0.75f;

        // A GPU that slows its clocks under light load looks busier than it is, so now and then a raise is tried anyway.
        constexpr int32 kFramesToProbe    = 240;

        // Shadows, culling and simulation cost the same at any resolution, so a drop saves less than the pixels it removes.
        constexpr float kFixedCostShare   = 0.3f;

        // Long enough for a raise to have shown up in the average.
        constexpr int32 kFramesToTrustRaise = 64;
    }

    void FDynamicResolution::SetTarget(float InFrameMs, float InMinScale)
    {
        if (InFrameMs <= 0.0f)
        {
            const float LastDrawnScale = DrawnScale;
            *this = FDynamicResolution();
            DrawnScale = LastDrawnScale;
            return;
        }
        FrameMs  = InFrameMs;
        MinScale = InMinScale;
    }

    int32 FDynamicResolution::LowestLevel() const
    {
        return (int32)Math::Ceil((1.0f - MinShare) / kStep - 0.001f);
    }

    float FDynamicResolution::ChooseScale(float MaxScale, float LowestScale)
    {
        MinShare   = Math::Clamp(Math::Max(MinScale, LowestScale) / Math::Max(MaxScale, 0.01f), 0.01f, 1.0f);
        Level      = Math::Min(Level, LowestLevel());
        FrameShare = GetShare();
        return MaxScale * FrameShare;
    }

    float FDynamicResolution::TakeFrameShare()
    {
        const float Share = FrameShare;
        FrameShare = 0.0f;
        return Share;
    }

    void FDynamicResolution::MoveTo(int32 NewLevel)
    {
        Level          = NewLevel;
        FramesAtLevel  = 0;
        FramesWellOver = 0;
        FramesWithRoom = 0;
        FramesInBudget = 0;
    }

    void FDynamicResolution::Lower(float GPUMs)
    {
        if (Level >= LowestLevel())
        {
            return;
        }

        if (bRaisedLast)
        {
            // The step below held until a moment ago, so there is nothing to work out.
            RefusedWait  = Level == RefusedLevel ? Math::Min(RefusedWait * 2, kLongestWait) : kFramesToProbe;
            RefusedLevel = Level;
            bRaisedLast  = false;
            MoveTo(Level + 1);
            return;
        }

        const float Wanted    = FrameMs * kBudgetShare * kRoomShare / GPUMs;
        const float PixelPart = Math::Max((Wanted - kFixedCostShare) / (1.0f - kFixedCostShare), 0.0f);
        const float Share     = GetShare() * Math::Sqrt(PixelPart);
        const int32 NewLevel  = (int32)Math::Ceil((1.0f - Share) / kStep - 0.001f);
        MoveTo(Math::Clamp(NewLevel, Level + 1, LowestLevel()));
    }

    void FDynamicResolution::OnFrameFinished(float GPUMs, float Share)
    {
        // A frame still on the GPU when the resolution last changed says nothing about the one in use.
        if (!IsEnabled() || GPUMs <= 0.0f || Share != GetShare())
        {
            return;
        }

        // A lone long frame is a load or a compile that no resolution would have saved, so it counts for little and only two in a row act at once.
        const float Budget   = FrameMs * kBudgetShare;
        const float WellOver = Budget * kWellOverShare;
        const float Counted  = Math::Min(GPUMs, WellOver);
        AverageMs      = FramesAtLevel == 0 ? Counted : AverageMs + (Counted - AverageMs) * kAverageWeight;
        FramesWellOver = GPUMs > WellOver ? FramesWellOver + 1 : 0;
        ++FramesAtLevel;
        if (FramesWellOver >= 2 || (FramesAtLevel >= kFramesToLower && AverageMs > Budget))
        {
            Lower(FramesWellOver >= 2 ? GPUMs : AverageMs);
            return;
        }

        if (bRaisedLast && FramesAtLevel > kFramesToTrustRaise)
        {
            bRaisedLast  = false;
            RefusedLevel = Level == RefusedLevel ? -1 : RefusedLevel;
        }
        if (Level == 0)
        {
            return;
        }

        // Every part of the frame is taken to grow with the pixels, which errs on the side of staying put.
        const float Raised = Math::Max(1.0f - (float)(Level - 1) * kStep, MinShare) / GetShare();
        const float RaisedMs = AverageMs * Raised * Raised;
        FramesWithRoom = RaisedMs < Budget * kRoomShare ? FramesWithRoom + 1 : 0;
        FramesInBudget = AverageMs < Budget ? FramesInBudget + 1 : 0;

        const int32 Refused = Level - 1 == RefusedLevel && RaisedMs > Budget * kPlentyShare ? RefusedWait : 0;
        if (FramesWithRoom >= Math::Max(kFramesToRaise, Refused) || FramesInBudget >= Math::Max(kFramesToProbe, Refused))
        {
            MoveTo(Level - 1);
            bRaisedLast = true;
        }
    }
}
