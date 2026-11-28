#pragma once

#include "Agent/AgentToolset.h"
#include "Agent/AgentTool.h"
#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Threading/Sync.h"
#include "Core/Threading/Thread.h"
#include "Memory/SmartPtr.h"

#include "MCPProfilerTools.generated.h"

namespace Lumina
{
    REFLECT()
    struct MCPEDITOR_API SProfilerCaptureParams
    {
        GENERATED_BODY()

        // How long to record while the editor keeps running, up to 60.
        PROPERTY()
        float Seconds = 5.0f;

        // Lifts the frame rate cap while recording, so the frame time shows the real cost rather than the cap.
        PROPERTY()
        bool bUncapFrameRate = true;

        // False returns at once with only CaptureFile set; read the results later with profiler.report.
        PROPERTY()
        bool bWait = true;

        // How many of the costliest CPU zones and GPU passes to report.
        PROPERTY()
        int32 Top = 20;

        // Only zones whose name contains this, case-insensitive.
        PROPERTY()
        FString Filter;

        // Rank by time in each zone minus its children, which finds the zone doing the work rather than its caller.
        PROPERTY()
        bool bSelfTime = false;
    };

    REFLECT()
    enum class EProfilerReportMode : uint8
    {
        Zones,
        Hitches,
    };

    REFLECT()
    struct MCPEDITOR_API SProfilerReportParams
    {
        GENERATED_BODY()

        PROPERTY()
        EProfilerReportMode Mode = EProfilerReportMode::Zones;

        // Hitches only. The trace to read. Empty reads the last capture.
        PROPERTY()
        FString CaptureFile;

        // Zones only, as are Filter and bSelfTime. See profiler.capture.
        PROPERTY()
        int32 Top = 20;

        PROPERTY()
        FString Filter;

        PROPERTY()
        bool bSelfTime = false;

        // Hitches only. Frames longer than this are hitches. Zero picks twice the median, and at least 8 ms over it.
        PROPERTY()
        float ThresholdMs = 0.0f;

        // Hitches only.
        PROPERTY()
        int32 MaxHitches = 8;

        // Hitches only. Zones to list per hitch, ranked by self time.
        PROPERTY()
        int32 TopZones = 10;
    };

    REFLECT()
    struct MCPEDITOR_API SProfilerZone
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        // Average cost per captured frame, which is what adds up to the frame time.
        PROPERTY()
        float MsPerFrame = 0.0f;

        PROPERTY()
        int32 Count = 0;

        PROPERTY()
        float MeanUs = 0.0f;

        PROPERTY()
        float MaxUs = 0.0f;
    };

    REFLECT()
    struct MCPEDITOR_API SProfilerCaptureResult
    {
        GENERATED_BODY()

        // The saved trace, which the Tracy profiler opens for the full timeline.
        PROPERTY()
        FString CaptureFile;

        // Why GPU pass timings are missing, empty when the GPU export worked.
        PROPERTY()
        FString GpuExportError;

        PROPERTY()
        int32 Frames = 0;

        // Wall-clock time from one frame to the next, which is what the frame rate follows.
        PROPERTY()
        float PeriodMs = 0.0f;

        // Time inside the frame zone, which leaves out the GPU fence wait that runs between frames.
        PROPERTY()
        float FrameMs = 0.0f;

        PROPERTY()
        float MaxFrameMs = 0.0f;

        // Time per frame the frame-rate limiter spent waiting, which is not work.
        PROPERTY()
        float LimiterMs = 0.0f;

        // Time per frame the CPU sat on the GPU fence, which marks a GPU-bound frame.
        PROPERTY()
        float GpuWaitMs = 0.0f;

        PROPERTY()
        TVector<SProfilerZone> Cpu;

        PROPERTY()
        TVector<SProfilerZone> Gpu;
    };

    REFLECT()
    struct MCPEDITOR_API SProfilerHitchZone
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        // Time inside this zone minus its children, summed over the hitch frame.
        PROPERTY()
        float SelfMs = 0.0f;

        PROPERTY()
        int32 Count = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SProfilerHitch
    {
        GENERATED_BODY()

        // Seconds from the start of the capture.
        PROPERTY()
        float AtSeconds = 0.0f;

        PROPERTY()
        float FrameMs = 0.0f;

        // Zones on the thread that runs the frame.
        PROPERTY()
        TVector<SProfilerHitchZone> GameThread;

        // Zones on every other thread during the same frame, merged by name.
        PROPERTY()
        TVector<SProfilerHitchZone> Workers;
    };

    REFLECT()
    struct MCPEDITOR_API SProfilerHitchResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString CaptureFile;

        // Leaves out the last frame, whose span to the next frame's start was never recorded.
        PROPERTY()
        int32 Frames = 0;

        PROPERTY()
        float MedianFrameMs = 0.0f;

        PROPERTY()
        float P99FrameMs = 0.0f;

        PROPERTY()
        float ThresholdMs = 0.0f;

        // Every frame over the threshold, though only the worst MaxHitches are broken down.
        PROPERTY()
        int32 HitchCount = 0;

        PROPERTY()
        TVector<SProfilerHitch> Hitches;
    };

    REFLECT()
    struct MCPEDITOR_API SProfilerReportResult
    {
        GENERATED_BODY()

        // Filled in Zones mode.
        PROPERTY()
        SProfilerCaptureResult Zones;

        // Filled in Hitches mode.
        PROPERTY()
        SProfilerHitchResult Hitches;
    };

    namespace MCP
    {
        // One capture at a time runs on its own thread, so the scene it measures can still be driven through other tools.
        struct FProfilerCaptureJob
        {
            FString File;
            FString Failure;
            int32 Seconds = 0;
            bool bCaptured = false;
            FThread Worker;
        };

        // Owned by FMCPEditorModule, which shuts it down before the DLL unloads.
        struct FProfilerToolsState
        {
            FMutex Mutex;
            TUniquePtr<FProfilerCaptureJob> Job;
            FString LastCaptureFile;

            void Shutdown();
        };

        struct FProfilerZoneTotals
        {
            double TotalNs = 0.0;
            double MaxNs = 0.0;
            int64 Count = 0;
        };

        MCPEDITOR_API TVector<FStringView> SplitProfilerFields(FStringView Line);

        // Adds one tracy-csvexport line to the totals, skipping the line while bHeaderPending is set and clearing it.
        MCPEDITOR_API void AddTracyZoneLine(FStringView Line, bool bGpuRows, bool& bHeaderPending, THashMap<FString, FProfilerZoneTotals>& Out);

        MCPEDITOR_API TVector<SProfilerZone> RankProfilerZones(const THashMap<FString, FProfilerZoneTotals>& Zones, int32 Frames, int32 Top, const FString& Filter);

        // One zone event from an unwrapped export, with its name interned.
        struct FProfilerZoneEvent
        {
            int64 Start = 0;
            int64 Duration = 0;
            int64 Self = 0;
            int32 Name = 0;
            int32 Thread = 0;
        };

        struct FProfilerZoneEvents
        {
            THashMap<FString, int32> NameIds;
            TVector<FString> Names;
            TVector<FProfilerZoneEvent> Events;
            bool bHeaderPending = true;
        };

        // Adds one line of a tracy-csvexport -u run, skipping the header line and rows with too few fields.
        MCPEDITOR_API void AddTracyEventLine(FStringView Line, FProfilerZoneEvents& Out);

        // Fills everything but CaptureFile, which the error messages name.
        MCPEDITOR_API FString AnalyzeProfilerHitches(FProfilerZoneEvents& Zones, const SProfilerReportParams& In, SProfilerHitchResult& Out);
    }

    // CPU profiler captures and their reports.
    REFLECT(NoCSharp)
    class MCPEDITOR_API CProfilerToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // Record a Tracy capture of the running editor and report frame time and the costliest CPU zones and GPU passes per frame. Other calls wait while it records unless bWait is false.
        FUNCTION(ReadOnly, AnyThread)
        static FString Capture(const SProfilerCaptureParams& Params, SProfilerCaptureResult& Result);

        // Zones waits for the capture profiler.capture started with bWait false and ranks its zones. Hitches breaks the long frames of a trace down by zone, on the game thread and the workers.
        FUNCTION(ReadOnly, AnyThread)
        static FString Report(const SProfilerReportParams& Params, SProfilerReportResult& Result);
    };
}
