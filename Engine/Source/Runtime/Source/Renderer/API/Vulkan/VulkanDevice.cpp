#include "RuntimePCH.h"
#include "VulkanDevice.h"

#include "Containers/Algorithm.h"
#include "Core/CommandLine/CommandLine.h"
#include "Log/Log.h"
#include "Memory/MemoryTracking.h"
#include "Platform/CrashHandler.h"
#include "Platform/CrashReporter.h"
#include "Renderer/API/Vulkan/VulkanAddressFallback.h"
#include "Renderer/RHIDiagnostics.h"

namespace Lumina::RHI
{
    static_assert(sizeof(GPUPtr) == sizeof(VkDeviceSize), "GPUPtr must be the same size as a vulkan device address");

    static FDeviceImpl* GDevice;

    FDeviceImpl* GetDevice()
    {
        return GDevice;
    }

    ICrashTracker& GetCrashTracker()
    {
        return *GDevice->CrashTracker;
    }

    const FDeviceCaps& GetDeviceCaps()
    {
        static const FDeviceCaps NoDevice;
        return GDevice != nullptr ? GDevice->Caps : NoDevice;
    }

    namespace Native
    {
        FNativeDeviceHandles GetNativeDeviceHandles()
        {
            FNativeDeviceHandles Handles;
            if (GDevice == nullptr)
            {
                return Handles;
            }

            // Dispatchable Vk handles convert to void* implicitly, and PFNs need a reinterpret.
            Handles.Instance            = GDevice->Instance;
            Handles.PhysicalDevice      = GDevice->PhysicsDevice;
            Handles.Device              = GDevice->Device;
            Handles.GraphicsQueue       = GDevice->Queues[(uint32)EQueueType::Graphics];
            Handles.GraphicsQueueFamily = GDevice->QueueFamilies[(uint32)EQueueType::Graphics];
            Handles.GetInstanceProcAddr = reinterpret_cast<void*>(Vk().GetInstanceProcAddr);
            Handles.GetDeviceProcAddr   = reinterpret_cast<void*>(Vk().GetDeviceProcAddr);
            Handles.ApiVersion          = GDevice->Properties.apiVersion;
            return Handles;
        }

        void* GetNativeCommandBuffer(FCmdListH CommandList)
        {
            if (GDevice == nullptr || !IsValid(CommandList))
            {
                return nullptr;
            }
            FCommandList& List = ListOf(CommandList);
            // Whatever the SDK binds replaces ours, so nothing recorded before it counts as set.
            List.Bound = {};
            return List.CommandBuffer;
        }

        FNativeTexture GetNativeTexture(FTextureH Texture)
        {
            FNativeTexture Out;
            if (GDevice == nullptr || !IsValid(Texture))
            {
                return Out;
            }
            const FTexture& TextureData = GDevice->Textures[Texture];
            Out.Image  = TextureData.Image;
            Out.View   = TextureData.DefaultImageView;
            Out.Format = (uint32)ConvertFormat(TextureData.Desc.Format);
            Out.Layout = (uint32)VK_IMAGE_LAYOUT_GENERAL;
            return Out;
        }

        void AcquireSubmitLock()
        {
            if (GDevice)
            {
                LockAllQueues();
            }
        }

        void ReleaseSubmitLock()
        {
            if (GDevice)
            {
                UnlockAllQueues();
            }
        }
    }

    void HandleDeviceLost()
    {
        LOG_ERROR("[DeviceLost] Vulkan device lost.");

        if (GDevice != nullptr)
        {
            const FString Innermost = GDevice->Breadcrumbs.ReportOutstanding();
            if (!Innermost.IsEmpty())
            {
                CrashReporting::SetAttribute("GPUPass", Innermost);
            }
        }

        if (GDevice != nullptr && GDevice->CrashTracker)
        {
            GDevice->CrashTracker->OnDeviceLost();
        }

        CrashHandler::ReportFatal("Vulkan device lost", CrashHandler::EFatalKind::Gpu);

        std::abort();
    }

    // Each segment map frees its own Vulkan object, so Clear and Erase are the only teardown paths.
    static void RegisterHandleDestructors()
    {
        GDevice->Semaphores.SetDtor([](FSemaphore* Semaphore)
        {
            Vk().DestroySemaphore(*GDevice, *Semaphore, Vulkan::HostAllocator());

            Semaphore->~FSemaphore();
        });

        GDevice->Pipelines.SetDtor([](FPipeline* Pipeline)
        {
            Vk().DestroyPipeline(*GDevice, *Pipeline, Vulkan::HostAllocator());

            Pipeline->~FPipeline();
        });

        GDevice->Textures.SetDtor([](FTexture* Texture)
        {
            FDeviceImpl::FReleaseWorker::FItem Item;
            Item.View = Texture->DefaultImageView;
            if (Texture->Memory.IsValid() || Texture->bBorrowsMemory)
            {
                Item.Image  = Texture->Image;
                Item.Memory = Texture->Memory;
            }
            if (Item.View != VK_NULL_HANDLE || Item.Image != VK_NULL_HANDLE)
            {
                QueueRelease(Item);
            }

            Texture->~FTexture();
        });

        GDevice->Swapchains.SetDtor([](FSwapchain* Swapchain)
        {
            DestroySwapchainImages(*Swapchain);
            Vk().DestroySwapchainKHR(*GDevice, Swapchain->Swapchain, Vulkan::HostAllocator());
            Vk().DestroySurfaceKHR(GDevice->Instance, Swapchain->Surface, Vulkan::HostAllocator());

            Swapchain->~FSwapchain();
        });

        GDevice->Surfaces.SetDtor([](FSurface* Surface)
        {
            // Null once CreateSwapchain has taken ownership, which vkDestroySurfaceKHR accepts.
            Vk().DestroySurfaceKHR(GDevice->Instance, Surface->Surface, Vulkan::HostAllocator());

            Surface->~FSurface();
        });

#if defined(LUMINA_WITH_GPU_PROFILING)
        GDevice->QueryPools.SetDtor([](FQueryPool* QueryPool)
        {
            if (QueryPool->Pool != VK_NULL_HANDLE)
            {
                Vk().DestroyQueryPool(*GDevice, QueryPool->Pool, Vulkan::HostAllocator());
            }

            QueryPool->~FQueryPool();
        });
#endif
    }

    // A streaming image carries VK_IMAGE_USAGE_HOST_TRANSFER_BIT, so the bit must not cost one its VRAM.
    static bool ProbeHostImageCopy()
    {
        // The bit alone hangs some drivers, so there has to be a way out without a rebuild.
        if (Global::GCommandLine != nullptr && Global::GCommandLine->Has("nohostimagecopy"))
        {
            LOG_DISPLAY("Host image copy declined; -nohostimagecopy was passed.");
            return false;
        }

        VkPhysicalDeviceHostImageCopyProperties HostCopyProps
            { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_PROPERTIES };
        VkPhysicalDeviceProperties2 HostCopyQuery
            { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &HostCopyProps };
        Vk().GetPhysicalDeviceProperties2(GDevice->PhysicsDevice, &HostCopyQuery);

        // Both the host transition and every host copy name GENERAL, so the driver has to list it.
        TVector<VkImageLayout> CopyDstLayouts(HostCopyProps.copyDstLayoutCount);
        HostCopyProps.pCopyDstLayouts = CopyDstLayouts.GetData();
        Vk().GetPhysicalDeviceProperties2(GDevice->PhysicsDevice, &HostCopyQuery);

        if (!Algo::Contains(CopyDstLayouts, VK_IMAGE_LAYOUT_GENERAL))
        {
            LOG_DISPLAY("Host image copy declined; the driver cannot host-copy into GENERAL.");
            return false;
        }

        if (HostCopyProps.identicalMemoryTypeRequirements)
        {
            LOG_DISPLAY("Host image copy enabled; the usage bit does not change image memory requirements.");
            return true;
        }

        // NVIDIA answers false here, so compare the memory an image may live in with and without the bit.
        VkImageCreateInfo Probe
        {
            .sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType     = VK_IMAGE_TYPE_2D,
            .format        = VK_FORMAT_BC7_UNORM_BLOCK,
            .extent        = { 256, 256, 1 },
            .mipLevels     = 4,
            .arrayLayers   = 1,
            .samples       = VK_SAMPLE_COUNT_1_BIT,
            .tiling        = VK_IMAGE_TILING_OPTIMAL,
            .usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            .sharingMode   = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };

        const auto AllowedTypes = [&Probe]() -> uint32
        {
            VkImage ProbeImage = VK_NULL_HANDLE;
            if (Vk().CreateImage(GDevice->Device, &Probe, Vulkan::HostAllocator(), &ProbeImage) != VK_SUCCESS)
            {
                return 0u;
            }
            VkMemoryRequirements Requirements{};
            Vk().GetImageMemoryRequirements(GDevice->Device, ProbeImage, &Requirements);
            Vk().DestroyImage(GDevice->Device, ProbeImage, Vulkan::HostAllocator());
            return Requirements.memoryTypeBits;
        };

        const uint32 PlainTypes = AllowedTypes();
        Probe.usage |= VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
        const uint32 HostTypes = AllowedTypes();
        if (HostTypes == 0u)
        {
            LOG_DISPLAY("Host image copy declined; an image carrying the usage bit could not be created.");
            return false;
        }

        VkPhysicalDeviceMemoryProperties MemProps{};
        Vk().GetPhysicalDeviceMemoryProperties(GDevice->PhysicsDevice, &MemProps);

        // Device-local types a sampled image normally gets that are not CPU-mapped, which is where streamed mips belong.
        uint32 PlainVramTypes = 0u;
        for (uint32 TypeIndex = 0; TypeIndex < MemProps.memoryTypeCount; ++TypeIndex)
        {
            const VkMemoryPropertyFlags Flags = MemProps.memoryTypes[TypeIndex].propertyFlags;
            if ((Flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0 && (Flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0)
            {
                PlainVramTypes |= 1u << TypeIndex;
            }
        }
        PlainVramTypes &= PlainTypes;

        // On NVIDIA the bit leaves only host-visible types (system RAM or mapped VRAM), and streaming into those stalled frames for 100 ms.
        if (PlainVramTypes != 0u && (HostTypes & PlainVramTypes) != PlainVramTypes)
        {
            LOG_DISPLAY("Host image copy declined; the usage bit narrows image memory from types {:#x} to {:#x}.",
                        PlainTypes, HostTypes);
            return false;
        }

        LOG_DISPLAY("Host image copy enabled; the usage bit keeps image memory types {:#x}.", HostTypes);
        return true;
    }

    static void CreateAllocator(bool bMemoryPriority, bool bMemoryBudget)
    {
        GDevice->MemoryAllocator.Initialize(GDevice->Api, GDevice->PhysicsDevice, GDevice->Device, bMemoryBudget, bMemoryPriority);
        StartReleaseWorker();
    }

    void Internal::CreateDevice(const FDeviceDesc& DeviceDesc)
    {
        LUMINA_MEMORY_SCOPE("RHI");
        GDevice = new FDeviceImpl{};
        GDevice->CrashTracker = MakeUnique<FVulkanCrashTracker>();
        GDevice->bHeadless    = DeviceDesc.bHeadless;

        // The cache file can run to hundreds of megabytes, so it is read while the driver builds the instance and the device.
        TVector<uint8> PipelineCacheData;
        FThread PipelineCacheRead(FThreadOptions{ "Pipeline Cache Read" }, [&PipelineCacheData, &DeviceDesc]
        {
            ReadPipelineCache(DeviceDesc.PipelineCachePath, PipelineCacheData);
        });

        CheckVulkanLoader(DeviceDesc);

        const uint32 ValidationLayerVersion = CreateInstance(DeviceDesc);

        SelectPhysicalDevice(DeviceDesc);

        bool bDeviceFault    = false;
        bool bNvDiagnostics  = false;
        bool bBufferMarker   = false;
        bool bMemoryPriority = false;
        bool bPageableMemory = false;
        bool bMemoryBudget   = false;
        bool bUnifiedImageLayouts = false;
        bool bSwapchainMaintenance1 = false;
        bool bDeviceAddressCommands = false;
#if USING(WITH_EDITOR)
        bool bPipelineStats  = false;
#endif
        {
            uint32 ExtCount = 0;
            Vk().EnumerateDeviceExtensionProperties(GDevice->PhysicsDevice, nullptr, &ExtCount, nullptr);
            TVector<VkExtensionProperties> Available(ExtCount);
            Vk().EnumerateDeviceExtensionProperties(GDevice->PhysicsDevice, nullptr, &ExtCount, Available.GetData());

            auto HasExtension = [&](const char* Name)
            {
                for (const VkExtensionProperties& Ext : Available)
                {
                    if (strcmp(Ext.extensionName, Name) == 0)
                    {
                        return true;
                    }
                }
                return false;
            };

            if (!DeviceDesc.bHeadless)
            {
                // Presence is a selection requirement, so a device that got this far has it.
                GDevice->EnabledDeviceExtensions.Add(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
            }

            auto EnableIfPresent = [&](const char* Name)
            {
                if (HasExtension(Name))
                {
                    GDevice->EnabledDeviceExtensions.Add(Name);
                    return true;
                }
                return false;
            };

            EnableIfPresent(VK_EXT_SAMPLER_FILTER_MINMAX_EXTENSION_NAME);
            // Turns the allocator's heap budgets into the driver's live figures rather than a share of heap size.
            bMemoryBudget = EnableIfPresent(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
            EnableIfPresent(VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME);
            bNvDiagnostics  = EnableIfPresent(VK_NV_DEVICE_DIAGNOSTICS_CONFIG_EXTENSION_NAME);
            bDeviceFault    = EnableIfPresent(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
            bBufferMarker   = EnableIfPresent(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
            const bool bLayerKnowsUnifiedLayouts = ValidationLayerVersion == 0 || ValidationLayerVersion >= VK_MAKE_API_VERSION(0, 1, 4, 311);
            bUnifiedImageLayouts = bLayerKnowsUnifiedLayouts && EnableIfPresent(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
            if (GDevice->bSurfaceMaintenance1)
            {
                // EXT first, matching the surface extension the instance chose for the same reason.
                bSwapchainMaintenance1 = EnableIfPresent(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME)
                                      || EnableIfPresent(VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
            }
            bMemoryPriority = EnableIfPresent(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
            if (bMemoryPriority)
            {
                bPageableMemory = EnableIfPresent(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
            }

            if (GDevice->Caps.bMeshShaders)
            {
                EnableIfPresent(VK_EXT_MESH_SHADER_EXTENSION_NAME);
            }

            // -noaddresscommands forces the buffer-resolve fallback, which is what a driver without the extension runs.
            const bool bAddressCommandsDisabled = Global::GCommandLine != nullptr && Global::GCommandLine->Has("noaddresscommands");
            // 1.4.304 does not know this extension and passes its commands through unvalidated (not present in that SDK's own headers).
            const bool bLayerKnowsAddressCommands = ValidationLayerVersion == 0 || ValidationLayerVersion >= VK_MAKE_API_VERSION(0, 1, 4, 350);
            bDeviceAddressCommands = !bAddressCommandsDisabled && bLayerKnowsAddressCommands && EnableIfPresent(VK_KHR_DEVICE_ADDRESS_COMMANDS_EXTENSION_NAME);

#if USING(WITH_EDITOR)
            bPipelineStats = EnableIfPresent(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
#endif

            for (const Native::FDeviceCreationRequest& Request : PendingDeviceRequests())
            {
                for (const char* Name : Request.DeviceExtensions)
                {
                    bool bAlready = false;
                    for (const char* Existing : GDevice->EnabledDeviceExtensions)
                    {
                        if (strcmp(Existing, Name) == 0)
                        {
                            bAlready = true;
                            break;
                        }
                    }
                    if (!bAlready && HasExtension(Name))
                    {
                        GDevice->EnabledDeviceExtensions.Add(Name);
                    }
                }
            }
        }

        VkPhysicalDeviceVulkan14Features Supported14{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES };
        VkPhysicalDeviceVulkan13Features Supported13{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &Supported14 };
        VkPhysicalDeviceVulkan12Features Supported12{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &Supported13 };
        VkPhysicalDeviceVulkan11Features Supported11{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &Supported12 };
        VkPhysicalDeviceFeatures2        Supported2 { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,          .pNext = &Supported11 };
        Vk().GetPhysicalDeviceFeatures2(GDevice->PhysicsDevice, &Supported2);

        // All settled during selection, so nothing is re-queried here.

        VkPhysicalDeviceFeatures         Features10{};
        VkPhysicalDeviceVulkan11Features Features11{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
        VkPhysicalDeviceVulkan12Features Features12{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        VkPhysicalDeviceVulkan13Features Features13{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        VkPhysicalDeviceVulkan14Features Features14{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES };
        EnableRequiredFeatures(Features10, Features11, Features12, Features13);

        Features10.wideLines                            = Supported2.features.wideLines;
        Features10.geometryShader                       = Supported2.features.geometryShader;
        Features11.storageBuffer16BitAccess = Supported11.storageBuffer16BitAccess;

        const bool bCaptureReplayRequested = Algo::AnyOf(PendingDeviceRequests(), [](const Native::FDeviceCreationRequest& Request) { return Request.bBufferDeviceAddressCaptureReplay; });
        if (Supported12.bufferDeviceAddressCaptureReplay && bCaptureReplayRequested)
        {
            Features12.bufferDeviceAddressCaptureReplay = VK_TRUE;
            LOG_DISPLAY("RHI: bufferDeviceAddressCaptureReplay enabled so frame captures replay.");
        }
        Features12.hostQueryReset                               = Supported12.hostQueryReset;
        GDevice->bHostQueryReset                                = Supported12.hostQueryReset == VK_TRUE;
        // Slang declares ShaderViewportIndex for SV_ViewportArrayIndex, which is only legal with this enabled.
        Features12.shaderOutputViewportIndex                    = Supported12.shaderOutputViewportIndex;
        // Without it a shader cannot pick a viewport, so a draw only ever reaches the first.
        GDevice->Caps.MaxViewports = Supported12.shaderOutputViewportIndex == VK_TRUE ? GDevice->Properties.limits.maxViewports : 1u;
        // The compute rasterizer's depth and ID pairs, so a device without it keeps every meshlet on the hardware raster.
        Features12.shaderBufferInt64Atomics                     = Supported12.shaderBufferInt64Atomics;
        GDevice->Caps.bBufferInt64Atomics                       = Supported12.shaderBufferInt64Atomics == VK_TRUE;
        // Heap indices vary per lane in batched draws, and AMD otherwise uses the first lane's descriptor for the wave.
        Features12.shaderSampledImageArrayNonUniformIndexing    = Supported12.shaderSampledImageArrayNonUniformIndexing;
        Features12.shaderStorageImageArrayNonUniformIndexing    = Supported12.shaderStorageImageArrayNonUniformIndexing;
        // Wave ops on 64-bit and 8-bit integers, which some shaders issue.
        Features12.shaderSubgroupExtendedTypes                  = Supported12.shaderSubgroupExtendedTypes;
        Features13.subgroupSizeControl = GDevice->MeshRequiredSubgroupSize != 0 || GDevice->ComputeRequiredSubgroupSize != 0;
        Features14.smoothLines = Supported14.smoothLines;

        // Costs nothing unenabled, and the probe that decides whether to use it needs a device to exist.
        Features14.hostImageCopy = Supported14.hostImageCopy;

        // Feature pNext chain assembled back to front.
        void* FeatureChain = nullptr;
        auto Chain = [&FeatureChain](auto& Struct)
        {
            Struct.pNext = FeatureChain;
            FeatureChain = &Struct;
        };

        Chain(Features14);
        Chain(Features13);
        Chain(Features12);
        Chain(Features11);

        VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR UnifiedLayoutFeatures{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR };
        if (bUnifiedImageLayouts)
        {
            UnifiedLayoutFeatures.unifiedImageLayouts = VK_TRUE;
            Chain(UnifiedLayoutFeatures);
        }

        VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR SwapchainMaint1Features
            { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR };
        if (bSwapchainMaintenance1)
        {
            SwapchainMaint1Features.swapchainMaintenance1 = VK_TRUE;
            Chain(SwapchainMaint1Features);
            GDevice->Caps.bSwapchainMaintenance1 = true;
        }

        VkPhysicalDeviceFaultFeaturesEXT DeviceFaultFeatures{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT };
        if (bDeviceFault)
        {
            DeviceFaultFeatures.deviceFault = VK_TRUE;
            Chain(DeviceFaultFeatures);
            GDevice->CrashTracker->SetDeviceFaultEnabled(true);
        }

        VkPhysicalDeviceMemoryPriorityFeaturesEXT MemoryPriorityFeatures{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT };
        VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT PageableFeatures{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT };
        if (bMemoryPriority)
        {
            MemoryPriorityFeatures.memoryPriority = VK_TRUE;
            Chain(MemoryPriorityFeatures);
        }

        // Chaining a feature struct for an extension that was never enabled is invalid device creation.
        if (bPageableMemory)
        {
            PageableFeatures.pageableDeviceLocalMemory = VK_TRUE;
            Chain(PageableFeatures);
        }

        VkPhysicalDeviceMeshShaderFeaturesEXT MeshShaderFeatures{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
        if (GDevice->Caps.bMeshShaders)
        {
            MeshShaderFeatures.meshShader = VK_TRUE;
            MeshShaderFeatures.taskShader = VK_FALSE;   // no amplification stage, see MeshletCull.slang
            Chain(MeshShaderFeatures);
        }

        VkPhysicalDeviceDeviceAddressCommandsFeaturesKHR AddressCommandFeatures
            { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEVICE_ADDRESS_COMMANDS_FEATURES_KHR };
        if (bDeviceAddressCommands)
        {
            AddressCommandFeatures.deviceAddressCommands = VK_TRUE;
            Chain(AddressCommandFeatures);
        }
        LOG_DISPLAY("RHI: device-address commands {}.",
                    bDeviceAddressCommands ? "enabled, recording skips the buffer lookup"
                                           : "unavailable, recording resolves addresses to buffers");

        VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR PipelineStatsFeatures
            { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR };
#if USING(WITH_EDITOR)
        if (bPipelineStats)
        {
            PipelineStatsFeatures.pipelineExecutableInfo = VK_TRUE;
            Chain(PipelineStatsFeatures);
            GDevice->bPipelineStats = true;
        }
#endif

        VkDeviceDiagnosticsConfigCreateInfoNV* NvDiagnostics = nullptr;
        if (bNvDiagnostics)
        {
            if (void* Diagnostics = GDevice->CrashTracker->GetDeviceCreatePNext())
            {
                NvDiagnostics = static_cast<VkDeviceDiagnosticsConfigCreateInfoNV*>(Diagnostics);
                NvDiagnostics->pNext = FeatureChain;
                FeatureChain = NvDiagnostics;
            }
        }

        for (const Native::FDeviceCreationRequest& Request : PendingDeviceRequests())
        {
            if (Request.DeviceCreatePNext == nullptr)
            {
                continue;
            }
            auto* Head = static_cast<VkBaseOutStructure*>(Request.DeviceCreatePNext);
            VkBaseOutStructure* Tail = Head;
            while (Tail->pNext != nullptr)
            {
                Tail = Tail->pNext;
            }
            Tail->pNext = static_cast<VkBaseOutStructure*>(FeatureChain);
            FeatureChain = Head;
        }

        VkPhysicalDeviceFeatures2 Features2
        {
            .sType    = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
            .pNext    = FeatureChain,
            .features = Features10,
        };

        uint32 GraphicsFamily = Constants::kIndexNoneU32;
        uint32 ComputeFamily  = Constants::kIndexNoneU32;
        uint32 TransferFamily = Constants::kIndexNoneU32;
        uint32 ComputeSpare   = 0;
        uint32 TransferSpare  = 0;
        {
            uint32 FamilyCount = 0;
            Vk().GetPhysicalDeviceQueueFamilyProperties(GDevice->PhysicsDevice, &FamilyCount, nullptr);
            TVector<VkQueueFamilyProperties> Families(FamilyCount);
            Vk().GetPhysicalDeviceQueueFamilyProperties(GDevice->PhysicsDevice, &FamilyCount, Families.GetData());

            for (uint32 i = 0; i < FamilyCount; ++i)
            {
                if (GraphicsFamily == Constants::kIndexNoneU32 && (Families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                {
                    GraphicsFamily = i;
                }
            }
            for (uint32 i = 0; i < FamilyCount; ++i)
            {
                if (i != GraphicsFamily && (Families[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
                {
                    ComputeFamily = i;
                    break;
                }
            }
            for (uint32 i = 0; i < FamilyCount; ++i)
            {
                if (i != GraphicsFamily && i != ComputeFamily && (Families[i].queueFlags & VK_QUEUE_TRANSFER_BIT))
                {
                    TransferFamily = i;
                    break;
                }
            }

            // Selection refused any device without one, so reaching this means the two checks disagree.
            if (GraphicsFamily == Constants::kIndexNoneU32)
            {
                ShowVulkanInitFailure("Vulkan Device Unsuitable",
                    FString("Selected GPU '") + GDevice->Properties.deviceName
                    + "' exposes no graphics queue family, having passed a check that requires one.");
                std::abort();
            }

            auto SpareQueues = [&](uint32 Family)
            {
                return Family == Constants::kIndexNoneU32 ? 0u : Math::Min(Families[Family].queueCount - 1, kUserQueuesPerFamily);
            };
            ComputeSpare  = SpareQueues(ComputeFamily);
            TransferSpare = SpareQueues(TransferFamily);
        }

        {
            // The engine's own queue first, then the spares AcquireQueue hands out, which yield to it.
            constexpr float Priorities[1 + kUserQueuesPerFamily] = { 1.0f, 0.5f, 0.5f };
            TVector<VkDeviceQueueCreateInfo> QueueInfos;
            auto AddQueue = [&](uint32 Family, uint32 Spare)
            {
                if (Family == Constants::kIndexNoneU32)
                {
                    return;
                }
                QueueInfos.Add(VkDeviceQueueCreateInfo
                {
                    .sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                    .queueFamilyIndex = Family,
                    .queueCount       = 1 + Spare,
                    .pQueuePriorities = Priorities,
                });
            };
            AddQueue(GraphicsFamily, 0);
            AddQueue(ComputeFamily, ComputeSpare);
            AddQueue(TransferFamily, TransferSpare);

            VkDeviceCreateInfo DeviceInfo
            {
                .sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                .pNext                   = &Features2,
                .queueCreateInfoCount    = (uint32)QueueInfos.Num(),
                .pQueueCreateInfos       = QueueInfos.GetData(),
                .enabledExtensionCount   = (uint32)GDevice->EnabledDeviceExtensions.Num(),
                .ppEnabledExtensionNames = GDevice->EnabledDeviceExtensions.GetData(),
            };

            const VkResult DeviceResult = Vk().CreateDevice(GDevice->PhysicsDevice, &DeviceInfo, Vulkan::HostAllocator(), &GDevice->Device);
            if (DeviceResult != VK_SUCCESS)
            {
                ShowVulkanInitFailure("Vulkan Device Creation Failed",
                    FString("Failed to create the Vulkan logical device on '") + GDevice->Properties.deviceName +
                    "'.\n\nReason: " + Vulkan::VkResultToString(DeviceResult));
                std::abort();
            }

            GDevice->Api.LoadDevice(GDevice->Device);
            if (!bDeviceAddressCommands)
            {
                Vulkan::InstallAddressCommandFallback(GDevice->Api);
            }
        }

        if (Supported14.hostImageCopy)
        {
            GDevice->Caps.bHostImageCopy = ProbeHostImageCopy();
        }

        GDevice->CrashTracker->Initialize(GDevice->Device, GDevice->PhysicsDevice);

        BindQueues(GraphicsFamily, ComputeFamily, TransferFamily);
        GDevice->Caps.bAsyncCompute  = HasDedicatedQueue(EQueueType::Compute);
        GDevice->Caps.bAsyncTransfer = HasDedicatedQueue(EQueueType::Transfer);
        BindUserQueues(ComputeFamily, ComputeSpare, EQueueType::Compute);
        BindUserQueues(TransferFamily, TransferSpare, EQueueType::Transfer);

#if !defined(LE_SHIPPING)
        // After the device's entry points load, since it needs vkCmdWriteBufferMarkerAMD resolved.
        if (bBufferMarker)
        {
            GDevice->Breadcrumbs.Initialize(GDevice->Device, GDevice->PhysicsDevice,
                TSpan<const uint32>(GDevice->SharedQueueFamilies.GetData(), static_cast<int32>(GDevice->NumSharedQueueFamilies)));

            CrashHandler::AddDiagnosticProvider([]
            {
                if (GDevice != nullptr)
                {
                    (void)GDevice->Breadcrumbs.ReportOutstanding();
                }
            });
        }
        else
        {
            LOG_WARN("VK_AMD_buffer_marker not present; a device loss will not report which pass was running.");
        }
#endif

        CreateAllocator(bMemoryPriority, bMemoryBudget);

        {
            const uint32 APIVer = GDevice->Properties.apiVersion;
            LOG_TRACE("Vulkan RHI - {} - API: {}.{}.{} - Validation: {}", GDevice->Properties.deviceName,
                VK_API_VERSION_MAJOR(APIVer), VK_API_VERSION_MINOR(APIVer), VK_API_VERSION_PATCH(APIVer), DeviceDesc.bValidation);
        }

        if (DeviceDesc.bValidation || DeviceDesc.bDebugUtils)
        {
            if (Vk().SetDebugUtilsObjectNameEXT != nullptr)
            {
                LOG_TRACE("Vulkan RHI - debug-utils object naming active (crash reports resolve resources by name).");
            }
            else
            {
                LOG_WARN("Vulkan RHI - VK_EXT_debug_utils requested but vkSetDebugUtilsObjectNameEXT is unavailable; "
                         "GPU crash reports will show unnamed resources.");
            }
        }

        CreateBindlessLayout();
        CreateTextureHeap();
        PipelineCacheRead.Join();
        CreatePipelineCache(DeviceDesc.PipelineCachePath, PipelineCacheData);

        CreateTransientCommandPools();

        CreateGPUZoneContexts();
        RegisterHandleDestructors();
    }

    void Internal::FreeDevice()
    {
        Vk().DeviceWaitIdle(*GDevice);

        DestroyGPUZoneContexts();

        GDevice->Swapchains.Clear();
        GDevice->Surfaces.Clear();
        GDevice->Semaphores.Clear();
        GDevice->Pipelines.Clear();
        GDevice->Textures.Clear();
        DestroyTextureHeap();
        for (const TUniquePtr<FCommandList>& List : GDevice->CommandLists)
        {
            Vk().DestroyCommandPool(*GDevice, List->Pool, Vulkan::HostAllocator());
        }
        GDevice->CommandLists.Reset();
#if defined(LUMINA_WITH_GPU_PROFILING)
        GDevice->QueryPools.Clear();
#endif
        DestroyFrameTimer();

        StopReleaseWorker();

        FreeAllBuffers();

        GDevice->Breadcrumbs.Shutdown(GDevice->Device);

        for (auto& QueueRings : GDevice->TransientRings)
        {
            for (FDeviceImpl::FTransientRing& Ring : QueueRings)
            {
                Vk().DestroyCommandPool(*GDevice, Ring.Pool, Vulkan::HostAllocator());
            }
        }
        if (GDevice->PipelineCache != VK_NULL_HANDLE)
        {
            SavePipelineCache();
            Vk().DestroyPipelineCache(*GDevice, GDevice->PipelineCache, Vulkan::HostAllocator());
            GDevice->PipelineCache = VK_NULL_HANDLE;
        }
        Vk().DestroyPipelineLayout(*GDevice, GDevice->PipelineLayout, Vulkan::HostAllocator());
        Vk().DestroyDescriptorPool(*GDevice, GDevice->DescriptorPool, Vulkan::HostAllocator());
        Vk().DestroyDescriptorSetLayout(*GDevice, GDevice->DescriptorLayout, Vulkan::HostAllocator());

        GDevice->CrashTracker->Shutdown();
        GDevice->CrashTracker = nullptr;

        GDevice->MemoryAllocator.Shutdown();
        Vk().DestroyDevice(GDevice->Device, Vulkan::HostAllocator());

        if (GDevice->DebugMessenger != VK_NULL_HANDLE && Vk().DestroyDebugUtilsMessengerEXT != nullptr)
        {
            Vk().DestroyDebugUtilsMessengerEXT(GDevice->Instance, GDevice->DebugMessenger, Vulkan::HostAllocator());
        }
        Vk().DestroyInstance(GDevice->Instance, Vulkan::HostAllocator());
        GDevice->Api.CloseLoader();

        delete GDevice;
        GDevice = nullptr;
    }
}

const Lumina::Vulkan::FApi& Lumina::Vulkan::GetApi()
{
    return RHI::Vk();
}
