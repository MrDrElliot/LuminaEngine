#include "RuntimePCH.h"
#include "VulkanDevice.h"

#include "Containers/Algorithm.h"
#include "Log/Log.h"
#include "Memory/Allocators/Allocator.h"
#include "Memory/Construct.h"
#include "Renderer/GPUProfiler.h"
#include "Renderer/RHIDiagnostics.h"

namespace Lumina::RHI
{
    // One Tracy context per queue that can timestamp, named so the profiler labels its lanes.
    void CreateGPUZoneContexts()
    {
#if defined(TRACY_ENABLE)
        uint32 FamilyCount = 0;
        Vk().GetPhysicalDeviceQueueFamilyProperties(GetDevice()->PhysicsDevice, &FamilyCount, nullptr);
        TVector<VkQueueFamilyProperties> Families(FamilyCount);
        Vk().GetPhysicalDeviceQueueFamilyProperties(GetDevice()->PhysicsDevice, &FamilyCount, Families.GetData());

        auto CreateQueueContext = [&](EQueueType Queue, const char* Name, uint32 NameLength)
        {
            const uint32 QueueIndex  = (uint32)Queue;
            const uint32 QueueFamily = GetDevice()->QueueFamilies[QueueIndex];

            if (QueueFamily >= FamilyCount || Families[QueueFamily].timestampValidBits == 0)
            {
                LOG_WARN("Queue '{}' reports no valid timestamp bits; GPU zones disabled for it.", Name);
                return;
            }

            // Tracy re-begins this buffer for calibration, so the pool must allow per-buffer resets.
            const VkCommandPoolCreateInfo TracyPoolInfo
            {
                .sType              = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .pNext              = nullptr,
                .flags              = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                .queueFamilyIndex   = QueueFamily
            };
            VkCommandPool TracyPool = VK_NULL_HANDLE;
            VK_CHECK(Vk().CreateCommandPool(*GetDevice(), &TracyPoolInfo, Vulkan::HostAllocator(), &TracyPool));

            VkCommandBufferAllocateInfo TracyAllocInfo
            {
                .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .commandPool        = TracyPool,
                .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                .commandBufferCount = 1
            };
            VkCommandBuffer TracyCmd = VK_NULL_HANDLE;
            VK_CHECK(Vk().AllocateCommandBuffers(*GetDevice(), &TracyAllocInfo, &TracyCmd));

            tracy::VkCtx* Context = TracyVkContext(GetDevice()->Instance, GetDevice()->PhysicsDevice, GetDevice()->Device,
                GetDevice()->Queues[QueueIndex], TracyCmd, Vk().GetInstanceProcAddr, Vk().GetDeviceProcAddr);
            TracyVkContextName(Context, Name, (uint16_t)NameLength);

            GetDevice()->TracyContexts[QueueIndex] = Context;

            Vk().DestroyCommandPool(*GetDevice(), TracyPool, Vulkan::HostAllocator());
        };

        CreateQueueContext(EQueueType::Graphics, "Graphics", 8);

        if (HasDedicatedQueue(EQueueType::Compute))
        {
            CreateQueueContext(EQueueType::Compute, "Async Compute", 13);
        }
        else
        {
            GetDevice()->TracyContexts[(uint32)EQueueType::Compute] = GetDevice()->TracyContexts[(uint32)EQueueType::Graphics];
        }
#endif
    }

    void DestroyGPUZoneContexts()
    {
#if defined(TRACY_ENABLE)
        for (EQueueType Queue : { EQueueType::Compute, EQueueType::Graphics })
        {
            tracy::VkCtx*& Context = GetDevice()->TracyContexts[(uint32)Queue];
            if (Context != nullptr && HasDedicatedQueue(Queue))
            {
                TracyVkDestroy(Context);
            }
            Context = nullptr;
        }
#endif
    }

    void CollectGPUZones(EQueueType Queue, VkCommandBuffer Cmd)
    {
#if defined(TRACY_ENABLE)
        tracy::VkCtx* Context = GetDevice()->TracyContexts[(uint32)Queue];
        if (Context != nullptr && HasDedicatedQueue(Queue))
        {
            TracyVkCollect(Context, Cmd);
        }
#endif
    }

    void SetFrameTiming(bool bEnabled)
    {
        if (GetDevice() != nullptr)
        {
            GetDevice()->FrameTimer.bEnabled.store(bEnabled && GetDevice()->bHostQueryReset, std::memory_order_relaxed);
        }
    }

    float GetFrameGPUMs()
    {
        return GetDevice() != nullptr ? GetDevice()->FrameTimer.LastMs : 0.0f;
    }

    FSubmitTiming BeginSubmitTiming(EQueueType Queue)
    {
        FFrameTimer& Timer = GetDevice()->FrameTimer;
        FFrameTimer::FSlot& Slot = Timer.Slots[GetDevice()->CurrentRetireSlot.load(std::memory_order_acquire)];
        if (!Timer.bEnabled.load(std::memory_order_relaxed) || Slot.Pool == VK_NULL_HANDLE || Queue == EQueueType::Transfer
            || !GetDevice()->bQueueTimestamps[(uint32)Queue])
        {
            return {};
        }

        const uint32 Pair = Slot.Claimed.fetch_add(1, std::memory_order_relaxed);
        if (Pair >= FFrameTimer::kMaxSubmits)
        {
            return {};
        }

        const VkCommandBuffer Begin = BeginTransientCommandBuffer(Queue);
        Vk().CmdWriteTimestamp2(Begin, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, Slot.Pool, Pair * 2);
        Vk().EndCommandBuffer(Begin);
        return { .Begin = Begin, .Pool = Slot.Pool, .EndQuery = Pair * 2 + 1 };
    }

    void ResolveFrameTiming(uint32 SlotIndex)
    {
        FFrameTimer& Timer = GetDevice()->FrameTimer;
        FFrameTimer::FSlot& Slot = Timer.Slots[SlotIndex];
        constexpr uint32 kQueries = FFrameTimer::kMaxSubmits * 2;

        const uint32 NumSubmits = Math::Min(Slot.Claimed.exchange(0, std::memory_order_relaxed), FFrameTimer::kMaxSubmits);
        Timer.LastMs = 0.0f;
        if (NumSubmits != 0)
        {
            struct FStamp { uint64 Tick; uint64 Available; };
            struct FSpan { uint64 Begin; uint64 End; };
            FMemMark Mark;
            FStamp* Stamps = Mark.AllocArray<FStamp>(NumSubmits * 2);
            FSpan*  Spans  = Mark.AllocArray<FSpan>(NumSubmits);
            Vk().GetQueryPoolResults(*GetDevice(), Slot.Pool, 0, NumSubmits * 2, NumSubmits * 2 * sizeof(FStamp), Stamps, sizeof(FStamp),
                                     VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);

            // A submit that failed never wrote its stamps.
            int32 NumSpans = 0;
            for (uint32 i = 0; i < NumSubmits; ++i)
            {
                const FStamp& Begin = Stamps[i * 2];
                const FStamp& End   = Stamps[i * 2 + 1];
                if (Begin.Available != 0 && End.Available != 0 && End.Tick > Begin.Tick)
                {
                    Spans[NumSpans++] = { Begin.Tick, End.Tick };
                }
            }

            TSpan<FSpan> Sorted(Spans, NumSpans);
            Algo::Sort(Sorted, [](const FSpan& A, const FSpan& B) { return A.Begin < B.Begin; });
            uint64 Busy = 0;
            uint64 Done = 0;
            for (const FSpan& Span : Sorted)
            {
                Busy += Span.End > Done ? Span.End - Math::Max(Span.Begin, Done) : 0;
                Done  = Math::Max(Done, Span.End);
            }
            Timer.LastMs = (float)((double)Busy * GetDevice()->Caps.TimestampPeriodNs / 1000000.0);
        }

        if (!Timer.bEnabled.load(std::memory_order_relaxed))
        {
            return;
        }
        if (Slot.Pool == VK_NULL_HANDLE)
        {
            const VkQueryPoolCreateInfo Info
            {
                .sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                .queryType  = VK_QUERY_TYPE_TIMESTAMP,
                .queryCount = kQueries,
            };
            VK_CHECK(Vk().CreateQueryPool(*GetDevice(), &Info, Vulkan::HostAllocator(), &Slot.Pool));
        }
        Vk().ResetQueryPool(GetDevice()->Device, Slot.Pool, 0, kQueries);
    }

    void DestroyFrameTimer()
    {
        for (FFrameTimer::FSlot& Slot : GetDevice()->FrameTimer.Slots)
        {
            if (Slot.Pool != VK_NULL_HANDLE)
            {
                Vk().DestroyQueryPool(*GetDevice(), Slot.Pool, Vulkan::HostAllocator());
                Slot.Pool = VK_NULL_HANDLE;
            }
        }
    }

#if defined(LUMINA_WITH_GPU_PROFILING)

    // Relaxed, since arming is a coarse mode change rather than a handshake with the recording thread.
    static TAtomic<bool> GTimestampCollection{false};

    void SetTimestampCollection(bool bEnabled)
    {
        GTimestampCollection.store(bEnabled, std::memory_order_relaxed);
    }

    bool IsTimestampCollectionEnabled()
    {
        return GTimestampCollection.load(std::memory_order_relaxed);
    }

    FQueryPoolH CreateTimestampPool(uint32 Capacity)
    {
        if (!GetDeviceCaps().bTimestamps || Capacity == 0)
        {
            return {};
        }

        VkQueryPoolCreateInfo Info
        {
            .sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .pNext      = nullptr,
            .flags      = 0,
            .queryType  = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = Capacity,
            .pipelineStatistics = 0,
        };

        VkQueryPool Pool = VK_NULL_HANDLE;
        VK_CHECK(Vk().CreateQueryPool(*GetDevice(), &Info, Vulkan::HostAllocator(), &Pool));

        return GetDevice()->QueryPools.Emplace(FQueryPool{ Pool, Capacity });
    }

    void Internal::DestroyNow(FQueryPoolH Pool)
    {
        if (GetDevice() == nullptr || !IsValid(Pool))
        {
            return;
        }

        GetDevice()->QueryPools.Erase(Pool);
    }

    bool ResetTimestamps(FQueryPoolH Pool, uint32 First, uint32 Count)
    {
        if (!GetDevice()->bHostQueryReset || !IsValid(Pool))
        {
            return false;
        }

        const FQueryPool& Query = GetDevice()->QueryPools[Pool];
        if (Query.Pool == VK_NULL_HANDLE || First >= Query.Capacity)
        {
            return false;
        }

        const uint32 Clamped = Math::Min(Count, Query.Capacity - First);
        if (Clamped > 0)
        {
            Vk().ResetQueryPool(GetDevice()->Device, Query.Pool, First, Clamped);
        }
        return true;
    }

    // Clamped rather than asserted, so a profiler that outgrows its pool loses tail samples instead of the frame.
    void CmdResetTimestamps(FCmdListH CL, FQueryPoolH Pool, uint32 First, uint32 Count)
    {
        const FCommandList& List = ListOf(CL);
        if (!IsTimestampCollectionEnabled() || !IsValid(Pool))
        {
            return;
        }

        const FQueryPool& Query = List.Device.QueryPools[Pool];
        // A transfer-only family can neither reset nor be relied on to write, so its scopes read as unavailable.
        if (Query.Pool == VK_NULL_HANDLE || First >= Query.Capacity || !List.Device.bQueueResetsQueries[(uint32)List.Queue])
        {
            return;
        }

        const uint32 Clamped = Math::Min(Count, Query.Capacity - First);
        if (Clamped > 0)
        {
            List.Vk.CmdResetQueryPool(List.CommandBuffer, Query.Pool, First, Clamped);
        }
    }

    void CmdWriteTimestamp(FCmdListH CL, FQueryPoolH Pool, uint32 Index, EStageFlags Stage)
    {
        FCommandList& List = ListOf(CL);
        if (!IsTimestampCollectionEnabled() || !IsValid(Pool))
        {
            return;
        }

        const FQueryPool& Query = List.Device.QueryPools[Pool];
        const uint32 QueueIndex = (uint32)List.Queue;
        // Without a host reset the query can only have been reset on this queue, which some families cannot do.
        const bool bQueueCanWrite = List.Device.bQueueTimestamps[QueueIndex]
            && (List.Device.bHostQueryReset || List.Device.bQueueResetsQueries[QueueIndex]);
        if (Query.Pool == VK_NULL_HANDLE || Index >= Query.Capacity || !bQueueCanWrite)
        {
            return;
        }

        const VkPipelineStageFlags2 VkStage = ToVkPipelineState(ClampStagesToQueue(Stage, List.Queue));
        List.Vk.CmdWriteTimestamp2(List.CommandBuffer, VkStage, Query.Pool, Index);
    }

    // No WAIT bit, so an unfinished frame reports not-ready instead of stalling the caller.
    bool ReadTimestamps(FQueryPoolH Pool, uint32 First, uint32 Count, TSpan<uint64> OutTicks)
    {
        if (!IsValid(Pool) || Count == 0 || static_cast<uint32>(OutTicks.Num()) < Count)
        {
            return false;
        }

        const FQueryPool& Query = GetDevice()->QueryPools[Pool];
        if (Query.Pool == VK_NULL_HANDLE || First >= Query.Capacity || First + Count > Query.Capacity)
        {
            return false;
        }

        struct FTickWithAvailability
        {
            uint64 Tick;
            uint64 Available;
        };
        FMemMark Mark;
        FTickWithAvailability* Results = Mark.AllocArray<FTickWithAvailability>(Count);

        const VkResult Result = Vk().GetQueryPoolResults(*GetDevice(), Query.Pool, First, Count,
            Count * sizeof(FTickWithAvailability), Results, sizeof(FTickWithAvailability),
            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);

        if (Result != VK_SUCCESS && Result != VK_NOT_READY)
        {
            return false;
        }

        bool bAllAvailable = true;
        for (uint32 i = 0; i < Count; ++i)
        {
            const bool bAvailable = Results[i].Available != 0;
            OutTicks[i] = bAvailable ? Results[i].Tick : kTimestampUnavailable;
            bAllAvailable &= bAvailable;
        }
        return bAllAvailable;
    }

#endif

#if !defined(LE_SHIPPING)
    void CmdBeginDebugLabel(FCmdListH CL, const char* Name)
    {
        FCommandList& List = ListOf(CL);
        #ifdef LUMINA_WITH_GPU_PROFILING
        if (List.Vk.CmdBeginDebugUtilsLabelEXT != nullptr)
        {
            VkDebugUtilsLabelEXT Label
            {
                .sType      = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
                .pNext      = nullptr,
                .pLabelName = Name,
                .color      = { 0.0f, 0.0f, 0.0f, 0.0f }
            };

            List.Vk.CmdBeginDebugUtilsLabelEXT(List.CommandBuffer, &Label);
        }
        #endif
    }

    void CmdEndDebugLabel(FCmdListH CL)
    {
        FCommandList& List = ListOf(CL);
        #ifdef LUMINA_WITH_GPU_PROFILING
        if (List.Vk.CmdEndDebugUtilsLabelEXT != nullptr)
        {
            List.Vk.CmdEndDebugUtilsLabelEXT(List.CommandBuffer);
        }
        #endif
    }

    void CmdBeginMarker(FCmdListH CL, const char* Name)
    {
        FCommandList& List = ListOf(CL);

        if (List.BreadcrumbDepth < FGpuBreadcrumbs::MaxDepth)
        {
            List.BreadcrumbStack[List.BreadcrumbDepth] =
                List.Device.Breadcrumbs.Begin(List.CommandBuffer, Name, List.BreadcrumbDepth);
        }
        ++List.BreadcrumbDepth;

        CmdBeginDebugLabel(CL, Name);

        #ifdef LUMINA_WITH_GPU_PROFILING
        {
            const uint32 Depth  = List.ProfilerDepth;
            const int32  Parent = Depth > 0 && Depth <= kMaxProfilerDepth ? List.ProfilerScopes[Depth - 1] : Constants::kIndexNone;
            const int32  Scope  = FGPUProfiler::Get().BeginScope(CL, Name, Parent, (int32)Depth);
            if (Depth < kMaxProfilerDepth)
            {
                List.ProfilerScopes[Depth] = Scope;
            }
            ++List.ProfilerDepth;
        }
        #endif

#if defined(TRACY_ENABLE)
        tracy::VkCtx* ZoneContext = List.Device.TracyContexts[(uint32)List.Queue];
        if (ZoneContext != nullptr && List.GPUZoneDepth < kMaxGPUZoneDepth)
        {
            void* Slot = &List.GPUZoneStack[List.GPUZoneDepth * sizeof(tracy::VkCtxScope)];
            Memory::ConstructAt(static_cast<tracy::VkCtxScope*>(Slot), ZoneContext, 0u, __FILE__, sizeof(__FILE__) - 1,
                "GPUMarker", 9, Name, strlen(Name), List.CommandBuffer, true);
        }
        ++List.GPUZoneDepth;
#endif
    }

    void CmdEndMarker(FCmdListH CL)
    {
        FCommandList& List = ListOf(CL);

#if defined(LUMINA_WITH_GPU_PROFILING)
        if (List.ProfilerDepth > 0)
        {
            --List.ProfilerDepth;
            if (List.ProfilerDepth < kMaxProfilerDepth)
            {
                FGPUProfiler::Get().EndScope(CL, List.ProfilerScopes[List.ProfilerDepth]);
            }
        }
#endif

        if (List.BreadcrumbDepth > 0)
        {
            --List.BreadcrumbDepth;
            if (List.BreadcrumbDepth < FGpuBreadcrumbs::MaxDepth)
            {
                List.Device.Breadcrumbs.End(List.CommandBuffer, List.BreadcrumbStack[List.BreadcrumbDepth]);
            }
        }

        #if defined(TRACY_ENABLE)
        if (List.GPUZoneDepth > 0)
        {
            --List.GPUZoneDepth;
            if (List.Device.TracyContexts[(uint32)List.Queue] != nullptr && List.GPUZoneDepth < kMaxGPUZoneDepth)
            {
                void* Slot = &List.GPUZoneStack[List.GPUZoneDepth * sizeof(tracy::VkCtxScope)];
                static_cast<tracy::VkCtxScope*>(Slot)->~VkCtxScope();
            }
        }
        #endif

        CmdEndDebugLabel(CL);
    }
#endif
}
