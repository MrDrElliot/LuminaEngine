#include "RuntimePCH.h"
#include "VulkanDevice.h"

#include "Log/Log.h"
#include "Memory/MemoryTracking.h"
#include "Renderer/RHICore.h"
#include "Renderer/RHIDiagnostics.h"

namespace Lumina::RHI
{
    // Binding numbers of the heap's descriptor arrays, which RHI.slang declares.
    static constexpr uint32 kSamplerBindingSlot = 0;
    static constexpr uint32 kImageBindingSlot   = 1;
    static constexpr uint32 kRWImageBindingSlot = 2;

    // Upper bounds the device limits can lower. Some drivers report UINT32_MAX, and every slot costs descriptor memory up front.
    static constexpr uint32 kMaxSampledTextureHeapSize = 1u << 20;
    static constexpr uint32 kMaxStorageTextureHeapSize = 1u << 16;
    static constexpr uint32 kSamplerHeapSize           = 64;

    // The engine's single descriptor set (sampler, sampled, storage) and the one pipeline layout on it.
    void CreateBindlessLayout()
    {
        VkPhysicalDeviceDescriptorIndexingProperties IndexingLimits{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES };
        VkPhysicalDeviceProperties2 DeviceProperties{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &IndexingLimits };
        Vk().GetPhysicalDeviceProperties2(GetDevice()->PhysicsDevice, &DeviceProperties);

        GetDevice()->SampledHeapCapacity = Math::Min(kMaxSampledTextureHeapSize,
            Math::Min(IndexingLimits.maxDescriptorSetUpdateAfterBindSampledImages, IndexingLimits.maxPerStageDescriptorUpdateAfterBindSampledImages));
        GetDevice()->StorageHeapCapacity = Math::Min(kMaxStorageTextureHeapSize,
            Math::Min(IndexingLimits.maxDescriptorSetUpdateAfterBindStorageImages, IndexingLimits.maxPerStageDescriptorUpdateAfterBindStorageImages));
        LOG_INFO("RHI: bindless heap holds {} sampled and {} storage images.", GetDevice()->SampledHeapCapacity, GetDevice()->StorageHeapCapacity);

        constexpr auto Flags =    VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT
                                | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT
                                | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;

        VkDescriptorBindingFlags VariableFlag[] =
        {
            Flags,
            Flags,
            Flags,
        };

        VkDescriptorSetLayoutBindingFlagsCreateInfo BindingFlags
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
            .pNext = nullptr,
            .bindingCount = std::size(VariableFlag),
            .pBindingFlags = VariableFlag
        };

        VkDescriptorPoolSize Pools[] =
        {
            {
                .type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                .descriptorCount = GetDevice()->SampledHeapCapacity * kFramesInFlight
            },
            {
                .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .descriptorCount = GetDevice()->StorageHeapCapacity * kFramesInFlight
            },
            {
                .type = VK_DESCRIPTOR_TYPE_SAMPLER,
                .descriptorCount = kSamplerHeapSize * kFramesInFlight
            }
        };

        VkDescriptorSetLayoutBinding Bindings[] =
        {
            {
                .binding            = kSamplerBindingSlot,
                .descriptorType     = VK_DESCRIPTOR_TYPE_SAMPLER,
                .descriptorCount    = kSamplerHeapSize,
                .stageFlags         = VK_SHADER_STAGE_ALL,
                .pImmutableSamplers = nullptr,
            },
            {
                .binding            = kImageBindingSlot,
                .descriptorType     = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                .descriptorCount    = GetDevice()->SampledHeapCapacity,
                .stageFlags         = VK_SHADER_STAGE_ALL,
                .pImmutableSamplers = nullptr
            },
            {
                .binding            = kRWImageBindingSlot,
                .descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .descriptorCount    = GetDevice()->StorageHeapCapacity,
                .stageFlags         = VK_SHADER_STAGE_ALL,
                .pImmutableSamplers = nullptr
            },
        };

        VkDescriptorSetLayoutCreateInfo LayoutInfo
        {
            .sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .pNext          = &BindingFlags,
            .flags          = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
            .bindingCount   = std::size(Bindings),
            .pBindings      = Bindings
        };

        VkDescriptorPoolCreateInfo PoolInfo
        {
            .sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .pNext          = nullptr,
            .flags          = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
            .maxSets        = kFramesInFlight,
            .poolSizeCount  = std::size(Pools),
            .pPoolSizes     = Pools
        };

        Vk().CreateDescriptorSetLayout(*GetDevice(), &LayoutInfo, Vulkan::HostAllocator(), &GetDevice()->DescriptorLayout);
        Vk().CreateDescriptorPool(*GetDevice(), &PoolInfo, Vulkan::HostAllocator(), &GetDevice()->DescriptorPool);

        // The per draw args, then the shared pointers. Mirrors FRootConstants in RHI.slang.
        VkPushConstantRange PushConstantRanges
        {
            .stageFlags = VK_SHADER_STAGE_ALL,
            .offset = 0,
            .size = (1 + kNumSharedRoots) * sizeof(GPUPtr)
        };

        VkPipelineLayoutCreateInfo CreateInfo
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .setLayoutCount = 1,
            .pSetLayouts = &GetDevice()->DescriptorLayout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &PushConstantRanges
        };

        VK_CHECK(Vk().CreatePipelineLayout(*GetDevice(), &CreateInfo, Vulkan::HostAllocator(), &GetDevice()->PipelineLayout));
    }

    // After the slot's timelines are waited and before its retire queue drains, so no deferred view is freed first.
    void Internal::ApplyDeferredHeapWrites(uint32 Slot)
    {
        const uint32 Copy = Slot % kFramesInFlight;

        FScopeLock Lock(GetDevice()->HeapMutex);
        FTextureHeap& HeapData = GetDevice()->TextureHeap;
        TVector<FDeferredSampledWrite>& Pending = HeapData.DeferredWrites[Copy];
        if (Pending.IsEmpty())
        {
            return;
        }

        // A level load can register thousands of textures at once, so the writes go out a fixed batch at a time.
        constexpr uint32 kWriteBatch = 256;
        VkDescriptorImageInfo Infos[kWriteBatch];
        VkWriteDescriptorSet  Writes[kWriteBatch];
        uint32 Count = 0;

        for (const FDeferredSampledWrite& Write : Pending)
        {
            const bool bSampler = Write.Sampler != VK_NULL_HANDLE;
            Infos[Count] = bSampler
                ? VkDescriptorImageInfo{ Write.Sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED }
                : VkDescriptorImageInfo{ VK_NULL_HANDLE, Write.View, VK_IMAGE_LAYOUT_GENERAL };
            Writes[Count] = VkWriteDescriptorSet
            {
                .sType              = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext              = nullptr,
                .dstSet             = HeapData.DescriptorSets[Copy],
                .dstBinding         = (uint32)(bSampler ? kSamplerBindingSlot : kImageBindingSlot),
                .dstArrayElement    = Write.Slot,
                .descriptorCount    = 1,
                .descriptorType     = bSampler ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                .pImageInfo         = &Infos[Count],
                .pBufferInfo        = nullptr,
                .pTexelBufferView   = nullptr
            };

            if (++Count == kWriteBatch)
            {
                Vk().UpdateDescriptorSets(*GetDevice(), Count, Writes, 0, nullptr);
                Count = 0;
            }
        }

        if (Count > 0)
        {
            Vk().UpdateDescriptorSets(*GetDevice(), Count, Writes, 0, nullptr);
        }
        Pending.Reset();
        HeapData.DeferredWriteIndex[Copy].Reset();
    }

    void CreateTextureHeap()
    {
        LUMINA_MEMORY_SCOPE("RHI");
        const uint32 Sampled = GetDevice()->SampledHeapCapacity;
        const uint32 Storage = GetDevice()->StorageHeapCapacity;

        FTextureHeap& Heap = GetDevice()->TextureHeap;
        Heap.SamplerSlots      = FHandleAllocator{ kSamplerHeapSize };
        Heap.SampledImageSlots = FHandleAllocator{ Sampled };
        Heap.RWImageSlots      = FHandleAllocator{ Storage };
        Heap.Samplers          = TVector<VkSampler>((int32)kSamplerHeapSize, nullptr);
        Heap.SampledOwners     = TVector<FTextureH>((int32)Sampled, FTextureH{});
        Heap.RWImageViews      = TVector<VkImageView>((int32)Storage, nullptr);

        VkDescriptorSetLayout Layouts[kFramesInFlight];
        for (VkDescriptorSetLayout& Layout : Layouts)
        {
            Layout = GetDevice()->DescriptorLayout;
        }
        const VkDescriptorSetAllocateInfo Info
        {
            .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool     = GetDevice()->DescriptorPool,
            .descriptorSetCount = kFramesInFlight,
            .pSetLayouts        = Layouts,
        };
        VK_CHECK(Vk().AllocateDescriptorSets(*GetDevice(), &Info, Heap.DescriptorSets));
    }

    // The sets go with their pool, and sampled slots only name views their textures own.
    void DestroyTextureHeap()
    {
        GetDevice()->TextureHeap.RWImageSlots.ForEachAllocated([](uint32 Slot)
        {
            Vk().DestroyImageView(*GetDevice(), GetDevice()->TextureHeap.RWImageViews[Slot], Vulkan::HostAllocator());
        });
        GetDevice()->TextureHeap.SamplerSlots.ForEachAllocated([](uint32 Slot)
        {
            Vk().DestroySampler(*GetDevice(), GetDevice()->TextureHeap.Samplers[Slot], Vulkan::HostAllocator());
        });
    }

#if USING(WITH_EDITOR)
    // Caller holds HeapMutex. TryGet rather than indexing, since the previous owner may already be destroyed.
    static void ClearOwnerBackReference(FTextureHeap& HeapData, uint32 Slot)
    {
        const FTextureH Previous = HeapData.SampledOwners[Slot];
        if (FTexture* PreviousData = IsValid(Previous) ? GetDevice()->Textures.TryGet(Previous) : nullptr)
        {
            if (PreviousData->BoundSampledSlot == Slot)
            {
                PreviousData->BoundSampledSlot = kInvalidHeapSlot;
            }
        }
    }
#endif

    // Sampler slots number separately from image slots, so a write is keyed by its kind as well as its slot.
    static uint64 DeferredWriteKey(uint32 Slot, bool bSampler)
    {
        return (uint64)Slot | ((uint64)bSampler << 32);
    }

    // Caller holds HeapMutex. Each copy takes the write at its own frame slot's next BeginFrame, replacing one already queued.
    static void QueueDeferredWrite(FTextureHeap& HeapData, const FDeferredSampledWrite& Write)
    {
        const uint64 Key = DeferredWriteKey(Write.Slot, Write.Sampler != VK_NULL_HANDLE);
        for (uint32 Copy = 0; Copy < kFramesInFlight; ++Copy)
        {
            TVector<FDeferredSampledWrite>& Writes = HeapData.DeferredWrites[Copy];
            THashMap<uint64, uint32>& Index = HeapData.DeferredWriteIndex[Copy];
            if (const uint32* Existing = Index.Find(Key))
            {
                Writes[*Existing] = Write;
            }
            else
            {
                Index.Add(Key, (uint32)Writes.Num());
                Writes.Add(Write);
            }
        }
    }

    // Caller holds HeapMutex.
    static void DropDeferredWrite(FTextureHeap& HeapData, uint32 Slot, bool bSampler)
    {
        const uint64 Key = DeferredWriteKey(Slot, bSampler);
        for (uint32 Copy = 0; Copy < kFramesInFlight; ++Copy)
        {
            TVector<FDeferredSampledWrite>& Writes = HeapData.DeferredWrites[Copy];
            THashMap<uint64, uint32>& Index = HeapData.DeferredWriteIndex[Copy];

            const auto It = Index.Find(Key);
            if (It == nullptr)
            {
                continue;
            }

            const uint32 At = *It;
            Index.Remove(Key);

            if (At + 1u != (uint32)Writes.Num())
            {
                Writes[At] = Writes.Last();
                Index[DeferredWriteKey(Writes[At].Slot, Writes[At].Sampler != VK_NULL_HANDLE)] = At;
            }
            Writes.Pop();
        }
    }

    // Caller holds HeapMutex. Every copy at once, so only for a slot no in-flight frame reads.
    static void WriteHeapDescriptor(FTextureHeap& HeapData, uint32 Binding, uint32 Slot, VkDescriptorType Type, const VkDescriptorImageInfo& ImageInfo)
    {
        if (Binding == kImageBindingSlot || Binding == kSamplerBindingSlot)
        {
            DropDeferredWrite(HeapData, Slot, Binding == kSamplerBindingSlot);
        }

        VkWriteDescriptorSet Writes[kFramesInFlight];
        for (uint32 Copy = 0; Copy < kFramesInFlight; ++Copy)
        {
            Writes[Copy] = VkWriteDescriptorSet
            {
                .sType              = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext              = nullptr,
                .dstSet             = HeapData.DescriptorSets[Copy],
                .dstBinding         = Binding,
                .dstArrayElement    = Slot,
                .descriptorCount    = 1,
                .descriptorType     = Type,
                .pImageInfo         = &ImageInfo,
                .pBufferInfo        = nullptr,
                .pTexelBufferView   = nullptr
            };
        }

        Vk().UpdateDescriptorSets(*GetDevice(), kFramesInFlight, Writes, 0, nullptr);
    }

    // Caller holds HeapMutex.
    static void DeferSampledWrite(FTextureHeap& HeapData, uint32 Slot, VkImageView View)
    {
        QueueDeferredWrite(HeapData, FDeferredSampledWrite{ Slot, View });
    }

    // Caller holds HeapMutex.
    static void DeferSamplerWrite(FTextureHeap& HeapData, uint32 Slot, VkSampler Sampler)
    {
        QueueDeferredWrite(HeapData, FDeferredSampledWrite{ Slot, VK_NULL_HANDLE, Sampler });
    }

    // Caller holds HeapMutex. Slot must already be marked occupied.
    static void PointSampledSlotAt(FTextureHeap& HeapData, uint32 Slot, FTextureH Texture, bool bSlotMayBeInFlight)
    {
        // A destroyed texture's entry still holds its freed view, which the GPU would sample long after the memory is gone.
        if (!GetDevice()->Textures.IsLive(Texture))
        {
            LOG_ERROR("RHI: bindless slot {} was asked to name texture handle {:#x}, which is already destroyed. "
                      "Pointing it at the fallback instead.", Slot, Texture.Handle);
            PointSampledSlotAtFallback(HeapData, Slot);
            return;
        }

        FTexture& TextureData = GetDevice()->Textures[Texture];

#if USING(WITH_EDITOR)
        ClearOwnerBackReference(HeapData, Slot);
        TextureData.BoundSampledSlot = Slot;
#endif
        HeapData.SampledOwners[Slot] = Texture;

        if (bSlotMayBeInFlight)
        {
            DeferSampledWrite(HeapData, Slot, TextureData.DefaultImageView);
            return;
        }

        const VkDescriptorImageInfo ImageInfo
        {
            .sampler        = VK_NULL_HANDLE,
            .imageView      = TextureData.DefaultImageView,
            .imageLayout    = VK_IMAGE_LAYOUT_GENERAL
        };

        WriteHeapDescriptor(HeapData, kImageBindingSlot, Slot, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, ImageInfo);
    }

    uint32 HeapWriteTexture(FTextureH Texture)
    {
        if (!IsValid(Texture))
        {
            return FHandleAllocator::kInvalidHandle;
        }

        FTextureHeap& HeapData = GetDevice()->TextureHeap;

        FScopeLock Lock(GetDevice()->HeapMutex);
        const uint32 Slot = HeapData.SampledImageSlots.Alloc();
        if (Slot == FHandleAllocator::kInvalidHandle)
        {
            LOG_ERROR("RHI: sampled texture heap exhausted ({} slots); texture not registered.", HeapData.SampledImageSlots.GetCapacity());
            return FHandleAllocator::kInvalidHandle;
        }

        PointSampledSlotAt(HeapData, Slot, Texture, false);

        return Slot;
    }

    void HeapRepointTexture(uint32 Slot, FTextureH Texture)
    {
        if (!IsValid(Texture))
        {
            return;
        }

        FTextureHeap& HeapData = GetDevice()->TextureHeap;

        FScopeLock Lock(GetDevice()->HeapMutex);
        if (Slot >= HeapData.SampledImageSlots.GetCapacity())
        {
            return;
        }

        HeapData.SampledImageSlots.MarkAllocated(Slot);
        PointSampledSlotAt(HeapData, Slot, Texture, true);
    }

    uint32 HeapWriteRWTexture(FTextureH Texture, uint32 Mip)
    {
        if (!IsValid(Texture))
        {
            return FHandleAllocator::kInvalidHandle;
        }

        FTextureHeap& HeapData = GetDevice()->TextureHeap;
        const FTexture& TextureData = GetDevice()->Textures[Texture];

        // Storage views of cube images must be 2D arrays.
        VkImageViewType ViewType = ImageViewTypeFor(TextureData.Desc.Type);
        if (ViewType == VK_IMAGE_VIEW_TYPE_CUBE || ViewType == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY)
        {
            ViewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        }

        const VkImageSubresourceRange MipRange { AspectsForFormat(TextureData.Desc.Format), Mip, 1, 0, VK_REMAINING_ARRAY_LAYERS };
        const VkImageView View = CreateImageView(TextureData.Image, ViewType, ConvertFormat(TextureData.Desc.Format), MipRange);

        FScopeLock Lock(GetDevice()->HeapMutex);
        const uint32 Slot = HeapData.RWImageSlots.Alloc();
        if (Slot == FHandleAllocator::kInvalidHandle)
        {
            Vk().DestroyImageView(*GetDevice(), View, Vulkan::HostAllocator());
            LOG_ERROR("RHI: RW texture heap exhausted ({} slots); storage view not registered.", HeapData.RWImageSlots.GetCapacity());
            return FHandleAllocator::kInvalidHandle;
        }

        HeapData.RWImageViews[Slot] = View;

        const VkDescriptorImageInfo ImageInfo
        {
            .sampler        = VK_NULL_HANDLE,
            .imageView      = View,
            .imageLayout    = VK_IMAGE_LAYOUT_GENERAL
        };

        WriteHeapDescriptor(HeapData, kRWImageBindingSlot, Slot, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, ImageInfo);

        return Slot;
    }

    // A request past what the device supports is clamped rather than refused, so one setting fits every GPU.
    static VkSampler CreateVkSampler(const FSamplerDesc& Desc)
    {
        const float Anisotropy = Math::Clamp(Desc.MaxAnisotropy, 1.0f, GetDevice()->Properties.limits.maxSamplerAnisotropy);

        VkSamplerReductionModeCreateInfo ReductionInfo
        {
            .sType         = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO,
            .pNext         = nullptr,
            .reductionMode = Desc.Reduction == EReduction::Min ? VK_SAMPLER_REDUCTION_MODE_MIN : VK_SAMPLER_REDUCTION_MODE_MAX
        };

        VkSamplerCreateInfo SamplerInfo
        {
            .sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .pNext                   = Desc.Reduction != EReduction::None ? &ReductionInfo : nullptr,
            .flags                   = 0,
            .magFilter               = ToVkFilter(Desc.MagFilter),
            .minFilter               = ToVkFilter(Desc.MinFilter),
            .mipmapMode              = ToVkMipmapMode(Desc.MipFilter),
            .addressModeU            = ToVkAddressMode(Desc.AddressU),
            .addressModeV            = ToVkAddressMode(Desc.AddressV),
            .addressModeW            = ToVkAddressMode(Desc.AddressW),
            .mipLodBias              = Desc.MipBias,
            .anisotropyEnable        = Anisotropy > 1.0f,
            .maxAnisotropy           = Anisotropy,
            .compareEnable           = Desc.CompareOp != EOp::Never,
            .compareOp               = ToVkCompareOp(Desc.CompareOp),
            .minLod                  = 0.0f,
            .maxLod                  = VK_LOD_CLAMP_NONE,
            .borderColor             = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
            .unnormalizedCoordinates = false,
        };

        VkSampler Sampler = VK_NULL_HANDLE;
        VK_CHECK(Vk().CreateSampler(*GetDevice(), &SamplerInfo, Vulkan::HostAllocator(), &Sampler));
        return Sampler;
    }

    uint32 HeapWriteSampler(const FSamplerDesc& Desc)
    {
        FTextureHeap& HeapData = GetDevice()->TextureHeap;

        FScopeLock Lock(GetDevice()->HeapMutex);
        const uint32 Slot = HeapData.SamplerSlots.Alloc();
        if (Slot == FHandleAllocator::kInvalidHandle)
        {
            LOG_ERROR("RHI: sampler heap exhausted ({} slots); sampler not registered.", HeapData.SamplerSlots.GetCapacity());
            return FHandleAllocator::kInvalidHandle;
        }

        VkSampler Sampler = CreateVkSampler(Desc);

        HeapData.Samplers[Slot] = Sampler;

        const VkDescriptorImageInfo ImageInfo
        {
            .sampler        = Sampler,
            .imageView      = VK_NULL_HANDLE,
            .imageLayout    = VK_IMAGE_LAYOUT_UNDEFINED
        };

        WriteHeapDescriptor(HeapData, kSamplerBindingSlot, Slot, VK_DESCRIPTOR_TYPE_SAMPLER, ImageInfo);

        if (Slot == 0)
        {
            TVector<VkDescriptorImageInfo> SeedInfos;
            SeedInfos.SetNum(HeapData.SamplerSlots.GetCapacity() - 1, VkDescriptorImageInfo
            {
                .sampler        = Sampler,
                .imageView      = VK_NULL_HANDLE,
                .imageLayout    = VK_IMAGE_LAYOUT_UNDEFINED
            });

            for (VkDescriptorSet Set : HeapData.DescriptorSets)
            {
                if (SeedInfos.IsEmpty())
                {
                    break;
                }

                const VkWriteDescriptorSet Write
                {
                    .sType              = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .pNext              = nullptr,
                    .dstSet             = Set,
                    .dstBinding         = kSamplerBindingSlot,
                    .dstArrayElement    = 1,
                    .descriptorCount    = (uint32)SeedInfos.Num(),
                    .descriptorType     = VK_DESCRIPTOR_TYPE_SAMPLER,
                    .pImageInfo         = SeedInfos.GetData(),
                    .pBufferInfo        = nullptr,
                    .pTexelBufferView   = nullptr
                };

                Vk().UpdateDescriptorSets(*GetDevice(), 1, &Write, 0, nullptr);
            }
        }

        return Slot;
    }

    uint32 GetSampledHeapCapacity()
    {
        return GetDevice() != nullptr ? GetDevice()->SampledHeapCapacity : 0u;
    }

    void HeapSetFallbackTexture(FTextureH Texture)
    {
        FTextureHeap& HeapData = GetDevice()->TextureHeap;

        FScopeLock Lock(GetDevice()->HeapMutex);
        HeapData.FallbackView = IsValid(Texture) ? GetDevice()->Textures[Texture].DefaultImageView : VK_NULL_HANDLE;

        if (HeapData.FallbackView == VK_NULL_HANDLE)
        {
            return;
        }

        // Written in bounded runs, since a heap of a million slots would otherwise stage every descriptor at once.
        constexpr uint32 kFallbackRun = 4096;
        TVector<VkDescriptorImageInfo> ImageInfos;
        ImageInfos.Reserve(kFallbackRun);

        uint32 First = 0;
        auto FlushRun = [&]()
        {
            if (ImageInfos.IsEmpty())
            {
                return;
            }

            for (VkDescriptorSet Set : HeapData.DescriptorSets)
            {
                const VkWriteDescriptorSet Write
                {
                    .sType              = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .pNext              = nullptr,
                    .dstSet             = Set,
                    .dstBinding         = kImageBindingSlot,
                    .dstArrayElement    = First,
                    .descriptorCount    = (uint32)ImageInfos.Num(),
                    .descriptorType     = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                    .pImageInfo         = ImageInfos.GetData(),
                    .pBufferInfo        = nullptr,
                    .pTexelBufferView   = nullptr
                };

                Vk().UpdateDescriptorSets(*GetDevice(), 1, &Write, 0, nullptr);
            }
            ImageInfos.Reset();
        };

        for (uint32 Slot = 0; Slot < HeapData.SampledImageSlots.GetCapacity(); ++Slot)
        {
            if (HeapData.SampledImageSlots.IsAllocated(Slot))
            {
                // A live slot must keep its own view, so the run breaks here rather than overwriting it.
                FlushRun();
                continue;
            }

            if (ImageInfos.IsEmpty())
            {
                First = Slot;
            }

            ImageInfos.Add(VkDescriptorImageInfo
            {
                .sampler        = VK_NULL_HANDLE,
                .imageView      = HeapData.FallbackView,
                .imageLayout    = VK_IMAGE_LAYOUT_GENERAL
            });

            if (ImageInfos.Num() == kFallbackRun)
            {
                FlushRun();
            }
        }
        FlushRun();
    }

    // Caller holds HeapMutex.
    void PointSampledSlotAtFallback(FTextureHeap& HeapData, uint32 Slot)
    {
#if USING(WITH_EDITOR)
        ClearOwnerBackReference(HeapData, Slot);
#endif
        HeapData.SampledOwners[Slot] = {};

        if (HeapData.FallbackView != VK_NULL_HANDLE)
        {
            const VkDescriptorImageInfo ImageInfo
            {
                .sampler        = VK_NULL_HANDLE,
                .imageView      = HeapData.FallbackView,
                .imageLayout    = VK_IMAGE_LAYOUT_GENERAL
            };

            WriteHeapDescriptor(HeapData, kImageBindingSlot, Slot, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, ImageInfo);
        }
    }

    void HeapUnbindTexture(uint32 Slot)
    {
        FTextureHeap& HeapData = GetDevice()->TextureHeap;

        FScopeLock Lock(GetDevice()->HeapMutex);
        if (Slot >= static_cast<uint32>(HeapData.SampledOwners.Num()))
        {
            return;
        }

#if USING(WITH_EDITOR)
        ClearOwnerBackReference(HeapData, Slot);
#endif
        HeapData.SampledOwners[Slot] = {};

        if (HeapData.FallbackView != VK_NULL_HANDLE)
        {
            DeferSampledWrite(HeapData, Slot, HeapData.FallbackView);
        }
    }

    void HeapFreeTexture(uint32 Slot)
    {
        FTextureHeap& HeapData = GetDevice()->TextureHeap;

        FScopeLock Lock(GetDevice()->HeapMutex);
        if (Slot >= static_cast<uint32>(HeapData.SampledOwners.Num()))
        {
            return;
        }

        HeapData.SampledImageSlots.Free(Slot);
        PointSampledSlotAtFallback(HeapData, Slot);
    }

    void GetHeapTextures(TVector<FHeapTextureInfo>& OutTextures)
    {
        FTextureHeap& HeapData = GetDevice()->TextureHeap;

        FScopeLock Lock(GetDevice()->HeapMutex);
        // Occupied slots only, so this skips empty words wholesale rather than testing every index.
        HeapData.SampledImageSlots.ForEachAllocated([&](uint32 Slot)
        {
            const FTexture* Owner = GetDevice()->Textures.TryGet(HeapData.SampledOwners[Slot]);
            if (Owner == nullptr)
            {
                return;
            }
            OutTextures.Add(FHeapTextureInfo
            {
                .Slot = Slot,
                .Desc = Owner->Desc
            });
        });
    }

    void HeapFreeRWTexture(uint32 Slot)
    {
        FTextureHeap& HeapData = GetDevice()->TextureHeap;

        FScopeLock Lock(GetDevice()->HeapMutex);
        if (Slot >= static_cast<uint32>(HeapData.RWImageViews.Num()))
        {
            return;
        }

        // Reached only on the retire fence, so nothing in flight still names the view.
        if (HeapData.RWImageViews[Slot] != VK_NULL_HANDLE)
        {
            Vk().DestroyImageView(*GetDevice(), HeapData.RWImageViews[Slot], Vulkan::HostAllocator());
            HeapData.RWImageViews[Slot] = VK_NULL_HANDLE;
        }
        HeapData.RWImageSlots.Free(Slot);
    }

    void HeapRewriteSampler(uint32 Slot, const FSamplerDesc& Desc)
    {
        FTextureHeap& HeapData = GetDevice()->TextureHeap;
        const VkSampler Sampler = CreateVkSampler(Desc);

        VkSampler Replaced = VK_NULL_HANDLE;
        {
            FScopeLock Lock(GetDevice()->HeapMutex);
            if (Slot >= static_cast<uint32>(HeapData.Samplers.Num()) || HeapData.Samplers[Slot] == VK_NULL_HANDLE)
            {
                Vk().DestroySampler(*GetDevice(), Sampler, Vulkan::HostAllocator());
                return;
            }

            Replaced = HeapData.Samplers[Slot];
            HeapData.Samplers[Slot] = Sampler;

            // An in-flight frame still samples through the old one, so each copy switches at its own frame start.
            DeferSamplerWrite(HeapData, Slot, Sampler);
        }

        RetireCallback([Replaced]()
        {
            Vk().DestroySampler(*GetDevice(), Replaced, Vulkan::HostAllocator());
        });
    }

    void HeapFreeSampler(uint32 Slot)
    {
        FTextureHeap& HeapData = GetDevice()->TextureHeap;

        FScopeLock Lock(GetDevice()->HeapMutex);
        if (Slot >= static_cast<uint32>(HeapData.Samplers.Num()))
        {
            return;
        }

        if (HeapData.Samplers[Slot] != VK_NULL_HANDLE)
        {
            Vk().DestroySampler(*GetDevice(), HeapData.Samplers[Slot], Vulkan::HostAllocator());
            HeapData.Samplers[Slot] = VK_NULL_HANDLE;
        }
        HeapData.SamplerSlots.Free(Slot);
    }
}
