#include "RuntimePCH.h"
#include "VulkanDevice.h"

#include "Containers/Algorithm.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Profiler/Profile.h"
#include "Log/Log.h"
#include "Renderer/RHICore.h"
#include "Renderer/RenderResource.h"

namespace Lumina::RHI
{
    namespace
    {
        TConsoleVar<int32> CVarLogCopyTraffic("RHI.LogCopyTraffic", 0,
            "Logs each frame's GPU copy bytes by direction and destination for this many frames.");
    }

    bool CopyTrafficArmed()
    {
        return CVarLogCopyTraffic.GetValue() > 0;
    }

    // Caller holds MemoryMutex shared.
    static bool IsHostMemoryLocked(GPUPtr Ptr)
    {
        const FMemoryBlock* Block = SearchMemory(Ptr);
        return Block != nullptr && Block->MemType != EMemoryType::GPUOnly;
    }

    // Caller holds MemoryMutex shared. The ledger is keyed by base address, so an interior pointer takes a scan.
    static const char* LedgerNameLocked(GPUPtr Ptr)
    {
#if USING(WITH_EDITOR)
        for (const auto& [Address, Record] : GetDevice()->AllocationLedger)
        {
            if (Ptr >= Address && Ptr - Address < Record.Size)
            {
                return Record.Name[0] != '\0' ? Record.Name : "unnamed buffer";
            }
        }
#endif
        return "unnamed buffer";
    }

    static void TextureTrafficName(FTextureH Texture, char (&Out)[kMaxBlockNameLength])
    {
        Out[0] = '\0';
#if USING(WITH_EDITOR)
        FScopeLock Lock(GetDevice()->TextureLedgerMutex);
        if (const FTextureRecord* Record = GetDevice()->TextureLedger.Find(Texture.Handle); Record != nullptr)
        {
            CopyBlockName(Out, Record->Name);
        }
#endif
        if (Out[0] == '\0')
        {
            CopyBlockName(Out, "unnamed texture");
        }
    }

    static uint64 TextureRegionBytes(const FTexture& Texture, VkExtent3D Extent, uint32 Layers)
    {
        const FFormatInfo& Info   = RHI::Format::Info(Texture.Desc.Format);
        const uint32       Block  = Math::Max<uint32>(Info.BlockSize, 1u);
        const uint64       Blocks = (uint64)((Extent.width + Block - 1u) / Block) * ((Extent.height + Block - 1u) / Block) * Math::Max(Extent.depth, 1u);
        return Blocks * Info.BytesPerBlock * Math::Max(Layers, 1u);
    }

    static void RecordCopyTraffic(ECopyTraffic Kind, uint64 Bytes, const char* DestName)
    {
        FDeviceImpl::FCopyTraffic& Traffic = GetDevice()->CopyTraffic;
        FScopeLock Lock(Traffic.Mutex);
        Traffic.Bytes[(uint32)Kind] += Bytes;
        ++Traffic.Count[(uint32)Kind];
        for (FDeviceImpl::FCopyTraffic::FDest& Dest : Traffic.Dests)
        {
            if (strcmp(Dest.Name, DestName) == 0)
            {
                Dest.Bytes += Bytes;
                ++Dest.Count;
                return;
            }
        }
        FDeviceImpl::FCopyTraffic::FDest& Dest = Traffic.Dests.AddDefaultedGetRef();
        CopyBlockName(Dest.Name, DestName);
        Dest.Bytes = Bytes;
        Dest.Count = 1;
    }

    // Caller holds MemoryMutex shared.
    static ECopyTraffic CopyDirectionLocked(GPUPtr Source, GPUPtr Dest)
    {
        return IsHostMemoryLocked(Dest)   ? ECopyTraffic::DeviceToHost
             : IsHostMemoryLocked(Source) ? ECopyTraffic::HostToDevice
                                          : ECopyTraffic::DeviceToDevice;
    }

    static void RecordBufferCopies(TSpan<const FBufferCopy> Copies)
    {
        FReadScopeLock Lock(GetDevice()->MemoryMutex);
        for (const FBufferCopy& Copy : Copies)
        {
            if (Copy.Source.Size != 0)
            {
                RecordCopyTraffic(CopyDirectionLocked(Copy.Source.Address, Copy.Dest.Address), Copy.Source.Size, LedgerNameLocked(Copy.Dest.Address));
            }
        }
    }

    static void RecordBufferWrite(ECopyTraffic Kind, FGPURange Dest)
    {
        FReadScopeLock Lock(GetDevice()->MemoryMutex);
        RecordCopyTraffic(Kind, Dest.Size, LedgerNameLocked(Dest.Address));
    }

    static void RecordTextureCopy(ECopyTraffic Kind, FTextureH Dest, uint64 Bytes)
    {
        char Name[kMaxBlockNameLength];
        TextureTrafficName(Dest, Name);
        RecordCopyTraffic(Kind, Bytes, Name);
    }

    static void RecordMemoryToTexture(GPUPtr Source, FTextureH Dest, uint64 Bytes)
    {
        ECopyTraffic Kind;
        {
            FReadScopeLock Lock(GetDevice()->MemoryMutex);
            Kind = IsHostMemoryLocked(Source) ? ECopyTraffic::HostToDevice : ECopyTraffic::DeviceToDevice;
        }
        RecordTextureCopy(Kind, Dest, Bytes);
    }

    static void RecordTextureToMemory(GPUPtr Dest, uint64 Bytes)
    {
        FReadScopeLock Lock(GetDevice()->MemoryMutex);
        RecordCopyTraffic(IsHostMemoryLocked(Dest) ? ECopyTraffic::DeviceToHost : ECopyTraffic::DeviceToDevice, Bytes, LedgerNameLocked(Dest));
    }

    void LogCopyTrafficFrame()
    {
        FDeviceImpl::FCopyTraffic& Traffic = GetDevice()->CopyTraffic;
        {
            FScopeLock Lock(Traffic.Mutex);
            LOG_INFO("RHI copy traffic: host->device {} KiB in {} copies, device->host {} KiB in {}, device->device {} KiB in {}, fills {} KiB in {}, transient ring {} KiB.",
                     Traffic.Bytes[0] / 1024, Traffic.Count[0], Traffic.Bytes[1] / 1024, Traffic.Count[1],
                     Traffic.Bytes[2] / 1024, Traffic.Count[2], Traffic.Bytes[3] / 1024, Traffic.Count[3], TransientDemandLastFrame() / 1024);
            Algo::Sort(Traffic.Dests, [](const FDeviceImpl::FCopyTraffic::FDest& A, const FDeviceImpl::FCopyTraffic::FDest& B) { return A.Bytes > B.Bytes; });
            constexpr int32 kTopDests = 16;
            uint64 OtherBytes = 0;
            uint32 OtherCount = 0;
            for (int32 i = 0; i < Traffic.Dests.Num(); ++i)
            {
                if (i < kTopDests)
                {
                    LOG_INFO("    {} KiB in {} copies -> {}", Traffic.Dests[i].Bytes / 1024, Traffic.Dests[i].Count, Traffic.Dests[i].Name);
                    continue;
                }
                OtherBytes += Traffic.Dests[i].Bytes;
                OtherCount += Traffic.Dests[i].Count;
            }
            if (Traffic.Dests.Num() > kTopDests)
            {
                LOG_INFO("    {} KiB in {} copies -> {} other destinations", OtherBytes / 1024, OtherCount, Traffic.Dests.Num() - kTopDests);
            }
            Traffic.Dests.Reset();
            for (uint32 i = 0; i < (uint32)ECopyTraffic::Count; ++i)
            {
                Traffic.Bytes[i] = 0;
                Traffic.Count[i] = 0;
            }
        }
        if (--*CVarLogCopyTraffic.GetValuePtr() == 0)
        {
            // The console persisted the armed count, so without this every later boot would log again.
            FConsoleRegistry::Get().SaveToConfig();
        }
    }

    void CmdMemcpy(FCmdListH CL, FGPURange Dest, FGPURange Source)
    {
        const FBufferCopy Copy(Dest, Source);
        CmdMemcpyBatch(CL, TSpan<const FBufferCopy>(&Copy, 1));
    }

    void CmdMemcpyBatch(FCmdListH CL, TSpan<const FBufferCopy> Copies)
    {
        FCommandList& List = ListOf(CL);
        if (CopyTrafficArmed())
        {
            RecordBufferCopies(Copies);
        }

        constexpr uint32 kRegionsPerCommand = 64;
        VkDeviceMemoryCopyKHR Regions[kRegionsPerCommand];
        uint32 Count = 0;

        const auto Flush = [&]
        {
            const VkCopyDeviceMemoryInfoKHR Info
            {
                .sType       = VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_INFO_KHR,
                .regionCount = Count,
                .pRegions    = Regions,
            };
            List.Vk.CmdCopyMemoryKHR(List, &Info);
            Count = 0;
        };

        for (const FBufferCopy& Copy : Copies)
        {
            DEBUG_ASSERT(Copy.Dest.Size >= Copy.Source.Size, "Copy destination is smaller than its source range.");
            if (Copy.Source.Size == 0)
            {
                continue;
            }

            Regions[Count++] = VkDeviceMemoryCopyKHR
            {
                .sType    = VK_STRUCTURE_TYPE_DEVICE_MEMORY_COPY_KHR,
                .srcRange = AddressRange(Copy.Source),
                .srcFlags = kEngineAddressFlags,
                .dstRange = AddressRange({ Copy.Dest.Address, Copy.Source.Size }),
                .dstFlags = kEngineAddressFlags,
            };
            if (Count == kRegionsPerCommand)
            {
                Flush();
            }
        }

        if (Count != 0)
        {
            Flush();
        }
    }

    void CmdMemset(FCmdListH CL, FGPURange Dest, uint32 Value)
    {
        // A fill writes whole words, and the range must not name the tail bytes it cannot write.
        Dest.Size &= ~3ull;
        if (Dest.Size == 0)
        {
            return;
        }
        if (CopyTrafficArmed())
        {
            RecordBufferWrite(ECopyTraffic::Fill, Dest);
        }

        FCommandList& List = ListOf(CL);
        const VkDeviceAddressRangeKHR Range = AddressRange(Dest);
        List.Vk.CmdFillMemoryKHR(List, &Range, kEngineAddressFlags, Value);
    }

    void CmdWriteMemory(FCmdListH CL, FGPURange Dest, const void* Data)
    {
        ASSERT(Dest.Size <= kMaxInlineWrite, "CmdWriteMemory is for inline writes (<= 64 KiB); stage larger data through CmdMemcpy");
        ASSERT((Dest.Address & 3) == 0 && (Dest.Size & 3) == 0, "An inline write needs a 4-byte aligned address and size");
        if (CopyTrafficArmed())
        {
            RecordBufferWrite(ECopyTraffic::HostToDevice, Dest);
        }

        FCommandList& List = ListOf(CL);
        const VkDeviceAddressRangeKHR Range = AddressRange(Dest);
        List.Vk.CmdUpdateMemoryKHR(List, &Range, kEngineAddressFlags, Dest.Size, Data);
    }

    static VkImageSubresourceLayers SliceLayers(const FTexture& Texture, const FTextureSlice& Slice)
    {
        return VkImageSubresourceLayers
        {
            .aspectMask     = AspectsForFormat(Texture.Desc.Format),
            .mipLevel       = Slice.Mip,
            .baseArrayLayer = Slice.Layer,
            .layerCount     = Slice.LayerCount
        };
    }

    static VkExtent3D SliceExtent(const FTexture& Texture, const FTextureSlice& Slice)
    {
        if (Slice.Extent.x != 0)
        {
            return { Slice.Extent.x, Math::Max(Slice.Extent.y, 1u), Math::Max(Slice.Extent.z, 1u) };
        }

        const FTextureDesc& Desc = Texture.Desc;
        const uint32 DepthDim = Desc.Type == ETextureType::Tex3D ? Math::Max(Desc.Dimension.z, 1u) : 1u;

        return
        {
            Math::Max(Desc.Dimension.x >> Slice.Mip, 1u),
            Math::Max(Desc.Dimension.y >> Slice.Mip, 1u),
            Math::Max(DepthDim >> Slice.Mip, 1u)
        };
    }

    // Shared by the queued and host copy paths, since both take the same callers' extents.
    static bool ClampMemoryCopyToMip(const FTexture& Texture, const FTextureSlice& Slice, uint32 RowLength, const char* CopyKind,
                                     VkExtent3D& OutExtent, uint32& OutRowLengthBlocks)
    {
        const uint8 BlockW = RHI::Format::Info(Texture.Desc.Format).BlockSize;
        OutRowLengthBlocks = (BlockW > 1) ? Math::AlignUp(RowLength, (uint32)BlockW) : RowLength;

        // imageOffset has no clamp, so an offset already outside the subresource is dropped.
        const FTextureDesc& Desc = Texture.Desc;
        const uint32 DepthDim = (Desc.Type == ETextureType::Tex3D) ? Math::Max(Desc.Dimension.z, 1u) : 1u;

        const uint32 MipW = Math::Max(Desc.Dimension.x >> Slice.Mip, 1u);
        const uint32 MipH = Math::Max(Desc.Dimension.y >> Slice.Mip, 1u);
        const uint32 MipD = Math::Max(DepthDim >> Slice.Mip, 1u);

        if (Slice.Offset.x >= MipW || Slice.Offset.y >= MipH || Slice.Offset.z >= MipD)
        {
            LOG_ERROR("RHI: dropped a {} whose offset ({}, {}, {}) is outside mip {} "
                      "({}x{}x{}). The caller's mip dimensions disagree with the image's own chain.",
                CopyKind, Slice.Offset.x, Slice.Offset.y, Slice.Offset.z, Slice.Mip, MipW, MipH, MipD);
            return false;
        }

        OutExtent = SliceExtent(Texture, Slice);
        OutExtent.width  = Math::Min(OutExtent.width,  MipW - Slice.Offset.x);
        OutExtent.height = Math::Min(OutExtent.height, MipH - Slice.Offset.y);
        OutExtent.depth  = Math::Min(OutExtent.depth,  MipD - Slice.Offset.z);

        // A shorter row is out of spec and surfaces only as a device-lost with a write fault at address 0.
        if (OutRowLengthBlocks != 0 && OutRowLengthBlocks < OutExtent.width)
        {
            LOG_ERROR("RHI: dropped a {} with an out-of-spec region (rowLength {} < extent width {}, mip {}). "
                      "Pass the mip's own dimensions to Upload.", CopyKind, OutRowLengthBlocks, OutExtent.width, Slice.Mip);
            return false;
        }
        return true;
    }

    void CmdCopyTexture(FCmdListH CL, FTextureH Source, const FTextureSlice& SourceSlice, FTextureH Dest, const FTextureSlice& DestSlice)
    {
        FCommandList& List = ListOf(CL);
        const FTexture& SourceTexture = List.Device.Textures[Source];
        const FTexture& DestTexture   = List.Device.Textures[Dest];

        const VkExtent3D Extent = SliceExtent(SourceTexture, SourceSlice);

        VkImageCopy Region
        {
            .srcSubresource = SliceLayers(SourceTexture, SourceSlice),
            .srcOffset      = { (int32)SourceSlice.Offset.x, (int32)SourceSlice.Offset.y, (int32)SourceSlice.Offset.z },
            .dstSubresource = SliceLayers(DestTexture, DestSlice),
            .dstOffset      = { (int32)DestSlice.Offset.x, (int32)DestSlice.Offset.y, (int32)DestSlice.Offset.z },
            .extent         = Extent
        };

        if (CopyTrafficArmed())
        {
            RecordTextureCopy(ECopyTraffic::DeviceToDevice, Dest, TextureRegionBytes(SourceTexture, Extent, SourceSlice.LayerCount));
        }
        List.Vk.CmdCopyImage(List.CommandBuffer, SourceTexture.Image, VK_IMAGE_LAYOUT_GENERAL, DestTexture.Image, VK_IMAGE_LAYOUT_GENERAL, 1, &Region);
    }

    static VkOffset3D SliceOffset(const FTextureSlice& Slice)
    {
        return { (int32)Slice.Offset.x, (int32)Slice.Offset.y, (int32)Slice.Offset.z };
    }

    static VkDeviceMemoryImageCopyKHR MemoryImageRegion(FGPURange Memory, uint32 RowLength, const FTexture& Texture, const FTextureSlice& Slice, VkExtent3D Extent)
    {
        return
        {
            .sType            = VK_STRUCTURE_TYPE_DEVICE_MEMORY_IMAGE_COPY_KHR,
            .addressRange     = AddressRange(Memory),
            .addressFlags     = kEngineAddressFlags,
            .addressRowLength = RowLength,
            .imageSubresource = SliceLayers(Texture, Slice),
            .imageLayout      = VK_IMAGE_LAYOUT_GENERAL,
            .imageOffset      = SliceOffset(Slice),
            .imageExtent      = Extent,
        };
    }

    void CmdCopyMemoryToTexture(FCmdListH CL, FGPURange Source, uint32 RowLength, FTextureH Dest, const FTextureSlice& Slice)
    {
        FCommandList& List = ListOf(CL);
        const FTexture& Texture = List.Device.Textures[Dest];

        VkExtent3D Extent = {};
        uint32 RowLengthBlocks = 0;
        if (!ClampMemoryCopyToMip(Texture, Slice, RowLength, "texture copy", Extent, RowLengthBlocks))
        {
            return;
        }
        if (CopyTrafficArmed())
        {
            RecordMemoryToTexture(Source.Address, Dest, TextureRegionBytes(Texture, Extent, Slice.LayerCount));
        }

        const VkDeviceMemoryImageCopyKHR Region = MemoryImageRegion(Source, RowLengthBlocks, Texture, Slice, Extent);
        const VkCopyDeviceMemoryImageInfoKHR Info
        {
            .sType       = VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_IMAGE_INFO_KHR,
            .image       = Texture.Image,
            .regionCount = 1,
            .pRegions    = &Region,
        };
        List.Vk.CmdCopyMemoryToImageKHR(List, &Info);
    }

    bool HostCopyToTextureUnsynchronized(FTextureH Dest, const FTextureSlice& Slice, const void* Data, uint32 RowLength)
    {
        if (!GetDeviceCaps().bHostImageCopy || Data == nullptr || !IsValid(Dest))
        {
            return false;
        }

        const FTexture& DestTexture = GetDevice()->Textures[Dest];

        // Copying into an image that never asked for the usage bit is undefined, so refuse rather than risk it.
        if (!EnumHasAnyFlags(DestTexture.Desc.Usage, EImageUsageFlags::HostTransfer))
        {
            LOG_ERROR("RHI: dropped a host texture copy into an image created without EImageUsageFlags::HostTransfer.");
            return false;
        }

        VkExtent3D Extent = {};
        uint32 RowLengthBlocks = 0;
        if (!ClampMemoryCopyToMip(DestTexture, Slice, RowLength, "host texture copy", Extent, RowLengthBlocks))
        {
            return false;
        }

        const VkMemoryToImageCopy Region
        {
            .sType             = VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY,
            .pHostPointer      = Data,
            .memoryRowLength   = RowLengthBlocks,
            .memoryImageHeight = 0,
            .imageSubresource  = SliceLayers(DestTexture, Slice),
            .imageOffset       = { (int32)Slice.Offset.x, (int32)Slice.Offset.y, (int32)Slice.Offset.z },
            .imageExtent       = Extent,
        };

        const VkCopyMemoryToImageInfo Info
        {
            .sType          = VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO,
            .dstImage       = DestTexture.Image,
            .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
            .regionCount    = 1,
            .pRegions       = &Region,
        };

        LUMINA_PROFILE_SECTION("RHI::HostCopyToTexture");
        if (CopyTrafficArmed())
        {
            RecordTextureCopy(ECopyTraffic::HostToDevice, Dest, TextureRegionBytes(DestTexture, Extent, Slice.LayerCount));
        }
        const VkResult Result = Vk().CopyMemoryToImage(*GetDevice(), &Info);

        static TAtomic<uint64> HostCopyCount{0};
        const uint64 Ordinal = HostCopyCount.fetch_add(1, std::memory_order_relaxed) + 1;
        LUMINA_PROFILE_VALUE("RHI/HostTextureCopies", Ordinal);

        // Enabled and never reached is a real outcome, so say once that it is actually carrying uploads.
        if (Ordinal == 1)
        {
            LOG_DISPLAY("Host image copy is carrying texture uploads; the first wrote {}x{} into mip {}.",
                        Extent.width, Extent.height, Slice.Mip);
        }

        if (Result != VK_SUCCESS)
        {
            LOG_ERROR("RHI: host texture copy failed ({}); the caller falls back to staging.",
                      Vulkan::VkResultToString(Result));
            return false;
        }
        return true;
    }

    void CmdCopyTextureToMemory(FCmdListH CL, FTextureH Source, const FTextureSlice& Slice, FGPURange Dest, uint32 RowLength)
    {
        FCommandList& List = ListOf(CL);
        const FTexture& Texture = List.Device.Textures[Source];
        const VkExtent3D Extent = SliceExtent(Texture, Slice);

        // Block-compressed formats need the row length block-aligned, as in CmdCopyMemoryToTexture.
        const uint32 BlockWidth = Math::Max<uint32>(RHI::Format::Info(Texture.Desc.Format).BlockSize, 1u);
        if (CopyTrafficArmed())
        {
            RecordTextureToMemory(Dest.Address, TextureRegionBytes(Texture, Extent, Slice.LayerCount));
        }

        const VkDeviceMemoryImageCopyKHR Region = MemoryImageRegion(Dest, Math::AlignUp(RowLength, BlockWidth), Texture, Slice, Extent);
        const VkCopyDeviceMemoryImageInfoKHR Info
        {
            .sType       = VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_IMAGE_INFO_KHR,
            .image       = Texture.Image,
            .regionCount = 1,
            .pRegions    = &Region,
        };
        List.Vk.CmdCopyImageToMemoryKHR(List, &Info);
    }

    void CmdBlitTexture(FCmdListH CL, FTextureH Source, const FTextureSlice& SourceSlice, FTextureH Dest, const FTextureSlice& DestSlice, EFilter Filter)
    {
        FCommandList& List = ListOf(CL);
        const FTexture& SourceTexture = List.Device.Textures[Source];
        const FTexture& DestTexture   = List.Device.Textures[Dest];

        const VkExtent3D SourceExtent = SliceExtent(SourceTexture, SourceSlice);
        const VkExtent3D DestExtent   = SliceExtent(DestTexture, DestSlice);

        VkImageBlit Region
        {
            .srcSubresource = SliceLayers(SourceTexture, SourceSlice),
            .srcOffsets =
            {
                { (int32)SourceSlice.Offset.x, (int32)SourceSlice.Offset.y, (int32)SourceSlice.Offset.z },
                { (int32)(SourceSlice.Offset.x + SourceExtent.width), (int32)(SourceSlice.Offset.y + SourceExtent.height), (int32)(SourceSlice.Offset.z + SourceExtent.depth) }
            },
            .dstSubresource = SliceLayers(DestTexture, DestSlice),
            .dstOffsets =
            {
                { (int32)DestSlice.Offset.x, (int32)DestSlice.Offset.y, (int32)DestSlice.Offset.z },
                { (int32)(DestSlice.Offset.x + DestExtent.width), (int32)(DestSlice.Offset.y + DestExtent.height), (int32)(DestSlice.Offset.z + DestExtent.depth) }
            }
        };

        List.Vk.CmdBlitImage(List.CommandBuffer, SourceTexture.Image, VK_IMAGE_LAYOUT_GENERAL, DestTexture.Image, VK_IMAGE_LAYOUT_GENERAL, 1, &Region, ToVkFilter(Filter));
    }

    void CmdResolveTexture(FCmdListH CL, FTextureH Source, FTextureH Dest)
    {
        FCommandList& List = ListOf(CL);
        const FTexture& SourceTexture = List.Device.Textures[Source];
        const FTexture& DestTexture   = List.Device.Textures[Dest];

        VkImageResolve Region
        {
            .srcSubresource = SliceLayers(SourceTexture, {}),
            .srcOffset      = { 0, 0, 0 },
            .dstSubresource = SliceLayers(DestTexture, {}),
            .dstOffset      = { 0, 0, 0 },
            .extent         = SliceExtent(SourceTexture, {})
        };

        List.Vk.CmdResolveImage(List.CommandBuffer, SourceTexture.Image, VK_IMAGE_LAYOUT_GENERAL, DestTexture.Image, VK_IMAGE_LAYOUT_GENERAL, 1, &Region);
    }

    static void RecordTextureClear(FTextureH Texture, const FTexture& TextureData)
    {
        uint64 Bytes = 0;
        for (uint32 Mip = 0; Mip < Math::Max(TextureData.Desc.MipCount, 1u); ++Mip)
        {
            Bytes += TextureRegionBytes(TextureData, SliceExtent(TextureData, { .Mip = Mip }), TextureData.Desc.LayerCount);
        }
        RecordTextureCopy(ECopyTraffic::Fill, Texture, Bytes);
    }

    void CmdClearTexture(FCmdListH CL, FTextureH Texture, const float Value[4])
    {
        FCommandList& List = ListOf(CL);
        const FTexture& TextureData = List.Device.Textures[Texture];
        if (CopyTrafficArmed())
        {
            RecordTextureClear(Texture, TextureData);
        }
        const VkImageAspectFlags Aspect = AspectsForFormat(TextureData.Desc.Format);
        const VkImageSubresourceRange Range = FullSubresourceRange(Aspect);

        if (Aspect & VK_IMAGE_ASPECT_COLOR_BIT)
        {
            VkClearColorValue Clear;
            Clear.float32[0] = Value[0];
            Clear.float32[1] = Value[1];
            Clear.float32[2] = Value[2];
            Clear.float32[3] = Value[3];

            List.Vk.CmdClearColorImage(List.CommandBuffer, TextureData.Image, VK_IMAGE_LAYOUT_GENERAL, &Clear, 1, &Range);
        }
        else
        {
            const VkClearDepthStencilValue Clear { Value[0], static_cast<uint32>(Value[1]) };
            List.Vk.CmdClearDepthStencilImage(List.CommandBuffer, TextureData.Image, VK_IMAGE_LAYOUT_GENERAL, &Clear, 1, &Range);
        }
    }

    void CmdClearTextureUInt(FCmdListH CL, FTextureH Texture, const uint32 Value[4])
    {
        FCommandList& List = ListOf(CL);
        const FTexture& TextureData = List.Device.Textures[Texture];
        if (CopyTrafficArmed())
        {
            RecordTextureClear(Texture, TextureData);
        }
        const VkImageSubresourceRange Range = FullSubresourceRange(VK_IMAGE_ASPECT_COLOR_BIT);

        VkClearColorValue Clear;
        Clear.uint32[0] = Value[0];
        Clear.uint32[1] = Value[1];
        Clear.uint32[2] = Value[2];
        Clear.uint32[3] = Value[3];

        List.Vk.CmdClearColorImage(List.CommandBuffer, TextureData.Image, VK_IMAGE_LAYOUT_GENERAL, &Clear, 1, &Range);
    }
}
