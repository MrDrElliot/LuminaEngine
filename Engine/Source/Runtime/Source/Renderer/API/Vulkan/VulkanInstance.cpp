#include "RuntimePCH.h"
#include "VulkanDevice.h"
#include "Renderer/RHIDiagnostics.h"

#include "Containers/StringFormat.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Windows/GLFWInclude.h"
#include "Log/Log.h"
#include "Tools/Dialogs/Dialogs.h"

namespace Lumina::Vulkan
{
    void ShowVulkanCheckFailureDialog(const FString& Expr, const char* File, int Line, const FString& ResultString)
    {
        FString Body = "Vulkan call failed:\n\n";
        Body += Expr;
        Body += "\n\nLocation: ";
        Body += File;
        Body += ":";
        Body += *Lumina::Format("{}", Line);
        Body += "\n\n";
        Body += ResultString;
        Dialogs::ShowInternal(Dialogs::ESeverity::FatalError, Dialogs::EType::Ok, "Vulkan Error", Body);
    }
}

namespace Lumina::RHI
{
    static TVector<Native::FDeviceCreationRequest> GPendingDeviceRequests;

    const TVector<Native::FDeviceCreationRequest>& PendingDeviceRequests()
    {
        return GPendingDeviceRequests;
    }

    void Native::RegisterDeviceCreationRequest(const FDeviceCreationRequest& Request)
    {
        GPendingDeviceRequests.Add(Request);
    }

    static TAtomic<FValidationHandlerFn> GValidationHandler{nullptr};
    static TAtomic<void*>                GValidationHandlerUserData{nullptr};

    void SetValidationHandler(FValidationHandlerFn Handler, void* UserData)
    {
        GValidationHandlerUserData.store(UserData, std::memory_order_relaxed);
        GValidationHandler.store(Handler, std::memory_order_release);
    }

    static VkBool32 VKAPI_PTR VkDebugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT MessageSeverity,
        VkDebugUtilsMessageTypeFlagsEXT MessageTypes,
        const VkDebugUtilsMessengerCallbackDataEXT* CallbackData,
        void* UserData)
    {
        if (MessageTypes & VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT)
        {
            return VK_FALSE;
        }

        auto GetMessageTypeString = [](VkDebugUtilsMessageTypeFlagsEXT Types) -> FFixedString
        {
            FFixedString Result;
            if (Types & VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT)
            {
                Result += "[General] ";
            }
            if (Types & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT)
            {
                Result += "[Validation] ";
            }
            return Result.IsEmpty() ? "[Unknown] " : Result;
        };

        const FFixedString TypeString = GetMessageTypeString(MessageTypes);
        const FStringView StringView(*TypeString, TypeString.Len());

        EValidationSeverity Severity;
        switch (MessageSeverity)
        {
        case VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT:
            LOG_TRACE("Vulkan {}{}", StringView, CallbackData->pMessage);
            Severity = EValidationSeverity::Verbose;
            break;
        case VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT:
            LOG_DEBUG("Vulkan {}{}", StringView, CallbackData->pMessage);
            Severity = EValidationSeverity::Info;
            break;
        case VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT:
            LOG_WARN("Vulkan {}{}", StringView, CallbackData->pMessage);
            Severity = EValidationSeverity::Warning;
            break;
        default:
            LOG_ERROR("Vulkan {}{}", StringView, CallbackData->pMessage);
            Severity = EValidationSeverity::Error;
            break;
        }

        if (const FValidationHandlerFn Handler = GValidationHandler.load(std::memory_order_acquire))
        {
            Handler(Severity, CallbackData->pMessage, GValidationHandlerUserData.load(std::memory_order_relaxed));
        }

        return VK_FALSE;
    }

    void ShowVulkanInitFailure(const char* Title, const FString& Message)
    {
        LOG_CRITICAL("{}: {}", Title, Message);
        Dialogs::ShowInternal(Dialogs::ESeverity::FatalError, Dialogs::EType::Ok, Title, Message);
    }

    // Physical memory the GPU renders out of, read before a device exists and so before its allocator does.
    static uint64 QueryDeviceLocalMemoryBytes(VkPhysicalDevice Gpu, const VkPhysicalDeviceProperties& Props)
    {
        VkPhysicalDeviceMemoryProperties MemProps{};
        Vk().GetPhysicalDeviceMemoryProperties(Gpu, &MemProps);

        uint64 DeviceLocal = 0;
        uint64 AllHeaps    = 0;
        for (uint32 HeapIndex = 0; HeapIndex < MemProps.memoryHeapCount; ++HeapIndex)
        {
            const VkMemoryHeap& Heap = MemProps.memoryHeaps[HeapIndex];
            AllHeaps += Heap.size;
            if (Heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            {
                DeviceLocal += Heap.size;
            }
        }

        // An APU allocates across every heap, so its device-local carve-out understates what it has.
        if (Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
        {
            return AllHeaps;
        }

        return DeviceLocal;
    }

    template <typename TFeatures>
    struct TRequiredFeature
    {
        const char*             Name;
        VkBool32 TFeatures::*   Member;
    };

#define LUMINA_REQUIRED_FEATURE(Struct, Field) TRequiredFeature<Struct>{ #Field, &Struct::Field }

    // Selection turns down a device missing any of these, and CreateDevice enables every one.
    constexpr TRequiredFeature<VkPhysicalDeviceFeatures> kRequiredFeatures10[] =
    {
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, fragmentStoresAndAtomics),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, samplerAnisotropy),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, sampleRateShading),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, fillModeNonSolid),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, imageCubeArray),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, multiViewport),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, multiDrawIndirect),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, shaderStorageImageWriteWithoutFormat),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, shaderStorageImageReadWithoutFormat),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, shaderStorageImageExtendedFormats),
        // Gathers carrying a constant offset, which is how the GTAO passes read a whole quad in one tap.
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, shaderImageGatherExtended),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, drawIndirectFirstInstance),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, vertexPipelineStoresAndAtomics),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, shaderInt16),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, shaderInt64),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, independentBlend),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, pipelineStatisticsQuery),
        // Virtual shadow meshlets clip their raster to the drawn pages under them.
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceFeatures, shaderClipDistance),
    };

    constexpr TRequiredFeature<VkPhysicalDeviceVulkan11Features> kRequiredFeatures11[] =
    {
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan11Features, shaderDrawParameters),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan11Features, multiview),
    };

    constexpr TRequiredFeature<VkPhysicalDeviceVulkan12Features> kRequiredFeatures12[] =
    {
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, timelineSemaphore),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, drawIndirectCount),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, bufferDeviceAddress),
        // Slang lays out pointer-reached structs scalar-packed (a float3 at offset 4), which std430 forbids without this.
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, scalarBlockLayout),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, descriptorIndexing),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, descriptorBindingPartiallyBound),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, descriptorBindingSampledImageUpdateAfterBind),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, descriptorBindingStorageImageUpdateAfterBind),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, descriptorBindingUpdateUnusedWhilePending),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, samplerFilterMinmax),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, runtimeDescriptorArray),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan12Features, shaderInt8),
    };

    constexpr TRequiredFeature<VkPhysicalDeviceVulkan13Features> kRequiredFeatures13[] =
    {
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan13Features, dynamicRendering),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan13Features, synchronization2),
        LUMINA_REQUIRED_FEATURE(VkPhysicalDeviceVulkan13Features, shaderDemoteToHelperInvocation),
    };

#undef LUMINA_REQUIRED_FEATURE

    template <typename TFeatures, size_t N>
    static void EnableRequired(TFeatures& Enabled, const TRequiredFeature<TFeatures> (&Required)[N])
    {
        for (const TRequiredFeature<TFeatures>& Feature : Required)
        {
            Enabled.*Feature.Member = VK_TRUE;
        }
    }

    void EnableRequiredFeatures(VkPhysicalDeviceFeatures& Features10, VkPhysicalDeviceVulkan11Features& Features11,
                                VkPhysicalDeviceVulkan12Features& Features12, VkPhysicalDeviceVulkan13Features& Features13)
    {
        EnableRequired(Features10, kRequiredFeatures10);
        EnableRequired(Features11, kRequiredFeatures11);
        EnableRequired(Features12, kRequiredFeatures12);
        EnableRequired(Features13, kRequiredFeatures13);
    }

    template <typename TFeatures, size_t N>
    static void AppendMissingFeatures(const TFeatures& Supported, const TRequiredFeature<TFeatures> (&Required)[N], FString& OutMissing)
    {
        for (const TRequiredFeature<TFeatures>& Feature : Required)
        {
            if (Supported.*Feature.Member != VK_TRUE)
            {
                OutMissing += OutMissing.IsEmpty() ? "" : ", ";
                OutMissing += Feature.Name;
            }
        }
    }

    // What a mesh shader here declares, checked against the device (MESHLET_MESH_GROUP_SIZE and its output arrays in MeshletGeometry.slang).
    static constexpr uint32 kMeshWorkGroupSize       = 32;
    static constexpr uint32 kMeshMaxOutputVertices   = 64;
    static constexpr uint32 kMeshMaxOutputPrimitives = 64;

    struct FDeviceSuitability
    {
        bool    bSuitable = false;

        /// Physical device-local memory, reported whether or not the device passed.
        uint64  DeviceLocalMemoryBytes = 0;

        /// Set when the only thing wrong with the device was how much memory it has.
        bool    bRejectedForMemory = false;

        /// Why the device was turned down, phrased to be read in a dialog. Empty when suitable.
        FString Reason;

        /// Whether the mesh path is usable here. A device can be suitable without it.
        bool    bMeshCapable = false;

        /// Why the mesh path is unavailable, folded into Reason when the caller required it.
        FString MeshReason;

        /// Width the mesh stage must be pinned to, or zero when the device needs no pinning.
        uint32  MeshRequiredSubgroupSize = 0;

        /// maxMeshWorkGroupCount[0] as reported, before the overflow clamp the caller applies.
        uint32  MaxMeshWorkGroupCount = 0;

        // An indirect draw must also respect this, and some drivers report it below the per-axis limit.
        uint32  MaxMeshWorkGroupTotalCount = 0;
    };

    static FDeviceSuitability EvaluateDeviceSuitability(VkPhysicalDevice Gpu, const FDeviceDesc& DeviceDesc,
        const VkPhysicalDeviceProperties& Props, bool bLog)
    {
        const bool           bHeadless        = DeviceDesc.bHeadless;
        const EDeviceFeature RequiredFeatures = DeviceDesc.RequiredFeatures;

        FDeviceSuitability Result;
        Result.DeviceLocalMemoryBytes = QueryDeviceLocalMemoryBytes(Gpu, Props);

        uint32 ExtCount = 0;
        Vk().EnumerateDeviceExtensionProperties(Gpu, nullptr, &ExtCount, nullptr);
        TVector<VkExtensionProperties> Available(ExtCount);
        Vk().EnumerateDeviceExtensionProperties(Gpu, nullptr, &ExtCount, Available.GetData());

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

        if (!bHeadless && !HasExtension(VK_KHR_SWAPCHAIN_EXTENSION_NAME))
        {
            Result.Reason = "no VK_KHR_swapchain support";
            return Result;
        }

        {
            uint32 FamilyCount = 0;
            Vk().GetPhysicalDeviceQueueFamilyProperties(Gpu, &FamilyCount, nullptr);
            TVector<VkQueueFamilyProperties> Families(FamilyCount);
            Vk().GetPhysicalDeviceQueueFamilyProperties(Gpu, &FamilyCount, Families.GetData());

            bool bHasGraphics = false;
            for (const VkQueueFamilyProperties& Family : Families)
            {
                if (Family.queueFlags & VK_QUEUE_GRAPHICS_BIT)
                {
                    bHasGraphics = true;
                    break;
                }
            }

            if (!bHasGraphics)
            {
                Result.Reason = "exposes no graphics queue family";
                return Result;
            }
        }

        {
            VkPhysicalDeviceVulkan13Features Supported13{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
            VkPhysicalDeviceVulkan12Features Supported12{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &Supported13 };
            VkPhysicalDeviceVulkan11Features Supported11{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &Supported12 };
            VkPhysicalDeviceFeatures2        Supported2 { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,          .pNext = &Supported11 };
            Vk().GetPhysicalDeviceFeatures2(Gpu, &Supported2);

            FString Missing;
            AppendMissingFeatures(Supported2.features, kRequiredFeatures10, Missing);
            AppendMissingFeatures(Supported11, kRequiredFeatures11, Missing);
            AppendMissingFeatures(Supported12, kRequiredFeatures12, Missing);
            AppendMissingFeatures(Supported13, kRequiredFeatures13, Missing);
            if (!Missing.IsEmpty())
            {
                Result.Reason = FString("does not support the Vulkan features ") + Missing;
                return Result;
            }
        }

        if (DeviceDesc.MinDeviceLocalMemoryMiB != 0
            && (Result.DeviceLocalMemoryBytes >> 20) < DeviceDesc.MinDeviceLocalMemoryMiB)
        {
            Result.bRejectedForMemory = true;
            Result.Reason = FString("reports ")
                + *Lumina::Format("{}", Result.DeviceLocalMemoryBytes >> 20)
                + " MiB of graphics memory, below the "
                + *Lumina::Format("{}", DeviceDesc.MinDeviceLocalMemoryMiB)
                + " MiB minimum";
            return Result;
        }

        // Reported rather than fatal, since a renderer that never dispatches a mesh shader still runs here.
        Result.MeshReason = [&]() -> FString
        {
            if (EnumHasAnyFlags(DeviceDesc.DisabledFeatures, EDeviceFeature::MeshShading))
            {
                return "turned off at launch";
            }

            if (!HasExtension(VK_EXT_MESH_SHADER_EXTENSION_NAME))
            {
                return "no VK_EXT_mesh_shader extension";
            }

            VkPhysicalDeviceMeshShaderFeaturesEXT SupportedMesh
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
            VkPhysicalDeviceFeatures2 MeshQuery
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &SupportedMesh };
            Vk().GetPhysicalDeviceFeatures2(Gpu, &MeshQuery);

            if (!SupportedMesh.meshShader)
            {
                return "the meshShader feature is not supported";
            }

            // Core since Vulkan 1.3, and callers only offer devices that already reported 1.4.
            VkPhysicalDeviceSubgroupProperties SubgroupOps
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES };
            VkPhysicalDeviceSubgroupSizeControlProperties SubgroupProps
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES, .pNext = &SubgroupOps };
            VkPhysicalDeviceMeshShaderPropertiesEXT MeshProps
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT, .pNext = &SubgroupProps };
            VkPhysicalDeviceProperties2 MeshPropQuery
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &MeshProps };
            Vk().GetPhysicalDeviceProperties2(Gpu, &MeshPropQuery);

            VkPhysicalDeviceVulkan13Features Supported13
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
            VkPhysicalDeviceFeatures2 FeatureQuery
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &Supported13 };
            Vk().GetPhysicalDeviceFeatures2(Gpu, &FeatureQuery);

            const struct { const char* Name; uint32 Required; uint32 Actual; } Limits[] =
            {
                { "maxMeshWorkGroupSize[0]",     kMeshWorkGroupSize,       MeshProps.maxMeshWorkGroupSize[0]     },
                { "maxMeshWorkGroupInvocations", kMeshWorkGroupSize,       MeshProps.maxMeshWorkGroupInvocations },
                { "maxMeshOutputVertices",       kMeshMaxOutputVertices,   MeshProps.maxMeshOutputVertices       },
                { "maxMeshOutputPrimitives",     kMeshMaxOutputPrimitives, MeshProps.maxMeshOutputPrimitives     },
            };

            for (const auto& Limit : Limits)
            {
                if (Limit.Actual < Limit.Required)
                {
                    return FString("reports ") + Limit.Name + " = "
                        + *Lumina::Format("{}", Limit.Actual) + ", the geometry path needs at least "
                        + *Lumina::Format("{}", Limit.Required);
                }
            }

            // The meshlet clip test shuffles vertex results across the subgroup inside the mesh stage.
            constexpr VkSubgroupFeatureFlags MeshSubgroupOps = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
            if ((SubgroupOps.supportedStages & VK_SHADER_STAGE_MESH_BIT_EXT) == 0
                || (SubgroupOps.supportedOperations & MeshSubgroupOps) != MeshSubgroupOps)
            {
                return FString("does not support subgroup shuffles in the mesh stage");
            }

            if (SubgroupProps.minSubgroupSize < kMeshWorkGroupSize)
            {
                const bool bMeshStagePinnable =
                    (SubgroupProps.requiredSubgroupSizeStages & VK_SHADER_STAGE_MESH_BIT_EXT) != 0;

                if (!Supported13.subgroupSizeControl || !bMeshStagePinnable
                    || SubgroupProps.maxSubgroupSize < kMeshWorkGroupSize)
                {
                    return FString("may run a mesh subgroup as narrow as ")
                        + *Lumina::Format("{}", SubgroupProps.minSubgroupSize) + " and cannot be pinned to "
                        + *Lumina::Format("{}", kMeshWorkGroupSize) + " (subgroupSizeControl: "
                        + (Supported13.subgroupSizeControl ? "yes" : "no") + ", mesh stage pinnable: "
                        + (bMeshStagePinnable ? "yes" : "no") + ", maxSubgroupSize: "
                        + *Lumina::Format("{}", SubgroupProps.maxSubgroupSize) + ")";
                }

                Result.MeshRequiredSubgroupSize = kMeshWorkGroupSize;
            }

            if (bLog)
            {
                // A device reporting the maximum there is the signature of an overflow that rendered nothing.
                LOG_DISPLAY("Mesh shader limits: workgroup {} (max invocations {}), out verts {}, out prims {}, "
                            "out components {}, out memory {} B, max workgroup count {} (total {}). "
                            "Subgroup {}-{}, mesh workgroup is {} threads{}.",
                            MeshProps.maxMeshWorkGroupSize[0], MeshProps.maxMeshWorkGroupInvocations,
                            MeshProps.maxMeshOutputVertices, MeshProps.maxMeshOutputPrimitives,
                            MeshProps.maxMeshOutputComponents, MeshProps.maxMeshOutputMemorySize,
                            MeshProps.maxMeshWorkGroupCount[0], MeshProps.maxMeshWorkGroupTotalCount,
                            SubgroupProps.minSubgroupSize, SubgroupProps.maxSubgroupSize, kMeshWorkGroupSize,
                            Result.MeshRequiredSubgroupSize != 0 ? " (subgroup size pinned)" : "");
            }

            Result.MaxMeshWorkGroupCount      = MeshProps.maxMeshWorkGroupCount[0];
            Result.MaxMeshWorkGroupTotalCount = MeshProps.maxMeshWorkGroupTotalCount;
            return {};
        }();

        Result.bMeshCapable = Result.MeshReason.IsEmpty();

        if (!Result.bMeshCapable && EnumHasAllFlags(RequiredFeatures, EDeviceFeature::MeshShading))
        {
            Result.Reason = Result.MeshReason;
            return Result;
        }

        Result.bSuitable = true;
        return Result;
    }

    // Aborts with a readable dialog rather than a null-dispatch crash when there is no usable loader.
    void CheckVulkanLoader(const FDeviceDesc& DeviceDesc)
    {
    // A headless caller has no GLFW instance, so asking would report failure on a good driver.
    if (!DeviceDesc.bHeadless && !glfwVulkanSupported())
    {
        ShowVulkanInitFailure("Vulkan Not Supported",
            "GLFW reports that this system does not support Vulkan. The Vulkan loader ("
        #if defined(LE_PLATFORM_WINDOWS)
            "vulkan-1.dll"
        #else
            "libvulkan.so.1"
        #endif
            ") was not found, or no installed GPU driver provides a Vulkan ICD.");
        std::abort();
    }

    if (!GetDevice()->Api.OpenLoader())
    {
        ShowVulkanInitFailure("Vulkan Loader Failure",
            "Failed to load the Vulkan loader's entry points. The Vulkan runtime appears to be missing or corrupted.");
        std::abort();
    }
    }

    void Internal::PreloadDriver()
    {
        // Left open, since closing the only handle on the loader would unload the drivers its first enumeration just brought in.
        Vulkan::FApi Api;
        if (Api.OpenLoader())
        {
            uint32 Count = 0;
            Api.EnumerateInstanceExtensionProperties(nullptr, &Count, nullptr);
        }
    }

    // Returns the validation layer's spec version, or 0 when the layer is not enabled.
    uint32 CreateInstance(const FDeviceDesc& DeviceDesc)
    {
        uint32 ValidationLayerVersion = 0;
        const char* EnabledLayers[1] = {};
        uint32 LayerCount = 0;

        if (DeviceDesc.bValidation)
        {
            uint32 AvailableCount = 0;
            Vk().EnumerateInstanceLayerProperties(&AvailableCount, nullptr);
            TVector<VkLayerProperties> Available(AvailableCount);
            Vk().EnumerateInstanceLayerProperties(&AvailableCount, Available.GetData());

            for (const VkLayerProperties& Layer : Available)
            {
                if (strcmp(Layer.layerName, "VK_LAYER_KHRONOS_validation") == 0)
                {
                    EnabledLayers[LayerCount++] = "VK_LAYER_KHRONOS_validation";
                    ValidationLayerVersion = Layer.specVersion;
                    break;
                }
            }
            if (LayerCount == 0)
            {
                LOG_WARN("Vulkan validation requested but VK_LAYER_KHRONOS_validation is not installed.");
            }
        }

        // Headless takes neither, since the query returns null and there is nothing to present to.
        TVector<const char*> InstanceExtensions;
        if (!DeviceDesc.bHeadless)
        {
            uint32 GlfwExtCount = 0;
            const char** GlfwExts = glfwGetRequiredInstanceExtensions(&GlfwExtCount);
            InstanceExtensions.Reset();
            InstanceExtensions.Append(GlfwExts, GlfwExts + GlfwExtCount);
        }
        if (DeviceDesc.bValidation || DeviceDesc.bDebugUtils)
        {
            InstanceExtensions.Add(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }

        if (!DeviceDesc.bHeadless)
        {
            uint32 InstCount = 0;
            Vk().EnumerateInstanceExtensionProperties(nullptr, &InstCount, nullptr);
            TVector<VkExtensionProperties> InstAvail(InstCount);
            Vk().EnumerateInstanceExtensionProperties(nullptr, &InstCount, InstAvail.GetData());

            auto HasInstanceExt = [&InstAvail](const char* Name)
            {
                for (const VkExtensionProperties& E : InstAvail)
                {
                    if (strcmp(E.extensionName, Name) == 0) { return true; }
                }
                return false;
            };

            // EXT first, because shipping validation layers predate the identical KHR promotion.
            const char* SurfaceMaint = nullptr;
            if (HasInstanceExt(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME))      { SurfaceMaint = VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME; }
            else if (HasInstanceExt(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME)) { SurfaceMaint = VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME; }

            if (SurfaceMaint != nullptr && HasInstanceExt(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME))
            {
                InstanceExtensions.Add(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
                InstanceExtensions.Add(SurfaceMaint);
                GetDevice()->bSurfaceMaintenance1 = true;
            }

            // Lists the HDR color spaces among a surface's formats, without which no swapchain can present HDR10.
            if (HasInstanceExt(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
            {
                InstanceExtensions.Add(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
                GetDevice()->bSwapchainColorSpace = true;
            }
        }

        if (!PendingDeviceRequests().IsEmpty())
        {
            uint32 AvailCount = 0;
            Vk().EnumerateInstanceExtensionProperties(nullptr, &AvailCount, nullptr);
            TVector<VkExtensionProperties> Available(AvailCount);
            Vk().EnumerateInstanceExtensionProperties(nullptr, &AvailCount, Available.GetData());

            auto IsAvailable = [&](const char* Name)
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
            auto AppendUnique = [](TVector<const char*>& List, const char* Name)
            {
                for (const char* Existing : List)
                {
                    if (strcmp(Existing, Name) == 0)
                    {
                        return;
                    }
                }
                List.Add(Name);
            };

            for (const Native::FDeviceCreationRequest& Request : PendingDeviceRequests())
            {
                for (const char* Name : Request.InstanceExtensions)
                {
                    if (IsAvailable(Name))
                    {
                        AppendUnique(InstanceExtensions, Name);
                    }
                    else
                    {
                        LOG_WARN("Skipping unsupported requested instance extension '{}'.", Name);
                    }
                }
            }
        }

        VkApplicationInfo AppInfo
        {
            .sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO,
            .pNext              = nullptr,
            .pApplicationName   = "Lumina Engine",
            .applicationVersion = 1,
            .pEngineName        = "Lumina",
            .engineVersion      = 1,
            .apiVersion         = VK_API_VERSION_1_4,
        };

        // Messenger info doubles as instance-creation pNext so create/destroy are covered too.
        VkDebugUtilsMessengerCreateInfoEXT MessengerInfo
        {
            .sType           = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .pNext           = nullptr,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT
                             | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
            .messageType     = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
                             | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
            .pfnUserCallback = VkDebugCallback,
        };

        static constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";

        static constexpr VkBool32 kEnable  = VK_TRUE;
        static constexpr VkBool32 kDisable = VK_FALSE;

        VkLayerSettingEXT LayerSettings[24] = {};
        uint32 LayerSettingCount = 0;

        auto AddSetting = [&](const char* Name, const VkBool32& Value)
        {
            ASSERT(LayerSettingCount < std::size(LayerSettings));

            LayerSettings[LayerSettingCount++] = VkLayerSettingEXT
            {
                .pLayerName   = kValidationLayer,
                .pSettingName = Name,
                .type         = VK_LAYER_SETTING_TYPE_BOOL32_EXT,
                .valueCount   = 1,
                .pValues      = &Value,
            };
        };

        auto AddUIntSetting = [&](const char* Name, const uint32& Value)
        {
            ASSERT(LayerSettingCount < std::size(LayerSettings));

            LayerSettings[LayerSettingCount++] = VkLayerSettingEXT
            {
                .pLayerName   = kValidationLayer,
                .pSettingName = Name,
                .type         = VK_LAYER_SETTING_TYPE_UINT32_EXT,
                .valueCount   = 1,
                .pValues      = &Value,
            };
        };

        auto IsListed = [](const char* Argument, const char* Check)
        {
            if (Global::GCommandLine == nullptr)
            {
                return false;
            }

            const TOptional<FFixedString> List = Global::GCommandLine->Get(Argument);
            if (!List.IsSet())
            {
                return false;
            }

            const FString Haystack = FString(",") + *List.GetValue() + ",";
            const FString Needle   = FString(",") + Check + ",";
            return Haystack.Find(Needle) != Constants::kIndexNone;
        };

        auto ResolveCheck = [&](const char* Check, bool bDefault)
        {
            if (IsListed("novalidate", Check))
            {
                return false;
            }
            if (IsListed("validate", Check))
            {
                return true;
            }
            return bDefault;
        };

        AddSetting("validate_sync", ResolveCheck("sync", true) ? kEnable : kDisable);

        AddSetting("syncval_message_extra_properties", ResolveCheck("syncdetail", true) ? kEnable : kDisable);

        if (DeviceDesc.bValidation)
        {
            AddSetting("gpuav_enable", kEnable);

            struct FCheck { const char* Setting; const char* Token; bool bDefault; };
            static constexpr FCheck kChecks[] =
            {
                { "gpuav_shader_instrumentation",          "instrument",       false },

                { "gpuav_descriptor_checks",               "descriptor",       false },
                { "gpuav_buffer_address_oob",              "bda",              true  },
                { "gpuav_post_process_descriptor_indexing","postprocess",      false },
                { "gpuav_buffers_validation",              "buffers",          true  },
                { "gpuav_indirect_draws_buffers",          "indirectdraw",     true  },
                { "gpuav_indirect_dispatches_buffers",     "indirectdispatch", true  },
                { "gpuav_index_buffers",                   "indexbuffer",      true  },
                { "gpuav_buffer_copies",                   "buffercopy",       true  },
                { "gpuav_image_layout",                    "imagelayout",      true  },
                { "gpuav_reserve_binding_slot",            "slot",             true  },
            };

            for (const FCheck& Check : kChecks)
            {
                AddSetting(Check.Setting, ResolveCheck(Check.Token, Check.bDefault) ? kEnable : kDisable);
            }

            static constexpr uint32 kMaxTrackedAddresses = 65536;
            AddUIntSetting("gpuav_max_buffer_device_addresses", kMaxTrackedAddresses);
        }
        else
        {
            AddSetting("gpuav_enable", kDisable);
        }

        if (Global::GCommandLine != nullptr)
        {
            if (const TOptional<FFixedString> Disabled = Global::GCommandLine->Get("novalidate"))
            {
                LOG_WARN("Vulkan RHI - validation checks disabled by --novalidate: {}", *Disabled.GetValue());
            }
            if (const TOptional<FFixedString> Enabled = Global::GCommandLine->Get("validate"))
            {
                LOG_WARN("Vulkan RHI - validation checks force-enabled by --validate: {}", *Enabled.GetValue());
            }
        }

        VkLayerSettingsCreateInfoEXT LayerSettingsInfo
        {
            .sType        = VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT,
            .pNext        = &MessengerInfo,
            .settingCount = LayerSettingCount,
            .pSettings    = LayerSettings,
        };

        VkInstanceCreateInfo InstanceInfo
        {
            .sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
            .pNext                   = DeviceDesc.bValidation ? (const void*)&LayerSettingsInfo : nullptr,
            .pApplicationInfo        = &AppInfo,
            .enabledLayerCount       = LayerCount,
            .ppEnabledLayerNames     = EnabledLayers,
            .enabledExtensionCount   = (uint32)InstanceExtensions.Num(),
            .ppEnabledExtensionNames = InstanceExtensions.GetData(),
        };

        const VkResult InstanceResult = Vk().CreateInstance(&InstanceInfo, Vulkan::HostAllocator(), &GetDevice()->Instance);
        if (InstanceResult != VK_SUCCESS)
        {
            ShowVulkanInitFailure("Vulkan Instance Creation Failed",
                FString("Failed to create a Vulkan 1.4 instance: ") + Vulkan::VkResultToString(InstanceResult));
            std::abort();
        }

        GetDevice()->Api.LoadInstance(GetDevice()->Instance);

        if (DeviceDesc.bValidation && Vk().CreateDebugUtilsMessengerEXT != nullptr)
        {
            VK_CHECK(Vk().CreateDebugUtilsMessengerEXT(GetDevice()->Instance, &MessengerInfo, Vulkan::HostAllocator(), &GetDevice()->DebugMessenger));
        }

        return ValidationLayerVersion;
    }

    // Picks the best GPU that satisfies the caller's required features and can present.
    void SelectPhysicalDevice(const FDeviceDesc& DeviceDesc)
    {
        uint32 GpuCount = 0;
        Vk().EnumeratePhysicalDevices(GetDevice()->Instance, &GpuCount, nullptr);
        TVector<VkPhysicalDevice> Gpus(GpuCount);
        Vk().EnumeratePhysicalDevices(GetDevice()->Instance, &GpuCount, Gpus.GetData());

        VkPhysicalDevice Best = VK_NULL_HANDLE;
        int32 BestScore = -1;

        // Lets a machine where every device is unusable name each one and its reason.
        FString Rejections;
        bool bAnyModernDevice = false;
        bool bAnyMemoryRejection = false;

        for (VkPhysicalDevice Gpu : Gpus)
        {
            VkPhysicalDeviceProperties Props;
            Vk().GetPhysicalDeviceProperties(Gpu, &Props);

            if (Props.apiVersion < VK_API_VERSION_1_4)
            {
                continue;
            }

            bAnyModernDevice = true;

            // A device that cannot run the renderer must not outrank one that can on type alone.
            const FDeviceSuitability Suitability = EvaluateDeviceSuitability(Gpu, DeviceDesc, Props, false);

            if (!Suitability.bSuitable)
            {
                LOG_WARN("Skipping GPU '{}': {}.", Props.deviceName, Suitability.Reason);
                Rejections += FString("  ") + Props.deviceName + ": " + Suitability.Reason + "\n";
                bAnyMemoryRejection |= Suitability.bRejectedForMemory;
                continue;
            }

            const int32 Score = (Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 1000
                              : (Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) ? 100 : 1;
            if (Score > BestScore)
            {
                Best = Gpu;
                BestScore = Score;
            }
        }

        if (Best == VK_NULL_HANDLE && bAnyModernDevice)
        {
            FString Message = "No GPU meeting the renderer's requirements was found.\n\n";
            Message += Rejections;
            if (EnumHasAllFlags(DeviceDesc.RequiredFeatures, EDeviceFeature::MeshShading))
            {
                Message += "\nMesh shaders need Turing (GTX 16-series / RTX 20-series) or newer on NVIDIA, "
                    "RDNA2 (RX 6000) or newer on AMD, or Arc on Intel.";
            }
            if (bAnyMemoryRejection)
            {
                Message += "\n\nThe renderer reserves over a gigabyte of graphics memory before any content "
                    "loads, for its render targets, shadow atlases and streaming texture pool. A card under "
                    "the minimum does not fail cleanly. It renders corrupt frames and eventually loses the "
                    "device.\n\nLaunch with -ignoreminspec to run anyway, unsupported.";
            }
            ShowVulkanInitFailure("Vulkan Device Unsuitable", Message);
            std::abort();
        }

        if (Best == VK_NULL_HANDLE)
        {
            uint32 InstanceVersion = VK_API_VERSION_1_0;
            if (Vk().EnumerateInstanceVersion != nullptr)
            {
                Vk().EnumerateInstanceVersion(&InstanceVersion);
            }

            FString Message = "No GPU supporting Vulkan 1.4 was found.\n\nDetected Vulkan instance API version: ";
            Message += *Lumina::Format("{}", VK_API_VERSION_MAJOR(InstanceVersion));
            Message += ".";
            Message += *Lumina::Format("{}", VK_API_VERSION_MINOR(InstanceVersion));
            Message += "\n\nLumina requires Vulkan 1.4 with dynamic rendering, synchronization2, descriptor indexing, "
                "buffer device address, and timeline semaphores.";
            ShowVulkanInitFailure("Vulkan Device Selection Failed", Message);
            std::abort();
        }

        GetDevice()->PhysicsDevice = Best;
        Vk().GetPhysicalDeviceProperties(Best, &GetDevice()->Properties);

        // The selection loop stayed quiet so a rejected candidate's limits cannot be mistaken for these.
        const FDeviceSuitability Chosen = EvaluateDeviceSuitability(Best, DeviceDesc, GetDevice()->Properties, true);

        FDeviceCaps& Caps = GetDevice()->Caps;
        const VkPhysicalDeviceProperties& Props = GetDevice()->Properties;
        Caps.Name      = Props.deviceName;
        Caps.APIName   = *Lumina::Format("Vulkan {}.{}.{}", VK_API_VERSION_MAJOR(Props.apiVersion), VK_API_VERSION_MINOR(Props.apiVersion), VK_API_VERSION_PATCH(Props.apiVersion));
        Caps.VendorID  = Props.vendorID;
        Caps.bDiscrete = Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
        Caps.DeviceLocalMemoryBytes = Chosen.DeviceLocalMemoryBytes;
#if defined(LUMINA_WITH_GPU_PROFILING)
        // A zero period means the device cannot timestamp at all, whatever the queues report.
        Caps.bTimestamps       = Props.limits.timestampPeriod > 0.0f;
        Caps.TimestampPeriodNs = Props.limits.timestampPeriod;
#endif

        LOG_DISPLAY("Selected GPU '{}' with {} MiB of graphics memory.",
            GetDevice()->Properties.deviceName, Chosen.DeviceLocalMemoryBytes >> 20);

        VkPhysicalDeviceDriverProperties DriverProperties{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
        VkPhysicalDeviceProperties2 DriverQuery{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &DriverProperties };
        Vk().GetPhysicalDeviceProperties2(Best, &DriverQuery);

        // driverVersion is packed differently by each vendor, so the raw value goes out beside the vendor's own string.
        LOG_DISPLAY("GPU driver: {} {} (driverVersion 0x{:08X}, vendor 0x{:04X}, device 0x{:04X}).",
            DriverProperties.driverName, DriverProperties.driverInfo, GetDevice()->Properties.driverVersion,
            GetDevice()->Properties.vendorID, GetDevice()->Properties.deviceID);

        GetDevice()->Caps.bMeshShaders        = Chosen.bMeshCapable;
        GetDevice()->MeshRequiredSubgroupSize = Chosen.MeshRequiredSubgroupSize;

        // Every compute pass runs 32 wide as on NVIDIA, since Intel can go 16 and AMD picks 64 on its own.
        {
            constexpr uint32 ComputeSubgroupWidth = 32;
            VkPhysicalDeviceSubgroupSizeControlProperties SubgroupProps
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES };
            VkPhysicalDeviceProperties2 SubgroupQuery
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &SubgroupProps };
            Vk().GetPhysicalDeviceProperties2(Best, &SubgroupQuery);

            VkPhysicalDeviceVulkan13Features Supported13
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
            VkPhysicalDeviceFeatures2 FeatureQuery
                { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &Supported13 };
            Vk().GetPhysicalDeviceFeatures2(Best, &FeatureQuery);

            const bool bWidthVaries = SubgroupProps.minSubgroupSize < SubgroupProps.maxSubgroupSize;
            if (bWidthVaries && SubgroupProps.minSubgroupSize <= ComputeSubgroupWidth && SubgroupProps.maxSubgroupSize >= ComputeSubgroupWidth
                && Supported13.subgroupSizeControl && (SubgroupProps.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0)
            {
                GetDevice()->ComputeRequiredSubgroupSize = ComputeSubgroupWidth;
                LOG_DISPLAY("RHI: compute subgroups pinned to {} lanes (device runs {}-{}).",
                    ComputeSubgroupWidth, SubgroupProps.minSubgroupSize, SubgroupProps.maxSubgroupSize);
            }
            else if (SubgroupProps.minSubgroupSize < ComputeSubgroupWidth)
            {
                LOG_WARN("RHI: compute may run {} lanes wide and cannot be pinned to {}; wave-voting passes can drop instances.",
                    SubgroupProps.minSubgroupSize, ComputeSubgroupWidth);
            }
        }

        if (!Chosen.bMeshCapable)
        {
            LOG_DISPLAY("Mesh shading unavailable ({}); meshlets draw through the vertex path.", Chosen.MeshReason);
        }

        // A driver reporting the maximum means no limit, but every derived divide then overflows.
        constexpr uint32 kMaxMeshGroupsPerDraw = 1u << 24;
        GetDevice()->Caps.MaxMeshWorkGroupCount = Math::Min(kMaxMeshGroupsPerDraw,
                                          Math::Min(Chosen.MaxMeshWorkGroupCount, Chosen.MaxMeshWorkGroupTotalCount));

        // AMD reports a higher limit but an indirect mesh draw past 65535 groups wraps to the remainder, dropping meshlets.
        constexpr uint32 AmdVendorId                  = 0x1002u;
        constexpr uint32 kAmdMaxIndirectMeshGroups    = 65535u;
        if (GetDevice()->Properties.vendorID == AmdVendorId && GetDevice()->Caps.MaxMeshWorkGroupCount > kAmdMaxIndirectMeshGroups)
        {
            GetDevice()->Caps.MaxMeshWorkGroupCount = kAmdMaxIndirectMeshGroups;
            LOG_DISPLAY("RHI: mesh draws capped at {} workgroups each, since AMD wraps larger indirect counts.", kAmdMaxIndirectMeshGroups);
        }
    }
}
