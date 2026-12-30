#include "RuntimePCH.h"
#include "VulkanDevice.h"
#include "Renderer/RHIDiagnostics.h"

#include "Containers/StringFormat.h"
#include "Core/CommandLine/CommandLine.h"
#include "Log/Log.h"
#include "Memory/Allocators/Allocator.h"
#include "Memory/Memcpy.h"
#include "Memory/MemoryTracking.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"

namespace Lumina::RHI
{
    static constexpr uint32 SpecializationConstantSize(ESpecializationConstantType Type)
    {
        switch (Type)
        {
            case ESpecializationConstantType::UInt8:
            case ESpecializationConstantType::Int8:
            case ESpecializationConstantType::Boolean: return 1;
            case ESpecializationConstantType::UInt16:
            case ESpecializationConstantType::Int16:   return 2;
            case ESpecializationConstantType::UInt32:
            case ESpecializationConstantType::Int32:
            case ESpecializationConstantType::Float32: return 4;
        }
        return 4;
    }

    static VkSpecializationInfo ConstructSpecializationInfo(FMemMark& Mem, TSpan<const FSpecializationConstant> Constants)
    {
        if (Constants.IsEmpty())
        {
            return VkSpecializationInfo{ .mapEntryCount = 0, .pMapEntries = nullptr, .dataSize = 0, .pData = nullptr };
        }

        uint32 TotalSize = 0;
        for (const FSpecializationConstant& Constant : Constants)
        {
            TotalSize += SpecializationConstantSize(Constant.Type);
        }

        auto* Entries = Mem.AllocArray<VkSpecializationMapEntry>(Constants.Num());
        auto* Data    = static_cast<std::byte*>(Mem.Allocate(TotalSize, 16));

        uint32 Offset = 0;
        for (int32 i = 0; i < Constants.Num(); ++i)
        {
            const FSpecializationConstant& Constant = Constants[i];
            const uint32 Size = SpecializationConstantSize(Constant.Type);

            Memory::Memcpy(Data + Offset, &Constant.AsInt, Size);

            Entries[i].constantID = Constant.ConstantID;
            Entries[i].offset     = Offset;
            Entries[i].size       = Size;

            Offset += Size;
        }

        return VkSpecializationInfo
        {
            .mapEntryCount = static_cast<uint32>(Constants.Num()),
            .pMapEntries   = Entries,
            .dataSize      = TotalSize,
            .pData         = Data
        };
    }

    static VkPipelineCreateFlags PipelineCreateFlags();

    // A cache file is only handed to the driver when this exact driver and device wrote it.
    static bool IsPipelineCacheCompatible(const TVector<uint8>& Data)
    {
        if (static_cast<size_t>(Data.Num()) < sizeof(VkPipelineCacheHeaderVersionOne))
        {
            return false;
        }
        VkPipelineCacheHeaderVersionOne Header;
        Memory::Memcpy(&Header, Data.GetData(), sizeof(Header));
        const VkPhysicalDeviceProperties& Props = GetDevice()->Properties;
        return Header.headerSize >= sizeof(Header)
            && Header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE
            && Header.vendorID == Props.vendorID
            && Header.deviceID == Props.deviceID
            && Memory::Memcmp(Header.pipelineCacheUUID, Props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
    }

    constexpr size_t kMaxPipelineCacheBytes = size_t(256) << 20;

    void ReadPipelineCache(const FString& Path, TVector<uint8>& Data)
    {
        const FStringView PathView(*Path, Path.Len());
        if (Path.IsEmpty() || !Paths::Exists(PathView) || !FileHelper::LoadFileToArray(Data, PathView))
        {
            Data.Reset();
        }
    }

    void CreatePipelineCache(const FString& Path, TVector<uint8>& Data)
    {
        GetDevice()->PipelineCachePath = Path;

        if (!Data.IsEmpty() && !IsPipelineCacheCompatible(Data))
        {
            LOG_INFO("RHI: the pipeline cache at {} was written by another driver or GPU and is ignored.", Path);
            Data.Reset();
        }

        // The driver never drops an entry, so every shader change grows the file and each save rewrites all of it.
        if ((size_t)Data.Num() > kMaxPipelineCacheBytes)
        {
            LOG_INFO("RHI: the pipeline cache at {} reached {} MiB and starts over, keeping only what this run builds.", Path, (uint32)(Data.Num() >> 20));
            Data.Reset();
        }

        const VkPipelineCacheCreateInfo Info
        {
            .sType           = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
            .pNext           = nullptr,
            .flags           = 0,
            .initialDataSize = static_cast<size_t>(Data.Num()),
            .pInitialData    = Data.IsEmpty() ? nullptr : Data.GetData(),
        };
        if (Vk().CreatePipelineCache(*GetDevice(), &Info, Vulkan::HostAllocator(), &GetDevice()->PipelineCache) != VK_SUCCESS)
        {
            // Pipelines still build without one, only slower on the next launch.
            GetDevice()->PipelineCache = VK_NULL_HANDLE;
            LOG_WARN("RHI: could not create a pipeline cache; pipelines will not persist between runs.");
            return;
        }
        GetDevice()->PipelineCacheFileBytes = Info.initialDataSize;
        LOG_INFO("RHI: pipeline cache {} ({} KiB).", Data.IsEmpty() ? "started empty" : "loaded", (uint32)(Data.Num() / 1024));
    }

    void Internal::DestroyNow(FPipelineH Pipeline)
    {
        if (GetDevice() != nullptr)
        {
            GetDevice()->Pipelines.Erase(Pipeline);
        }
    }

    namespace
    {
        constexpr uint32 SpvOpExtInstImport = 11u;
        constexpr uint32 SpvOpExtInst       = 12u;
        constexpr uint32 SpvHeaderWords     = 5u;
        constexpr uint32 NvidiaVendorId     = 0x10DEu;

        bool IsShaderDebugInfoImport(const uint32* Instruction, uint32 WordCount)
        {
            constexpr FStringView Name = "NonSemantic.Shader.DebugInfo.100";
            const char* Literal = reinterpret_cast<const char*>(Instruction + 2);
            const size_t MaxBytes = (WordCount - 2u) * sizeof(uint32);
            return MaxBytes > Name.Len() && FStringView(Literal, Name.Len()) == Name && Literal[Name.Len()] == '\0';
        }

        // Instructions that name or decorate another id, and must go with it when that id is removed.
        bool TargetsAnotherId(uint32 Opcode)
        {
            constexpr uint32 Targeting[] = { 5u, 6u, 71u, 72u, 332u, 5632u, 5633u };
            for (const uint32 Op : Targeting)
            {
                if (Op == Opcode)
                {
                    return true;
                }
            }
            return false;
        }

        // Drops NonSemantic.Shader.DebugInfo, which AMD's pipeline compiler has crashed on while only Aftermath on NVIDIA reads it.
        bool StripShaderDebugInfo(TSpan<const uint32> Words, TVector<uint32>& Out)
        {
            // -stripshaderdebug forces it on any GPU, so the path can be exercised where it would otherwise be skipped.
            static const bool bForced = Global::GCommandLine != nullptr && Global::GCommandLine->Has("stripshaderdebug");
            if (static_cast<uint32>(Words.Num()) <= SpvHeaderWords || (GetDevice()->Properties.vendorID == NvidiaVendorId && !bForced))
            {
                return false;
            }

            // Imports precede every use, so one pass can mark both the sets and the ids their instructions define.
            const uint32 Bound = Words[3];
            TVector<uint8> DebugSet(Bound, 0u);
            TVector<uint8> Removed(Bound, 0u);
            bool bFound = false;
            for (int32 At = SpvHeaderWords; At < Words.Num();)
            {
                const uint32 WordCount = Words[At] >> 16;
                const uint32 Opcode    = Words[At] & 0xFFFFu;
                if (WordCount == 0u || At + WordCount > static_cast<unsigned int>(Words.Num()))
                {
                    return false;
                }
                if (Opcode == SpvOpExtInstImport && WordCount > 2u && Words[At + 1] < Bound && IsShaderDebugInfoImport(&Words[At], WordCount))
                {
                    DebugSet[Words[At + 1]] = 1u;
                    bFound = true;
                }
                else if (Opcode == SpvOpExtInst && WordCount > 3u && Words[At + 3] < Bound && DebugSet[Words[At + 3]] && Words[At + 2] < Bound)
                {
                    Removed[Words[At + 2]] = 1u;
                }
                At += WordCount;
            }
            if (!bFound)
            {
                return false;
            }

            Out.Reset();
            Out.Reserve(Words.Num());
            Out.Append(Words.begin(), Words.begin() + SpvHeaderWords);
            for (int32 At = SpvHeaderWords; At < Words.Num();)
            {
                const uint32 WordCount = Words[At] >> 16;
                const uint32 Opcode    = Words[At] & 0xFFFFu;
                const uint32 First     = WordCount > 1u ? Words[At + 1] : 0u;
                const bool bDebugImport = Opcode == SpvOpExtInstImport && First < Bound && DebugSet[First];
                const bool bDebugInst   = Opcode == SpvOpExtInst && WordCount > 3u && Words[At + 3] < Bound && DebugSet[Words[At + 3]];
                const bool bOrphanName  = TargetsAnotherId(Opcode) && First < Bound && Removed[First];
                if (!bDebugImport && !bDebugInst && !bOrphanName)
                {
                    Out.Append(Words.begin() + At, Words.begin() + At + WordCount);
                }
                At += WordCount;
            }
            return true;
        }

        // Drivers trust SPIR-V, so a stream that is not even well framed is refused before it can crash one.
        bool IsWellFramedSpirv(TSpan<const uint32> Words)
        {
            constexpr uint32 SpvMagic   = 0x07230203u;
            constexpr uint32 MaxIdBound = 1u << 22;
            if (static_cast<uint32>(Words.Num()) <= SpvHeaderWords || Words[0] != SpvMagic || Words[3] == 0u || Words[3] > MaxIdBound)
            {
                return false;
            }
            for (int32 At = SpvHeaderWords; At < Words.Num();)
            {
                const uint32 WordCount = Words[At] >> 16;
                if (WordCount == 0u || At + WordCount > static_cast<unsigned int>(Words.Num()))
                {
                    return false;
                }
                At += WordCount;
            }
            return true;
        }

        VkShaderModule CreateShaderModule(const FShaderSource& Shader)
        {
            const TSpan<const uint32> Words(reinterpret_cast<const uint32*>(Shader.Source.GetData()), Shader.Source.Num() / sizeof(uint32));
            if (Shader.Source.Num() % sizeof(uint32) != 0 || !IsWellFramedSpirv(Words))
            {
                LOG_ERROR("Shader '{}' is not valid SPIR-V ({} bytes), so no pipeline is built from it", Shader.DebugName, Shader.Source.Num());
                return VK_NULL_HANDLE;
            }
            TVector<uint32> Stripped;
            const bool bStripped = StripShaderDebugInfo(Words, Stripped);

            VkShaderModuleCreateInfo Info
            {
                .sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                .pNext    = nullptr,
                .flags    = 0,
                .codeSize = bStripped ? Stripped.Num() * sizeof(uint32) : Shader.Source.Num(),
                .pCode    = bStripped ? Stripped.GetData() : Words.GetData(),
            };

            VkShaderModule Module = VK_NULL_HANDLE;
            VK_CHECK(Vk().CreateShaderModule(*GetDevice(), &Info, Vulkan::HostAllocator(), &Module));
            return Module;
        }
    }

    static FStringView ShaderLabel(const FShaderSource& Shader)
    {
        if (Shader.Source.IsEmpty())
        {
            return "<none>";
        }
        return Shader.DebugName.IsEmpty() ? FStringView("<unnamed>") : Shader.DebugName;
    }

    // Everything but the stages and input assembly is shared by vertex and mesh pipelines, the rest being dynamic state.
    static VkPipeline CreateRasterPipeline(FMemMark& Mark, const FRasterDesc& Desc, const VkPipelineShaderStageCreateInfo* Stages, uint32 StageCount,
                                           const VkPipelineVertexInputStateCreateInfo* VertexInput, const VkPipelineInputAssemblyStateCreateInfo* InputAssembly)
    {
        VkFormat DepthAttachmentFormat   = ConvertFormat(Desc.DepthFormat);
        VkFormat StencilAttachmentFormat = ConvertFormat(Desc.StencilFormat);

        const uint32 ColorTargetCount = static_cast<uint32>(Desc.ColorTargets.Num());

        auto* ColorBlendAttachments  = Mark.AllocArray<VkPipelineColorBlendAttachmentState>(ColorTargetCount);
        auto* ColorAttachmentFormats = Mark.AllocArray<VkFormat>(ColorTargetCount);

        for (uint32 i = 0; i < ColorTargetCount; ++i)
        {
            const FBlendDesc& Blend = Desc.ColorTargets[i].Blend;

            ColorBlendAttachments[i].blendEnable         = Blend.bBlendEnable;
            ColorBlendAttachments[i].srcColorBlendFactor = ToVkBlendFactor(Blend.SrcColorFactor);
            ColorBlendAttachments[i].dstColorBlendFactor = ToVkBlendFactor(Blend.DstColorFactor);
            ColorBlendAttachments[i].colorBlendOp        = ToVkBlendOp(Blend.ColorOp);
            ColorBlendAttachments[i].srcAlphaBlendFactor = ToVkBlendFactor(Blend.SrcAlphaFactor);
            ColorBlendAttachments[i].dstAlphaBlendFactor = ToVkBlendFactor(Blend.DstAlphaFactor);
            ColorBlendAttachments[i].alphaBlendOp        = ToVkBlendOp(Blend.AlphaOp);
            ColorBlendAttachments[i].colorWriteMask      = static_cast<VkColorComponentFlags>(Blend.ColorWriteMask & 0xF);

            ColorAttachmentFormats[i] = ConvertFormat(Desc.ColorTargets[i].Format);
        }

        VkPipelineColorBlendStateCreateInfo ColorBlendStates
        {
            .sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .pNext           = nullptr,
            .flags           = 0,
            .logicOpEnable   = false,
            .logicOp         = VK_LOGIC_OP_NO_OP,
            .attachmentCount = ColorTargetCount,
            .pAttachments    = ColorBlendAttachments,
            .blendConstants  = {1.f, 1.f, 1.f, 1.f},
        };

        VkPipelineRasterizationStateCreateInfo RasterState
        {
            .sType                   = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .pNext                   = nullptr,
            .flags                   = 0,
            .depthClampEnable        = false,
            .rasterizerDiscardEnable = false,
            .polygonMode             = Desc.bWireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL,
            .cullMode                = VK_CULL_MODE_BACK_BIT,
            .frontFace               = VK_FRONT_FACE_CLOCKWISE,
            .depthBiasEnable         = true,
            .depthBiasConstantFactor = 0,
            .depthBiasClamp          = 0,
            .depthBiasSlopeFactor    = 0,
            .lineWidth               = 1.0f,
        };

        const VkSampleCountFlagBits SampleCount = static_cast<VkSampleCountFlagBits>(Desc.SampleCount == 0 ? 1 : Desc.SampleCount);

        VkPipelineMultisampleStateCreateInfo MultiSampleState
        {
            .sType                 = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .pNext                 = nullptr,
            .flags                 = 0,
            .rasterizationSamples  = SampleCount,
            .sampleShadingEnable   = false,
            .minSampleShading      = 1.0f,
            .pSampleMask           = nullptr,
            .alphaToCoverageEnable = Desc.bAlphaToCoverage,
            .alphaToOneEnable      = false,
        };

        VkPipelineDepthStencilStateCreateInfo DepthStencilState
        {
            .sType                 = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .pNext                 = nullptr,
            .flags                 = 0,
            .depthTestEnable       = VK_FALSE,
            .depthWriteEnable      = VK_FALSE,
            .depthCompareOp        = VK_COMPARE_OP_ALWAYS,
            .depthBoundsTestEnable = VK_FALSE,
            .stencilTestEnable     = VK_FALSE,
            .minDepthBounds        = 0.0f,
            .maxDepthBounds        = 1.0f,
        };

        VkDynamicState DynamicState[] =
        {
            VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
            VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
            VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
            VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
            VK_DYNAMIC_STATE_STENCIL_OP,
            VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
            VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
            VK_DYNAMIC_STATE_STENCIL_REFERENCE,
            VK_DYNAMIC_STATE_CULL_MODE,
            VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
            VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
            VK_DYNAMIC_STATE_DEPTH_BIAS,
            VK_DYNAMIC_STATE_LINE_WIDTH,
        };

        VkPipelineViewportStateCreateInfo ViewportState
        {
            .sType          = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .pNext          = nullptr,
            .flags          = 0,
            .viewportCount  = 0,
            .pViewports     = nullptr,
            .scissorCount   = 0,
            .pScissors      = nullptr
        };

        VkPipelineDynamicStateCreateInfo DynamicStateInfo
        {
            .sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .pNext             = nullptr,
            .flags             = 0,
            .dynamicStateCount = std::size(DynamicState),
            .pDynamicStates    = DynamicState,
        };

        VkPipelineRenderingCreateInfo PipelineCreate
        {
            .sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .pNext                   = nullptr,
            .viewMask                = 0,
            .colorAttachmentCount    = ColorTargetCount,
            .pColorAttachmentFormats = ColorAttachmentFormats,
            .depthAttachmentFormat   = DepthAttachmentFormat,
            .stencilAttachmentFormat = StencilAttachmentFormat,
        };

        VkGraphicsPipelineCreateInfo CreateInfo
        {
            .sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext               = &PipelineCreate,
            .flags               = PipelineCreateFlags(),
            .stageCount          = StageCount,
            .pStages             = Stages,
            .pVertexInputState   = VertexInput,
            .pInputAssemblyState = InputAssembly,
            .pTessellationState  = nullptr,
            .pViewportState      = &ViewportState,
            .pRasterizationState = &RasterState,
            .pMultisampleState   = &MultiSampleState,
            .pDepthStencilState  = &DepthStencilState,
            .pColorBlendState    = &ColorBlendStates,
            .pDynamicState       = &DynamicStateInfo,
            .layout              = GetDevice()->PipelineLayout,
            .renderPass          = VK_NULL_HANDLE,
            .subpass             = 0,
            .basePipelineHandle  = VK_NULL_HANDLE,
            .basePipelineIndex   = 0,
        };

        VkPipeline VulkanPipeline = VK_NULL_HANDLE;
        VK_CHECK(Vk().CreateGraphicsPipelines(*GetDevice(), GetDevice()->PipelineCache, 1, &CreateInfo, Vulkan::HostAllocator(), &VulkanPipeline));
        NameObject(VK_OBJECT_TYPE_PIPELINE, (uint64)VulkanPipeline, Desc.DebugName);
        return VulkanPipeline;
    }

    FPipelineH CreateGraphicsPipeline(const FShaderSource& Vertex, const FShaderSource& Fragment, const FRasterDesc& Desc, TSpan<const FSpecializationConstant> Constants)
    {
        if (GetDevice() == nullptr)
        {
            return {};
        }
        LUMINA_MEMORY_SCOPE("RHI");
        // Logged before the driver compiles, so a crash inside the driver still names the shader.
        LOG_TRACE("Creating graphics pipeline for '{}' + '{}'.", ShaderLabel(Vertex), ShaderLabel(Fragment));
        VkShaderModule VertModule = CreateShaderModule(Vertex);

        // Fragment stage is optional.
        VkShaderModule FragModule = VK_NULL_HANDLE;
        if (!Fragment.Source.IsEmpty())
        {
            FragModule = CreateShaderModule(Fragment);
        }

        if (VertModule == VK_NULL_HANDLE || (!Fragment.Source.IsEmpty() && FragModule == VK_NULL_HANDLE))
        {
            Vk().DestroyShaderModule(*GetDevice(), VertModule, Vulkan::HostAllocator());
            Vk().DestroyShaderModule(*GetDevice(), FragModule, Vulkan::HostAllocator());
            return {};
        }

        FMemMark Mark;
        const VkSpecializationInfo SpecializationInfo = ConstructSpecializationInfo(Mark, Constants);

        VkPipelineShaderStageCreateInfo Stages[] =
        {
            VkPipelineShaderStageCreateInfo
            {
                .sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .pNext               = nullptr,
                .flags               = 0,
                .stage               = VK_SHADER_STAGE_VERTEX_BIT,
                .module              = VertModule,
                .pName               = "main",
                .pSpecializationInfo = &SpecializationInfo,
            },
            VkPipelineShaderStageCreateInfo
            {
                .sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .pNext               = nullptr,
                .flags               = 0,
                .stage               = VK_SHADER_STAGE_FRAGMENT_BIT,
                .module              = FragModule,
                .pName               = "main",
                .pSpecializationInfo = &SpecializationInfo,
            },
        };

        VkPipelineVertexInputStateCreateInfo VertexInputAssembly
        {
            .sType                              = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .pNext                              = nullptr,
            .flags                              = 0,
            .vertexBindingDescriptionCount      = 0,
            .pVertexBindingDescriptions         = nullptr,
            .vertexAttributeDescriptionCount    = 0,
            .pVertexAttributeDescriptions       = nullptr,
        };

        VkPipelineInputAssemblyStateCreateInfo InputAssemblyState
        {
            .sType                  = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .pNext                  = nullptr,
            .flags                  = 0,
            .topology               = ToVkTopology(Desc.Topology),
            .primitiveRestartEnable = false,
        };

        const VkPipeline VulkanPipeline = CreateRasterPipeline(Mark, Desc, Stages, FragModule != VK_NULL_HANDLE ? 2u : 1u,
                                                               &VertexInputAssembly, &InputAssemblyState);

        Vk().DestroyShaderModule(*GetDevice(), VertModule, Vulkan::HostAllocator());
        if (FragModule != VK_NULL_HANDLE)
        {
            Vk().DestroyShaderModule(*GetDevice(), FragModule, Vulkan::HostAllocator());
        }

        return GetDevice()->Pipelines.Emplace(VulkanPipeline, VK_PIPELINE_BIND_POINT_GRAPHICS);
    }

#if USING(WITH_EDITOR)

    static void LogShaderISACaptureState();

    // Internal representations are opt-in because capturing them makes every pipeline creation slower.
    static VkPipelineCreateFlags PipelineCaptureFlags()
    {
        // Resolved on first use because the command line is not parsed yet when the device is created.
        static const bool bArmOnce = [] {
            GetDevice()->bCaptureShaderISA = Global::GCommandLine != nullptr && Global::GCommandLine->Has("dumpshaderisa");
            LogShaderISACaptureState();
            return true;
        }();
        (void)bArmOnce;

        VkPipelineCreateFlags Flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
        if (GetDevice()->bCaptureShaderISA)
        {
            Flags |= VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
        }
        return Flags;
    }

    static VkPipelineCreateFlags PipelineCreateFlags()
    {
        return GetDevice()->bPipelineStats ? PipelineCaptureFlags() : 0u;
    }

    bool IsShaderISACaptureEnabled()
    {
        return GetDevice() != nullptr && GetDevice()->bPipelineStats && GetDevice()->bCaptureShaderISA;
    }

    // Reported once, since a silent no-op here is indistinguishable from a driver that returned nothing.
    static void LogShaderISACaptureState()
    {
        LOG_DISPLAY("ShaderISA: capture {} (pipeline-executable-properties {}).",
                    GetDevice()->bCaptureShaderISA ? "ARMED" : "off",
                    GetDevice()->bPipelineStats ? "available" : "MISSING");
    }

    bool GetPipelineDisassembly(FPipelineH Pipeline, TVector<FString>& Out)
    {
        if (!IsShaderISACaptureEnabled() || Pipeline.Handle == 0)
        {
            return false;
        }

        const FPipeline Resolved = GetDevice()->Pipelines[Pipeline];
        if (Resolved.Pipeline == VK_NULL_HANDLE)
        {
            return false;
        }

        VkPipelineInfoKHR Info{ .sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = Resolved.Pipeline };

        uint32 ExecutableCount = 0;
        if (Vk().GetPipelineExecutablePropertiesKHR(*GetDevice(), &Info, &ExecutableCount, nullptr) != VK_SUCCESS || ExecutableCount == 0)
        {
            return false;
        }

        for (uint32 Index = 0; Index < ExecutableCount; ++Index)
        {
            VkPipelineExecutableInfoKHR ExecInfo
            {
                .sType           = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR,
                .pipeline        = Resolved.Pipeline,
                .executableIndex = Index,
            };

            uint32 ReprCount = 0;
            if (Vk().GetPipelineExecutableInternalRepresentationsKHR(*GetDevice(), &ExecInfo, &ReprCount, nullptr) != VK_SUCCESS || ReprCount == 0)
            {
                continue;
            }

            TVector<VkPipelineExecutableInternalRepresentationKHR> Reprs(ReprCount,
                VkPipelineExecutableInternalRepresentationKHR{ .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR });

            // First call fills the sizes, and the second needs owned storage for each blob.
            if (Vk().GetPipelineExecutableInternalRepresentationsKHR(*GetDevice(), &ExecInfo, &ReprCount, Reprs.GetData()) != VK_SUCCESS)
            {
                continue;
            }

            TVector<TVector<char>> Storage(ReprCount);
            for (uint32 R = 0; R < ReprCount; ++R)
            {
                Storage[R].SetNum(IntCastChecked<int32>(Reprs[R].dataSize));
                Reprs[R].pData = Storage[R].GetData();
            }

            if (Vk().GetPipelineExecutableInternalRepresentationsKHR(*GetDevice(), &ExecInfo, &ReprCount, Reprs.GetData()) != VK_SUCCESS)
            {
                continue;
            }

            for (uint32 R = 0; R < ReprCount; ++R)
            {
                FString Text = Lumina::Format("; ==== {} ====\n", Reprs[R].name);

                if (Reprs[R].isText && !Storage[R].IsEmpty())
                {
                    Text += FString(Storage[R].GetData(), Storage[R].Num());
                }
                else
                {
                    Text += Lumina::Format("; (binary representation, {} bytes)\n", (uint64)Reprs[R].dataSize);
                }

                Out.Add(Move(Text));
            }
        }

        return !Out.IsEmpty();
    }

    bool GetPipelineStatistics(FPipelineH Pipeline, TVector<FPipelineStat>& Out)
    {
        if (GetDevice() == nullptr || !GetDevice()->bPipelineStats || Pipeline.Handle == 0)
        {
            return false;
        }

        const FPipeline Resolved = GetDevice()->Pipelines[Pipeline];
        if (Resolved.Pipeline == VK_NULL_HANDLE)
        {
            return false;
        }

        VkPipelineInfoKHR Info{ .sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = Resolved.Pipeline };

        uint32 ExecutableCount = 0;
        if (Vk().GetPipelineExecutablePropertiesKHR(*GetDevice(), &Info, &ExecutableCount, nullptr) != VK_SUCCESS || ExecutableCount == 0)
        {
            return false;
        }

        TVector<VkPipelineExecutablePropertiesKHR> Executables(ExecutableCount,
            VkPipelineExecutablePropertiesKHR{ .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR });
        if (Vk().GetPipelineExecutablePropertiesKHR(*GetDevice(), &Info, &ExecutableCount, Executables.GetData()) != VK_SUCCESS)
        {
            return false;
        }

        for (uint32 Index = 0; Index < ExecutableCount; ++Index)
        {
            VkPipelineExecutableInfoKHR ExecInfo
            {
                .sType           = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR,
                .pipeline        = Resolved.Pipeline,
                .executableIndex = Index,
            };

            uint32 StatCount = 0;
            if (Vk().GetPipelineExecutableStatisticsKHR(*GetDevice(), &ExecInfo, &StatCount, nullptr) != VK_SUCCESS || StatCount == 0)
            {
                continue;
            }

            TVector<VkPipelineExecutableStatisticKHR> Stats(StatCount,
                VkPipelineExecutableStatisticKHR{ .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR });
            if (Vk().GetPipelineExecutableStatisticsKHR(*GetDevice(), &ExecInfo, &StatCount, Stats.GetData()) != VK_SUCCESS)
            {
                continue;
            }

            for (const VkPipelineExecutableStatisticKHR& Stat : Stats)
            {
                FPipelineStat& Emitted = Out.EmplaceGetRef();
                Emitted.Stage = Executables[Index].name;
                Emitted.Name  = Stat.name;

                switch (Stat.format)
                {
                    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:   Emitted.Value = Stat.value.b32 ? 1.0 : 0.0;   break;
                    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:    Emitted.Value = (double)Stat.value.i64;       break;
                    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:   Emitted.Value = (double)Stat.value.u64;       break;
                    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR:  Emitted.Value = Stat.value.f64;               break;
                    default:                                                   Emitted.Value = 0.0;                          break;
                }
                Emitted.bIsFloat = (Stat.format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR);
            }
        }

        return !Out.IsEmpty();
    }

#else

    static VkPipelineCreateFlags PipelineCreateFlags() { return 0u; }
    bool IsShaderISACaptureEnabled() { return false; }
    bool GetPipelineDisassembly(FPipelineH, TVector<FString>&) { return false; }
    bool GetPipelineStatistics(FPipelineH, TVector<FPipelineStat>&) { return false; }

#endif

    void SavePipelineCache()
    {
        if (GetDevice() == nullptr || GetDevice()->PipelineCache == VK_NULL_HANDLE || GetDevice()->PipelineCachePath.IsEmpty())
        {
            return;
        }

        // Two saves racing would interleave their writes into one file.
        FScopeLock Lock(GetDevice()->PipelineCacheSaveMutex);

        size_t Size = 0;
        if (Vk().GetPipelineCacheData(*GetDevice(), GetDevice()->PipelineCache, &Size, nullptr) != VK_SUCCESS || Size == 0)
        {
            return;
        }
        TVector<uint8> Data(IntCastChecked<int32>(Size));
        if (Vk().GetPipelineCacheData(*GetDevice(), GetDevice()->PipelineCache, &Size, Data.GetData()) != VK_SUCCESS)
        {
            return;
        }
        if (Size == GetDevice()->PipelineCacheFileBytes)
        {
            return;
        }
        Data.SetNum(IntCastChecked<int32>(Size));

        const FString& Path = GetDevice()->PipelineCachePath;
        const FString Parent = Paths::Parent(FStringView(*Path, Path.Len()), true);
        if (!Parent.IsEmpty())
        {
            Paths::CreateDirectories(FStringView(*Parent, Parent.Len()));
        }
        if (!FileHelper::SaveArrayToFile(Data, FStringView(*Path, Path.Len())))
        {
            LOG_WARN("RHI: could not write the pipeline cache to {}.", Path);
            return;
        }
        GetDevice()->PipelineCacheFileBytes = Size;
    }

    FPipelineH CreateComputePipeline(const FShaderSource& Compute, TSpan<const FSpecializationConstant> Constants)
    {
        if (GetDevice() == nullptr)
        {
            return {};
        }
        LUMINA_MEMORY_SCOPE("RHI");
        LOG_TRACE("Creating compute pipeline for '{}'.", ShaderLabel(Compute));
        VkShaderModule ShaderModule = CreateShaderModule(Compute);
        if (ShaderModule == VK_NULL_HANDLE)
        {
            return {};
        }

        FMemMark Mark{};
        VkSpecializationInfo SpecializationInfo = ConstructSpecializationInfo(Mark, Constants);

        const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo ComputeSubgroupSize
        {
            .sType                = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
            .requiredSubgroupSize = GetDevice()->ComputeRequiredSubgroupSize,
        };

        VkComputePipelineCreateInfo Info
        {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .pNext = nullptr,
            .flags = PipelineCreateFlags(),
            .stage =
                {
                    .sType                  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    .pNext                  = GetDevice()->ComputeRequiredSubgroupSize != 0 ? &ComputeSubgroupSize : nullptr,
                    .flags                  = 0,
                    .stage                  = VK_SHADER_STAGE_COMPUTE_BIT,
                    .module                 = ShaderModule,
                    .pName                  = Compute.EntryPoint.GetData(),
                    .pSpecializationInfo    = &SpecializationInfo
                },
            .layout                 = GetDevice()->PipelineLayout,
            .basePipelineHandle     = VK_NULL_HANDLE,
            .basePipelineIndex      = 0
        };

        VkPipeline Pipeline{};
        VK_CHECK(Vk().CreateComputePipelines(*GetDevice(), GetDevice()->PipelineCache, 1, &Info, Vulkan::HostAllocator(), &Pipeline));

        Vk().DestroyShaderModule(*GetDevice(), ShaderModule, Vulkan::HostAllocator());

        return GetDevice()->Pipelines.Emplace(Pipeline, VK_PIPELINE_BIND_POINT_COMPUTE);
    }

    FPipelineH CreateMeshShaderPipeline(const FShaderSource& Task, const FShaderSource& Mesh, const FShaderSource& Fragment, const FRasterDesc& Desc, TSpan<const FSpecializationConstant> Constants)
    {
        if (GetDevice() == nullptr)
        {
            return {};
        }
        LUMINA_MEMORY_SCOPE("RHI");

        if (!GetDevice()->Caps.bMeshShaders)
        {
            LOG_ERROR("RHI: mesh pipeline requested on a device without mesh shading. "
                      "Pass EDeviceFeature::MeshShading in FDeviceDesc::RequiredFeatures to demand it at selection.");
            return {};
        }

        LOG_TRACE("Creating mesh pipeline for '{}' + '{}' + '{}'.", ShaderLabel(Task), ShaderLabel(Mesh), ShaderLabel(Fragment));

        auto MakeModule = [](const FShaderSource& Src) -> VkShaderModule
        {
            if (Src.Source.IsEmpty())
            {
                return VK_NULL_HANDLE;
            }

            return CreateShaderModule(Src);
        };

        ASSERT(!Mesh.Source.IsEmpty(), "Mesh shader pipeline created without a mesh stage.");
        VkShaderModule TaskModule = MakeModule(Task);
        VkShaderModule MeshModule = MakeModule(Mesh);
        VkShaderModule FragModule = MakeModule(Fragment);
        if (MeshModule == VK_NULL_HANDLE || (!Task.Source.IsEmpty() && TaskModule == VK_NULL_HANDLE) || (!Fragment.Source.IsEmpty() && FragModule == VK_NULL_HANDLE))
        {
            Vk().DestroyShaderModule(*GetDevice(), TaskModule, Vulkan::HostAllocator());
            Vk().DestroyShaderModule(*GetDevice(), MeshModule, Vulkan::HostAllocator());
            Vk().DestroyShaderModule(*GetDevice(), FragModule, Vulkan::HostAllocator());
            return {};
        }

        FMemMark Mark;
        const VkSpecializationInfo SpecializationInfo = ConstructSpecializationInfo(Mark, Constants);

        VkPipelineShaderStageCreateInfo Stages[3];
        uint32 StageCount = 0;
        if (TaskModule != VK_NULL_HANDLE)
        {
            Stages[StageCount++] = VkPipelineShaderStageCreateInfo
            {
                .sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .pNext               = nullptr,
                .flags               = 0,
                .stage               = VK_SHADER_STAGE_TASK_BIT_EXT,
                .module              = TaskModule,
                .pName               = "main",
                .pSpecializationInfo = &SpecializationInfo,
            };
        }
        // Device init leaves this at 0 on hardware that cannot pick a narrower subgroup.
        const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo MeshSubgroupSize
        {
            .sType                = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
            .pNext                = nullptr,
            .requiredSubgroupSize = GetDevice()->MeshRequiredSubgroupSize,
        };

        Stages[StageCount++] = VkPipelineShaderStageCreateInfo
        {
            .sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext               = GetDevice()->MeshRequiredSubgroupSize != 0 ? &MeshSubgroupSize : nullptr,
            .flags               = 0,
            .stage               = VK_SHADER_STAGE_MESH_BIT_EXT,
            .module              = MeshModule,
            .pName               = "main",
            .pSpecializationInfo = &SpecializationInfo,
        };
        if (FragModule != VK_NULL_HANDLE)
        {
            Stages[StageCount++] = VkPipelineShaderStageCreateInfo
            {
                .sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .pNext               = nullptr,
                .flags               = 0,
                .stage               = VK_SHADER_STAGE_FRAGMENT_BIT,
                .module              = FragModule,
                .pName               = "main",
                .pSpecializationInfo = &SpecializationInfo,
            };
        }

        // Mesh pipelines have no input assembler, so those state pointers are ignored and left null.
        const VkPipeline VulkanPipeline = CreateRasterPipeline(Mark, Desc, Stages, StageCount, nullptr, nullptr);

        if (TaskModule != VK_NULL_HANDLE)
        {
            Vk().DestroyShaderModule(*GetDevice(), TaskModule, Vulkan::HostAllocator());
        }
        Vk().DestroyShaderModule(*GetDevice(), MeshModule, Vulkan::HostAllocator());
        if (FragModule != VK_NULL_HANDLE)
        {
            Vk().DestroyShaderModule(*GetDevice(), FragModule, Vulkan::HostAllocator());
        }

        return GetDevice()->Pipelines.Emplace(VulkanPipeline, VK_PIPELINE_BIND_POINT_GRAPHICS);
    }
}
