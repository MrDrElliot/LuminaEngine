#include "RuntimePCH.h"
#include "VulkanDevice.h"

#include "Core/Profiler/Profile.h"
#include "Core/Windows/GLFWInclude.h"
#include "Memory/MemoryTracking.h"
#include "Renderer/PresentMode.h"
#include "Renderer/RHICore.h"
#include "Renderer/RHISwapchain.h"

namespace Lumina::RHI
{
    static EPresentMode GPresentMode = EPresentMode::Immediate;

    void SetPresentMode(EPresentMode Mode)
    {
        GPresentMode = Mode;
    }

    EPresentMode GetPresentMode()
    {
        return GPresentMode;
    }

    static VkPresentModeKHR ChoosePresentMode(VkSurfaceKHR Surface)
    {
        if (GPresentMode == EPresentMode::FIFO)
        {
            return VK_PRESENT_MODE_FIFO_KHR;
        }

        uint32 Count = 0;
        Vk().GetPhysicalDeviceSurfacePresentModesKHR(GetDevice()->PhysicsDevice, Surface, &Count, nullptr);
        TVector<VkPresentModeKHR> Modes(Count);
        Vk().GetPhysicalDeviceSurfacePresentModesKHR(GetDevice()->PhysicsDevice, Surface, &Count, Modes.GetData());

        auto Supports = [&](VkPresentModeKHR Mode)
        {
            for (VkPresentModeKHR M : Modes)
            {
                if (M == Mode)
                {
                    return true;
                }
            }
            return false;
        };

        const VkPresentModeKHR Requested = GPresentMode == EPresentMode::Mailbox
            ? VK_PRESENT_MODE_MAILBOX_KHR
            : VK_PRESENT_MODE_IMMEDIATE_KHR;

        if (Supports(Requested))
        {
            return Requested;
        }

        // Both remaining modes render uncapped, so the other one is a closer match than falling back to FIFO.
        const VkPresentModeKHR Alternate = Requested == VK_PRESENT_MODE_MAILBOX_KHR
            ? VK_PRESENT_MODE_IMMEDIATE_KHR
            : VK_PRESENT_MODE_MAILBOX_KHR;

        if (Supports(Alternate))
        {
            return Alternate;
        }

        return VK_PRESENT_MODE_FIFO_KHR;
    }

    static VkSurfaceFormatKHR ChooseSurfaceFormat(const FSwapchain& SC)
    {
        constexpr VkSurfaceFormatKHR SDR { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
        if (!SC.bHDRRequested || !GetDevice()->bSwapchainColorSpace)
        {
            return SDR;
        }

        uint32 Count = 0;
        Vk().GetPhysicalDeviceSurfaceFormatsKHR(GetDevice()->PhysicsDevice, SC.Surface, &Count, nullptr);
        TVector<VkSurfaceFormatKHR> Formats(Count);
        Vk().GetPhysicalDeviceSurfaceFormatsKHR(GetDevice()->PhysicsDevice, SC.Surface, &Count, Formats.GetData());

        for (const VkSurfaceFormatKHR& Candidate : Formats)
        {
            if (Candidate.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && Candidate.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT)
            {
                return Candidate;
            }
        }
        return SDR;
    }

    static bool BuildSwapchainImages(FSwapchain& SC, const FUIntVector2& Extent, VkSwapchainKHR OldSwapchain)
    {
        VkSurfaceCapabilitiesKHR Caps{};
        if (Vk().GetPhysicalDeviceSurfaceCapabilitiesKHR(GetDevice()->PhysicsDevice, SC.Surface, &Caps) != VK_SUCCESS)
        {
            return false;   // surface transiently unqueryable, caller retries next frame
        }

        VkExtent2D ActualExtent = (Caps.currentExtent.width != UINT32_MAX)
            ? Caps.currentExtent
            : VkExtent2D{ Extent.x, Extent.y };
        ActualExtent.width  = Math::Clamp(ActualExtent.width,  Caps.minImageExtent.width,  Caps.maxImageExtent.width);
        ActualExtent.height = Math::Clamp(ActualExtent.height, Caps.minImageExtent.height, Caps.maxImageExtent.height);

        // A zero-area extent is rejected by AMD, and the reported minimum can also be zero.
        if (ActualExtent.width == 0 || ActualExtent.height == 0)
        {
            return false;
        }

        const VkPresentModeKHR PresentMode = ChoosePresentMode(SC.Surface);

        // An uncapped mode needs a spare image, or the acquire blocks on the one still being scanned out.
        const bool bUncapped = PresentMode == VK_PRESENT_MODE_MAILBOX_KHR || PresentMode == VK_PRESENT_MODE_IMMEDIATE_KHR;
        const uint32 DesiredImages = bUncapped ? (uint32)kFramesInFlight + 1u : (uint32)kFramesInFlight;

        uint32 ImageCount = Math::Max(DesiredImages, Caps.minImageCount);
        if (Caps.maxImageCount != 0)
        {
            ImageCount = Math::Min(ImageCount, Caps.maxImageCount);
        }

        const VkSurfaceFormatKHR SurfaceFormat = ChooseSurfaceFormat(SC);
        const VkFormat Format = SurfaceFormat.format;
        SC.bHDR = SurfaceFormat.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;

        VkSwapchainCreateInfoKHR Info
        {
            .sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface          = SC.Surface,
            .minImageCount    = ImageCount,
            .imageFormat      = Format,
            .imageColorSpace  = SurfaceFormat.colorSpace,
            .imageExtent      = ActualExtent,
            .imageArrayLayers = 1,
            // Transfer source lets a window capture copy the presented image back, where the surface allows it.
            .imageUsage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                              | (Caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT),
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .preTransform     = Caps.currentTransform,
            .compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode      = PresentMode,
            .clipped          = VK_TRUE,
            .oldSwapchain     = OldSwapchain,
        };

        if (Vk().CreateSwapchainKHR(*GetDevice(), &Info, Vulkan::HostAllocator(), &SC.Swapchain) != VK_SUCCESS)
        {
            SC.Swapchain = VK_NULL_HANDLE;
            return false;   // transient create failure during resize, retried next frame
        }

        SC.Extent = FUIntVector2(ActualExtent.width, ActualExtent.height);

        uint32 Count = 0;
        Vk().GetSwapchainImagesKHR(*GetDevice(), SC.Swapchain, &Count, nullptr);
        TVector<VkImage> Raw(Count);
        Vk().GetSwapchainImagesKHR(*GetDevice(), SC.Swapchain, &Count, Raw.GetData());

        FTextureDesc Desc;
        Desc.Type      = ETextureType::Tex2D;
        Desc.Dimension = FUIntVector3(SC.Extent.x, SC.Extent.y, 1);
        Desc.Format    = SC.bHDR ? EFormat::R10G10B10A2_UNORM : EFormat::BGRA8_UNORM;
        Desc.Usage     = EImageUsageFlags::ColorAttachment | EImageUsageFlags::TransferDst;

        SC.Images.Reserve(Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            const VkImageView View = CreateImageView(Raw[i], VK_IMAGE_VIEW_TYPE_2D, Format, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

            SC.Images.Add(GetDevice()->Textures.Emplace(FTexture
            {
                .Image            = Raw[i],
                .DefaultImageView = View,
                .Desc             = Desc,
            }));
        }

        // Maintenance1 pools its present semaphores on demand, so only the fallback needs one per image.
        const uint32 AcquireCount = Math::Max((uint32)kFramesInFlight, Count);
        SC.PresentSemaphores.SetNum(GetDevice()->Caps.bSwapchainMaintenance1 ? 0 : Count);
        SC.AcquireSemaphores.SetNum(AcquireCount);

        const VkSemaphoreCreateInfo SemInfo { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        for (VkSemaphore& Semaphore : SC.PresentSemaphores) { VK_CHECK(Vk().CreateSemaphore(*GetDevice(), &SemInfo, Vulkan::HostAllocator(), &Semaphore)); }
        for (uint32 i = 0; i < AcquireCount; ++i) { VK_CHECK(Vk().CreateSemaphore(*GetDevice(), &SemInfo, Vulkan::HostAllocator(), &SC.AcquireSemaphores[i])); }

        return true;
    }

    // Blocks on this swapchain's outstanding presents only, which is what replaces the device-wide idle.
    static void WaitSwapchainPresents(FSwapchain& SC)
    {
        TVector<VkFence> Pending;
        for (const FPresentSync& Sync : SC.PresentSyncInFlight)
        {
            Pending.Add(Sync.Fence);
        }

        if (!Pending.IsEmpty())
        {
            Vk().WaitForFences(*GetDevice(), (uint32)Pending.Num(), Pending.GetData(), VK_TRUE, UINT64_MAX);
            Vk().ResetFences(*GetDevice(), (uint32)Pending.Num(), Pending.GetData());
        }

        SC.PresentSyncFree.Append(SC.PresentSyncInFlight);
        SC.PresentSyncInFlight.Reset();
    }

    // Presents in flight beyond this are waited on rather than pooled, which bounds a surface that stops presenting.
    constexpr size_t kMaxPresentsInFlight = 16;

    // Recycles pairs whose present has finished, so a present never waits on an earlier present of the same image.
    static FPresentSync TakePresentSync(FSwapchain& SC)
    {
        if (static_cast<size_t>(SC.PresentSyncInFlight.Num()) >= kMaxPresentsInFlight)
        {
            LUMINA_PROFILE_SECTION("Present Pool Wait");
            TVector<VkFence> Pending;
            for (const FPresentSync& Sync : SC.PresentSyncInFlight)
            {
                Pending.Add(Sync.Fence);
            }
            Vk().WaitForFences(*GetDevice(), (uint32)Pending.Num(), Pending.GetData(), VK_FALSE, UINT64_MAX);
        }

        for (int32 i = 0; i < SC.PresentSyncInFlight.Num();)
        {
            FPresentSync& Sync = SC.PresentSyncInFlight[i];
            if (Vk().GetFenceStatus(*GetDevice(), Sync.Fence) != VK_SUCCESS)
            {
                ++i;
                continue;
            }

            Vk().ResetFences(*GetDevice(), 1, &Sync.Fence);
            SC.PresentSyncFree.Add(Sync);
            Sync = SC.PresentSyncInFlight.Last();
            SC.PresentSyncInFlight.Pop();
        }

        if (!SC.PresentSyncFree.IsEmpty())
        {
            const FPresentSync Sync = SC.PresentSyncFree.Last();
            SC.PresentSyncFree.Pop();
            return Sync;
        }

        FPresentSync Sync;
        const VkSemaphoreCreateInfo SemInfo { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        const VkFenceCreateInfo FenceInfo { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        VK_CHECK(Vk().CreateSemaphore(*GetDevice(), &SemInfo, Vulkan::HostAllocator(), &Sync.Semaphore));
        VK_CHECK(Vk().CreateFence(*GetDevice(), &FenceInfo, Vulkan::HostAllocator(), &Sync.Fence));
        return Sync;
    }

    void DestroySwapchainImages(FSwapchain& SC)
    {
        for (FTextureH Image : SC.Images)
        {
            GetDevice()->Textures.Erase(Image);
        }
        SC.Images.Reset();

        WaitSwapchainPresents(SC);
        for (const FPresentSync& Sync : SC.PresentSyncFree)
        {
            Vk().DestroySemaphore(*GetDevice(), Sync.Semaphore, Vulkan::HostAllocator());
            Vk().DestroyFence(*GetDevice(), Sync.Fence, Vulkan::HostAllocator());
        }
        SC.PresentSyncFree.Reset();

        for (VkSemaphore Semaphore : SC.PresentSemaphores)
        {
            Vk().DestroySemaphore(*GetDevice(), Semaphore, Vulkan::HostAllocator());
        }
        for (VkSemaphore Semaphore : SC.AcquireSemaphores)
        {
            Vk().DestroySemaphore(*GetDevice(), Semaphore, Vulkan::HostAllocator());
        }
        SC.PresentSemaphores.Reset();
        SC.AcquireSemaphores.Reset();
    }

    FSurfaceH CreateSurface(void* WindowHandle)
    {
        if (GetDevice()->bHeadless)
        {
            ShowVulkanInitFailure("Headless Device Cannot Present",
                "CreateSurface was called on a device created with FDeviceDesc::bHeadless. That device "
                "requested neither the window-system instance extensions nor VK_KHR_swapchain, so it can "
                "never present. Check for a POSITIONAL FDeviceDesc initializer -- bHeadless is the third "
                "field, and a stray third argument sets it.");
            std::abort();
        }

        FSurface Surface{};

        VK_CHECK(glfwCreateWindowSurface(GetDevice()->Instance, static_cast<GLFWwindow*>(WindowHandle), Vulkan::HostAllocator(), &Surface.Surface));

        return GetDevice()->Surfaces.Emplace(Move(Surface));
    }

    void Internal::DestroyNow(FSurfaceH Surface)
    {
        if (GetDevice() != nullptr)
        {
            GetDevice()->Surfaces.Erase(Surface);
        }
    }

    FSwapchainH CreateSwapchain(FSurfaceH SurfaceHandle, const FUIntVector2& Extent)
    {
        LUMINA_MEMORY_SCOPE("RHI");
        FSurface& Source = GetDevice()->Surfaces[SurfaceHandle];

        FSwapchain SC{};
        SC.Surface = Source.Surface;

        Source.Surface = VK_NULL_HANDLE;
        GetDevice()->Surfaces.Erase(SurfaceHandle);

        BuildSwapchainImages(SC, Extent, VK_NULL_HANDLE);
        SC.AcquireIndex = 0;
        SC.CurrentImageIndex = 0;
        SC.CurrentAcquire = VK_NULL_HANDLE;

        return GetDevice()->Swapchains.Emplace(Move(SC));
    }

    void Internal::DestroyNow(FSwapchainH Swapchain)
    {
        if (GetDevice() != nullptr)
        {
            GetDevice()->Swapchains.Erase(Swapchain);
        }
    }

    void RecreateSwapchain(FSwapchainH Swapchain, const FUIntVector2& Extent)
    {
        Internal::WaitPendingPresent();
        FAllQueuesLock QueueLock;

        FSwapchain& SC = GetDevice()->Swapchains[Swapchain];
        if (!GetDevice()->Caps.bSwapchainMaintenance1)
        {
            Vk().DeviceWaitIdle(*GetDevice());
        }

        VkSwapchainKHR Old = SC.Swapchain;

        DestroySwapchainImages(SC);
        if (!BuildSwapchainImages(SC, Extent, Old))
        {
            // With no drawable area it is left unbuilt, and callers skip the frame and retry.
            SC.Swapchain = VK_NULL_HANDLE;
            SC.Extent = FUIntVector2(0, 0);
        }

        if (Old != VK_NULL_HANDLE)
        {
            Vk().DestroySwapchainKHR(*GetDevice(), Old, Vulkan::HostAllocator());
        }

        SC.AcquireIndex = 0;
        SC.CurrentImageIndex = 0;
        SC.CurrentAcquire = VK_NULL_HANDLE;
    }

    FTextureH AcquireNextImage(FSwapchainH Swapchain)
    {
        FSwapchain& SC = GetDevice()->Swapchains[Swapchain];

        if (SC.Swapchain == VK_NULL_HANDLE || SC.AcquireSemaphores.IsEmpty())
        {
            return {};   // swapchain not built for a zero-area surface, caller retries next frame
        }

        VkSemaphore Acquire = SC.AcquireSemaphores[SC.AcquireIndex];
        const VkResult Result = Vk().AcquireNextImageKHR(*GetDevice(), SC.Swapchain, UINT64_MAX, Acquire, VK_NULL_HANDLE, &SC.CurrentImageIndex);

        if (Result != VK_SUCCESS && Result != VK_SUBOPTIMAL_KHR)
        {
            SC.CurrentAcquire = VK_NULL_HANDLE;
            return {};   // caller recreates + retries next frame
        }

        SC.CurrentAcquire = Acquire;
        SC.AcquireIndex = (SC.AcquireIndex + 1) % (uint32)SC.AcquireSemaphores.Num();
        return SC.Images[SC.CurrentImageIndex];
    }

    FUIntVector2 GetSwapchainExtent(FSwapchainH Swapchain)
    {
        return GetDevice()->Swapchains[Swapchain].Extent;
    }

    EFormat GetSwapchainFormat(FSwapchainH Swapchain)
    {
        return GetDevice()->Swapchains[Swapchain].bHDR ? EFormat::R10G10B10A2_UNORM : EFormat::BGRA8_UNORM;
    }

    void SetSwapchainHDR(FSwapchainH Swapchain, bool bHDR)
    {
        GetDevice()->Swapchains[Swapchain].bHDRRequested = bHDR;
    }

    bool IsSwapchainHDR(FSwapchainH Swapchain)
    {
        return GetDevice()->Swapchains[Swapchain].bHDR;
    }

    static void SwapchainImageBarrier(VkCommandBuffer Cmd, VkImage Image, VkImageLayout Old, VkImageLayout New,
                                      VkPipelineStageFlags2 SrcStage, VkAccessFlags2 SrcAccess,
                                      VkPipelineStageFlags2 DstStage, VkAccessFlags2 DstAccess)
    {
        VkImageMemoryBarrier2 Barrier
        {
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext               = nullptr,
            .srcStageMask        = SrcStage,
            .srcAccessMask       = SrcAccess,
            .dstStageMask        = DstStage,
            .dstAccessMask       = DstAccess,
            .oldLayout           = Old,
            .newLayout           = New,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image               = Image,
            .subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };

        VkDependencyInfo Dep { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &Barrier };
        Vk().CmdPipelineBarrier2(Cmd, &Dep);
    }

    void CmdSwapchainBarrierToRender(FCmdListH CL, FSwapchainH Swapchain)
    {
        FSwapchain& SC = GetDevice()->Swapchains[Swapchain];
        const FTexture& Image = GetDevice()->Textures[SC.Images[SC.CurrentImageIndex]];

        // Chained to the acquire wait's stages, which include transfer for the game build's blit.
        SwapchainImageBarrier(ListOf(CL).CommandBuffer, Image.Image,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    }

    void SubmitSwapchainFrame(FSwapchainH Swapchain, FCmdListH FinalCommandList, FSemaphoreH FrameSignal, uint64 FrameSignalValue,
                              FSemaphoreH ExtraWait, uint64 ExtraWaitValue)
    {
        FSwapchain& SC = GetDevice()->Swapchains[Swapchain];
        FCommandList& CL = ListOf(FinalCommandList);

        const FTexture& Image = GetDevice()->Textures[SC.Images[SC.CurrentImageIndex]];

        // The game build fills the image with a blit, which is a transfer write rather than an attachment write.
        SwapchainImageBarrier(CL.CommandBuffer, Image.Image,
            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);

        // Drains available GPU timestamps and resets their queries on this frame's final buffer.
        CollectGPUZones(EQueueType::Graphics, CL.CommandBuffer);

        // Present submits outside RHI::Submit, so the open-list count would never come back down.
        if (CL.bOpen)
        {
            CL.bOpen = false;
            GetDevice()->OpenCommandLists[(uint32)CL.Queue].fetch_sub(1, std::memory_order_release);
        }

        Vk().EndCommandBuffer(CL.CommandBuffer);

        const FPresentSync Sync = GetDevice()->Caps.bSwapchainMaintenance1
            ? TakePresentSync(SC)
            : FPresentSync{ SC.PresentSemaphores[SC.CurrentImageIndex], VK_NULL_HANDLE };
        const VkSemaphore PresentSem = Sync.Semaphore;

        FScopeLock SubmitLock(QueueLockFor(EQueueType::Graphics));

        VkCommandBuffer TransitionBuffer = DrainPendingImageInits(EQueueType::Graphics);

        VkSemaphoreSubmitInfo WaitInfos[2] {};
        uint32 WaitCount = 0;
        if (SC.CurrentAcquire != VK_NULL_HANDLE)
        {
            WaitInfos[WaitCount++] =
            {
                .sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .pNext     = nullptr,
                .semaphore = SC.CurrentAcquire,
                .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            };
        }
        if (IsValid(ExtraWait) && ExtraWaitValue != 0)
        {
            WaitInfos[WaitCount++] =
            {
                .sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .pNext     = nullptr,
                .semaphore = GetDevice()->Semaphores[ExtraWait].Semaphore,
                .value     = ExtraWaitValue,
                .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            };
        }

        VkSemaphoreSubmitInfo SignalInfos[2]
        {
            { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = PresentSem, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT },
            { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = GetDevice()->Semaphores[FrameSignal].Semaphore, .value = FrameSignalValue, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT },
        };

        const uint32 TransitionCount = TransitionBuffer != VK_NULL_HANDLE ? 1u : 0u;

        VkCommandBufferSubmitInfo CmdInfos[2]
        {
            { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = TransitionBuffer, .deviceMask = 1 },
            { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = CL.CommandBuffer, .deviceMask = 1 },
        };

        VkSubmitInfo2 Submit
        {
            .sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
            .pNext                    = nullptr,
            .flags                    = 0,
            .waitSemaphoreInfoCount   = WaitCount,
            .pWaitSemaphoreInfos      = WaitInfos,
            .commandBufferInfoCount   = 1 + TransitionCount,
            .pCommandBufferInfos      = TransitionCount != 0 ? CmdInfos : &CmdInfos[1],
            .signalSemaphoreInfoCount = 2,
            .pSignalSemaphoreInfos    = SignalInfos,
        };

        VkQueue GraphicsQueue = GetDevice()->Queues[(uint32)EQueueType::Graphics];
        VK_CHECK(Vk().QueueSubmit2(GraphicsQueue, 1, &Submit, VK_NULL_HANDLE));
        SC.SubmittedSync = Sync;
    }

    bool QueueSwapchainPresent(FSwapchainH Swapchain)
    {
        FSwapchain& SC = GetDevice()->Swapchains[Swapchain];
        const FPresentSync Sync = SC.SubmittedSync;
        const VkSemaphore PresentSem = Sync.Semaphore;
        const VkFence PresentFence = Sync.Fence;

        FScopeLock PresentLock(QueueLockFor(EQueueType::Graphics));
        VkQueue GraphicsQueue = GetDevice()->Queues[(uint32)EQueueType::Graphics];

        const VkSwapchainPresentFenceInfoKHR PresentFenceInfo
        {
            .sType          = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR,
            .pNext          = nullptr,
            .swapchainCount = 1,
            .pFences        = &PresentFence,
        };

        VkPresentInfoKHR PresentInfo
        {
            .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .pNext              = PresentFence != VK_NULL_HANDLE ? &PresentFenceInfo : nullptr,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores    = &PresentSem,
            .swapchainCount     = 1,
            .pSwapchains        = &SC.Swapchain,
            .pImageIndices      = &SC.CurrentImageIndex,
            .pResults           = nullptr
        };

        const VkResult Result = Vk().QueuePresentKHR(GraphicsQueue, &PresentInfo);
        if (PresentFence != VK_NULL_HANDLE)
        {
            // An out-of-date present is taken not to signal its fence, so that pair goes straight back to the pool.
            (Result == VK_ERROR_OUT_OF_DATE_KHR ? SC.PresentSyncFree : SC.PresentSyncInFlight).Add(Sync);
        }
        return Result == VK_SUCCESS;
    }
}
