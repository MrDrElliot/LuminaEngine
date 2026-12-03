#pragma once

#include "ModuleAPI.h"
#include "Containers/Vector.h"
#include "RHI.h"
#include "Lumina.h"

namespace Lumina::RHI::Native
{
    struct FNativeDeviceHandles
    {
        EBackend Backend             = EBackend::Vulkan;
        void*    Instance            = nullptr;   // VkInstance on Vulkan
        void*    PhysicalDevice      = nullptr;   // VkPhysicalDevice on Vulkan
        void*    Device              = nullptr;   // VkDevice on Vulkan
        void*    GraphicsQueue       = nullptr;   // the graphics VkQueue on Vulkan
        uint32   GraphicsQueueFamily = Constants::kIndexNoneU32;
        void*    GetInstanceProcAddr = nullptr;   // PFN_vkGetInstanceProcAddr on Vulkan
        void*    GetDeviceProcAddr   = nullptr;   // PFN_vkGetDeviceProcAddr on Vulkan
        uint32   ApiVersion          = 0;         // a VK_MAKE_API_VERSION value on Vulkan
    };

    // Snapshot the live native handles. Returns an all-null struct if no device exists yet.
    RUNTIME_API FNativeDeviceHandles GetNativeDeviceHandles();

    // The VkCommandBuffer behind an RHI handle on Vulkan, or null without a device.
    RUNTIME_API void* GetNativeCommandBuffer(FCmdListH CommandList);

    struct FNativeTexture
    {
        void*  Image  = nullptr;   // VkImage on Vulkan
        void*  View   = nullptr;   // VkImageView over every mip and layer
        uint32 Format = 0;         // VkFormat
        uint32 Layout = 0;         // VkImageLayout the image stays in between passes
    };

    // For an SDK that records its own work against an engine texture, such as an upscaler. All null if the handle is dead.
    RUNTIME_API FNativeTexture GetNativeTexture(FTextureH Texture);
    
    struct FDeviceCreationRequest
    {
        TVector<const char*> InstanceExtensions;
        TVector<const char*> DeviceExtensions;
        void*                DeviceCreatePNext = nullptr;
        // For a capture tool whose recorded buffer addresses must come back the same at replay.
        bool                 bBufferDeviceAddressCaptureReplay = false;
    };
    
    RUNTIME_API void RegisterDeviceCreationRequest(const FDeviceCreationRequest& Request);
    
    RUNTIME_API void AcquireSubmitLock();
    RUNTIME_API void ReleaseSubmitLock();

    // RAII form of AcquireSubmitLock/ReleaseSubmitLock.
    struct FScopedSubmitLock
    {
        FScopedSubmitLock()  { AcquireSubmitLock(); }
        ~FScopedSubmitLock() { ReleaseSubmitLock(); }
        FScopedSubmitLock(const FScopedSubmitLock&) = delete;
        FScopedSubmitLock& operator=(const FScopedSubmitLock&) = delete;
        FScopedSubmitLock(FScopedSubmitLock&&) = delete;
        FScopedSubmitLock& operator=(FScopedSubmitLock&&) = delete;
    };
}
