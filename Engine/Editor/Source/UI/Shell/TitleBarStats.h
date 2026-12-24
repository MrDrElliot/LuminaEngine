#pragma once

#include "Containers/String.h"

namespace Lumina
{
    // The frame rate and memory readouts at the right of the title bar, measured so the bar can leave them exactly the room they need.
    class FTitleBarStats
    {
    public:

        void Update(float DeltaSeconds);
        void Draw() const;

        NODISCARD float GetWidth() const { return Width; }

    private:

        struct FEntry
        {
            const char*      Label   = nullptr;
            const char*      Tooltip = nullptr;
            TFixedString<48> Value;
        };

        // Eases toward each sample, starting on the first one.
        struct FSmoothedValue
        {
            float Value = 0.0f;

            void Add(float Sample, float Weight) { Value = Value <= 0.0f ? Sample : Value + (Sample - Value) * Weight; }
        };

        void SampleMemory(float Weight);
        void ComposeText();

        FSmoothedValue  FrameTimeMs;
        FSmoothedValue  MemoryMiB;
        FSmoothedValue  GPUMemoryMiB;
        float           GPUBudgetMiB = 0.0f;
        double          LastSampleSeconds = -1.0;

        FEntry          Entries[5];
        float           LabelGap = 0.0f;
        float           EntryGap = 0.0f;
        float           Width    = 0.0f;
    };
}
