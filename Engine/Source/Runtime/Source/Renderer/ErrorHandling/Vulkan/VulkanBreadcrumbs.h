#pragma once

#include <atomic>
#include <vulkan/vulkan.h>

#include "Containers/Span.h"
#include "Containers/String.h"
#include "Lumina.h"

namespace Lumina::RHI
{
    class FGpuBreadcrumbs
    {
    public:

        static constexpr uint32 MaxMarkers   = 2048;
        static constexpr uint32 MaxNameChars = 64;
        static constexpr uint32 MaxDepth     = 32;
        static constexpr uint32 InvalidIndex = Constants::kIndexNoneU32;

        // Every family that records markers, since each writes into the one buffer.
        bool Initialize(VkDevice InDevice, VkPhysicalDevice InPhysicalDevice, TSpan<const uint32> QueueFamilies);
        void Shutdown(VkDevice InDevice);

        NODISCARD bool IsEnabled() const { return Mapped != nullptr; }

        // Records a begin marker. Returns the index to hand to End, or InvalidIndex when disabled.
        uint32 Begin(VkCommandBuffer Cmd, const char* Name, uint32 Depth);

        void End(VkCommandBuffer Cmd, uint32 Index);

        FString ReportOutstanding() const;

    private:

        struct FEntry
        {
            char   Name[MaxNameChars];
            uint32 MarkerId;
            uint32 Depth;
        };

        VkBuffer         Buffer = VK_NULL_HANDLE;
        VkDeviceMemory   Memory = VK_NULL_HANDLE;

        volatile uint32* Mapped = nullptr;

        FEntry Entries[MaxMarkers] = {};

        std::atomic<uint32> NextMarkerId{ 1 };

        // Mutable so ReportOutstanding, logically a read, can stay const.
        mutable std::atomic<bool> bReported{ false };
    };
}
