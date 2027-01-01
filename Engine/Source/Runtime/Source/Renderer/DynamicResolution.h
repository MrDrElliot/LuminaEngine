#pragma once

#include "Core/Math/Math.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    // Chooses how much of the render resolution to draw so the GPU keeps up with a frame rate. It knows no device, so tests drive it with made-up times.
    class FDynamicResolution
    {
    public:

        // Zero milliseconds turns it off, and the next time it starts again from the full resolution.
        RUNTIME_API void SetTarget(float InFrameMs, float InMinScale);

        NODISCARD bool IsEnabled() const { return FrameMs > 0.0f; }

        // The fraction of the display to draw this frame, given the most and least the view can use.
        RUNTIME_API float ChooseScale(float MaxScale, float LowestScale = 0.0f);

        // What the last view drew at, whether or not this chose it.
        void NoteDrawnScale(float Scale) { DrawnScale = Scale; }
        NODISCARD float GetDrawnScale() const { return DrawnScale; }

        // What ChooseScale picked since the last call, as the share of that most, or zero when nothing drew. The caller hands it back with the frame's time.
        RUNTIME_API float TakeFrameShare();

        RUNTIME_API void OnFrameFinished(float GPUMs, float Share);

        // One is the full render resolution.
        NODISCARD float GetShare() const { return Math::Max(1.0f - (float)Level * kStep, MinShare); }

        static constexpr float kStep = 0.05f;

    private:

        void Lower(float GPUMs);
        void MoveTo(int32 NewLevel);
        NODISCARD int32 LowestLevel() const;

        float FrameMs  = 0.0f;
        float MinScale = 1.0f;
        float MinShare = 1.0f;

        // Steps below the full resolution.
        int32 Level    = 0;

        float AverageMs      = 0.0f;
        int32 FramesAtLevel  = 0;
        int32 FramesWellOver = 0;
        int32 FramesWithRoom = 0;
        int32 FramesInBudget = 0;

        // The step a raise last had to be taken back from, and how long to wait before trying it again, which doubles each time.
        int32 RefusedLevel = -1;
        int32 RefusedWait  = 0;
        bool  bRaisedLast  = false;

        float FrameShare   = 0.0f;
        float DrawnScale   = 1.0f;
    };
}
