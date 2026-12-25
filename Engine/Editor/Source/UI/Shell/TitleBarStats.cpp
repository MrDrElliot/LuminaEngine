#include "TitleBarStats.h"

#include <imgui.h>
#include "Containers/StringFormat.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectArray.h"
#include "Core/Object/ObjectCore.h"
#include "Platform/GenericPlatform.h"
#include "Platform/Process/PlatformProcess.h"
#include "Platform/Time/PlatformTime.h"
#include "Renderer/RHI.h"
#include "Renderer/RHIDiagnostics.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    namespace
    {
        // Time constants in seconds to reach 63% of a step, so settling is frame rate independent.
        constexpr float  kFrameTimeSmoothingSeconds = 0.2f;
        constexpr float  kMemorySmoothingSeconds = 1.0f;

        // The readouts query the OS and the GPU driver and their text is measured, so they refresh a few times a second rather than every frame.
        constexpr double kStatsSampleSeconds = 0.25;
        constexpr double kLongestSampleGapSeconds = 10.0;

        constexpr float  kBytesPerMiB = float(Constants::kMiB);
        constexpr float  kMiBPerGiB = 1024.0f;

        float SmoothingWeight(float ElapsedSeconds, float TimeConstantSeconds)
        {
            return ElapsedSeconds <= 0.0f ? 1.0f : 1.0f - Math::Exp(-ElapsedSeconds / TimeConstantSeconds);
        }

        TFixedString<48> FormatMemoryAmount(float MiB)
        {
            TFixedString<48> Result;
            if (MiB >= kMiBPerGiB)
            {
                FormatTo(Result, "{:.1f} GiB", MiB / kMiBPerGiB);
            }
            else
            {
                FormatTo(Result, "{:.0f} MiB", MiB);
            }
            return Result;
        }
    }

    void FTitleBarStats::Update(float DeltaSeconds)
    {
        // Smoothed as a time rather than a rate, since the mean of a reciprocal is not the reciprocal of the mean.
        FrameTimeMs.Add(DeltaSeconds * 1000.0f, SmoothingWeight(DeltaSeconds, kFrameTimeSmoothingSeconds));

        const double NowSeconds = PlatformTime::Seconds();
        const double SinceSample = NowSeconds - LastSampleSeconds;
        if (LastSampleSeconds >= 0.0 && SinceSample < kStatsSampleSeconds)
        {
            return;
        }

        LastSampleSeconds = NowSeconds;
        SampleMemory(SmoothingWeight((float)Math::Min(SinceSample, kLongestSampleGapSeconds), kMemorySmoothingSeconds));
        ComposeText();
    }

    void FTitleBarStats::SampleMemory(float Weight)
    {
        MemoryMiB.Add((float)Platform::GetProcessMemoryUsageBytes() / kBytesPerMiB, Weight);

        // Host-visible heaps are system RAM already counted in the working set, so they would double-count.
        RHI::FGPUMemoryStats GPUStats;
        RHI::GetGPUMemoryStats(GPUStats);

        uint64 UsedBytes = 0;
        uint64 BudgetBytes = 0;
        for (const RHI::FGPUMemoryHeapStats& Heap : GPUStats.Heaps)
        {
            if (Heap.bDeviceLocal)
            {
                UsedBytes   += Heap.UsageBytes;
                BudgetBytes += Heap.BudgetBytes;
            }
        }
        GPUMemoryMiB.Add((float)UsedBytes / kBytesPerMiB, Weight);
        GPUBudgetMiB = (float)BudgetBytes / kBytesPerMiB;
    }

    void FTitleBarStats::ComposeText()
    {
        Entries[0] = { "FPS", "Frame rate, smoothed." };
        FormatTo(Entries[0].Value, "{:.0f}", FrameTimeMs.Value > 0.0f ? 1000.0f / FrameTimeMs.Value : 0.0f);

        Entries[1] = { "Frame", "Frame time, smoothed." };
        FormatTo(Entries[1].Value, "{:.2f} ms", FrameTimeMs.Value);

        Entries[2] = { "Objects", "Live CObjects." };
        FormatTo(Entries[2].Value, "{}", Object::Internal::GetNumAliveObjects());

        Entries[3] = { "RAM", "Process working set (matches Task Manager), smoothed.", FormatMemoryAmount(MemoryMiB.Value) };

        Entries[4] = { "VRAM", "Device-local GPU memory in use against the driver's budget for this process, smoothed. "
                               "Includes memory other processes forced us to share." };
        if (GPUBudgetMiB >= kMiBPerGiB)
        {
            FormatTo(Entries[4].Value, "{:.1f} / {:.1f} GiB", GPUMemoryMiB.Value / kMiBPerGiB, GPUBudgetMiB / kMiBPerGiB);
        }
        else if (GPUBudgetMiB > 0.0f)
        {
            FormatTo(Entries[4].Value, "{:.0f} / {:.0f} MiB", GPUMemoryMiB.Value, GPUBudgetMiB);
        }
        else
        {
            Entries[4].Value = FormatMemoryAmount(GPUMemoryMiB.Value);
        }

        const float Scale = ImGuiX::GetUIScale();
        LabelGap = 5.0f * Scale;
        EntryGap = 16.0f * Scale;

        // One gap of slack, since the strings change width and a pixel short clips the last character.
        Width = EntryGap * (float)(std::size(Entries) - 1) + ImGui::GetStyle().ItemSpacing.x;
        for (const FEntry& Entry : Entries)
        {
            Width += ImGui::CalcTextSize(Entry.Label).x + LabelGap + ImGui::CalcTextSize(*Entry.Value).x;
        }
    }

    void FTitleBarStats::Draw() const
    {
        for (const FEntry& Entry : Entries)
        {
            if (&Entry != Entries)
            {
                ImGui::SameLine(0.0f, EntryGap);
            }

            ImGui::BeginGroup();
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
            ImGui::TextUnformatted(Entry.Label);
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, LabelGap);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::WithAlpha(EditorColors::TextPrimary(), 0.78f));
            ImGui::TextUnformatted(*Entry.Value);
            ImGui::PopStyleColor();
            ImGui::EndGroup();
            ImGuiX::TextTooltip("{}", Entry.Tooltip);
        }
    }
}
