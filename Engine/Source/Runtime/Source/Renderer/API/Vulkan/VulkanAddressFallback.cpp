#include "RuntimePCH.h"
#include "VulkanAddressFallback.h"

#include "VulkanBuffers.h"

namespace Lumina::Vulkan
{
    namespace
    {
        VKAPI_ATTR void VKAPI_CALL CopyMemory(VkCommandBuffer Cmd, const VkCopyDeviceMemoryInfoKHR* Info)
        {
            // Neighbors sharing both buffers go out as one copy.
            constexpr uint32 kMaxRun = 64;
            VkBufferCopy Run[kMaxRun];
            uint32   Count  = 0;
            VkBuffer Source = VK_NULL_HANDLE;
            VkBuffer Dest   = VK_NULL_HANDLE;

            const auto Flush = [&]
            {
                if (Count != 0)
                {
                    GetApi().CmdCopyBuffer(Cmd, Source, Dest, Count, Run);
                    Count = 0;
                }
            };

            for (uint32 i = 0; i < Info->regionCount; ++i)
            {
                const VkDeviceMemoryCopyKHR& Region = Info->pRegions[i];
                const FBufferRange From = ResolveBuffer(Region.srcRange.address);
                const FBufferRange To   = ResolveBuffer(Region.dstRange.address);
                if (!From || !To)
                {
                    continue;
                }
                if (From.Buffer != Source || To.Buffer != Dest || Count == kMaxRun)
                {
                    Flush();
                    Source = From.Buffer;
                    Dest   = To.Buffer;
                }
                Run[Count++] = { From.Offset, To.Offset, Region.srcRange.size };
            }
            Flush();
        }

        VKAPI_ATTR void VKAPI_CALL FillMemory(VkCommandBuffer Cmd, const VkDeviceAddressRangeKHR* Range, VkAddressCommandFlagsKHR, uint32_t Value)
        {
            if (const FBufferRange Dest = ResolveBuffer(Range->address))
            {
                GetApi().CmdFillBuffer(Cmd, Dest.Buffer, Dest.Offset, Range->size, Value);
            }
        }

        VKAPI_ATTR void VKAPI_CALL UpdateMemory(VkCommandBuffer Cmd, const VkDeviceAddressRangeKHR* Range, VkAddressCommandFlagsKHR, VkDeviceSize Size, const void* Data)
        {
            if (const FBufferRange Dest = ResolveBuffer(Range->address))
            {
                GetApi().CmdUpdateBuffer(Cmd, Dest.Buffer, Dest.Offset, Size, Data);
            }
        }

        VkBufferImageCopy ToBufferImageCopy(const VkDeviceMemoryImageCopyKHR& Region, VkDeviceSize Offset)
        {
            return
            {
                .bufferOffset      = Offset,
                .bufferRowLength   = Region.addressRowLength,
                .bufferImageHeight = Region.addressImageHeight,
                .imageSubresource  = Region.imageSubresource,
                .imageOffset       = Region.imageOffset,
                .imageExtent       = Region.imageExtent,
            };
        }

        VKAPI_ATTR void VKAPI_CALL CopyMemoryToImage(VkCommandBuffer Cmd, const VkCopyDeviceMemoryImageInfoKHR* Info)
        {
            for (uint32 i = 0; i < Info->regionCount; ++i)
            {
                const VkDeviceMemoryImageCopyKHR& Region = Info->pRegions[i];
                if (const FBufferRange Source = ResolveBuffer(Region.addressRange.address))
                {
                    const VkBufferImageCopy Copy = ToBufferImageCopy(Region, Source.Offset);
                    GetApi().CmdCopyBufferToImage(Cmd, Source.Buffer, Info->image, Region.imageLayout, 1, &Copy);
                }
            }
        }

        VKAPI_ATTR void VKAPI_CALL CopyImageToMemory(VkCommandBuffer Cmd, const VkCopyDeviceMemoryImageInfoKHR* Info)
        {
            for (uint32 i = 0; i < Info->regionCount; ++i)
            {
                const VkDeviceMemoryImageCopyKHR& Region = Info->pRegions[i];
                if (const FBufferRange Dest = ResolveBuffer(Region.addressRange.address))
                {
                    const VkBufferImageCopy Copy = ToBufferImageCopy(Region, Dest.Offset);
                    GetApi().CmdCopyImageToBuffer(Cmd, Info->image, Region.imageLayout, Dest.Buffer, 1, &Copy);
                }
            }
        }

        VKAPI_ATTR void VKAPI_CALL BindIndexBuffer(VkCommandBuffer Cmd, const VkBindIndexBuffer3InfoKHR* Info)
        {
            if (const FBufferRange Indices = ResolveBuffer(Info->addressRange.address))
            {
                GetApi().CmdBindIndexBuffer(Cmd, Indices.Buffer, Indices.Offset, Info->indexType);
            }
        }

        VKAPI_ATTR void VKAPI_CALL DispatchIndirect(VkCommandBuffer Cmd, const VkDispatchIndirect2InfoKHR* Info)
        {
            if (const FBufferRange Arguments = ResolveBuffer(Info->addressRange.address))
            {
                GetApi().CmdDispatchIndirect(Cmd, Arguments.Buffer, Arguments.Offset);
            }
        }

        // The three indirect draws share a signature, as do the two that read their count from memory.
        template<auto Entry>
        VKAPI_ATTR void VKAPI_CALL DrawIndirect(VkCommandBuffer Cmd, const VkDrawIndirect2InfoKHR* Info)
        {
            if (const FBufferRange Arguments = ResolveBuffer(Info->addressRange.address))
            {
                (GetApi().*Entry)(Cmd, Arguments.Buffer, Arguments.Offset, Info->drawCount, (uint32)Info->addressRange.stride);
            }
        }

        template<auto Entry>
        VKAPI_ATTR void VKAPI_CALL DrawIndirectCount(VkCommandBuffer Cmd, const VkDrawIndirectCount2InfoKHR* Info)
        {
            const FBufferRange Arguments = ResolveBuffer(Info->addressRange.address);
            const FBufferRange Count     = ResolveBuffer(Info->countAddressRange.address);
            if (Arguments && Count)
            {
                (GetApi().*Entry)(Cmd, Arguments.Buffer, Arguments.Offset, Count.Buffer, Count.Offset, Info->maxDrawCount, (uint32)Info->addressRange.stride);
            }
        }
    }

    void InstallAddressCommandFallback(FApi& Api)
    {
        Api.CmdCopyMemoryKHR                  = CopyMemory;
        Api.CmdFillMemoryKHR                  = FillMemory;
        Api.CmdUpdateMemoryKHR                = UpdateMemory;
        Api.CmdCopyMemoryToImageKHR           = CopyMemoryToImage;
        Api.CmdCopyImageToMemoryKHR           = CopyImageToMemory;
        Api.CmdBindIndexBuffer3KHR            = BindIndexBuffer;
        Api.CmdDispatchIndirect2KHR           = DispatchIndirect;
        Api.CmdDrawIndirect2KHR               = DrawIndirect<&FApi::CmdDrawIndirect>;
        Api.CmdDrawIndexedIndirect2KHR        = DrawIndirect<&FApi::CmdDrawIndexedIndirect>;
        Api.CmdDrawMeshTasksIndirect2EXT      = DrawIndirect<&FApi::CmdDrawMeshTasksIndirectEXT>;
        Api.CmdDrawIndirectCount2KHR          = DrawIndirectCount<&FApi::CmdDrawIndirectCount>;
        Api.CmdDrawMeshTasksIndirectCount2EXT = DrawIndirectCount<&FApi::CmdDrawMeshTasksIndirectCountEXT>;
    }
}
