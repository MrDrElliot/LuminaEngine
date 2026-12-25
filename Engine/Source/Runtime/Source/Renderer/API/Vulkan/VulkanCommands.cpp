#include "RuntimePCH.h"
#include "VulkanDevice.h"

#include "Core/Profiler/Profile.h"
#include "Memory/Allocators/Allocator.h"
#include "Memory/MemoryTracking.h"
#include "Renderer/RHICore.h"

namespace Lumina::RHI
{
    static void SetViewport(FCommandList& List, const VkViewport& Viewport)
    {
        const VkViewport& Bound = List.Bound.Viewport;
        if (Bound.x != Viewport.x || Bound.y != Viewport.y || Bound.width != Viewport.width || Bound.height != Viewport.height)
        {
            List.Bound.Viewport = Viewport;
            List.Vk.CmdSetViewportWithCount(List, 1, &Viewport);
        }
    }

    static void SetScissor(FCommandList& List, const VkRect2D& Scissor)
    {
        const VkRect2D& Bound = List.Bound.Scissor;
        if (Bound.offset.x != Scissor.offset.x || Bound.offset.y != Scissor.offset.y
            || Bound.extent.width != Scissor.extent.width || Bound.extent.height != Scissor.extent.height)
        {
            List.Bound.Scissor = Scissor;
            List.Vk.CmdSetScissorWithCount(List, 1, &Scissor);
        }
    }

    static VkViewport ViewportOf(const FRect& Rect)
    {
        return { (float)Rect.MinX, (float)Rect.MinY, (float)Rect.MaxX - (float)Rect.MinX, (float)Rect.MaxY - (float)Rect.MinY, 0.0f, 1.0f };
    }

    static VkRect2D ScissorOf(const FRect& Rect)
    {
        return { { Rect.MinX, Rect.MinY }, { (uint32)Math::Abs(Rect.MaxX - Rect.MinX), (uint32)Math::Abs(Rect.MaxY - Rect.MinY) } };
    }

    static FCmdListH CreateCommandList(EQueueType Type)
    {
        const VkCommandPoolCreateInfo PoolInfo
        {
            .sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            // No per-buffer reset bit, since the whole pool is reset and the bit can cost drivers their pool fast path.
            .flags            = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
            .queueFamilyIndex = GetDevice()->QueueFamilies[(uint32)Type],
        };
        VkCommandPool Pool = VK_NULL_HANDLE;
        VK_CHECK(Vk().CreateCommandPool(*GetDevice(), &PoolInfo, Vulkan::HostAllocator(), &Pool));

        const VkCommandBufferAllocateInfo BufferInfo
        {
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool        = Pool,
            .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VkCommandBuffer Buffer = VK_NULL_HANDLE;
        VK_CHECK(Vk().AllocateCommandBuffers(*GetDevice(), &BufferInfo, &Buffer));

        TUniquePtr<FCommandList> List = MakeUnique<FCommandList>(*GetDevice(), Vk(), GetDevice()->PipelineLayout, Buffer, Pool, Type);
        const FCmdListH Handle{ reinterpret_cast<uint64>(List.Get()) };

        FScopeLock Lock(GetDevice()->CommandPoolMutex);
        GetDevice()->CommandLists.Add(Move(List));
        return Handle;
    }

    FCmdListH OpenCommandList(EQueueType Type)
    {
        LUMINA_PROFILE_SCOPE();
        LUMINA_MEMORY_SCOPE("RHI");
        FCmdListH Handle;
        {
            FScopeLock Lock(GetDevice()->CommandPoolMutex);
            TVector<FCmdListH>& FreeList = GetDevice()->FreeCommandLists[(uint32)Type];
            if (!FreeList.IsEmpty())
            {
                Handle = FreeList.Last();
                FreeList.Pop();
            }
        }

        if (!IsValid(Handle))
        {
            Handle = CreateCommandList(Type);
        }

        FCommandList& CommandList = ListOf(Handle);
        CommandList.Bound = {};
        for (GPUPtr& Root : CommandList.SharedRoots)
        {
            // Null makes a missed CmdSetSharedRoots a null deref instead of a wild pointer into a previous frame's memory.
            Root = 0;
        }
#if defined(TRACY_ENABLE)
        CommandList.GPUZoneDepth = 0;
#endif
        CommandList.BreadcrumbDepth = 0;
#if defined(LUMINA_WITH_GPU_PROFILING)
        CommandList.ProfilerDepth = 0;
#endif
        CommandList.bOpen = true;
#if !defined(LE_SHIPPING)
        CommandList.NumDraws      = 0;
        CommandList.NumDispatches = 0;
#endif
        GetDevice()->OpenCommandLists[(uint32)Type].fetch_add(1, std::memory_order_release);

        // A recycled list's pool was already reset by ResetCommandList.
        static constexpr VkCommandBufferBeginInfo BeginInfo{ .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        Vk().BeginCommandBuffer(CommandList, &BeginInfo);

        return Handle;
    }

    void ResetCommandList(FCmdListH CommandList)
    {
        LUMINA_PROFILE_SCOPE();
        FCommandList& List = ListOf(CommandList);

        // A reset without a submit discards the recording, so it can never name anything.
        if (List.bOpen)
        {
            List.bOpen = false;
            GetDevice()->OpenCommandLists[(uint32)List.Queue].fetch_sub(1, std::memory_order_release);
        }

        // The pool belongs to this list alone, so only the free list push needs the lock.
        VK_CHECK(Vk().ResetCommandPool(*GetDevice(), List.Pool, 0));

        FScopeLock Lock(GetDevice()->CommandPoolMutex);
        GetDevice()->FreeCommandLists[(uint32)List.Queue].Add(CommandList);
    }

#if !defined(LE_SHIPPING)
    void Internal::AddCommandCounts(FCmdListH CommandList, uint32& InOutDraws, uint32& InOutDispatches)
    {
        const FCommandList& List = ListOf(CommandList);
        InOutDraws      += List.NumDraws;
        InOutDispatches += List.NumDispatches;
    }
#endif

    uint32 GetOpenCommandListCount(EQueueType Queue)
    {
        if (GetDevice() == nullptr)
        {
            return 0;
        }
        return GetDevice()->OpenCommandLists[(uint32)Queue].load(std::memory_order_acquire);
    }

    EStageFlags ClampStagesToQueue(EStageFlags Stages, EQueueType Queue)
    {
        // The mesh stage bit is only legal once the feature is enabled, and callers barrier it blindly.
        if (!GetDevice()->Caps.bMeshShaders)
        {
            Stages &= ~EStageFlags::MeshShader;
            if (Stages == EStageFlags::None)
            {
                Stages = EStageFlags::AllCommands;
            }
        }

        if (Queue == EQueueType::Graphics)
        {
            return Stages;
        }

        constexpr EStageFlags GraphicsOnly =
            EStageFlags::RasterColorOut | EStageFlags::PixelShader | EStageFlags::FragmentTests |
            EStageFlags::VertexShader   | EStageFlags::MeshShader;

        EStageFlags Clamped = Stages & ~GraphicsOnly;
        if (Queue == EQueueType::Transfer)
        {
            Clamped &= ~(EStageFlags::Compute | EStageFlags::IndirectArguments);
        }

        if (Clamped == EStageFlags::None)
        {
            Clamped = EStageFlags::AllCommands;
        }

        return Clamped;
    }

    // Drops access bits whose only stages the queue clamp removed, since Vulkan rejects that pairing.
    static EAccessFlags ClampAccessToStages(EAccessFlags Access, EStageFlags Stages)
    {
        if (EnumHasAnyFlags(Access, EAccessFlags::Any) || EnumHasAnyFlags(Stages, EStageFlags::AllCommands))
        {
            return Access;
        }

        constexpr EStageFlags ShaderStages = EStageFlags::Compute | EStageFlags::PixelShader |
                                             EStageFlags::VertexShader | EStageFlags::MeshShader;
        constexpr EStageFlags DepthStages  = EStageFlags::FragmentTests | EStageFlags::PixelShader;

        auto Keep = [&](EAccessFlags Bit, EStageFlags Needed)
        {
            if (EnumHasAnyFlags(Access, Bit) && !EnumHasAnyFlags(Stages, Needed))
            {
                Access &= ~Bit;
            }
        };

        Keep(EAccessFlags::TransferRead,      EStageFlags::Transfer);
        Keep(EAccessFlags::TransferWrite,     EStageFlags::Transfer);
        Keep(EAccessFlags::ShaderRead,        ShaderStages);
        Keep(EAccessFlags::ShaderWrite,       ShaderStages);
        Keep(EAccessFlags::ColorRead,         EStageFlags::RasterColorOut);
        Keep(EAccessFlags::ColorWrite,        EStageFlags::RasterColorOut);
        Keep(EAccessFlags::DepthStencilRead,  DepthStages);
        Keep(EAccessFlags::DepthStencilWrite, DepthStages);
        Keep(EAccessFlags::IndirectRead,      EStageFlags::IndirectArguments);
        Keep(EAccessFlags::IndexRead,         EStageFlags::VertexShader);
        Keep(EAccessFlags::HostRead,          EStageFlags::Host);

        // Everything the caller asked for was clamped away, so widen rather than drop the dependency.
        return Access == EAccessFlags::None ? EAccessFlags::Any : Access;
    }

    void CmdBarrier(FCmdListH CL, EStageFlags Before, EAccessFlags BeforeAccess,
                    EStageFlags After, EAccessFlags AfterAccess)
    {
        FCommandList& List = ListOf(CL);
        const EQueueType Queue = List.Queue;

        const EStageFlags SrcStages = ClampStagesToQueue(Before, Queue);
        const EStageFlags DstStages = ClampStagesToQueue(After, Queue);

        const VkPipelineStageFlags2 SrcStage = ToVkPipelineState(SrcStages);
        const VkPipelineStageFlags2 DstStage = ToVkPipelineState(DstStages);

        VkMemoryBarrier2 BarrierInfo
        {
            .sType          = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
            .pNext          = nullptr,
            .srcStageMask   = SrcStage,
            .srcAccessMask  = ToVkAccess(ClampAccessToStages(BeforeAccess, SrcStages)),
            .dstStageMask   = DstStage,
            .dstAccessMask  = ToVkAccess(ClampAccessToStages(AfterAccess, DstStages))
        };

        VkDependencyInfo DepInfo
        {
            .sType                      = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .pNext                      = nullptr,
            .dependencyFlags            = 0,
            .memoryBarrierCount         = 1,
            .pMemoryBarriers            = &BarrierInfo,
            .bufferMemoryBarrierCount   = 0,
            .pBufferMemoryBarriers      = nullptr,
            .imageMemoryBarrierCount    = 0,
            .pImageMemoryBarriers       = nullptr
        };

        List.Vk.CmdPipelineBarrier2(List.CommandBuffer, &DepInfo);
    }

    static void CmdQueueOwnershipTransfer(FCmdListH CL, FTextureH Texture, EQueueType From, EQueueType To, bool bRelease)
    {
        FCommandList& List = ListOf(CL);
        const uint32 FromFamily = List.Device.QueueFamilies[(uint32)From];
        const uint32 ToFamily   = List.Device.QueueFamilies[(uint32)To];
        const FTexture* Tex     = List.Device.Textures.TryGet(Texture);
        if (FromFamily == ToFamily || Tex == nullptr)
        {
            return;
        }

        // The release half carries only the source scope and the acquire half only the destination, as the spec reads them.
        const VkImageMemoryBarrier2 Barrier
        {
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext               = nullptr,
            .srcStageMask        = bRelease ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_2_NONE,
            .srcAccessMask       = bRelease ? VK_ACCESS_2_MEMORY_WRITE_BIT : VK_ACCESS_2_NONE,
            .dstStageMask        = bRelease ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask       = bRelease ? VK_ACCESS_2_NONE : (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT),
            .oldLayout           = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout           = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = FromFamily,
            .dstQueueFamilyIndex = ToFamily,
            .image               = Tex->Image,
            .subresourceRange    = FullSubresourceRange(AspectsForFormat(Tex->Desc.Format)),
        };

        const VkDependencyInfo DepInfo
        {
            .sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers    = &Barrier,
        };
        List.Vk.CmdPipelineBarrier2(List.CommandBuffer, &DepInfo);
    }

    void CmdReleaseTexture(FCmdListH CL, FTextureH Texture, EQueueType ToQueue)
    {
        CmdQueueOwnershipTransfer(CL, Texture, ListOf(CL).Queue, ToQueue, true);
    }

    void CmdAcquireTexture(FCmdListH CL, FTextureH Texture, EQueueType FromQueue)
    {
        CmdQueueOwnershipTransfer(CL, Texture, FromQueue, ListOf(CL).Queue, false);
    }

    EQueueType GetCommandListQueue(FCmdListH CL)
    {
        return ListOf(CL).Queue;
    }

    void CmdBeginRenderPass(FCmdListH CL, const FRenderPassDesc& Desc)
    {
        LUMINA_PROFILE_SCOPE();
        FCommandList& List = ListOf(CL);
        FMemMark Mark;
        const uint32 ColorCount = static_cast<uint32>(Desc.ColorAttachments.Num());
        auto* ColorInfos = Mark.AllocArray<VkRenderingAttachmentInfo>(ColorCount);

        for (uint32 i = 0; i < ColorCount; ++i)
        {
            const FRenderAttachment& Attachment = Desc.ColorAttachments[i];
            const bool bResolve = IsValid(Attachment.ResolveTexture);

            ColorInfos[i].sType                 = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            ColorInfos[i].pNext                 = nullptr;
            ColorInfos[i].imageView             = List.Device.Textures[Attachment.Texture].DefaultImageView;
            ColorInfos[i].imageLayout           = VK_IMAGE_LAYOUT_GENERAL;
            ColorInfos[i].resolveMode           = bResolve ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_NONE;
            ColorInfos[i].resolveImageView      = bResolve ? List.Device.Textures[Attachment.ResolveTexture].DefaultImageView : VK_NULL_HANDLE;
            ColorInfos[i].resolveImageLayout    = bResolve ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
            ColorInfos[i].loadOp                = ToVkLoadOp(Attachment.LoadOp);
            ColorInfos[i].storeOp               = ToVkStoreOp(Attachment.StoreOp);
            ColorInfos[i].clearValue.color      = { { Attachment.Color[0], Attachment.Color[1], Attachment.Color[2], Attachment.Color[3] } };
        }

        const bool bHasDepth = IsValid(Desc.DepthAttachment.Texture);
        VkRenderingAttachmentInfo DepthInfo{};
        if (bHasDepth)
        {
            const bool bResolve = IsValid(Desc.DepthAttachment.ResolveTexture);

            DepthInfo.sType                         = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            DepthInfo.pNext                         = nullptr;
            DepthInfo.imageView                     = List.Device.Textures[Desc.DepthAttachment.Texture].DefaultImageView;
            DepthInfo.imageLayout                   = VK_IMAGE_LAYOUT_GENERAL;
            DepthInfo.resolveMode                   = bResolve ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE;
            DepthInfo.resolveImageView              = bResolve ? List.Device.Textures[Desc.DepthAttachment.ResolveTexture].DefaultImageView : VK_NULL_HANDLE;
            DepthInfo.resolveImageLayout            = bResolve ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
            DepthInfo.loadOp                        = ToVkLoadOp(Desc.DepthAttachment.LoadOp);
            DepthInfo.storeOp                       = ToVkStoreOp(Desc.DepthAttachment.StoreOp);
            DepthInfo.clearValue.depthStencil.depth = Desc.DepthAttachment.Color[0];
        }

        const bool bHasStencil = IsValid(Desc.StencilAttachment.Texture);
        VkRenderingAttachmentInfo StencilInfo{};
        if (bHasStencil)
        {
            StencilInfo.sType                           = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            StencilInfo.pNext                           = nullptr;
            StencilInfo.imageView                       = List.Device.Textures[Desc.StencilAttachment.Texture].DefaultImageView;
            StencilInfo.imageLayout                     = VK_IMAGE_LAYOUT_GENERAL;
            StencilInfo.resolveMode                     = VK_RESOLVE_MODE_NONE;
            StencilInfo.loadOp                          = ToVkLoadOp(Desc.StencilAttachment.LoadOp);
            StencilInfo.storeOp                         = ToVkStoreOp(Desc.StencilAttachment.StoreOp);
            StencilInfo.clearValue.depthStencil.stencil = static_cast<uint32>(Desc.StencilAttachment.Color[0]);
        }

        VkRenderingInfo RenderingInfo
        {
            .sType                  = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .pNext                  = nullptr,
            .flags                  = 0,
            .renderArea             = { { 0, 0 }, { Desc.RenderArea.x, Desc.RenderArea.y } },
            .layerCount             = 1,
            .viewMask               = 0,
            .colorAttachmentCount   = ColorCount,
            .pColorAttachments      = ColorInfos,
            .pDepthAttachment       = bHasDepth ? &DepthInfo : nullptr,
            .pStencilAttachment     = bHasStencil ? &StencilInfo : nullptr,
        };

        List.Vk.CmdBeginRendering(List.CommandBuffer, &RenderingInfo);

        VkViewport Viewport
        {
            .x          = 0.0f,
            .y          = 0.0f,
            .width      = static_cast<float>(Desc.RenderArea.x),
            .height     = static_cast<float>(Desc.RenderArea.y),
            .minDepth   = 0.0f,
            .maxDepth   = 1.0f,
        };

        VkRect2D Scissor { { 0, 0 }, { Desc.RenderArea.x, Desc.RenderArea.y } };

        SetViewport(List, Viewport);
        SetScissor(List, Scissor);
    }

    void CmdEndRenderPass(FCmdListH CL)
    {
        FCommandList& List = ListOf(CL);
        List.Vk.CmdEndRendering(List.CommandBuffer);
    }

    static bool IsSameStencil(const FStencil& A, const FStencil& B)
    {
        return A.Test == B.Test && A.FailOp == B.FailOp && A.PassOp == B.PassOp && A.DepthFailOp == B.DepthFailOp && A.Reference == B.Reference;
    }

    static bool UsesStencil(const FStencil& Face)
    {
        return Face.Test != EOp::Always || Face.FailOp != EStencilOp::Keep || Face.PassOp != EStencilOp::Keep || Face.DepthFailOp != EStencilOp::Keep;
    }

    static bool UsesStencil(const FDepthStencilDesc& State)
    {
        return UsesStencil(State.StencilFront) || UsesStencil(State.StencilBack);
    }

    static void SetStencilFace(FCommandList& List, VkStencilFaceFlagBits Face, const FStencil& Stencil)
    {
        List.Vk.CmdSetStencilOp(List, Face, ToVkStencilOp(Stencil.FailOp), ToVkStencilOp(Stencil.PassOp),
                                ToVkStencilOp(Stencil.DepthFailOp), ToVkCompareOp(Stencil.Test));
        List.Vk.CmdSetStencilReference(List, Face, Stencil.Reference);
    }

    void CmdSetDepthStencil(FCmdListH CL, const FDepthStencilDesc& State)
    {
        FCommandList& List = ListOf(CL);
        const FDepthStencilDesc Old = List.Bound.DepthStencil;
        const bool bFirst = !List.Bound.bDepthStencilSet;
        List.Bound.DepthStencil     = State;
        List.Bound.bDepthStencilSet = true;

        if (bFirst || Old.DepthMode != State.DepthMode)
        {
            List.Vk.CmdSetDepthWriteEnable(List, EnumHasAnyFlags(State.DepthMode, EDepthFlags::Write));
            List.Vk.CmdSetDepthTestEnable(List, EnumHasAnyFlags(State.DepthMode, EDepthFlags::Read));
        }
        if (bFirst || Old.DepthTest != State.DepthTest)
        {
            List.Vk.CmdSetDepthCompareOp(List, ToVkCompareOp(State.DepthTest));
        }
        if (bFirst || Old.DepthBias != State.DepthBias || Old.DepthBiasSlopeFactor != State.DepthBiasSlopeFactor || Old.DepthBiasClamp != State.DepthBiasClamp)
        {
            List.Vk.CmdSetDepthBias(List, State.DepthBias, State.DepthBiasClamp, State.DepthBiasSlopeFactor);
        }

        const bool bStencil = UsesStencil(State);
        if (bFirst || UsesStencil(Old) != bStencil)
        {
            List.Vk.CmdSetStencilTestEnable(List, bStencil);
        }
        // The rest of the stencil state is read only while the test is on, and turning it on always differs from the state that had it off.
        const bool bSameStencil = !bFirst && IsSameStencil(Old.StencilFront, State.StencilFront) && IsSameStencil(Old.StencilBack, State.StencilBack)
            && Old.StencilReadMask == State.StencilReadMask && Old.StencilWriteMask == State.StencilWriteMask;
        if (bStencil && !bSameStencil)
        {
            SetStencilFace(List, VK_STENCIL_FACE_FRONT_BIT, State.StencilFront);
            SetStencilFace(List, VK_STENCIL_FACE_BACK_BIT, State.StencilBack);
            List.Vk.CmdSetStencilWriteMask(List, VK_STENCIL_FACE_FRONT_AND_BACK, State.StencilWriteMask);
            List.Vk.CmdSetStencilCompareMask(List, VK_STENCIL_FACE_FRONT_AND_BACK, State.StencilReadMask);
        }
    }

    void CmdSetFrontFace(FCmdListH CL, EFrontFace Front)
    {
        FCommandList& List = ListOf(CL);
        const VkFrontFace Wanted = ToVkFrontFace(Front);
        if (List.Bound.FrontFace != Wanted)
        {
            List.Bound.FrontFace = Wanted;
            List.Vk.CmdSetFrontFace(List, Wanted);
        }
    }

    void CmdSetCullMode(FCmdListH CL, ECullMode Mode)
    {
        FCommandList& List = ListOf(CL);
        const VkCullModeFlags Wanted = ToVkCullModeFlags(Mode);
        if (List.Bound.CullMode != Wanted)
        {
            List.Bound.CullMode = Wanted;
            List.Vk.CmdSetCullMode(List, Wanted);
        }
    }

    void CmdSetLineWidth(FCmdListH CL, float Width)
    {
        FCommandList& List = ListOf(CL);
        if (List.Bound.LineWidth != Width)
        {
            List.Bound.LineWidth = Width;
            List.Vk.CmdSetLineWidth(List, Width);
        }
    }

    static constexpr uint32 kSharedRootsOffset = sizeof(GPUPtr);

    // Runs with the first pipeline of a list, and with the first one after an SDK has recorded into it.
    static void BindRoot(FCommandList& List)
    {
        const uint32 Copy = List.Device.CurrentRetireSlot.load(std::memory_order_acquire) % kFramesInFlight;
        const VkDescriptorSet Heap = List.Device.TextureHeap.DescriptorSets[Copy];
        if (List.Queue == EQueueType::Graphics)
        {
            List.Vk.CmdBindDescriptorSets(List, VK_PIPELINE_BIND_POINT_GRAPHICS, List.Layout, 0, 1, &Heap, 0, nullptr);
        }
        List.Vk.CmdBindDescriptorSets(List, VK_PIPELINE_BIND_POINT_COMPUTE, List.Layout, 0, 1, &Heap, 0, nullptr);
        List.Vk.CmdPushConstants(List, List.Layout, VK_SHADER_STAGE_ALL, kSharedRootsOffset, sizeof(List.SharedRoots), List.SharedRoots);
        List.Bound.bRootSet = true;
    }

    void CmdSetSharedRoots(FCmdListH CL, TSpan<const GPUPtr> Roots)
    {
        FCommandList& List = ListOf(CL);
        ASSERT((uint32)Roots.Num() == kNumSharedRoots, "The root holds exactly kNumSharedRoots shared pointers.");
        for (uint32 i = 0; i < kNumSharedRoots; ++i)
        {
            DEBUG_ASSERT(IsRootAligned(Roots[i]), "Shared root pointers must sit on a 16-byte boundary.");
            List.SharedRoots[i] = Roots[i];
        }
        if (List.Bound.bRootSet)
        {
            List.Vk.CmdPushConstants(List, List.Layout, VK_SHADER_STAGE_ALL, kSharedRootsOffset, sizeof(List.SharedRoots), List.SharedRoots);
        }
    }

    void CmdSetPipeline(FCmdListH CL, FPipelineH Pipeline)
    {
        FCommandList& List = ListOf(CL);
        const FPipeline Wanted = IsValid(Pipeline) ? List.Device.Pipelines[Pipeline] : FPipeline{};
        if (Wanted.Pipeline == VK_NULL_HANDLE)
        {
            // The bind point of a pipeline that never built is unknown, and running the last one with this pass's arguments loses the device.
            List.Bound.GraphicsPipeline = VK_NULL_HANDLE;
            List.Bound.ComputePipeline  = VK_NULL_HANDLE;
            return;
        }

        VkPipeline& Bound = Wanted.BindPoint == VK_PIPELINE_BIND_POINT_COMPUTE ? List.Bound.ComputePipeline : List.Bound.GraphicsPipeline;
        if (Bound != Wanted.Pipeline)
        {
            if (!List.Bound.bRootSet)
            {
                BindRoot(List);
            }
            List.Vk.CmdBindPipeline(List, Wanted.BindPoint, Wanted.Pipeline);
            Bound = Wanted.Pipeline;
        }
    }

    void CmdSetScissor(FCmdListH CL, const FRect& Rect)
    {
        SetScissor(ListOf(CL), ScissorOf(Rect));
    }

    void CmdSetViewport(FCmdListH CL, const FRect& Rect)
    {
        SetViewport(ListOf(CL), ViewportOf(Rect));
    }

    void CmdSetViewportArray(FCmdListH CL, TSpan<const FRect> Rects)
    {
        FCommandList& List = ListOf(CL);
        constexpr uint32 kMaxViewportArray = 16;
        const uint32 Count = (uint32)Rects.Num();
        ASSERT(Count > 0u && Count <= Math::Min(kMaxViewportArray, List.Device.Properties.limits.maxViewports));

        VkViewport Viewports[kMaxViewportArray];
        VkRect2D   Scissors[kMaxViewportArray];
        for (uint32 i = 0; i < Count; ++i)
        {
            Viewports[i] = ViewportOf(Rects[i]);
            Scissors[i]  = ScissorOf(Rects[i]);
        }

        List.Bound.Viewport = FBoundState{}.Viewport;
        List.Bound.Scissor  = FBoundState{}.Scissor;
        List.Vk.CmdSetViewportWithCount(List, Count, Viewports);
        List.Vk.CmdSetScissorWithCount(List, Count, Scissors);
    }

    static void PushArgs(FCommandList& List, GPUPtr Args)
    {
        DEBUG_ASSERT(IsRootAligned(Args), "Pass args must sit on a 16-byte boundary; stage them with CopyTransient or AllocTransient.");
        if (Args != 0)
        {
            List.Vk.CmdPushConstants(List, List.Layout, VK_SHADER_STAGE_ALL, 0, sizeof(Args), &Args);
        }
    }

    // False when no graphics pipeline is bound, which skips the draw.
    static bool BeginDraw(FCommandList& List, GPUPtr Args)
    {
        if (List.Bound.GraphicsPipeline == VK_NULL_HANDLE)
        {
            return false;
        }
#if !defined(LE_SHIPPING)
        ++List.NumDraws;
#endif
        PushArgs(List, Args);
        return true;
    }

    static bool BeginDispatch(FCommandList& List, GPUPtr Args)
    {
        if (List.Bound.ComputePipeline == VK_NULL_HANDLE)
        {
            return false;
        }
#if !defined(LE_SHIPPING)
        ++List.NumDispatches;
#endif
        PushArgs(List, Args);
        return true;
    }

    static void BindIndices(FCommandList& List, FGPURange Indices, EIndexType Type)
    {
        DEBUG_ASSERT(Indices, "An indexed draw needs a non-empty index range.");
        const VkIndexType Wanted = ToVkIndexType(Type);
        if (Indices.Address == List.Bound.Indices.Address && Indices.Size == List.Bound.Indices.Size && Wanted == List.Bound.IndexType)
        {
            return;
        }
        List.Bound.Indices   = Indices;
        List.Bound.IndexType = Wanted;

        const VkBindIndexBuffer3InfoKHR Info
        {
            .sType        = VK_STRUCTURE_TYPE_BIND_INDEX_BUFFER_3_INFO_KHR,
            .addressRange = AddressRange(Indices),
            .addressFlags = kEngineAddressFlags,
            .indexType    = Wanted,
        };
        List.Vk.CmdBindIndexBuffer3KHR(List, &Info);
    }

    static VkDrawIndirect2InfoKHR IndirectInfo(FGPURange Arguments, uint32 DrawCount, uint32 Stride)
    {
        return
        {
            .sType        = VK_STRUCTURE_TYPE_DRAW_INDIRECT_2_INFO_KHR,
            .addressRange = StridedRange(Arguments, DrawCount, Stride),
            .addressFlags = kEngineAddressFlags,
            .drawCount    = DrawCount,
        };
    }

    static VkDrawIndirectCount2InfoKHR IndirectCountInfo(FGPURange Arguments, FGPURange Count, uint32 MaxDrawCount, uint32 Stride)
    {
        DEBUG_ASSERT(sizeof(uint32) <= Count.Size, "Indirect count draw reads past its count range.");
        return
        {
            .sType             = VK_STRUCTURE_TYPE_DRAW_INDIRECT_COUNT_2_INFO_KHR,
            .addressRange      = StridedRange(Arguments, MaxDrawCount, Stride),
            .addressFlags      = kEngineAddressFlags,
            .countAddressRange = AddressRange({ Count.Address, sizeof(uint32) }),
            .countAddressFlags = kEngineAddressFlags,
            .maxDrawCount      = MaxDrawCount,
        };
    }

    void CmdDispatch(FCmdListH CL, GPUPtr Args, uint32 GroupX, uint32 GroupY, uint32 GroupZ)
    {
        if (FCommandList& List = ListOf(CL); BeginDispatch(List, Args))
        {
            List.Vk.CmdDispatch(List, GroupX, GroupY, GroupZ);
        }
    }

    void CmdDispatchIndirect(FCmdListH CL, GPUPtr Args, FGPURange Arguments)
    {
        DEBUG_ASSERT(sizeof(FDispatchIndirectArguments) <= Arguments.Size, "Indirect dispatch reads past its argument range.");
        if (FCommandList& List = ListOf(CL); BeginDispatch(List, Args))
        {
            const VkDispatchIndirect2InfoKHR Info
            {
                .sType        = VK_STRUCTURE_TYPE_DISPATCH_INDIRECT_2_INFO_KHR,
                .addressRange = AddressRange({ Arguments.Address, sizeof(FDispatchIndirectArguments) }),
                .addressFlags = kEngineAddressFlags,
            };
            List.Vk.CmdDispatchIndirect2KHR(List, &Info);
        }
    }

    void CmdDraw(FCmdListH CL, GPUPtr Args, uint32 VertexCount, uint32 InstanceCount, uint32 FirstVertex, uint32 FirstInstance)
    {
        if (FCommandList& List = ListOf(CL); BeginDraw(List, Args))
        {
            List.Vk.CmdDraw(List, VertexCount, InstanceCount, FirstVertex, FirstInstance);
        }
    }

    void CmdDrawIndirect(FCmdListH CL, GPUPtr Args, FGPURange Arguments, uint32 DrawCount, uint32 Stride)
    {
        if (FCommandList& List = ListOf(CL); BeginDraw(List, Args))
        {
            const VkDrawIndirect2InfoKHR Info = IndirectInfo(Arguments, DrawCount, Stride);
            List.Vk.CmdDrawIndirect2KHR(List, &Info);
        }
    }

    void CmdDrawIndirectCount(FCmdListH CL, GPUPtr Args, FGPURange Arguments, FGPURange Count, uint32 MaxDrawCount, uint32 Stride)
    {
        if (FCommandList& List = ListOf(CL); BeginDraw(List, Args))
        {
            const VkDrawIndirectCount2InfoKHR Info = IndirectCountInfo(Arguments, Count, MaxDrawCount, Stride);
            List.Vk.CmdDrawIndirectCount2KHR(List, &Info);
        }
    }

    void CmdDrawIndexed(FCmdListH CL, GPUPtr Args, FGPURange Indices, uint32 IndexCount, uint32 InstanceCount, uint32 FirstIndex,
                        int32 VertexOffset, uint32 FirstInstance, EIndexType Type)
    {
        if (FCommandList& List = ListOf(CL); BeginDraw(List, Args))
        {
            BindIndices(List, Indices, Type);
            List.Vk.CmdDrawIndexed(List, IndexCount, InstanceCount, FirstIndex, VertexOffset, FirstInstance);
        }
    }

    void CmdDrawIndexedIndirect(FCmdListH CL, GPUPtr Args, FGPURange Indices, FGPURange Arguments, uint32 DrawCount, uint32 Stride, EIndexType Type)
    {
        if (FCommandList& List = ListOf(CL); BeginDraw(List, Args))
        {
            BindIndices(List, Indices, Type);
            const VkDrawIndirect2InfoKHR Info = IndirectInfo(Arguments, DrawCount, Stride);
            List.Vk.CmdDrawIndexedIndirect2KHR(List, &Info);
        }
    }

    void CmdDrawMeshTasks(FCmdListH CL, GPUPtr Args, uint32 GroupX, uint32 GroupY, uint32 GroupZ)
    {
        if (FCommandList& List = ListOf(CL); BeginDraw(List, Args))
        {
            List.Vk.CmdDrawMeshTasksEXT(List, GroupX, GroupY, GroupZ);
        }
    }

    void CmdDrawMeshTasksIndirect(FCmdListH CL, GPUPtr Args, FGPURange Arguments, uint32 DrawCount, uint32 Stride)
    {
        if (FCommandList& List = ListOf(CL); BeginDraw(List, Args))
        {
            const VkDrawIndirect2InfoKHR Info = IndirectInfo(Arguments, DrawCount, Stride);
            List.Vk.CmdDrawMeshTasksIndirect2EXT(List, &Info);
        }
    }

    void CmdDrawMeshTasksIndirectCount(FCmdListH CL, GPUPtr Args, FGPURange Arguments, FGPURange Count, uint32 MaxDrawCount, uint32 Stride)
    {
        if (FCommandList& List = ListOf(CL); BeginDraw(List, Args))
        {
            const VkDrawIndirectCount2InfoKHR Info = IndirectCountInfo(Arguments, Count, MaxDrawCount, Stride);
            List.Vk.CmdDrawMeshTasksIndirectCount2EXT(List, &Info);
        }
    }
}
