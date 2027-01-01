#include "RuntimePCH.h"
#include "VulkanDevice.h"

#include "Core/Profiler/Profile.h"
#include "Log/Log.h"
#include "Memory/Allocators/Allocator.h"
#include "Renderer/RHICore.h"

namespace Lumina::RHI
{
    FMutex& QueueLockFor(EQueueType Type)
    {
        return GetDevice()->QueueMutexes[GetDevice()->QueueLockIndex[(uint32)Type]];
    }

    bool HasDedicatedQueue(EQueueType Type)
    {
        return GetDevice()->QueueLockIndex[(uint32)Type] == (uint32)Type;
    }

    void LockAllQueues()
    {
        for (uint32 i = 0; i < 3; ++i)
        {
            if (GetDevice()->QueueLockIndex[i] == i)
            {
                GetDevice()->QueueMutexes[i].lock();
            }
        }
        for (uint32 i = 0; i < GetDevice()->NumUserQueues; ++i)
        {
            GetDevice()->UserQueues[i].Mutex.lock();
        }
    }

    void UnlockAllQueues()
    {
        for (uint32 i = GetDevice()->NumUserQueues; i-- > 0; )
        {
            GetDevice()->UserQueues[i].Mutex.unlock();
        }
        for (uint32 i = 3; i-- > 0; )
        {
            if (GetDevice()->QueueLockIndex[i] == i)
            {
                GetDevice()->QueueMutexes[i].unlock();
            }
        }
    }

    // One pool per queue and frame slot, holding the image-init transitions that submit prepends.
    void CreateTransientCommandPools()
    {
        for (uint32 QueueIndex = 0; QueueIndex < 3; ++QueueIndex)
        {
            VkCommandPoolCreateInfo TransientPoolInfo
            {
                .sType              = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .pNext              = nullptr,
                .flags              = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
                .queueFamilyIndex   = GetDevice()->QueueFamilies[QueueIndex]
            };
            for (FDeviceImpl::FTransientRing& Ring : GetDevice()->TransientRings[QueueIndex])
            {
                VK_CHECK(Vk().CreateCommandPool(*GetDevice(), &TransientPoolInfo, Vulkan::HostAllocator(), &Ring.Pool));
            }
        }
    }

    // Aliases compute and transfer onto graphics when the device exposes no dedicated family.
    void BindQueues(uint32 GraphicsFamily, uint32 ComputeFamily, uint32 TransferFamily)
    {
        VkQueue GraphicsQueue = VK_NULL_HANDLE;
        Vk().GetDeviceQueue(GetDevice()->Device, GraphicsFamily, 0, &GraphicsQueue);

        VkQueue ComputeQueue = GraphicsQueue;
        uint32  ComputeQueueFamily = GraphicsFamily;
        if (ComputeFamily != Constants::kIndexNoneU32)
        {
            Vk().GetDeviceQueue(GetDevice()->Device, ComputeFamily, 0, &ComputeQueue);
            ComputeQueueFamily = ComputeFamily;
        }
        else
        {
            LOG_DISPLAY("No dedicated compute queue family; routing compute submissions to the graphics queue.");
        }

        VkQueue TransferQueue = GraphicsQueue;
        uint32  TransferQueueFamily = GraphicsFamily;
        if (TransferFamily != Constants::kIndexNoneU32)
        {
            Vk().GetDeviceQueue(GetDevice()->Device, TransferFamily, 0, &TransferQueue);
            TransferQueueFamily = TransferFamily;
        }
        else
        {
            LOG_DISPLAY("No dedicated transfer queue family; routing transfer submissions to a shared queue.");
        }

        GetDevice()->Queues[(uint32)EQueueType::Graphics] = GraphicsQueue;
        GetDevice()->Queues[(uint32)EQueueType::Compute]  = ComputeQueue;
        GetDevice()->Queues[(uint32)EQueueType::Transfer] = TransferQueue;

        GetDevice()->QueueFamilies[(uint32)EQueueType::Graphics] = GraphicsFamily;
        GetDevice()->QueueFamilies[(uint32)EQueueType::Compute]  = ComputeQueueFamily;
        GetDevice()->QueueFamilies[(uint32)EQueueType::Transfer] = TransferQueueFamily;

        GetDevice()->QueueLockIndex[(uint32)EQueueType::Graphics] = (uint32)EQueueType::Graphics;
        GetDevice()->QueueLockIndex[(uint32)EQueueType::Compute]  = (ComputeFamily != Constants::kIndexNoneU32)
            ? (uint32)EQueueType::Compute  : (uint32)EQueueType::Graphics;
        GetDevice()->QueueLockIndex[(uint32)EQueueType::Transfer] = (TransferFamily != Constants::kIndexNoneU32)
            ? (uint32)EQueueType::Transfer : (uint32)EQueueType::Graphics;

        uint32 FamilyCount = 0;
        Vk().GetPhysicalDeviceQueueFamilyProperties(GetDevice()->PhysicsDevice, &FamilyCount, nullptr);
        TVector<VkQueueFamilyProperties> Families(FamilyCount);
        Vk().GetPhysicalDeviceQueueFamilyProperties(GetDevice()->PhysicsDevice, &FamilyCount, Families.GetData());
        for (uint32 QueueIndex = 0; QueueIndex < 3; ++QueueIndex)
        {
            const uint32 Family = GetDevice()->QueueFamilies[QueueIndex];
            const bool bKnown = Family < FamilyCount;
            GetDevice()->bQueueTimestamps[QueueIndex]    = bKnown && Families[Family].timestampValidBits != 0;
            GetDevice()->bQueueResetsQueries[QueueIndex] = GetDevice()->bQueueTimestamps[QueueIndex]
                && (Families[Family].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != 0;
        }

        GetDevice()->NumSharedQueueFamilies = 0;
        GetDevice()->SharedQueueFamilies[GetDevice()->NumSharedQueueFamilies++] = GraphicsFamily;
        if (ComputeFamily != Constants::kIndexNoneU32)
        {
            GetDevice()->SharedQueueFamilies[GetDevice()->NumSharedQueueFamilies++] = ComputeFamily;
        }
        if (TransferFamily != Constants::kIndexNoneU32)
        {
            GetDevice()->SharedQueueFamilies[GetDevice()->NumSharedQueueFamilies++] = TransferFamily;
        }

        LOG_DISPLAY("Queue families: graphics {}, compute {}, transfer {}. Async compute {}, async transfer {}.",
            GraphicsFamily, ComputeQueueFamily, TransferQueueFamily,
            HasDedicatedQueue(EQueueType::Compute)  ? "available" : "unavailable (aliased to graphics)",
            HasDedicatedQueue(EQueueType::Transfer) ? "available" : "unavailable (aliased to graphics)");
    }

    // The queues after the engine's own in Family, created with it by CreateDevice.
    void BindUserQueues(uint32 Family, uint32 Spare, EQueueType Type)
    {
        for (uint32 Index = 1; Index <= Spare; ++Index)
        {
            FDeviceImpl::FUserQueue& UserQueue = GetDevice()->UserQueues[GetDevice()->NumUserQueues++];
            Vk().GetDeviceQueue(GetDevice()->Device, Family, Index, &UserQueue.Queue);
            UserQueue.Type = Type;
        }
    }

    // Caller holds HeapMutex and the queue locks, or has otherwise guaranteed the device is idle.
    static void ResetTransientRing(FDeviceImpl::FTransientRing& Ring)
    {
        if (Ring.Used != 0)
        {
            VK_CHECK(Vk().ResetCommandPool(*GetDevice(), Ring.Pool, 0));
            Ring.Used = 0;
        }
    }

    // Called once this slot's timelines are waited, when everything recorded into it is known done.
    void Internal::RetireSlot(uint32 Slot)
    {
        for (uint32 QueueIndex = 0; QueueIndex < 3; ++QueueIndex)
        {
            FScopeLock RingLock(GetDevice()->TransientRingMutexes[QueueIndex]);
            ResetTransientRing(GetDevice()->TransientRings[QueueIndex][Slot]);
        }

        ResolveFrameTiming(Slot);
        GetDevice()->CurrentRetireSlot.store(Slot, std::memory_order_release);

        if (CopyTrafficArmed())
        {
            LogCopyTrafficFrame();
        }
    }

    void WaitDeviceIdle()
    {
        Internal::WaitPendingPresent();
        FAllQueuesLock QueueLock;
        Vk().DeviceWaitIdle(*GetDevice());

        for (auto& QueueRings : GetDevice()->TransientRings)
        {
            for (FDeviceImpl::FTransientRing& Ring : QueueRings)
            {
                ResetTransientRing(Ring);
            }
        }
    }

    uint64 GetSemaphoreValue(FSemaphoreH Semaphore)
    {
        uint64 Value = 0;
        VK_CHECK(Vk().GetSemaphoreCounterValue(*GetDevice(), GetDevice()->Semaphores[Semaphore].Semaphore, &Value));
        return Value;
    }

    void WaitSemaphore(FSemaphoreH Semaphore, uint64 Value)
    {
        VkSemaphore VulkanSemaphore = GetDevice()->Semaphores[Semaphore].Semaphore;

        VkSemaphoreWaitInfo WaitInfo
        {
            .sType              = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
            .pNext              = nullptr,
            .flags              = 0,
            .semaphoreCount     = 1,
            .pSemaphores        = &VulkanSemaphore,
            .pValues            = &Value
        };

        VK_CHECK(Vk().WaitSemaphores(*GetDevice(), &WaitInfo, UINT64_MAX));
    }

    void Internal::DestroyNow(FSemaphoreH Semaphore)
    {
        if (GetDevice() != nullptr)
        {
            GetDevice()->Semaphores.Erase(Semaphore);
        }
    }

    FSemaphoreH CreateTimelineSemaphore(uint64 Value)
    {
        if (GetDevice() == nullptr)
        {
            return {};
        }
        VkSemaphoreTypeCreateInfo TypeInfo
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
            .pNext = nullptr,
            .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
            .initialValue = Value
        };

        VkSemaphoreCreateInfo Info
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            .pNext = &TypeInfo,
            .flags = 0
        };

        VkSemaphore Semaphore;
        Vk().CreateSemaphore(*GetDevice(), &Info, Vulkan::HostAllocator(), &Semaphore);

        return GetDevice()->Semaphores.Emplace(Semaphore);
    }

    // Claims the next one-time command buffer from this queue's ring for the current slot, already begun.
    VkCommandBuffer BeginTransientCommandBuffer(EQueueType Queue)
    {
        FScopeLock RingLock(GetDevice()->TransientRingMutexes[(uint32)Queue]);
        const uint32 Slot = GetDevice()->CurrentRetireSlot.load(std::memory_order_acquire);
        FDeviceImpl::FTransientRing& Ring = GetDevice()->TransientRings[(uint32)Queue][Slot];

        if (Ring.Used == static_cast<uint32>(Ring.Buffers.Num()))
        {
            VkCommandBufferAllocateInfo AllocInfo = {};
            AllocInfo.sType                 = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            AllocInfo.level                 = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            AllocInfo.commandBufferCount    = 1;
            AllocInfo.commandPool           = Ring.Pool;

            VkCommandBuffer Grown = VK_NULL_HANDLE;
            VK_CHECK(Vk().AllocateCommandBuffers(*GetDevice(), &AllocInfo, &Grown));
            Ring.Buffers.Add(Grown);
        }

        VkCommandBuffer Buffer = Ring.Buffers[Ring.Used++];

        const VkCommandBufferBeginInfo BeginInfo
        {
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pNext              = nullptr,
            .flags              = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            .pInheritanceInfo   = nullptr
        };
        Vk().BeginCommandBuffer(Buffer, &BeginInfo);
        return Buffer;
    }

    void Internal::LockQueue(EQueueType Queue)
    {
        QueueLockFor(Queue).lock();
    }

    void Internal::UnlockQueue(EQueueType Queue)
    {
        QueueLockFor(Queue).unlock();
    }

    static void SubmitToQueue(VkQueue VulkanQueue, EQueueType Queue, bool bUserQueue, TSpan<const FCmdListH> CommandLists,
                              TSpan<const FSemaphoreInfo> Waits, TSpan<const FSemaphoreInfo> Signals)
    {
        LUMINA_PROFILE_SCOPE();

        FMemMark Scratch;

        auto* SignalInfos = Scratch.AllocArray<VkSemaphoreSubmitInfo>(Signals.Num());
        auto* WaitInfos   = Scratch.AllocArray<VkSemaphoreSubmitInfo>(Waits.Num());

        // A user queue's work runs beside the frame rather than in it.
        const bool bTimed = !bUserQueue && !CommandLists.IsEmpty();
        const FSubmitTiming Timing = bTimed ? BeginSubmitTiming(Queue) : FSubmitTiming{};

        VkCommandBuffer LeadBuffers[2];
        uint32 LeadCount = 0;
        for (VkCommandBuffer Lead : { Timing.Begin, DrainPendingImageInits(Queue) })
        {
            if (Lead != VK_NULL_HANDLE)
            {
                LeadBuffers[LeadCount++] = Lead;
            }
        }

        for (int32 i = 0; i < Signals.Num(); ++i)
        {
            const FSemaphoreInfo& Signal = Signals[i];
            VkSemaphore VulkanSemaphore = GetDevice()->Semaphores[Signal.Semaphore];

            VkSemaphoreSubmitInfo& SubmitInfo = SignalInfos[i];

            SubmitInfo.sType       = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            SubmitInfo.pNext       = nullptr;
            SubmitInfo.semaphore   = VulkanSemaphore;
            SubmitInfo.value       = Signal.Value;
            SubmitInfo.stageMask   = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            SubmitInfo.deviceIndex = 0;
        }

        for (int32 i = 0; i < Waits.Num(); ++i)
        {
            const FSemaphoreInfo& Wait = Waits[i];
            VkSemaphore VulkanSemaphore = GetDevice()->Semaphores[Wait.Semaphore];

            VkSemaphoreSubmitInfo& SubmitInfo = WaitInfos[i];

            SubmitInfo.sType       = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            SubmitInfo.pNext       = nullptr;
            SubmitInfo.semaphore   = VulkanSemaphore;
            SubmitInfo.value       = Wait.Value;
            SubmitInfo.stageMask   = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            SubmitInfo.deviceIndex = 0;
        }

        const uint32 TotalCommandBuffers = static_cast<uint32>(CommandLists.Num()) + LeadCount;

        auto* CommandSubmitInfos = Scratch.AllocArray<VkCommandBufferSubmitInfo>(TotalCommandBuffers);

        for (uint32 i = 0; i < LeadCount; ++i)
        {
            CommandSubmitInfos[i].sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
            CommandSubmitInfos[i].pNext         = nullptr;
            CommandSubmitInfos[i].deviceMask    = 1;
            CommandSubmitInfos[i].commandBuffer = LeadBuffers[i];
        }

        for (int32 i = 0; i < CommandLists.Num(); ++i)
        {
            FCommandList& CommandList = ListOf(CommandLists[i]);
            ASSERT(!bUserQueue || CommandList.Queue == Queue, "A user queue takes only command lists opened for its own queue type.");

            // Cleared after the caller took its submit lock, so the drain samples one consistent pair.
            if (CommandList.bOpen)
            {
                CommandList.bOpen = false;
                GetDevice()->OpenCommandLists[(uint32)Queue].fetch_sub(1, std::memory_order_release);
            }

            // A user queue never collects, since the engine queue of its type owns that context.
            if (Queue != EQueueType::Graphics && !bUserQueue && i + 1 == CommandLists.Num())
            {
                CollectGPUZones(Queue, CommandList.CommandBuffer);
            }

            if (Timing.Begin != VK_NULL_HANDLE && i + 1 == CommandLists.Num())
            {
                Vk().CmdWriteTimestamp2(CommandList.CommandBuffer, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, Timing.Pool, Timing.EndQuery);
            }
            Vk().EndCommandBuffer(CommandList.CommandBuffer);

            VkCommandBufferSubmitInfo& SubmitInfo = CommandSubmitInfos[LeadCount + i];

            SubmitInfo.sType            = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
            SubmitInfo.pNext            = nullptr;
            SubmitInfo.deviceMask       = 1;
            SubmitInfo.commandBuffer    = CommandList.CommandBuffer;
        }

        VkSubmitInfo2 SubmitInfo
        {
            .sType                      = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
            .pNext                      = nullptr,
            .flags                      = 0,
            .waitSemaphoreInfoCount     = static_cast<uint32>(Waits.Num()),
            .pWaitSemaphoreInfos        = WaitInfos,
            .commandBufferInfoCount     = TotalCommandBuffers,
            .pCommandBufferInfos        = CommandSubmitInfos,
            .signalSemaphoreInfoCount   = static_cast<uint32>(Signals.Num()),
            .pSignalSemaphoreInfos      = SignalInfos
        };

#if !defined(LE_SHIPPING)
        if (!bUserQueue)
        {
            // Flat and fixed, since a hash map here rehashes and allocates while the queue lock is held.
            struct FSignalHighWater { uint64 Native; uint64 Value; };
            // One table per queue lock, which the caller holds, so the check needs no lock of its own.
            static FSignalHighWater HighestSignaled[3][16] = {};

            for (const FSemaphoreInfo& Signal : Signals)
            {
                const uint64 Native = (uint64)GetDevice()->Semaphores[Signal.Semaphore].Semaphore;

                FSignalHighWater* Entry = nullptr;
                for (FSignalHighWater& Candidate : HighestSignaled[GetDevice()->QueueLockIndex[(uint32)Queue]])
                {
                    if (Candidate.Native == Native || Candidate.Native == 0)
                    {
                        Candidate.Native = Native;
                        Entry = &Candidate;
                        break;
                    }
                }

                // More distinct timelines than the table holds, so the check lapses rather than allocating.
                if (Entry == nullptr)
                {
                    continue;
                }

                uint64& High = Entry->Value;
                if (Signal.Value <= High && High != 0)
                {
                    LOG_ERROR("Timeline regression: native {:#x} signaled {} on queue {}, already at {}. "
                              "{} command list(s), {} wait(s).",
                        Native, Signal.Value, (uint32)Queue, High, CommandLists.Num(), Waits.Num());
                }
                else
                {
                    High = Signal.Value;
                }
            }
        }
#endif

#if USING(WITH_EDITOR)
        // Incremented before the submit, so a block freed during recording reads the right ordinal.
        GetDevice()->SubmitOrdinal.fetch_add(1, std::memory_order_relaxed);
#endif

        // A frame's first submit runs 3 to 4 times slower on cold driver caches, and a warm-up submit only adds to that.
        VK_CHECK(Vk().QueueSubmit2(VulkanQueue, 1, &SubmitInfo, VK_NULL_HANDLE));
    }

    void Internal::Submit(EQueueType Queue, TSpan<const FCmdListH> CommandLists, TSpan<const FSemaphoreInfo> Waits, TSpan<const FSemaphoreInfo> Signals)
    {
        SubmitToQueue(GetDevice()->Queues[(uint32)Queue], Queue, false, CommandLists, Waits, Signals);
    }

    uint32 Internal::GetUserQueueCount()
    {
        return GetDevice() != nullptr ? GetDevice()->NumUserQueues : 0;
    }

    EQueueType Internal::GetUserQueueType(uint32 Slot)
    {
        return GetDevice()->UserQueues[Slot].Type;
    }

    void Internal::LockUserQueue(uint32 Slot)
    {
        GetDevice()->UserQueues[Slot].Mutex.lock();
    }

    void Internal::UnlockUserQueue(uint32 Slot)
    {
        GetDevice()->UserQueues[Slot].Mutex.unlock();
    }

    void Internal::SubmitUserQueue(uint32 Slot, TSpan<const FCmdListH> CommandLists, TSpan<const FSemaphoreInfo> Waits, TSpan<const FSemaphoreInfo> Signals)
    {
        const FDeviceImpl::FUserQueue& UserQueue = GetDevice()->UserQueues[Slot];
        SubmitToQueue(UserQueue.Queue, UserQueue.Type, true, CommandLists, Waits, Signals);
    }
}
