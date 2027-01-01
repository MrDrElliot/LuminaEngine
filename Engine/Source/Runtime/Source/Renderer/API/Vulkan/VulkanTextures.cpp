#include "RuntimePCH.h"
#include "VulkanDevice.h"

#include "Containers/StringFormat.h"
#include "Core/Profiler/Profile.h"
#include "Log/Log.h"
#include "Memory/MemoryTracking.h"

namespace Lumina::RHI
{
    static VkComponentMapping ComponentMappingFor(ETextureSwizzle Swizzle)
    {
        switch (Swizzle)
        {
        case ETextureSwizzle::Grayscale:
            return { VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_ONE };
        case ETextureSwizzle::Alpha:
            return { VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R };
        case ETextureSwizzle::Identity:
            break;
        }
        return { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY };
    }

    VkImageView CreateImageView(VkImage Image, VkImageViewType Type, VkFormat Format, const VkImageSubresourceRange& Range,
        ETextureSwizzle Swizzle)
    {
        const VkImageViewCreateInfo Info
        {
            .sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext            = nullptr,
            .flags            = 0,
            .image            = Image,
            .viewType         = Type,
            .format           = Format,
            .components       = ComponentMappingFor(Swizzle),
            .subresourceRange = Range,
        };

        VkImageView View = VK_NULL_HANDLE;
        VK_CHECK(Vk().CreateImageView(*GetDevice(), &Info, Vulkan::HostAllocator(), &View));
        return View;
    }

    void SetDebugName(FTextureH Texture, const char* Name)
    {
        if (GetDevice() == nullptr || !IsValid(Texture))
        {
            return;
        }

        FTexture& TextureData = GetDevice()->Textures[Texture];

        NameObject(VK_OBJECT_TYPE_IMAGE, (uint64)TextureData.Image, Name);

#if USING(WITH_EDITOR)
        FScopeLock Lock(GetDevice()->TextureLedgerMutex);
        auto It = GetDevice()->TextureLedger.Find(Texture.Handle);
        if (It != nullptr)
        {
            CopyBlockName(It->Name, Name);
        }
#endif
    }

    void Internal::DestroyNow(FTextureH Texture)
    {
        LUMINA_PROFILE_SECTION("RHI::FreeTexture");

        // Indexing ignores the generation, so a stale handle would otherwise destroy whatever texture recycled its entry.
        if (GetDevice() != nullptr && !GetDevice()->Textures.IsLive(Texture))
        {
            LOG_ERROR("RHI: destroy of texture handle {:#x} skipped, since that texture is already gone and its entry "
                      "may now belong to a live one. Something retired the same texture twice.", Texture.Handle);
            return;
        }

        if (GetDevice() != nullptr)
        {
#if USING(WITH_EDITOR)
            // Every release path should unbind first, and if one does not, sample magenta and say so loudly.
            {
                FScopeLock Lock(GetDevice()->HeapMutex);
                FTexture& TextureData = GetDevice()->Textures[Texture];
                const uint32 Slot = TextureData.BoundSampledSlot;
                if (Slot != kInvalidHeapSlot)
                {
                    LOG_ERROR("RHI: destroying a {}x{} {}-mip texture (format {}) while bindless slot {} still "
                              "names it. The slot is being repointed at the fallback; whichever release path "
                              "skipped the unbind is a use-after-free waiting to happen.",
                        TextureData.Desc.Dimension.x, TextureData.Desc.Dimension.y, TextureData.Desc.MipCount,
                        (uint32)TextureData.Desc.Format, Slot);

                    PointSampledSlotAtFallback(GetDevice()->TextureHeap, Slot);
                }
            }
#endif

            {
                FScopeLock Lock(GetDevice()->InitMutex);
                TVector<FTextureH>& Pending = GetDevice()->UninitializedTextures;
                for (int32 i = 0; i < Pending.Num(); )
                {
                    if (Pending[i].Handle == Texture.Handle)
                    {
                        Pending[i] = Pending.Last();
                        Pending.Pop();
                    }
                    else
                    {
                        ++i;
                    }
                }
                GetDevice()->PendingImageInits.store((uint32)Pending.Num(), std::memory_order_release);
            }

#if USING(WITH_EDITOR)
            {
                FScopeLock Lock(GetDevice()->TextureLedgerMutex);
                GetDevice()->TextureLedger.Remove(Texture.Handle);
            }
#endif

            GetDevice()->Textures.Erase(Texture);
        }
    }

    // Host copies land before any GPU work, so the deferred UNDEFINED transition would be free to discard them.
    static bool HostTransitionToGeneral(VkImage Image, EFormat Format)
    {
        const VkHostImageLayoutTransitionInfo Transition
        {
            .sType            = VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO,
            .image            = Image,
            .oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout        = VK_IMAGE_LAYOUT_GENERAL,
            .subresourceRange = FullSubresourceRange(AspectsForFormat(Format)),
        };

        const VkResult Result = Vk().TransitionImageLayout(GetDevice()->Device, 1, &Transition);
        if (Result != VK_SUCCESS)
        {
            LOG_ERROR("RHI: host layout transition failed ({}); the image falls back to the deferred GPU init.",
                      Vulkan::VkResultToString(Result));
            return false;
        }
        return true;
    }

    // The startup probe only covers BC7, and the usage bit on an unsupported format makes image creation invalid.
    static bool FormatSupportsHostImageCopy(VkFormat Format)
    {
        VkFormatProperties3 Props3 { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
        VkFormatProperties2 Props2 { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &Props3 };
        Vk().GetPhysicalDeviceFormatProperties2(GetDevice()->PhysicsDevice, Format, &Props2);
        return (Props3.optimalTilingFeatures & VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT) != 0;
    }

    FTextureH CreateTexture(const FTextureDesc& Desc, FTextureH MemoryOwner)
    {
        LUMINA_MEMORY_SCOPE("RHI");
        if (GetDevice() == nullptr)
        {
            return {};
        }
        const VkFormat Format = ConvertFormat(Desc.Format);
        const VkImageAspectFlags Aspect = GuessImageAspectFlags(Format);

        const VkImageViewType ViewType = ImageViewTypeFor(Desc.Type);
        const VkImageType ImageType = Desc.Type == ETextureType::Tex1D ? VK_IMAGE_TYPE_1D
                                    : Desc.Type == ETextureType::Tex3D ? VK_IMAGE_TYPE_3D
                                    : VK_IMAGE_TYPE_2D;
        const bool bCube = Desc.Type == ETextureType::TexCube || Desc.Type == ETextureType::TexCubeArray;
        const VkImageCreateFlags CreateFlags = bCube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;

        VkImageUsageFlags Usage = 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::Sampled)         ? VK_IMAGE_USAGE_SAMPLED_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::Storage)         ? VK_IMAGE_USAGE_STORAGE_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::ColorAttachment) ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::DepthAttachment) ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::TransferSrc)     ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::TransferDst)     ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::HostTransfer)
              && GetDevice()->Caps.bHostImageCopy
              && FormatSupportsHostImageCopy(Format)                           ? VK_IMAGE_USAGE_HOST_TRANSFER_BIT : 0;

        const uint32 Depth = Desc.Type == ETextureType::Tex3D ? Math::Max(Desc.Dimension.z, 1u) : 1u;

        VkImageCreateInfo Info
        {
            .sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext         = nullptr,
            .flags         = CreateFlags,
            .imageType     = ImageType,
            .format        = Format,
            .extent        = { Desc.Dimension.x, Desc.Dimension.y, Depth },
            .mipLevels     = Math::Max(Desc.MipCount, 1u),
            .arrayLayers   = Math::Max(Desc.LayerCount, 1u),
            .samples       = static_cast<VkSampleCountFlagBits>(Desc.SampleCount == 0 ? 1 : Desc.SampleCount),
            .tiling        = VK_IMAGE_TILING_OPTIMAL,
            .usage         = Usage,
            .sharingMode   = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };

        VkImage Image = VK_NULL_HANDLE;
        Vulkan::FMemoryAllocation Memory;
        bool bBorrowed = false;

        // A large image or the first in a new shared block reaches the driver's allocator, a very different spike from the rest.
        VkResult ImageResult;
        {
            LUMINA_PROFILE_SECTION("RHI::CreateImageMemory");
            Vulkan::FDeviceMemoryAllocator& Allocator = GetDevice()->MemoryAllocator;
            const bool bShareable = EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::SharedMemory);
            ImageResult = Vk().CreateImage(GetDevice()->Device, &Info, Vulkan::HostAllocator(), &Image);
            bBorrowed   = ImageResult == VK_SUCCESS && IsValid(MemoryOwner)
                       && Allocator.BindToOwner(Image, GetDevice()->Textures[MemoryOwner].Memory);
            if (ImageResult == VK_SUCCESS && !bBorrowed)
            {
                NoteDriverAllocation();
            }
            if (ImageResult == VK_SUCCESS && !bBorrowed && !Allocator.AllocateImage(Image, Usage, bShareable, Memory))
            {
                Vk().DestroyImage(GetDevice()->Device, Image, Vulkan::HostAllocator());
                Image       = VK_NULL_HANDLE;
                ImageResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
        }
        if (ImageResult != VK_SUCCESS || Image == VK_NULL_HANDLE)
        {
            PanicOutOfGPUMemory(*::Lumina::Format("a {}x{}x{} texture, {} mips, {} layers, format {}",
                Desc.Dimension.x, Desc.Dimension.y, Depth, Info.mipLevels, Info.arrayLayers, (uint32)Format), ImageResult);
        }

        // Storage and attachment views have to be identity, so only a purely sampled image takes the swizzle.
        const bool bSwizzleAllowed = !EnumHasAnyFlags(Desc.Usage,
            EImageUsageFlags::Storage | EImageUsageFlags::ColorAttachment | EImageUsageFlags::DepthAttachment);
        const VkImageView View = CreateImageView(Image, ViewType, Format, FullSubresourceRange(Aspect),
            bSwizzleAllowed ? Desc.Swizzle : ETextureSwizzle::Identity);

        const bool bHostInitialized = (Usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) != 0 && HostTransitionToGeneral(Image, Desc.Format);

        // Host copies check this flag, so it has to say whether one can actually land in this image.
        FTextureDesc StoredDesc = Desc;
        if (!bHostInitialized)
        {
            StoredDesc.Usage &= ~EImageUsageFlags::HostTransfer;
        }

        FTextureH Handle = GetDevice()->Textures.Emplace(FTexture
        {
            .Image              = Image,
            .DefaultImageView   = View,
            .Memory             = Memory,
            .Desc               = StoredDesc,
            .bBorrowsMemory     = bBorrowed,
        });

        // One that shares memory would wipe its owner's contents here, so it waits for its turn to be opened.
        if (!bHostInitialized && !IsValid(MemoryOwner))
        {
            FScopeLock Lock(GetDevice()->InitMutex);
            GetDevice()->UninitializedTextures.Add(Handle);
            GetDevice()->PendingImageInits.store((uint32)GetDevice()->UninitializedTextures.Num(), std::memory_order_release);
        }

#if USING(WITH_EDITOR)
        {
            FScopeLock Lock(GetDevice()->TextureLedgerMutex);
            FTextureRecord& Record = GetDevice()->TextureLedger[Handle.Handle];
            Record.Size    = Memory.Size;
            Record.Desc    = Desc;
            Record.Name[0] = '\0';   // filled in by SetDebugName, which nearly every site calls
        }
#endif

        return Handle;
    }

    FTextureDesc GetTextureDesc(FTextureH Texture)
    {
        return GetDevice()->Textures[Texture].Desc;
    }

    static VkImageMemoryBarrier2 UndefinedToGeneral(const FTexture& Texture)
    {
        return
        {
            .sType                  = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext                  = nullptr,
            .srcStageMask           = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
            .srcAccessMask          = 0,
            .dstStageMask           = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask          = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
            .oldLayout              = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout              = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex    = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex    = VK_QUEUE_FAMILY_IGNORED,
            .image                  = Texture.Image,
            .subresourceRange       = FullSubresourceRange(AspectsForFormat(Texture.Desc.Format)),
        };
    }

    void CmdDiscardTexture(FCmdListH CL, FTextureH Texture)
    {
        const FCommandList& List = ListOf(CL);
        ASSERT(List.Queue == EQueueType::Graphics, "Only the graphics queue may change an image's layout.");

        VkImageMemoryBarrier2 Barrier = UndefinedToGeneral(List.Device.Textures[Texture]);
        Barrier.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        Barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;

        const VkDependencyInfo DependencyInfo
        {
            .sType                      = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount    = 1,
            .pImageMemoryBarriers       = &Barrier,
        };
        List.Vk.CmdPipelineBarrier2(List.CommandBuffer, &DependencyInfo);
    }

    // Both submit paths must call this, since a target created this frame is still UNDEFINED until it runs.
    VkCommandBuffer DrainPendingImageInits(EQueueType Queue)
    {
        LUMINA_PROFILE_SCOPE();
        // Images are EXCLUSIVE and a layout transition is a write, so only the graphics family may claim them.
        const bool bOwnFamily = Queue == EQueueType::Transfer || (Queue == EQueueType::Compute && HasDedicatedQueue(EQueueType::Compute));
        if (bOwnFamily || GetDevice()->PendingImageInits.load(std::memory_order_acquire) == 0)
        {
            return VK_NULL_HANDLE;
        }

        TVector<FTextureH> UninitializedTextures;
        {
            FScopeLock Lock(GetDevice()->InitMutex);
            swap(UninitializedTextures, GetDevice()->UninitializedTextures);
            GetDevice()->PendingImageInits.store(0, std::memory_order_release);
        }

        if (UninitializedTextures.IsEmpty())
        {
            return VK_NULL_HANDLE;
        }

        // A level load can create thousands of images between submits, so the barriers go out a fixed batch at a time.
        constexpr uint32 kBarrierBatch = 256;
        VkImageMemoryBarrier2 Barriers[kBarrierBatch];
        uint32 BarrierCount = 0;

        // Claimed on the first batch, so a drain whose textures were all destroyed submits nothing.
        VkCommandBuffer TransitionBuffer = VK_NULL_HANDLE;

        auto FlushBarriers = [&]()
        {
            if (BarrierCount == 0)
            {
                return;
            }
            if (TransitionBuffer == VK_NULL_HANDLE)
            {
                TransitionBuffer = BeginTransientCommandBuffer(Queue);
            }

            const VkDependencyInfo DependencyInfo
            {
                .sType                      = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .pNext                      = nullptr,
                .dependencyFlags            = 0,
                .memoryBarrierCount         = 0,
                .pMemoryBarriers            = nullptr,
                .bufferMemoryBarrierCount   = 0,
                .pBufferMemoryBarriers      = nullptr,
                .imageMemoryBarrierCount    = BarrierCount,
                .pImageMemoryBarriers       = Barriers
            };
            Vk().CmdPipelineBarrier2(TransitionBuffer, &DependencyInfo);
            BarrierCount = 0;
        };

        for (FTextureH Handle : UninitializedTextures)
        {
            const FTexture* Texture = GetDevice()->Textures.TryGet(Handle);
            if (Texture == nullptr)
            {
                continue;
            }

            Barriers[BarrierCount++] = UndefinedToGeneral(*Texture);

            if (BarrierCount == kBarrierBatch)
            {
                FlushBarriers();
            }
        }
        FlushBarriers();

        if (TransitionBuffer != VK_NULL_HANDLE)
        {
            Vk().EndCommandBuffer(TransitionBuffer);
        }
        return TransitionBuffer;
    }
}
