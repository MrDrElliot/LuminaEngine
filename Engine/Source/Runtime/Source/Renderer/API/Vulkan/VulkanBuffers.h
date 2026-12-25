#pragma once

#include <vulkan/vulkan.h>

namespace Lumina::Vulkan
{
    struct FBufferRange
    {
        VkBuffer     Buffer = VK_NULL_HANDLE;
        VkDeviceSize Offset = 0;

        explicit operator bool() const { return Buffer != VK_NULL_HANDLE; }
    };

    // The buffer behind an engine device address, or a null one when nothing the RHI allocated covers it.
    FBufferRange ResolveBuffer(VkDeviceAddress Address);
}
