#include <gtest/gtest.h>

#include "Config/EngineSettings.h"
#include "Config/GameUserSettings.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectCore.h"
#include "Renderer/DynamicResolution.h"

using namespace Lumina;

namespace
{
    constexpr float kFrameMs       = 1000.0f / 60.0f;
    constexpr int32 kFramesInFlight = 2;

    // A GPU whose frame costs a fixed part and a part that follows the pixels, answering a few frames late as a real one does.
    struct FFakeGPU
    {
        FDynamicResolution Resolution;
        float              FixedMs = 3.0f;
        float              PixelMs = 10.0f;
        float              MaxScale = 1.0f;
        float              Scale    = 1.0f;
        int32              NumChanges = 0;

        struct FFrame { float Ms; float Share; };
        TVector<FFrame> InFlight;

        explicit FFakeGPU(float MinScale = 0.5f, float FrameMs = kFrameMs) { Resolution.SetTarget(FrameMs, MinScale); }

        float Cost() const { return FixedMs + PixelMs * Scale * Scale; }

        void Run(int32 Frames, float SpikeMs = 0.0f)
        {
            for (int32 i = 0; i < Frames; ++i)
            {
                if (InFlight.Num() == kFramesInFlight)
                {
                    Resolution.OnFrameFinished(InFlight[0].Ms, InFlight[0].Share);
                    InFlight.RemoveAt(0);
                }
                const float Last = Scale;
                Scale = Resolution.ChooseScale(MaxScale);
                NumChanges += Scale != Last ? 1 : 0;
                InFlight.Add({ .Ms = Cost() + SpikeMs, .Share = Resolution.TakeFrameShare() });
            }
        }
    };
}

TEST(DynamicResolution, StaysFullWhileTheGPUKeepsUp)
{
    FFakeGPU GPU;
    GPU.Run(600);
    EXPECT_EQ(GPU.Scale, 1.0f);
    EXPECT_EQ(GPU.NumChanges, 0);
}

TEST(DynamicResolution, DropsUnderTheBudgetWithinAFewFramesAndHolds)
{
    FFakeGPU GPU;
    GPU.PixelMs = 22.0f;
    GPU.Run(20);
    EXPECT_LT(GPU.Cost(), kFrameMs);
    EXPECT_GT(GPU.Scale, 0.5f);

    // A minute of a load between two steps. Each refused try is two changes and doubles the wait for the next.
    GPU.NumChanges = 0;
    GPU.Run(3600);
    EXPECT_LT(GPU.Cost(), kFrameMs);
    EXPECT_LE(GPU.NumChanges, 14);
}

TEST(DynamicResolution, ComesBackOnceTheLoadPasses)
{
    FFakeGPU GPU;
    GPU.PixelMs = 30.0f;
    GPU.Run(60);
    EXPECT_LT(GPU.Scale, 0.8f);

    GPU.PixelMs = 8.0f;
    GPU.Run(600);
    EXPECT_EQ(GPU.Scale, 1.0f);
}

TEST(DynamicResolution, OneLongFrameChangesNothing)
{
    FFakeGPU GPU;
    GPU.Run(60);
    GPU.Run(1, 80.0f);
    GPU.Run(60);
    EXPECT_EQ(GPU.NumChanges, 0);
}

TEST(DynamicResolution, NeverGoesBelowTheLowestOrAboveTheChosenScale)
{
    FFakeGPU GPU(0.5f);
    GPU.MaxScale = 2.0f / 3.0f;
    GPU.PixelMs  = 400.0f;
    GPU.Run(120);
    EXPECT_FLOAT_EQ(GPU.Scale, 0.5f);

    GPU.PixelMs = 1.0f;
    GPU.Run(900);
    EXPECT_FLOAT_EQ(GPU.Scale, 2.0f / 3.0f);

    // A render resolution already under the lowest leaves nothing to take away.
    FFakeGPU Low(0.5f);
    Low.MaxScale = 1.0f / 3.0f;
    Low.PixelMs  = 400.0f;
    Low.Run(120);
    EXPECT_FLOAT_EQ(Low.Scale, 1.0f / 3.0f);

    // An upscaler that takes nothing but its own size holds the resolution still.
    EXPECT_FLOAT_EQ(Low.Resolution.ChooseScale(0.5f, 0.5f), 0.5f);
}

// A slowed-down GPU reads as busy however little it has to do, which would otherwise pin the resolution low for good.
TEST(DynamicResolution, TriesARaiseEvenWhenTheGPULooksBusy)
{
    FFakeGPU GPU;
    GPU.PixelMs = 30.0f;
    GPU.Run(60);
    const float Lowered = GPU.Scale;
    ASSERT_LT(Lowered, 1.0f);

    GPU.FixedMs = kFrameMs * 0.9f;
    GPU.PixelMs = 0.0f;
    GPU.Run(300);
    EXPECT_GT(GPU.Scale, Lowered);
}

TEST(DynamicResolution, OffForgetsWhatItLearned)
{
    FFakeGPU GPU;
    GPU.PixelMs = 60.0f;
    GPU.Run(60);
    EXPECT_LT(GPU.Scale, 1.0f);

    GPU.Resolution.SetTarget(0.0f, 0.5f);
    EXPECT_FALSE(GPU.Resolution.IsEnabled());
    GPU.Resolution.SetTarget(kFrameMs, 0.5f);
    EXPECT_EQ(GPU.Resolution.ChooseScale(1.0f), 1.0f);
}

TEST(DynamicResolution, APlayerStartsFromWhatTheProjectHas)
{
    CRendererSettings& Project = *GetMutableDefault<CRendererSettings>();
    const float Before = Project.DynamicResolutionMinPercentage;
    Project.DynamicResolutionMinPercentage = 33.0f;

    TStrongObjectPtr<CGameUserSettings> Player = NewObject<CGameUserSettings>();
    Player->OverrideDynamicResolution(true);
    EXPECT_FLOAT_EQ(Player->DynamicResolutionMinPercentage, 33.0f);

    // A choice already made is the player's own.
    Player->DynamicResolutionMinPercentage = 67.0f;
    Player->OverrideDynamicResolution(true);
    EXPECT_FLOAT_EQ(Player->DynamicResolutionMinPercentage, 67.0f);

    Project.DynamicResolutionMinPercentage = Before;
}
