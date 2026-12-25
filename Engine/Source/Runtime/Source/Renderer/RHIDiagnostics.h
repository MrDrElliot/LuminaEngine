#pragma once

#include "RHITypes.h"

// What tools, profilers and crash reports read from the device. A frame needs none of it to draw.
namespace Lumina::RHI
{
    // Set before CreateDevice. The handler fires on whichever thread the driver reports on, so it must be thread-safe.
    enum class EValidationSeverity : uint8 { Verbose, Info, Warning, Error };
    using FValidationHandlerFn = void (*)(EValidationSeverity Severity, const char* Message, void* UserData);
    RUNTIME_API void SetValidationHandler(FValidationHandlerFn Handler, void* UserData);

    RUNTIME_API void        HandleDeviceLost();

    class ICrashTracker;
    RUNTIME_API ICrashTracker& GetCrashTracker();

    RUNTIME_API FString     DescribeDeviceAddress(uint64 AddressLow, uint64 AddressHigh);

    struct FGPUMemoryHeapStats
    {
        uint32 HeapIndex       = 0;
        bool   bDeviceLocal    = false;
        bool   bHostVisible    = false;   // OR of all memory types pointing at this heap.
        bool   bReBAR          = false;   // CPU-writable VRAM (DeviceLocal+HostVisible) larger than the legacy 256MB BAR window.
        uint64 BudgetBytes     = 0;
        uint64 UsageBytes      = 0;
        uint64 AllocatedBytes  = 0;
        uint64 BlockBytes      = 0;
        uint32 BlockCount      = 0;
        uint32 AllocationCount = 0;
    };

    struct FGPUMemoryStats
    {
        uint64 TotalBudget      = 0;
        uint64 TotalUsage       = 0;
        uint64 TotalAllocated   = 0;
        uint64 TotalBlockBytes  = 0;
        uint32 TotalAllocations = 0;
        uint32 TotalBlocks      = 0;
        TInlineVector<FGPUMemoryHeapStats, 16> Heaps;   // VK_MAX_MEMORY_HEAPS == 16.
    };

    RUNTIME_API void           GetGPUMemoryStats(FGPUMemoryStats& Out);

    // What the allocator holds per EMemoryType, with the most it has held at once since startup.
    struct FGPUPoolStats
    {
        uint64 PageBytes[kNumMemoryTypes]      = {};
        uint64 PageUsedBytes[kNumMemoryTypes]  = {};
        uint32 PageCount[kNumMemoryTypes]      = {};
        uint64 DedicatedBytes[kNumMemoryTypes] = {};
        uint64 PeakHeldBytes[kNumMemoryTypes]  = {};
        uint64 ReleasedPages                   = 0;
    };

    RUNTIME_API void GetGPUPoolStats(FGPUPoolStats& Out);
    RUNTIME_API void LogGPUPoolStats(FStringView Label);

#if USING(WITH_EDITOR)

    enum class EGPUAllocationKind : uint8
    {
        Buffer,     // From RHI::Malloc, reached from a shader by device address
        Texture,    // RHI::CreateTexture
    };

    static constexpr uint32 kMaxGPUAllocationName = 64;

    struct FGPUAllocationInfo
    {
        char                Name[kMaxGPUAllocationName] = {};   // empty when the site never named it
        uint64              Size    = 0;                        // bytes the allocator reserved
        EGPUAllocationKind  Kind    = EGPUAllocationKind::Buffer;
        EMemoryType         Memory  = EMemoryType::GPUOnly;     // buffers only
        FTextureDesc        Desc    = {};                       // textures only
    };

    // Takes the allocator locks and copies the whole ledger, so call it from tools and never per frame.
    RUNTIME_API void GetGPUAllocations(TVector<FGPUAllocationInfo>& Out);

#endif

    struct FPipelineStat
    {
        FString Stage;              // executable name such as "Fragment Shader", one per compiled stage
        FString Name;               // driver's statistic name
        double  Value    = 0.0;     // widened to double, with bools as 0 or 1
        bool    bIsFloat = false;
    };

    RUNTIME_API bool            GetPipelineStatistics(FPipelineH Pipeline, TVector<FPipelineStat>& Out);

    // The driver's own disassembly of each executable, available only when -dumpshaderisa armed capture at creation.
    RUNTIME_API bool            GetPipelineDisassembly(FPipelineH Pipeline, TVector<FString>& Out);

    // Internal-representation capture costs pipeline creation time.
    RUNTIME_API bool            IsShaderISACaptureEnabled();

#if defined(LUMINA_WITH_GPU_PROFILING)

    // Timestamp indices are caller-assigned. Give each frame in flight its own pool so a read never races the next frame's writes.

    // While off, CmdWriteTimestamp is a relaxed load and a branch.
    RUNTIME_API void         SetTimestampCollection(bool bEnabled);
    RUNTIME_API bool         IsTimestampCollectionEnabled();

    NODISCARD RUNTIME_API FQueryPoolH  CreateTimestampPool(uint32 Capacity);

    // Vulkan requires a reset before any write, so record it first each frame.
    RUNTIME_API void         CmdResetTimestamps(FCmdListH CL, FQueryPoolH Pool, uint32 First, uint32 Count);

    // Host-side reset, legal anywhere a command reset inside a render pass is not. False when the device lacks hostQueryReset.
    RUNTIME_API bool         ResetTimestamps(FQueryPoolH Pool, uint32 First, uint32 Count);

    // No-op unless collection is armed.
    RUNTIME_API void         CmdWriteTimestamp(FCmdListH CL, FQueryPoolH Pool, uint32 Index, EStageFlags Stage);

    inline constexpr uint64  kTimestampUnavailable = ~0ull;

    // Returns false without blocking while any query is unwritten, and each of those reads as kTimestampUnavailable.
    RUNTIME_API bool         ReadTimestamps(FQueryPoolH Pool, uint32 First, uint32 Count, TSpan<uint64> OutTicks);

#endif

    struct FHeapTextureInfo
    {
        uint32       Slot;
        FTextureDesc Desc;
    };
    RUNTIME_API void        GetHeapTextures(TVector<FHeapTextureInfo>& OutTextures);
}
