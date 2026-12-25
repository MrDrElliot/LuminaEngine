#pragma once

#include "VulkanLoader.h"

namespace Lumina::Vulkan
{
    // Points the device address commands at stand-ins that look each buffer up, for a driver without VK_KHR_device_address_commands.
    void InstallAddressCommandFallback(FApi& Api);
}
