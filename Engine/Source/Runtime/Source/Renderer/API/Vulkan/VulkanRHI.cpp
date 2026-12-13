#include "Containers/Algorithm.h"
#include "Containers/HandleAllocator.h"
#include "RuntimePCH.h"
#include "Memory/Construct.h"
#include "Renderer/RHIInternal.h"
#include "Memory/MemoryTracking.h"
#include "Core/Templates/LuminaTemplate.h"

#include "Core/CommandLine/CommandLine.h"
#include "Core/Console/ConsoleVariable.h"
#include "Renderer/RHIUpload.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Sync.h"
#include "Core/Threading/Thread.h"
#include "Platform/Time/PlatformTime.h"
#include "Core/Windows/GLFWInclude.h"
#include "Memory/SmartPtr.h"
#include "Memory/Allocators/Allocator.h"
#include "Renderer/PresentMode.h"
#include "Renderer/RHI.h"
#include "Renderer/GPUProfiler.h"
#include "Renderer/RHICore.h"
#include "Renderer/API/Vulkan/VulkanMacros.h"
#include "Renderer/API/Vulkan/VulkanAllocator.h"
#include "Renderer/API/Vulkan/VulkanLoader.h"
#include "Renderer/API/Vulkan/VulkanMemory.h"
#include "Renderer/RHINative.h"
#include "Renderer/ErrorHandling/Vulkan/VulkanCrashTracker.h"
#include "Renderer/ErrorHandling/Vulkan/VulkanBreadcrumbs.h"
#include "Platform/CrashHandler.h"
#include "Platform/CrashReporter.h"
#include "Tools/Dialogs/Dialogs.h"

// Tracy resolves its few entry points through the proc-address getters it is handed, since the RHI exports no vk symbols.
#define TRACY_VK_USE_SYMBOL_TABLE
#include "tracy/TracyVulkan.hpp"
#include "Log/Log.h"
#include "Memory/Memcpy.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"
#include "Core/Profiler/Profile.h"
#include "Containers/StringFormat.h"

namespace Lumina
{
    struct FormatMapping
    {
        EFormat  Format;
        VkFormat vkFormat;
    };

    static const TArray<FormatMapping, static_cast<size_t>(EFormat::COUNT)> FormatMap = { {
        { EFormat::UNKNOWN,           VK_FORMAT_UNDEFINED                },
        { EFormat::R8_UINT,           VK_FORMAT_R8_UINT                  },
        { EFormat::R8_SINT,           VK_FORMAT_R8_SINT                  },
        { EFormat::R8_UNORM,          VK_FORMAT_R8_UNORM                 },
        { EFormat::R8_SNORM,          VK_FORMAT_R8_SNORM                 },
        { EFormat::RG8_UINT,          VK_FORMAT_R8G8_UINT                },
        { EFormat::RG8_SINT,          VK_FORMAT_R8G8_SINT                },
        { EFormat::RG8_UNORM,         VK_FORMAT_R8G8_UNORM               },
        { EFormat::RG8_SNORM,         VK_FORMAT_R8G8_SNORM               },
        { EFormat::R16_UINT,          VK_FORMAT_R16_UINT                 },
        { EFormat::R16_SINT,          VK_FORMAT_R16_SINT                 },
        { EFormat::R16_UNORM,         VK_FORMAT_R16_UNORM                },
        { EFormat::R16_SNORM,         VK_FORMAT_R16_SNORM                },
        { EFormat::R16_FLOAT,         VK_FORMAT_R16_SFLOAT               },
        { EFormat::BGRA4_UNORM,       VK_FORMAT_B4G4R4A4_UNORM_PACK16    },
        { EFormat::B5G6R5_UNORM,      VK_FORMAT_B5G6R5_UNORM_PACK16      },
        { EFormat::B5G5R5A1_UNORM,    VK_FORMAT_B5G5R5A1_UNORM_PACK16    },
        { EFormat::RGBA8_UINT,        VK_FORMAT_R8G8B8A8_UINT            },
        { EFormat::RGBA8_SINT,        VK_FORMAT_R8G8B8A8_SINT            },
        { EFormat::RGBA8_UNORM,       VK_FORMAT_R8G8B8A8_UNORM           },
        { EFormat::RGBA8_SNORM,       VK_FORMAT_R8G8B8A8_SNORM           },
        { EFormat::BGRA8_UNORM,       VK_FORMAT_B8G8R8A8_UNORM           },
        { EFormat::SRGBA8_UNORM,      VK_FORMAT_R8G8B8A8_SRGB            },
        { EFormat::SBGRA8_UNORM,      VK_FORMAT_B8G8R8A8_SRGB            },
        { EFormat::R10G10B10A2_UNORM, VK_FORMAT_A2B10G10R10_UNORM_PACK32 },
        { EFormat::R11G11B10_FLOAT,   VK_FORMAT_B10G11R11_UFLOAT_PACK32  },
        { EFormat::RG16_UINT,         VK_FORMAT_R16G16_UINT              },
        { EFormat::RG16_SINT,         VK_FORMAT_R16G16_SINT              },
        { EFormat::RG16_UNORM,        VK_FORMAT_R16G16_UNORM             },
        { EFormat::RG16_SNORM,        VK_FORMAT_R16G16_SNORM             },
        { EFormat::RG16_FLOAT,        VK_FORMAT_R16G16_SFLOAT            },
        { EFormat::R32_UINT,          VK_FORMAT_R32_UINT                 },
        { EFormat::R32_SINT,          VK_FORMAT_R32_SINT                 },
        { EFormat::R32_FLOAT,         VK_FORMAT_R32_SFLOAT               },
        { EFormat::RGBA16_UINT,       VK_FORMAT_R16G16B16A16_UINT        },
        { EFormat::RGBA16_SINT,       VK_FORMAT_R16G16B16A16_SINT        },
        { EFormat::RGBA16_FLOAT,      VK_FORMAT_R16G16B16A16_SFLOAT      },
        { EFormat::RGBA16_UNORM,      VK_FORMAT_R16G16B16A16_UNORM       },
        { EFormat::RGBA16_SNORM,      VK_FORMAT_R16G16B16A16_SNORM       },
        { EFormat::RG32_UINT,         VK_FORMAT_R32G32_UINT              },
        { EFormat::RG32_SINT,         VK_FORMAT_R32G32_SINT              },
        { EFormat::RG32_FLOAT,        VK_FORMAT_R32G32_SFLOAT            },
        { EFormat::RGB32_UINT,        VK_FORMAT_R32G32B32_UINT           },
        { EFormat::RGB32_SINT,        VK_FORMAT_R32G32B32_SINT           },
        { EFormat::RGB32_FLOAT,       VK_FORMAT_R32G32B32_SFLOAT         },
        { EFormat::RGBA32_UINT,       VK_FORMAT_R32G32B32A32_UINT        },
        { EFormat::RGBA32_SINT,       VK_FORMAT_R32G32B32A32_SINT        },
        { EFormat::RGBA32_FLOAT,      VK_FORMAT_R32G32B32A32_SFLOAT      },
        { EFormat::D16,               VK_FORMAT_D16_UNORM                },
        { EFormat::D24S8,             VK_FORMAT_D24_UNORM_S8_UINT        },
        { EFormat::X24G8_UINT,        VK_FORMAT_D24_UNORM_S8_UINT        },
        { EFormat::D32,               VK_FORMAT_D32_SFLOAT               },
        { EFormat::D32S8,             VK_FORMAT_D32_SFLOAT_S8_UINT       },
        { EFormat::X32G8_UINT,        VK_FORMAT_D32_SFLOAT_S8_UINT       },
        { EFormat::BC1_UNORM,         VK_FORMAT_BC1_RGBA_UNORM_BLOCK     },
        { EFormat::BC1_UNORM_SRGB,    VK_FORMAT_BC1_RGBA_SRGB_BLOCK      },
        { EFormat::BC2_UNORM,         VK_FORMAT_BC2_UNORM_BLOCK          },
        { EFormat::BC2_UNORM_SRGB,    VK_FORMAT_BC2_SRGB_BLOCK           },
        { EFormat::BC3_UNORM,         VK_FORMAT_BC3_UNORM_BLOCK          },
        { EFormat::BC3_UNORM_SRGB,    VK_FORMAT_BC3_SRGB_BLOCK           },
        { EFormat::BC4_UNORM,         VK_FORMAT_BC4_UNORM_BLOCK          },
        { EFormat::BC4_SNORM,         VK_FORMAT_BC4_SNORM_BLOCK          },
        { EFormat::BC5_UNORM,         VK_FORMAT_BC5_UNORM_BLOCK          },
        { EFormat::BC5_SNORM,         VK_FORMAT_BC5_SNORM_BLOCK          },
        { EFormat::BC6H_UFLOAT,       VK_FORMAT_BC6H_UFLOAT_BLOCK        },
        { EFormat::BC6H_SFLOAT,       VK_FORMAT_BC6H_SFLOAT_BLOCK        },
        { EFormat::BC7_UNORM,         VK_FORMAT_BC7_UNORM_BLOCK          },
        { EFormat::BC7_UNORM_SRGB,    VK_FORMAT_BC7_SRGB_BLOCK           },
    } };

    static VkFormat ConvertFormat(EFormat Format)
    {
        DEBUG_ASSERT(Format < EFormat::COUNT);
        DEBUG_ASSERT(FormatMap[static_cast<uint32>(Format)].Format == Format);

        return FormatMap[static_cast<uint32>(Format)].vkFormat;
    }

    static VkImageAspectFlags GuessImageAspectFlags(VkFormat Format)
    {
        switch (Format)
        {
        case VK_FORMAT_D16_UNORM:
        case VK_FORMAT_X8_D24_UNORM_PACK32:
        case VK_FORMAT_D32_SFLOAT:
            return VK_IMAGE_ASPECT_DEPTH_BIT;

        case VK_FORMAT_S8_UINT:
            return VK_IMAGE_ASPECT_STENCIL_BIT;

        case VK_FORMAT_D16_UNORM_S8_UINT:
        case VK_FORMAT_D24_UNORM_S8_UINT:
        case VK_FORMAT_D32_SFLOAT_S8_UINT:
            return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

        default:
            return VK_IMAGE_ASPECT_COLOR_BIT;
        }
    }
}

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
    static_assert(sizeof(GPUPtr) == sizeof(VkDeviceSize), "GPUPtr must be the same size as a vulkan device address");
        
    constexpr VkBufferUsageFlags kDefaultBufferUsages =
          VK_BUFFER_USAGE_INDEX_BUFFER_BIT
        | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
        | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
        | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
        | VK_BUFFER_USAGE_TRANSFER_DST_BIT
        | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
        | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
        | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

    // Indexed by EMemoryType. The host-visible classes stay small because a non-ReBAR aperture is ~256 MiB total.
    constexpr uint64 kMemoryPageSize[3] =
    {
        64  * Constants::kMiB,   // CPUWrite
        32  * Constants::kMiB,   // CPURead
        256 * Constants::kMiB,   // GPUOnly
    };

    constexpr uint64 kMinMemoryPageSize = 8 * Constants::kMiB;


    static constexpr VkAccessFlags2 ToVkAccess(EAccessFlags Flags)
    {
        constexpr VkAccessFlags2 Wildcard = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        if (EnumHasAnyFlags(Flags, EAccessFlags::Any))
        {
            return Wildcard;
        }

        VkAccessFlags2 Out = 0;
        Out |= EnumHasAnyFlags(Flags, EAccessFlags::TransferRead)      ? VK_ACCESS_2_TRANSFER_READ_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EAccessFlags::TransferWrite)     ? VK_ACCESS_2_TRANSFER_WRITE_BIT : 0;
        // Generic bits, since Intel's driver (101.9034) ignores device-address writes in a barrier naming only the storage subset.
        Out |=EnumHasAnyFlags(Flags, EAccessFlags::ShaderRead)        ? VK_ACCESS_2_SHADER_READ_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EAccessFlags::ShaderWrite)       ? VK_ACCESS_2_SHADER_WRITE_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EAccessFlags::ColorRead)         ? VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EAccessFlags::ColorWrite)        ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EAccessFlags::DepthStencilRead)  ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EAccessFlags::DepthStencilWrite) ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EAccessFlags::IndirectRead)      ? VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EAccessFlags::IndexRead)         ? VK_ACCESS_2_INDEX_READ_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EAccessFlags::HostRead)          ? VK_ACCESS_2_HOST_READ_BIT : 0;
        return Out;
    }

    static constexpr VkPipelineStageFlags2 ToVkPipelineState(EStageFlags Flags)
    {
        VkPipelineStageFlags2 Out = 0;
        
        Out |= EnumHasAnyFlags(Flags, EStageFlags::IndirectArguments)   ? VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EStageFlags::Transfer)            ? VK_PIPELINE_STAGE_2_TRANSFER_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EStageFlags::Compute)             ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EStageFlags::RasterColorOut)      ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EStageFlags::PixelShader)         ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT 
                                                                               | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT 
                                                                               | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT : 0;
        
        Out |= EnumHasAnyFlags(Flags, EStageFlags::FragmentTests)   ? VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT 
                                                                           | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT : 0;
        
        Out |= EnumHasAnyFlags(Flags, EStageFlags::VertexShader)    ? VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT
                                                                           | VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT : 0;

        Out |= EnumHasAnyFlags(Flags, EStageFlags::MeshShader)      ? VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT : 0;

        Out |= EnumHasAnyFlags(Flags, EStageFlags::Host)            ? VK_PIPELINE_STAGE_2_HOST_BIT : 0;
        Out |= EnumHasAnyFlags(Flags, EStageFlags::AllCommands)     ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : 0;

        return Out;
    }
    
    static VkImageAspectFlags AspectsForFormat(EFormat Format)
    {
        return GuessImageAspectFlags(ConvertFormat(Format));
    }

    static constexpr VkAttachmentLoadOp ToVkLoadOp(ELoadOp Op)
    {
        switch (Op)
        {
            case ELoadOp::Load:  return VK_ATTACHMENT_LOAD_OP_LOAD;
            case ELoadOp::Clear: return VK_ATTACHMENT_LOAD_OP_CLEAR;
            default:             return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }
    }

    static constexpr VkAttachmentStoreOp ToVkStoreOp(EStoreOp Op)
    {
        switch (Op)
        {
            case EStoreOp::Store:   return VK_ATTACHMENT_STORE_OP_STORE;
            case EStoreOp::Discard: return VK_ATTACHMENT_STORE_OP_DONT_CARE;
            default:                return VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }
    }
    
    static constexpr VkCullModeFlags ToVkCullModeFlags(ECullMode CullMode)
    {
        switch (CullMode)
        {
            case ECullMode::Front:  return VK_CULL_MODE_FRONT_BIT;
            case ECullMode::Back:   return VK_CULL_MODE_BACK_BIT;
            case ECullMode::None:   return VK_CULL_MODE_NONE;
        }
        
        return VK_CULL_MODE_FLAG_BITS_MAX_ENUM;
    }
    
    static constexpr VkFrontFace ToVkFrontFace(EFrontFace FrontFace)
    {
        switch (FrontFace)
        {
            case EFrontFace::CCW: return VK_FRONT_FACE_COUNTER_CLOCKWISE;
            case EFrontFace::CW: return VK_FRONT_FACE_CLOCKWISE;
        }
        return VK_FRONT_FACE_MAX_ENUM;
    }
    
    static constexpr VkStencilOp ToVkStencilOp(EStencilOp Op) 
    {
        switch (Op) 
        {
            case EStencilOp::Keep:              return VK_STENCIL_OP_KEEP;
            case EStencilOp::Zero:              return VK_STENCIL_OP_ZERO;
            case EStencilOp::Replace:           return VK_STENCIL_OP_REPLACE;
            case EStencilOp::IncrementAndClamp: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
            case EStencilOp::DecrementAndClamp: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
            case EStencilOp::Invert:            return VK_STENCIL_OP_INVERT;
            case EStencilOp::IncrementAndWrap:  return VK_STENCIL_OP_INCREMENT_AND_WRAP;
            case EStencilOp::DecrementAndWrap:  return VK_STENCIL_OP_DECREMENT_AND_WRAP;
        }
        return VK_STENCIL_OP_MAX_ENUM;
    }
    
    static constexpr VkCompareOp ToVkCompareOp(EOp Op)
    {
        switch (Op)
        {
            case EOp::Never:        return VK_COMPARE_OP_NEVER;
            case EOp::Less:         return VK_COMPARE_OP_LESS;
            case EOp::Equal:        return VK_COMPARE_OP_EQUAL;
            case EOp::LessEqual:    return VK_COMPARE_OP_LESS_OR_EQUAL;
            case EOp::Greater:      return VK_COMPARE_OP_GREATER;
            case EOp::NotEqual:     return VK_COMPARE_OP_NOT_EQUAL;
            case EOp::GreaterEqual: return VK_COMPARE_OP_GREATER_OR_EQUAL;
            case EOp::Always:       return VK_COMPARE_OP_ALWAYS;
            default:                return VK_COMPARE_OP_MAX_ENUM;
        }
    }
    
    static constexpr VkBlendFactor ToVkBlendFactor(EFactor Factor)
    {
        switch (Factor)
        {
            case EFactor::Zero:             return VK_BLEND_FACTOR_ZERO;
            case EFactor::One:              return VK_BLEND_FACTOR_ONE;
            case EFactor::SrcColor:         return VK_BLEND_FACTOR_SRC_COLOR;
            case EFactor::OneMinusSrcColor: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
            case EFactor::DstColor:         return VK_BLEND_FACTOR_DST_COLOR;
            case EFactor::OneMinusDstColor: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
            case EFactor::SrcAlpha:         return VK_BLEND_FACTOR_SRC_ALPHA;
            case EFactor::OneMinusSrcAlpha: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            case EFactor::DstAlpha:         return VK_BLEND_FACTOR_DST_ALPHA;
            case EFactor::OneMinusDstAlpha: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        }
        return VK_BLEND_FACTOR_MAX_ENUM;
    }

    static constexpr VkBlendOp ToVkBlendOp(EBlend Blend)
    {
        switch (Blend)
        {
            case EBlend::Add:         return VK_BLEND_OP_ADD;
            case EBlend::Subtract:    return VK_BLEND_OP_SUBTRACT;
            case EBlend::RevSubtract: return VK_BLEND_OP_REVERSE_SUBTRACT;
            case EBlend::Min:         return VK_BLEND_OP_MIN;
            case EBlend::Max:         return VK_BLEND_OP_MAX;
        }
        return VK_BLEND_OP_MAX_ENUM;
    }

    static constexpr VkIndexType ToVkIndexType(EIndexType Type)
    {
        return Type == EIndexType::Uint16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    }

    static constexpr VkFilter ToVkFilter(EFilter Filter)
    {
        return Filter == EFilter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    }

    static constexpr VkSamplerMipmapMode ToVkMipmapMode(EFilter Filter)
    {
        return Filter == EFilter::Nearest ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
    }

    static constexpr VkSamplerAddressMode ToVkAddressMode(EAddressMode Mode)
    {
        switch (Mode)
        {
            case EAddressMode::Repeat:         return VK_SAMPLER_ADDRESS_MODE_REPEAT;
            case EAddressMode::MirroredRepeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
            case EAddressMode::ClampToEdge:    return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            case EAddressMode::ClampToBorder:  return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        }
        return VK_SAMPLER_ADDRESS_MODE_MAX_ENUM;
    }

    static constexpr VkPrimitiveTopology ToVkTopology(ETopology Topology)
    {
        switch (Topology)
        {
            case ETopology::TriangleList:   return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; 
            case ETopology::TriangleStrip:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
            case ETopology::LineList:       return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        }
        
        return VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    }
    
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
    
    static constexpr uint32 kMaxBlockNameLength = 64;

    // One VkBuffer covering many allocations, or one dedicated allocation when Suballocator is null.
    struct FMemoryBlock
    {
        VkBuffer                    Buffer = VK_NULL_HANDLE;
        Vulkan::FMemoryAllocation   Memory;
        TUniquePtr<FRangeAllocator> Suballocator;
        void*                       Host   = nullptr;
        GPUPtr                      Device = 0;
        uint64                      Size   = 0;
        EMemoryType                 MemType = EMemoryType::GPUOnly;
        uint64                      EmptySinceTrim = 0;
        // Where this page sits in its type's PageOrder, kept by whoever moves it.
        int32                       OrderSlot = 0;
    };

    // One entry per allocation, keyed by base address, so Free is a lookup and tools name tenants, not pages.
    struct FAllocationRecord
    {
        GPUPtr               Device;
        uint64               Size;
        EMemoryType          MemType;
        // Null for a dedicated block.
        FRangeAllocator*         Suballocator;
        FRangeAllocator::FHandle Range;
#if USING(WITH_EDITOR)
        char                 Name[kMaxBlockNameLength];
#endif
    };

#if USING(WITH_EDITOR)
    struct FFreedBlock
    {
        GPUPtr          Device;
        uint64          Size;
        uint64          SubmitOrdinal;
        char            Name[kMaxBlockNameLength];
    };

    static constexpr uint32 kFreedBlockHistory = 4096;
    
    struct FTextureRecord
    {
        uint64          Size;
        FTextureDesc    Desc;
        char            Name[kMaxBlockNameLength];
    };
#endif
    
    static VkImageViewType ImageViewTypeFor(ETextureType Type)
    {
        switch (Type)
        {
            case ETextureType::Tex1D:        return VK_IMAGE_VIEW_TYPE_1D;
            case ETextureType::Tex3D:        return VK_IMAGE_VIEW_TYPE_3D;
            case ETextureType::TexCube:      return VK_IMAGE_VIEW_TYPE_CUBE;
            case ETextureType::Tex2DArray:   return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            case ETextureType::TexCubeArray: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
            default:                         return VK_IMAGE_VIEW_TYPE_2D;
        }
    }

    struct FTexture
    {
        VkImage Image;
        VkImageView DefaultImageView = VK_NULL_HANDLE;
        // Invalid for a swapchain image, whose memory the presentation engine owns.
        Vulkan::FMemoryAllocation Memory;
        FTextureDesc Desc;

#if USING(WITH_EDITOR)
        // A tripwire for a destroy that skipped unbind, since the heap's SampledOwners is the authority.
        uint32 BoundSampledSlot = kInvalidHeapSlot;
#endif

        operator VkImage() const { return Image; }
        operator VkImageView() const { return DefaultImageView; }
    };
    
    // A live slot's new view, held until that copy's frame slot has waited out every reader of the old one.
    struct FDeferredSampledWrite
    {
        uint32      Slot = kInvalidHeapSlot;
        VkImageView View = VK_NULL_HANDLE;
        VkSampler   Sampler = VK_NULL_HANDLE;
    };

    struct FTextureHeap
    {
        // One copy per frame slot, so a slot can change texture without rewriting a set an in-flight frame reads.
        VkDescriptorSet     DescriptorSets[kFramesInFlight];
        VkDescriptorPool    DescriptorPool;
        FHandleAllocator    SamplerSlots;
        FHandleAllocator    SampledImageSlots;
        FHandleAllocator    RWImageSlots;
        
        TVector<VkSampler>   Samplers;
        TVector<FTextureH>   SampledOwners;
        TVector<VkImageView> RWImageViews;
        VkImageView          FallbackView = VK_NULL_HANDLE;

        TVector<FDeferredSampledWrite> DeferredWrites[kFramesInFlight];

        // Where each slot's pending write sits in DeferredWrites, so a load registering thousands of textures stays linear.
        THashMap<uint64, uint32>       DeferredWriteIndex[kFramesInFlight];
    };
    
    struct FSemaphore
    {
        VkSemaphore Semaphore;
        
        operator VkSemaphore() const { return Semaphore; }
    };
    
    struct FPipeline
    {
        VkPipeline Pipeline;
        VkPipelineBindPoint BindPoint;
        
        operator VkPipeline() const { return Pipeline; }
    };
    
#if defined(TRACY_ENABLE)
    static tracy::VkCtx* GTracyGPUContexts[3] = {};
    static tracy::VkCtx* GTracyOwnedContexts[3] = {};

    // The graphics context, for the paths that are graphics-only by construction (present/collect).
    static tracy::VkCtx*& GTracyGPUContext = GTracyGPUContexts[0];

    static constexpr uint32 kMaxGPUZoneDepth = 16;
#endif

#if defined(LUMINA_WITH_GPU_PROFILING)
    static constexpr uint32 kMaxProfilerDepth = 32;
#endif

    // Defined once FDeviceImpl is, for the command list helpers that record before it.
    static FORCEINLINE const Vulkan::FApi& Vk();

    struct FCommandList
    {
        VkCommandBuffer CommandBuffer;
        VkCommandPool   Pool;
        GPUPtr          CurrentIndexBuffer;
        uint64          CurrentIndexSize;
        VkIndexType     CurrentIndexType;
        VkViewport      CurrentViewport;
        VkRect2D        CurrentScissor;
        FDepthStencilDesc CurrentDepthStencil;
        bool            bDepthStencilSet = false;
        EQueueType      Queue;

#if defined(TRACY_ENABLE)
        alignas(tracy::VkCtxScope) uint8 GPUZoneStack[kMaxGPUZoneDepth * sizeof(tracy::VkCtxScope)];
        uint32 GPUZoneDepth = 0;
#endif

        uint32 BreadcrumbStack[FGpuBreadcrumbs::MaxDepth] = {};
        uint32 BreadcrumbDepth = 0;

#if defined(LUMINA_WITH_GPU_PROFILING)
        // Per list, so scopes recorded in parallel on other lists or queues never nest under this one's.
        int32  ProfilerScopes[kMaxProfilerDepth] = {};
        uint32 ProfilerDepth = 0;
#endif

        // Tracked per list, since a submitted list is not reset until its frame slot comes back around.
        bool bOpen = false;

        // A failed bind leaves the previous pipeline live, and running it with this pass's arguments loses the device.
        bool bGraphicsPipelineBound = false;
        bool bComputePipelineBound  = false;
        // What the driver holds per bind point, so binding the same pipeline again records nothing.
        VkPipeline BoundGraphicsPipeline = VK_NULL_HANDLE;
        VkPipeline BoundComputePipeline  = VK_NULL_HANDLE;

#if !defined(LE_SHIPPING)
        // As recorded, an indirect command counting once, for RHI::Submit to sum while stats are collected.
        uint32 NumDraws      = 0;
        uint32 NumDispatches = 0;
#endif
    };

    static FORCEINLINE void CountDraw(FCommandList& List)
    {
#if !defined(LE_SHIPPING)
        ++List.NumDraws;
#endif
    }

    static FORCEINLINE void CountDispatch(FCommandList& List)
    {
#if !defined(LE_SHIPPING)
        ++List.NumDispatches;
#endif
    }

    // Vulkan rejects a zero-width viewport and a negative scissor offset, so no real set matches these.
    static constexpr VkViewport kUnsetViewport = {};
    static constexpr VkRect2D   kUnsetScissor  = { { -1, -1 }, {} };

    static void ForgetBoundState(FCommandList& CommandList)
    {
        CommandList.CurrentIndexBuffer        = 0;
        CommandList.CurrentIndexSize          = 0;
        CommandList.CurrentIndexType          = VK_INDEX_TYPE_UINT32;
        CommandList.CurrentViewport           = kUnsetViewport;
        CommandList.CurrentScissor            = kUnsetScissor;
        CommandList.bDepthStencilSet          = false;
        CommandList.BoundGraphicsPipeline     = VK_NULL_HANDLE;
        CommandList.BoundComputePipeline      = VK_NULL_HANDLE;
    }

    static void SetViewport(FCommandList& List, const VkViewport& Viewport)
    {
        const VkViewport& Current = List.CurrentViewport;
        if (Current.x == Viewport.x && Current.y == Viewport.y && Current.width == Viewport.width && Current.height == Viewport.height
            && Current.minDepth == Viewport.minDepth && Current.maxDepth == Viewport.maxDepth)
        {
            return;
        }
        List.CurrentViewport = Viewport;
        Vk().CmdSetViewportWithCount(List.CommandBuffer, 1, &Viewport);
    }

    static void SetScissor(FCommandList& List, const VkRect2D& Scissor)
    {
        const VkRect2D& Current = List.CurrentScissor;
        if (Current.offset.x == Scissor.offset.x && Current.offset.y == Scissor.offset.y
            && Current.extent.width == Scissor.extent.width && Current.extent.height == Scissor.extent.height)
        {
            return;
        }
        List.CurrentScissor = Scissor;
        Vk().CmdSetScissorWithCount(List.CommandBuffer, 1, &Scissor);
    }

    struct FSurface
    {
        VkSurfaceKHR Surface = VK_NULL_HANDLE;
    };

#if defined(LUMINA_WITH_GPU_PROFILING)
    struct FQueryPool
    {
        VkQueryPool Pool     = VK_NULL_HANDLE;
        uint32      Capacity = 0;
    };
#endif

    struct FPresentSync
    {
        VkSemaphore Semaphore = VK_NULL_HANDLE;
        VkFence     Fence     = VK_NULL_HANDLE;
    };

    struct FSwapchain
    {
        VkSurfaceKHR            Surface;
        VkSwapchainKHR          Swapchain;
        FUIntVector2           Extent;
        TVector<FTextureH>     Images;             // external FTextures (one per swapchain image)
        TVector<VkSemaphore>   AcquireSemaphores;  // binary, ring
        TVector<VkSemaphore>   PresentSemaphores;  // binary, one per image, only without swapchain maintenance1
        TVector<FPresentSync>  PresentSyncFree;    // with maintenance1, pairs whose present has finished
        TVector<FPresentSync>  PresentSyncInFlight;
        uint32                 AcquireIndex;
        uint32                 CurrentImageIndex;
        VkSemaphore            CurrentAcquire;
        FPresentSync           SubmittedSync;      // signaled by the frame submit, waited by the present after it
        bool                   bHDRRequested = false;
        bool                   bHDR          = false;   // built as HDR10, which a surface without it never is
    };

    // What a GPU copy crosses, since host-sourced bytes are the ones that cost PCIe bandwidth every frame.
    enum class ECopyTraffic : uint8
    {
        HostToDevice,
        DeviceToHost,
        DeviceToDevice,
        Fill,
        Count
    };

    struct FDeviceImpl
    {
        VkInstance                      Instance = VK_NULL_HANDLE;
        VkDebugUtilsMessengerEXT        DebugMessenger = VK_NULL_HANDLE;
        VkPhysicalDeviceProperties      Properties = {};
        TVector<const char*>            EnabledDeviceExtensions;
        FDeviceCaps                     Caps;
        // Non-zero when the mesh stage must be pinned at pipeline creation, see the shuffle note.
        uint32                          MeshRequiredSubgroupSize = 0;
        uint32                          ComputeRequiredSubgroupSize = 0;
        // Commands can take a device address directly, so recording one needs no buffer lookup.
        bool                            bDeviceAddressCommands = false;
        bool                            bSwapchainColorSpace = false;
        bool                            bHostQueryReset = false;
        // Per EQueueType, from the family it resolves to, since a transfer-only family may report no timestamp bits.
        bool                            bQueueTimestamps[3] = {};
        bool                            bQueueResetsQueries[3] = {};
#if USING(WITH_EDITOR)
        bool                            bPipelineStats = false;
        // Capture the driver's internal representations too, which costs pipeline creation time.
        bool                            bCaptureShaderISA = false;
#endif
        TUniquePtr<FVulkanCrashTracker> CrashTracker;
        FGpuBreadcrumbs                 Breadcrumbs;

        VkDevice                        Device;
        VkPhysicalDevice                PhysicsDevice;
        // Bindless binding sizes after clamping to the device's descriptor indexing limits.
        uint32                          SampledHeapCapacity = 0;
        uint32                          StorageHeapCapacity = 0;
        // The device's entry points and memory, first and so last to go, since every other member is torn down through them.
        Vulkan::FApi                    Api;
        Vulkan::FDeviceMemoryAllocator  MemoryAllocator;
        TArray<VkQueue, 3>              Queues;
        TArray<uint32, 3>               QueueFamilies;

        // Spare queues of the compute and transfer families, which no frame submits to or waits on.
        struct FUserQueue
        {
            VkQueue    Queue = VK_NULL_HANDLE;
            EQueueType Type  = EQueueType::Compute;
            FMutex     Mutex;
        };
        TArray<FUserQueue, Internal::kMaxUserQueues> UserQueues;
        uint32                          NumUserQueues = 0;

        TArray<uint32, 3>               SharedQueueFamilies;
        uint32                          NumSharedQueueFamilies = 0;
        // Checked by the presentation entry points, so headless fails with a sentence, not a null dispatch.
        bool                            bHeadless = false;

        VkDescriptorPool                DescriptorPool;
        VkDescriptorSetLayout           DescriptorLayout;
        VkPipelineLayout                PipelineLayout;

        // Shared by every pipeline creation and internally synchronized, so workers compile against it concurrently.
        VkPipelineCache                 PipelineCache = VK_NULL_HANDLE;
        FString                         PipelineCachePath;
        FMutex                          PipelineCacheSaveMutex;

        // Image-init transitions record into a bump ring per queue and frame slot, reset whole by RetireSlot.
        struct FTransientRing
        {
            VkCommandPool            Pool = VK_NULL_HANDLE;
            TVector<VkCommandBuffer> Buffers;
            uint32                   Used = 0;
        };
        FTransientRing                  TransientRings[3][kFramesInFlight];
        // Apart from the queue locks, so a slot reset does not wait out a present holding the graphics queue.
        FMutex                          TransientRingMutexes[3];
        // Published after the reset, so a concurrent submit never records into the ring being reset.
        TAtomic<uint32>                 CurrentRetireSlot{0};

        // Both lists are sorted by device address, and Malloc walks only the pages so dedicated blocks never lengthen that scan.
        TVector<FMemoryBlock>           MemoryPages;
        TVector<FMemoryBlock>           DedicatedBlocks;
        // Indices into MemoryPages per EMemoryType from fullest to emptiest, so Malloc fills full pages and lets light ones drain.
        TVector<int32>                  PageOrder[kNumMemoryTypes];

        // Pages plus dedicated blocks per EMemoryType, guarded by MemoryMutex like the lists themselves.
        uint64                          HeldBytes[kNumMemoryTypes] = {};
        uint64                          PeakHeldBytes[kNumMemoryTypes] = {};
        uint64                          TrimCount = 0;
        uint64                          ReleasedPages = 0;

        // Peak live is what the buffer count would be without pooling, so the pair reports the win.
#if USING(WITH_EDITOR)
        uint64                          MallocCount = 0;
        uint32                          LiveAllocations = 0;
        uint32                          PeakLiveAllocations = 0;
#endif

        THashMap<GPUPtr, FAllocationRecord> AllocationLedger;

#if USING(WITH_EDITOR)
        // Unsorted, since it is read once by the device-lost report where a linear scan is free.
        TVector<FFreedBlock>            FreedBlocks;
        uint32                          FreedBlockCursor = 0;
        // Relaxed, since it is a coarse age rather than a synchronizer.
        TAtomic<uint64>                 SubmitOrdinal{0};

        // Its own lock, since texture creation and buffer allocation both run on the streaming jobs.
        THashMap<uint64, FTextureRecord> TextureLedger;
        FMutex                           TextureLedgerMutex;
#endif

        // One frame of copy bytes by direction and destination, gathered only while RHI.LogCopyTraffic is nonzero.
        struct FCopyTraffic
        {
            struct FDest
            {
                char   Name[kMaxBlockNameLength];
                uint64 Bytes = 0;
                uint32 Count = 0;
            };
            uint64         Bytes[(uint32)ECopyTraffic::Count] = {};
            uint32         Count[(uint32)ECopyTraffic::Count] = {};
            TVector<FDest> Dests;
            FMutex         Mutex;
        };
        FCopyTraffic                    CopyTraffic;

        TSegmentMap<FSemaphore>         Semaphores;
        TSegmentMap<FPipeline>          Pipelines;
        TSegmentMap<FTexture>           Textures;
        TSegmentMap<FCommandList>       CommandLists;
        TSegmentMap<FTextureHeap>       TextureHeaps;
        TSegmentMap<FSwapchain>         Swapchains;
        TSegmentMap<FSurface>           Surfaces;
#if defined(LUMINA_WITH_GPU_PROFILING)
        TSegmentMap<FQueryPool>         QueryPools;
#endif

        TArray<TVector<FCmdListH>, 3>   FreeCommandLists;
        
        TAtomic<uint32>                 OpenCommandLists[3] = {};

        TVector<FTextureH>              UninitializedTextures;
        // Published under InitMutex, so Submit can skip the lock when no image is waiting.
        TAtomic<uint32>                 PendingImageInits{0};


        // Driver frees of whole blocks and images run here, since one large block takes the driver tens of milliseconds to free.
        struct FReleaseWorker
        {
            struct FItem
            {
                VkBuffer                  Buffer = VK_NULL_HANDLE;
                VkImage                   Image  = VK_NULL_HANDLE;
                VkImageView               View   = VK_NULL_HANDLE;
                Vulkan::FMemoryAllocation Memory;
            };
            TVector<FItem>     Items;
            FMutex             Mutex;
            FConditionVariable Wake;
            FThread            Thread;
            TAtomic<bool>      bStop{false};
            // When the driver last created a buffer block or an image, since a driver free beside an allocation stalls them both.
            TAtomic<uint64>    LastAllocCycles{0};
        };
        FReleaseWorker                  Release;

        FSharedMutex                    MemoryMutex;
        TArray<FMutex, 3>               QueueMutexes;
        TArray<uint32, 3>               QueueLockIndex;
        FMutex                          CommandPoolMutex;
        FMutex                          InitMutex;
        FMutex                          HeapMutex;

        operator VkDevice() const           { return Device; }
        operator VkPhysicalDevice() const   { return PhysicsDevice; }
    };

    static FDeviceImpl* GDevice;

    static FORCEINLINE const Vulkan::FApi& Vk()
    {
        return GDevice->Api;
    }

    static void ReleaseNow(const FDeviceImpl::FReleaseWorker::FItem& Item)
    {
        if (Item.View != VK_NULL_HANDLE)
        {
            Vk().DestroyImageView(GDevice->Device, Item.View, Vulkan::HostAllocator());
        }
        if (Item.Image != VK_NULL_HANDLE)
        {
            Vk().DestroyImage(GDevice->Device, Item.Image, Vulkan::HostAllocator());
        }
        else if (Item.Buffer != VK_NULL_HANDLE)
        {
            Vk().DestroyBuffer(GDevice->Device, Item.Buffer, Vulkan::HostAllocator());
        }
        Vulkan::FMemoryAllocation Memory = Item.Memory;
        GDevice->MemoryAllocator.Free(Memory);
    }

    // How long the driver goes without creating memory before the worker hands it the next free.
    static constexpr double kReleaseQuietSeconds = 0.25;
    static constexpr uint32 kReleaseQuietPollMs  = 10;
    // The longest a batch waits for quiet, so steady texture streaming cannot hold freed memory forever.
    static constexpr double kReleaseMaxHoldSeconds = 2.0;

    // Stamped on every buffer block or image creation, which the release worker waits out.
    static void NoteDriverAllocation()
    {
        GDevice->Release.LastAllocCycles.store(PlatformTime::Cycles(), std::memory_order_relaxed);
    }

    static void StartReleaseWorker()
    {
        FDeviceImpl::FReleaseWorker& Release = GDevice->Release;
        Release.bStop  = false;
        Release.Thread = FThread(FThreadOptions{ .Name = "RHI Release", .Priority = EThreadPriority::Background }, [&Release]()
        {
            TVector<FDeviceImpl::FReleaseWorker::FItem> Batch;
            for (;;)
            {
                {
                    FUniqueLock Lock(Release.Mutex);
                    Release.Wake.Wait(Lock, [&Release] { return Release.bStop || !Release.Items.IsEmpty(); });
                    if (Release.Items.IsEmpty())
                    {
                        return;
                    }
                    Batch = Move(Release.Items);
                    Release.Items.Reset();
                }

                const uint64 BatchStart = PlatformTime::Cycles();
                for (const FDeviceImpl::FReleaseWorker::FItem& Item : Batch)
                {
                    // Held while the frame is allocating, so a scene load's new buffers never queue behind an old one's free in the driver.
                    while (!Release.bStop
                        && PlatformTime::ToSeconds(PlatformTime::Cycles() - Release.LastAllocCycles.load(std::memory_order_relaxed)) < kReleaseQuietSeconds
                        && PlatformTime::ToSeconds(PlatformTime::Cycles() - BatchStart) < kReleaseMaxHoldSeconds)
                    {
                        PlatformTime::SleepMilliseconds(kReleaseQuietPollMs);
                    }
                    LUMINA_PROFILE_SECTION("RHI::ReleaseMemory");
                    ReleaseNow(Item);
                }
            }
        });
    }

    // Frees inline once the worker has stopped, so a release during teardown still reaches the driver.
    static void QueueRelease(const FDeviceImpl::FReleaseWorker::FItem& Item)
    {
        FDeviceImpl::FReleaseWorker& Release = GDevice->Release;
        {
            FScopeLock Lock(Release.Mutex);
            if (Release.Thread.Joinable() && !Release.bStop)
            {
                Release.Items.Add(Item);
                Release.Wake.NotifyOne();
                return;
            }
        }
        ReleaseNow(Item);
    }

    // Drains what is queued before returning, since the allocator the frees go through is destroyed next.
    static void StopReleaseWorker()
    {
        FDeviceImpl::FReleaseWorker& Release = GDevice->Release;
        {
            FScopeLock Lock(Release.Mutex);
            Release.bStop = true;
            Release.Wake.NotifyAll();
        }
        if (Release.Thread.Joinable())
        {
            Release.Thread.Join();
        }
    }

    static VkPipelineCreateFlags PipelineCreateFlags();

    static bool GLogCopies = false;

    namespace
    {
        TConsoleVar<int32> CVarLogCopyTraffic("RHI.LogCopyTraffic", 0,
            "Logs each frame's GPU copy bytes by direction and destination for this many frames.");
    }

    static constexpr uint32 kUserQueuesPerFamily = 2;
    static_assert(kUserQueuesPerFamily * 2 <= Internal::kMaxUserQueues, "The compute and transfer spares must fit the user queue slots.");

    // The mutex owning the VkQueue that Type resolves to. Aliased types share the owner's lock.
    static FMutex& QueueLockFor(EQueueType Type)
    {
        return GDevice->QueueMutexes[GDevice->QueueLockIndex[(uint32)Type]];
    }

    static bool HasDedicatedQueue(EQueueType Type)
    {
        return GDevice->QueueLockIndex[(uint32)Type] == (uint32)Type;
    }

    // Only the owner of a lock index takes it, since aliased types would double-lock.
    static void LockAllQueues()
    {
        for (uint32 i = 0; i < 3; ++i)
        {
            if (GDevice->QueueLockIndex[i] == i)
            {
                GDevice->QueueMutexes[i].lock();
            }
        }
        for (uint32 i = 0; i < GDevice->NumUserQueues; ++i)
        {
            GDevice->UserQueues[i].Mutex.lock();
        }
    }

    static void UnlockAllQueues()
    {
        for (uint32 i = GDevice->NumUserQueues; i-- > 0; )
        {
            GDevice->UserQueues[i].Mutex.unlock();
        }
        for (uint32 i = 3; i-- > 0; )
        {
            if (GDevice->QueueLockIndex[i] == i)
            {
                GDevice->QueueMutexes[i].unlock();
            }
        }
    }

    class FAllQueuesLock
    {
    public:
        FAllQueuesLock()  { LockAllQueues(); }
        ~FAllQueuesLock() { UnlockAllQueues(); }

        FAllQueuesLock(const FAllQueuesLock&) = delete;
        FAllQueuesLock& operator=(const FAllQueuesLock&) = delete;
        FAllQueuesLock(FAllQueuesLock&&) = delete;
        FAllQueuesLock& operator=(FAllQueuesLock&&) = delete;
    };

    static void DestroySwapchainImages(FSwapchain& SC);

    static TVector<Native::FDeviceCreationRequest> GPendingDeviceRequests;

    // Set during instance creation, since swapchain maintenance1 cannot be enabled without it.
    static bool GSurfaceMaintenance1Available = false;

    // Bumped under the write lock on every insert, erase and clear, which is what can move a cached block.
    static TAtomic<uint64> GMemoryBlockGeneration{ 1 };

    // A copy rather than a pointer into the ledger, so a hit reads nothing the write lock guards.
    struct FBlockCacheEntry
    {
        GPUPtr   Device     = 0;
        uint64   Size       = 0;
        VkBuffer Buffer     = VK_NULL_HANDLE;
        uint64   Generation = 0;
    };

    // Indirect draws and staged copies resolve the same few buffers every call, so a tiny cache nearly always hits.
    static constexpr uint32 kBlockCacheSize = 4;

    struct FBlockCache
    {
        FBlockCacheEntry Entries[kBlockCacheSize];
        uint32           NextSlot = 0;
    };

    static FBlockCache& ThreadBlockCache()
    {
        static thread_local FBlockCache Cache;
        return Cache;
    }

    static const FMemoryBlock* SearchSorted(const TVector<FMemoryBlock>& Blocks, GPUPtr Ptr)
    {
        auto It = Algo::UpperBound(Blocks, Ptr, [](GPUPtr Value, const FMemoryBlock& Block) { return Value < Block.Device; });
        if (It == Blocks.begin())
        {
            return nullptr;
        }
        --It;
        if (Ptr - It->Device >= It->Size)
        {
            return nullptr;
        }
        return It;
    }

    // Caller holds MemoryMutex, shared or exclusive.
    static const FMemoryBlock* SearchMemory(GPUPtr Ptr)
    {
        const FMemoryBlock* Found = SearchSorted(GDevice->MemoryPages, Ptr);
        return Found != nullptr ? Found : SearchSorted(GDevice->DedicatedBlocks, Ptr);
    }

    // Every engine buffer is non-sparse and carries STORAGE_BUFFER, so one constant covers every address.
    static constexpr VkAddressCommandFlagsKHR kEngineAddressFlags =
        VK_ADDRESS_COMMAND_FULLY_BOUND_BIT_KHR | VK_ADDRESS_COMMAND_STORAGE_BUFFER_USAGE_BIT_KHR;

    FORCEINLINE bool UseAddressCommands()
    {
        return GDevice->bDeviceAddressCommands;
    }

    FORCEINLINE VkDeviceAddressRangeKHR AddressRange(GPUPtr Ptr, uint64 Size)
    {
        return VkDeviceAddressRangeKHR{ .address = (VkDeviceAddress)Ptr, .size = Size };
    }

    FORCEINLINE VkStridedDeviceAddressRangeKHR StridedRange(GPUPtr Ptr, uint64 Size, uint64 Stride)
    {
        return VkStridedDeviceAddressRangeKHR{ .address = (VkDeviceAddress)Ptr, .size = Size, .stride = Stride };
    }

    struct FBufferRange
    {
        VkBuffer     Buffer;
        VkDeviceSize Offset;
    };

    // Lock-free. A block that moved or died since it was cached bumped the generation, and a pointer into a freed block is the caller's bug either way.
    static bool ResolveCachedBuffer(GPUPtr Ptr, FBufferRange& Out)
    {
        const uint64 Generation = GMemoryBlockGeneration.load(std::memory_order_acquire);
        for (const FBlockCacheEntry& Entry : ThreadBlockCache().Entries)
        {
            // Underflow when Ptr is below the base wraps past Size, so one compare covers both ends.
            if (Entry.Generation == Generation && Ptr - Entry.Device < Entry.Size)
            {
                Out = { Entry.Buffer, Ptr - Entry.Device };
                return true;
            }
        }
        return false;
    }

    // Caller holds MemoryMutex shared.
    static bool ResolveBufferLocked(GPUPtr Ptr, FBufferRange& Out)
    {
        if (ResolveCachedBuffer(Ptr, Out))
        {
            return true;
        }

        const FMemoryBlock* Block = SearchMemory(Ptr);
        if (Block == nullptr)
        {
            return false;
        }

        // Stamped with the generation read under the lock, so no writer can have moved the block in between.
        FBlockCache& Cache = ThreadBlockCache();
        Cache.Entries[Cache.NextSlot] = FBlockCacheEntry{ Block->Device, Block->Size, Block->Buffer,
                                                          GMemoryBlockGeneration.load(std::memory_order_relaxed) };
        Cache.NextSlot = (Cache.NextSlot + 1u) % kBlockCacheSize;

        Out = { Block->Buffer, Ptr - Block->Device };
        return true;
    }

    static bool ResolveBuffer(GPUPtr Ptr, FBufferRange& Out)
    {
        if (ResolveCachedBuffer(Ptr, Out))
        {
            return true;
        }
        FReadScopeLock Lock(GDevice->MemoryMutex);
        return ResolveBufferLocked(Ptr, Out);
    }

    static bool ResolveBuffers(GPUPtr A, FBufferRange& OutA, GPUPtr B, FBufferRange& OutB)
    {
        if (ResolveCachedBuffer(A, OutA) && ResolveCachedBuffer(B, OutB))
        {
            return true;
        }
        FReadScopeLock Lock(GDevice->MemoryMutex);
        return ResolveBufferLocked(A, OutA) && ResolveBufferLocked(B, OutB);
    }

    static void PushDrawArgs(VkCommandBuffer Cmd, GPUPtr Args)
    {
        DEBUG_ASSERT(IsRootAligned(Args), "Pass args must sit on a 16-byte boundary; stage them with CopyTransient or AllocTransient.");
        if (Args != 0)
        {
            Vk().CmdPushConstants(Cmd, GDevice->PipelineLayout, VK_SHADER_STAGE_ALL, 0, sizeof(VkDeviceAddress), &Args);
        }
    }

    static VkDrawIndirect2InfoKHR StridedDrawInfo(GPUPtr Ptr, uint32 DrawCount, uint32 Stride)
    {
        return VkDrawIndirect2InfoKHR
        {
            .sType        = VK_STRUCTURE_TYPE_DRAW_INDIRECT_2_INFO_KHR,
            .addressRange = StridedRange(Ptr, (uint64)DrawCount * Stride, Stride),
            .addressFlags = kEngineAddressFlags,
            .drawCount    = DrawCount,
        };
    }

    static constexpr VkImageSubresourceRange FullSubresourceRange(VkImageAspectFlags Aspect)
    {
        return { Aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    }

    static VkComponentMapping ComponentMappingFor(ETextureSwizzle Swizzle)
    {
        switch (Swizzle)
        {
        case ETextureSwizzle::Grayscale:
            return { VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_ONE };
        case ETextureSwizzle::Alpha:
            return { VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R };
        case ETextureSwizzle::Identity:
            break;
        }
        return { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY };
    }

    static VkImageView CreateImageView(VkImage Image, VkImageViewType Type, VkFormat Format, const VkImageSubresourceRange& Range,
        ETextureSwizzle Swizzle = ETextureSwizzle::Identity)
    {
        const VkImageViewCreateInfo Info
        {
            .sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext            = nullptr,
            .flags            = 0,
            .image            = Image,
            .viewType         = Type,
            .format           = Format,
            .components       = ComponentMappingFor(Swizzle),
            .subresourceRange = Range,
        };

        VkImageView View = VK_NULL_HANDLE;
        VK_CHECK(Vk().CreateImageView(*GDevice, &Info, Vulkan::HostAllocator(), &View));
        return View;
    }

    static void CopyBlockName(char (&Dest)[kMaxBlockNameLength], const char* Name)
    {
        if (Name == nullptr)
        {
            Dest[0] = '\0';
            return;
        }

        std::snprintf(Dest, kMaxBlockNameLength, "%s", Name);
    }

    static bool CopyTrafficArmed()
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
        for (const auto& [Address, Record] : GDevice->AllocationLedger)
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
        FScopeLock Lock(GDevice->TextureLedgerMutex);
        if (const FTextureRecord* Record = GDevice->TextureLedger.Find(Texture.Handle); Record != nullptr)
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
        FDeviceImpl::FCopyTraffic& Traffic = GDevice->CopyTraffic;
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
    static void RecordBufferCopyLocked(GPUPtr Source, GPUPtr Dest, uint64 Bytes)
    {
        const ECopyTraffic Kind = IsHostMemoryLocked(Dest)   ? ECopyTraffic::DeviceToHost
                                : IsHostMemoryLocked(Source) ? ECopyTraffic::HostToDevice
                                                             : ECopyTraffic::DeviceToDevice;
        RecordCopyTraffic(Kind, Bytes, LedgerNameLocked(Dest));
    }

    static void RecordBufferCopy(GPUPtr Source, GPUPtr Dest, uint64 Bytes)
    {
        FReadScopeLock Lock(GDevice->MemoryMutex);
        RecordBufferCopyLocked(Source, Dest, Bytes);
    }

    static void RecordBufferWrite(ECopyTraffic Kind, GPUPtr Dest, uint64 Bytes)
    {
        FReadScopeLock Lock(GDevice->MemoryMutex);
        RecordCopyTraffic(Kind, Bytes, LedgerNameLocked(Dest));
    }

    static void RecordTextureCopy(ECopyTraffic Kind, FTextureH Dest, uint64 Bytes)
    {
        char Name[kMaxBlockNameLength];
        TextureTrafficName(Dest, Name);
        RecordCopyTraffic(Kind, Bytes, Name);
    }

    static void LogCopyTrafficFrame()
    {
        FDeviceImpl::FCopyTraffic& Traffic = GDevice->CopyTraffic;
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

#if USING(WITH_EDITOR)
    // Allocated once and overwritten forever after, since this runs on the free path.
    static void RecordFreedBlockLocked(GPUPtr Device, uint64 Size, const char* Name)
    {
        TVector<FFreedBlock>& Ring = GDevice->FreedBlocks;
        if (static_cast<uint32>(Ring.Num()) < kFreedBlockHistory)
        {
            Ring.SetNum(kFreedBlockHistory);
            for (FFreedBlock& Entry : Ring)
            {
                Entry.Device = 0;
                Entry.Size   = 0;
            }
        }

        FFreedBlock& Entry  = Ring[GDevice->FreedBlockCursor];
        Entry.Device        = Device;
        Entry.Size          = Size;
        Entry.SubmitOrdinal = GDevice->SubmitOrdinal.load(std::memory_order_relaxed);
        CopyBlockName(Entry.Name, Name);

        GDevice->FreedBlockCursor = (GDevice->FreedBlockCursor + 1u) % kFreedBlockHistory;
    }
#endif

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

    static void ShowVulkanInitFailure(const char* Title, const FString& Message)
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
    static void EnableRequiredFeatures(TFeatures& Enabled, const TRequiredFeature<TFeatures> (&Required)[N])
    {
        for (const TRequiredFeature<TFeatures>& Feature : Required)
        {
            Enabled.*Feature.Member = VK_TRUE;
        }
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

    ICrashTracker& GetCrashTracker()
    {
        return *GDevice->CrashTracker;
    }

    void GetGPUMemoryStats(FGPUMemoryStats& Out)
    {
        Out = FGPUMemoryStats{};
        if (GDevice == nullptr)
        {
            return;
        }

        VkPhysicalDeviceMemoryProperties MemProps{};
        Vk().GetPhysicalDeviceMemoryProperties(GDevice->PhysicsDevice, &MemProps);

        Vulkan::FHeapBudget Budgets[VK_MAX_MEMORY_HEAPS];
        GDevice->MemoryAllocator.GetHeapBudgets(Budgets);

        for (uint32 HeapIndex = 0; HeapIndex < MemProps.memoryHeapCount; ++HeapIndex)
        {
            const Vulkan::FHeapBudget& Budget = Budgets[HeapIndex];

            FGPUMemoryHeapStats Heap;
            Heap.HeapIndex       = HeapIndex;
            Heap.bDeviceLocal    = (MemProps.memoryHeaps[HeapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
            Heap.BudgetBytes     = Budget.BudgetBytes;
            Heap.UsageBytes      = Budget.UsageBytes;
            Heap.AllocatedBytes  = Budget.AllocationBytes;
            Heap.BlockBytes      = Budget.BlockBytes;
            Heap.BlockCount      = Budget.BlockCount;
            Heap.AllocationCount = Budget.AllocationCount;

            for (uint32 TypeIndex = 0; TypeIndex < MemProps.memoryTypeCount; ++TypeIndex)
            {
                if (MemProps.memoryTypes[TypeIndex].heapIndex != HeapIndex)
                {
                    continue;
                }
                if (MemProps.memoryTypes[TypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
                {
                    Heap.bHostVisible = true;
                }
            }
            Heap.bReBAR = Heap.bDeviceLocal && Heap.bHostVisible && MemProps.memoryHeaps[HeapIndex].size > (256ull << 20);

            Out.TotalBudget      += Heap.BudgetBytes;
            Out.TotalUsage       += Heap.UsageBytes;
            Out.TotalAllocated   += Heap.AllocatedBytes;
            Out.TotalBlockBytes  += Heap.BlockBytes;
            Out.TotalAllocations += Heap.AllocationCount;
            Out.TotalBlocks      += Heap.BlockCount;
            Out.Heaps.Add(Heap);
        }
    }

    static const char* MemoryTypeToString(EMemoryType Type)
    {
        switch (Type)
        {
        case EMemoryType::CPUWrite: return "CPUWrite";
        case EMemoryType::CPURead:  return "CPURead";
        case EMemoryType::GPUOnly:  return "GPUOnly";
        }
        return "Unknown";
    }

    [[noreturn]] static void PanicOutOfGPUMemory(const char* What, VkResult Result)
    {
        FGPUMemoryStats Stats;
        GetGPUMemoryStats(Stats);

        LOG_CRITICAL("GPU OUT OF MEMORY allocating {}: {}", What, Vulkan::VkResultToString(Result));
        for (const FGPUMemoryHeapStats& Heap : Stats.Heaps)
        {
            const char* Kind = Heap.bReBAR      ? "Device (ReBAR)"
                             : Heap.bDeviceLocal ? (Heap.bHostVisible ? "Device (BAR)" : "Device")
                             : "Host";

            LOG_CRITICAL("  Heap {} {}: {} / {} MiB used, {} allocations across {} blocks.",
                Heap.HeapIndex, Kind, Heap.UsageBytes >> 20, Heap.BudgetBytes >> 20, Heap.AllocationCount, Heap.BlockCount);
        }

        PANIC("GPU out of memory allocating {}.", What);
        std::unreachable();
    }

    // Share of a small (non-ReBAR) CPU-visible VRAM aperture that any one CPU-write ring may reserve.
    static constexpr uint64 kCPUWriteApertureDivisor = 4;
    static constexpr uint64 kMinCPUWriteSlice        = 8 * Constants::kMiB;

    uint64 GetCPUWriteSliceCap(uint32 SliceCount)
    {
        if (GDevice == nullptr || SliceCount == 0)
        {
            return ~0ull;
        }

        FGPUMemoryStats Stats;
        GetGPUMemoryStats(Stats);

        uint64 Aperture = 0;
        for (const FGPUMemoryHeapStats& Heap : Stats.Heaps)
        {
            if (!Heap.bDeviceLocal || !Heap.bHostVisible)
            {
                continue;
            }
            if (Heap.bReBAR)
            {
                return ~0ull;
            }
            Aperture = Math::Max(Aperture, Heap.BudgetBytes);
        }

        // With no host-visible VRAM heap, a CPU write already lands in system memory.
        if (Aperture == 0)
        {
            return ~0ull;
        }

        const uint64 PerSlice = (Aperture / kCPUWriteApertureDivisor) / SliceCount;
        return Math::Max(kMinCPUWriteSlice, (PerSlice / Constants::kMiB) * Constants::kMiB);
    }

    uint64 Internal::ClampCPUWriteSlice(const char* RingName, uint64 DesiredSliceSize, uint32 SliceCount)
    {
        const uint64 Cap = GetCPUWriteSliceCap(SliceCount);
        if (Cap >= DesiredSliceSize)
        {
            return DesiredSliceSize;
        }

        uint64 Aperture = 0;
        FGPUMemoryStats Stats;
        GetGPUMemoryStats(Stats);
        for (const FGPUMemoryHeapStats& Heap : Stats.Heaps)
        {
            if (Heap.bDeviceLocal && Heap.bHostVisible)
            {
                Aperture = Math::Max(Aperture, Heap.BudgetBytes);
            }
        }

        LOG_DISPLAY("RHI: {} ring clamped {} MiB -> {} MiB/slice x{} (ReBAR off, {} MiB CPU-visible aperture).",
            RingName, DesiredSliceSize >> 20, Cap >> 20, SliceCount, Aperture >> 20);
        return Cap;
    }

#if USING(WITH_EDITOR)
    void GetGPUAllocations(TVector<FGPUAllocationInfo>& Out)
    {
        Out.Reset();
        if (GDevice == nullptr)
        {
            return;
        }

        {
            FReadScopeLock Lock(GDevice->MemoryMutex);
            Out.Reserve(GDevice->AllocationLedger.Num());

            for (const auto& [Address, Record] : GDevice->AllocationLedger)
            {
                FGPUAllocationInfo& Alloc = Out.AddDefaultedGetRef();
                Alloc.Kind   = EGPUAllocationKind::Buffer;
                Alloc.Size   = Record.Size;
                Alloc.Memory = Record.MemType;
                std::snprintf(Alloc.Name, kMaxGPUAllocationName, "%s", Record.Name);
            }
        }

        {
            FScopeLock Lock(GDevice->TextureLedgerMutex);
            Out.Reserve(Out.Num() + GDevice->TextureLedger.Num());

            for (const auto& [Handle, Record] : GDevice->TextureLedger)
            {
                FGPUAllocationInfo& Alloc = Out.AddDefaultedGetRef();
                Alloc.Kind = EGPUAllocationKind::Texture;
                Alloc.Size = Record.Size;
                Alloc.Desc = Record.Desc;
                std::snprintf(Alloc.Name, kMaxGPUAllocationName, "%s", Record.Name);
            }
        }
    }
#endif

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
            Handles.Backend = EBackend::Vulkan;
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
            FCommandList& List = GDevice->CommandLists[CommandList];
            ForgetBoundState(List);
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

        void RegisterDeviceCreationRequest(const FDeviceCreationRequest& Request)
        {
            GPendingDeviceRequests.Add(Request);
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

    // The engine's single descriptor set (sampler, sampled, storage) and the one pipeline layout on it.
    static void CreateBindlessLayout()
    {
    VkPhysicalDeviceDescriptorIndexingProperties IndexingLimits{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES };
    VkPhysicalDeviceProperties2 DeviceProperties{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &IndexingLimits };
    Vk().GetPhysicalDeviceProperties2(GDevice->PhysicsDevice, &DeviceProperties);

    GDevice->SampledHeapCapacity = Math::Min(kMaxSampledTextureHeapSize,
        Math::Min(IndexingLimits.maxDescriptorSetUpdateAfterBindSampledImages, IndexingLimits.maxPerStageDescriptorUpdateAfterBindSampledImages));
    GDevice->StorageHeapCapacity = Math::Min(kMaxStorageTextureHeapSize,
        Math::Min(IndexingLimits.maxDescriptorSetUpdateAfterBindStorageImages, IndexingLimits.maxPerStageDescriptorUpdateAfterBindStorageImages));
    LOG_INFO("RHI: bindless heap holds {} sampled and {} storage images.", GDevice->SampledHeapCapacity, GDevice->StorageHeapCapacity);

    constexpr auto Flags =    VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT
                            | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT
                            | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    
    VkDescriptorBindingFlags VariableFlag[] = 
    {
        Flags,
        Flags,
        Flags,
    };
    
    VkDescriptorSetLayoutBindingFlagsCreateInfo BindingFlags
    {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        .pNext = nullptr,
        .bindingCount = std::size(VariableFlag),
        .pBindingFlags = VariableFlag
    };
    
    VkDescriptorPoolSize Pools[] =
    {
        {
            .type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            .descriptorCount = GDevice->SampledHeapCapacity * kFramesInFlight
        },
        {
            .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .descriptorCount = GDevice->StorageHeapCapacity * kFramesInFlight
        },
        {
            .type = VK_DESCRIPTOR_TYPE_SAMPLER,
            .descriptorCount = kMaxNumSamplers * kFramesInFlight
        }
    };
    
    VkDescriptorSetLayoutBinding Bindings[] = 
    {
        {
            .binding            = kSamplerBindingSlot,
            .descriptorType     = VK_DESCRIPTOR_TYPE_SAMPLER,
            .descriptorCount    = kMaxNumSamplers,
            .stageFlags         = VK_SHADER_STAGE_ALL,
            .pImmutableSamplers = nullptr,
        },
        {
            .binding            = kImageBindingSlot,
            .descriptorType     = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            .descriptorCount    = GDevice->SampledHeapCapacity,
            .stageFlags         = VK_SHADER_STAGE_ALL,
            .pImmutableSamplers = nullptr
        },
        {
            .binding            = kRWImageBindingSlot,
            .descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .descriptorCount    = GDevice->StorageHeapCapacity,
            .stageFlags         = VK_SHADER_STAGE_ALL,
            .pImmutableSamplers = nullptr
        },
    };
    
    VkDescriptorSetLayoutCreateInfo LayoutInfo
    {
        .sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext          = &BindingFlags,
        .flags          = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
        .bindingCount   = std::size(Bindings),
        .pBindings      = Bindings
    };
    
    VkDescriptorPoolCreateInfo PoolInfo
    {
        .sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .pNext          = nullptr,
        .flags          = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
        .maxSets        = kMaxNumTextureHeaps * kFramesInFlight,
        .poolSizeCount  = std::size(Pools),
        .pPoolSizes     = Pools
    };

    Vk().CreateDescriptorSetLayout(*GDevice, &LayoutInfo, Vulkan::HostAllocator(), &GDevice->DescriptorLayout);
    Vk().CreateDescriptorPool(*GDevice, &PoolInfo, Vulkan::HostAllocator(), &GDevice->DescriptorPool);
    
    // Offset 8 is the scene root that only CmdSetSceneRoot touches. Mirrors FRHIRoot in GlobalRHI.slang.
    VkPushConstantRange PushConstantRanges
    {
        .stageFlags = VK_SHADER_STAGE_ALL,
        .offset = 0,
        .size = 5 * sizeof(VkDeviceAddress)
    };
    
    VkPipelineLayoutCreateInfo CreateInfo
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .setLayoutCount = 1,
        .pSetLayouts = &GDevice->DescriptorLayout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &PushConstantRanges
    };
    
    VK_CHECK(Vk().CreatePipelineLayout(*GDevice, &CreateInfo, Vulkan::HostAllocator(), &GDevice->PipelineLayout));
    }

    // A cache file is only handed to the driver when this exact driver and device wrote it.
    static bool IsPipelineCacheCompatible(const TVector<uint8>& Data)
    {
        if (static_cast<size_t>(Data.Num()) < sizeof(VkPipelineCacheHeaderVersionOne))
        {
            return false;
        }
        VkPipelineCacheHeaderVersionOne Header;
        Memory::Memcpy(&Header, Data.GetData(), sizeof(Header));
        const VkPhysicalDeviceProperties& Props = GDevice->Properties;
        return Header.headerSize >= sizeof(Header)
            && Header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE
            && Header.vendorID == Props.vendorID
            && Header.deviceID == Props.deviceID
            && Memory::Memcmp(Header.pipelineCacheUUID, Props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
    }

    static void ReadPipelineCache(const FString& Path, TVector<uint8>& Data)
    {
        const FStringView PathView(*Path, Path.Len());
        if (Path.IsEmpty() || !Paths::Exists(PathView) || !FileHelper::LoadFileToArray(Data, PathView))
        {
            Data.Reset();
        }
    }

    static void CreatePipelineCache(const FString& Path, TVector<uint8>& Data)
    {
        GDevice->PipelineCachePath = Path;

        if (!Data.IsEmpty() && !IsPipelineCacheCompatible(Data))
        {
            LOG_INFO("RHI: the pipeline cache at {} was written by another driver or GPU and is ignored.", Path);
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
        if (Vk().CreatePipelineCache(*GDevice, &Info, Vulkan::HostAllocator(), &GDevice->PipelineCache) != VK_SUCCESS)
        {
            // Pipelines still build without one, only slower on the next launch.
            GDevice->PipelineCache = VK_NULL_HANDLE;
            LOG_WARN("RHI: could not create a pipeline cache; pipelines will not persist between runs.");
            return;
        }
        LOG_INFO("RHI: pipeline cache {} ({} KiB).", Data.IsEmpty() ? "started empty" : "loaded", (uint32)(Data.Num() / 1024));
    }

    // One pool per queue and frame slot, holding the image-init transitions that submit prepends.
    static void CreateTransientCommandPools()
    {
    for (uint32 QueueIndex = 0; QueueIndex < 3; ++QueueIndex)
    {
        VkCommandPoolCreateInfo TransientPoolInfo
        {
            .sType              = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .pNext              = nullptr,
            .flags              = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
            .queueFamilyIndex   = GDevice->QueueFamilies[QueueIndex]
        };
        for (FDeviceImpl::FTransientRing& Ring : GDevice->TransientRings[QueueIndex])
        {
            VK_CHECK(Vk().CreateCommandPool(*GDevice, &TransientPoolInfo, Vulkan::HostAllocator(), &Ring.Pool));
        }
    }
    }

    // One Tracy context per queue that can timestamp, named so the profiler labels its lanes.
    static void InitializeGPUProfilerContexts()
    {
#if defined(TRACY_ENABLE)
    {
        uint32 FamilyCount = 0;
        Vk().GetPhysicalDeviceQueueFamilyProperties(GDevice->PhysicsDevice, &FamilyCount, nullptr);
        TVector<VkQueueFamilyProperties> Families(FamilyCount);
        Vk().GetPhysicalDeviceQueueFamilyProperties(GDevice->PhysicsDevice, &FamilyCount, Families.GetData());

        auto CreateQueueContext = [&](EQueueType Queue, const char* Name, uint32 NameLength)
        {
            const uint32 QueueIndex  = (uint32)Queue;
            const uint32 QueueFamily = GDevice->QueueFamilies[QueueIndex];

            if (QueueFamily >= FamilyCount || Families[QueueFamily].timestampValidBits == 0)
            {
                LOG_WARN("Queue '{}' reports no valid timestamp bits; GPU zones disabled for it.", Name);
                return;
            }

            // Tracy re-begins this buffer for calibration, so the pool must allow per-buffer resets.
            const VkCommandPoolCreateInfo TracyPoolInfo
            {
                .sType              = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .pNext              = nullptr,
                .flags              = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                .queueFamilyIndex   = QueueFamily
            };
            VkCommandPool TracyPool = VK_NULL_HANDLE;
            VK_CHECK(Vk().CreateCommandPool(*GDevice, &TracyPoolInfo, Vulkan::HostAllocator(), &TracyPool));

            VkCommandBufferAllocateInfo TracyAllocInfo
            {
                .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .commandPool        = TracyPool,
                .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                .commandBufferCount = 1
            };
            VkCommandBuffer TracyCmd = VK_NULL_HANDLE;
            VK_CHECK(Vk().AllocateCommandBuffers(*GDevice, &TracyAllocInfo, &TracyCmd));

            tracy::VkCtx* Context = TracyVkContext(GDevice->Instance, GDevice->PhysicsDevice, GDevice->Device,
                GDevice->Queues[QueueIndex], TracyCmd, Vk().GetInstanceProcAddr, Vk().GetDeviceProcAddr);
            TracyVkContextName(Context, Name, (uint16_t)NameLength);

            GTracyGPUContexts[QueueIndex]   = Context;
            GTracyOwnedContexts[QueueIndex] = Context;

            // TEMPORARY DIAGNOSTIC (leaked query pool at vkDestroyDevice).
            LOG_DISPLAY("Tracy ctx '{}' queue {} -> ctx {:#x}, query pool {:#x}",
                Name, QueueIndex, (uint64)(uintptr_t)Context, (uint64)Context->GetQueryPool());

            Vk().DestroyCommandPool(*GDevice, TracyPool, Vulkan::HostAllocator());
        };

        CreateQueueContext(EQueueType::Graphics, "Graphics", 8);

        if (HasDedicatedQueue(EQueueType::Compute))
        {
            CreateQueueContext(EQueueType::Compute, "Async Compute", 13);
        }
        else
        {
            GTracyGPUContexts[(uint32)EQueueType::Compute] = GTracyGPUContexts[(uint32)EQueueType::Graphics];
        }
    }
#endif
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
        if (Texture->Memory.IsValid())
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
    
    GDevice->TextureHeaps.SetDtor([](FTextureHeap* Heap)
    {
        Vk().FreeDescriptorSets(*GDevice, Heap->DescriptorPool, kFramesInFlight, Heap->DescriptorSets);

        // Sampled slots reference texture-owned views, and only RW views and samplers are heap-owned.
        for (VkImageView View : Heap->RWImageViews)
        {
            if (View != VK_NULL_HANDLE)
            {
                Vk().DestroyImageView(*GDevice, View, Vulkan::HostAllocator());
            }
        }

        for (VkSampler Sampler : Heap->Samplers)
        {
            if (Sampler != VK_NULL_HANDLE)
            {
                Vk().DestroySampler(*GDevice, Sampler, Vulkan::HostAllocator());
            }
        }

        Heap->~FTextureHeap();

    });
    
    GDevice->CommandLists.SetDtor([](FCommandList* CommandList)
    {
        Vk().DestroyCommandPool(*GDevice, CommandList->Pool, Vulkan::HostAllocator());

        CommandList->~FCommandList();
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

    // Aborts with a readable dialog rather than a null-dispatch crash when there is no usable loader.
    static void CheckVulkanLoader(const FDeviceDesc& DeviceDesc)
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

    if (!GDevice->Api.OpenLoader())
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
    static uint32 CreateInstance(const FDeviceDesc& DeviceDesc)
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
                GSurfaceMaintenance1Available = true;
            }

            // Lists the HDR color spaces among a surface's formats, without which no swapchain can present HDR10.
            if (HasInstanceExt(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
            {
                InstanceExtensions.Add(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
                GDevice->bSwapchainColorSpace = true;
            }
        }

        if (!GPendingDeviceRequests.IsEmpty())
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

            for (const Native::FDeviceCreationRequest& Request : GPendingDeviceRequests)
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

        const VkResult InstanceResult = Vk().CreateInstance(&InstanceInfo, Vulkan::HostAllocator(), &GDevice->Instance);
        if (InstanceResult != VK_SUCCESS)
        {
            ShowVulkanInitFailure("Vulkan Instance Creation Failed",
                FString("Failed to create a Vulkan 1.4 instance: ") + Vulkan::VkResultToString(InstanceResult));
            std::abort();
        }

        GDevice->Api.LoadInstance(GDevice->Instance);

        if (DeviceDesc.bValidation && Vk().CreateDebugUtilsMessengerEXT != nullptr)
        {
            VK_CHECK(Vk().CreateDebugUtilsMessengerEXT(GDevice->Instance, &MessengerInfo, Vulkan::HostAllocator(), &GDevice->DebugMessenger));
        }

        return ValidationLayerVersion;
    }

    // Picks the best GPU that satisfies the caller's required features and can present.
    static void SelectPhysicalDevice(const FDeviceDesc& DeviceDesc)
    {
        uint32 GpuCount = 0;
        Vk().EnumeratePhysicalDevices(GDevice->Instance, &GpuCount, nullptr);
        TVector<VkPhysicalDevice> Gpus(GpuCount);
        Vk().EnumeratePhysicalDevices(GDevice->Instance, &GpuCount, Gpus.GetData());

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

        GDevice->PhysicsDevice = Best;
        Vk().GetPhysicalDeviceProperties(Best, &GDevice->Properties);

        // The selection loop stayed quiet so a rejected candidate's limits cannot be mistaken for these.
        const FDeviceSuitability Chosen = EvaluateDeviceSuitability(Best, DeviceDesc, GDevice->Properties, true);

        FDeviceCaps& Caps = GDevice->Caps;
        const VkPhysicalDeviceProperties& Props = GDevice->Properties;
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
            GDevice->Properties.deviceName, Chosen.DeviceLocalMemoryBytes >> 20);

        VkPhysicalDeviceDriverProperties DriverProperties{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
        VkPhysicalDeviceProperties2 DriverQuery{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &DriverProperties };
        Vk().GetPhysicalDeviceProperties2(Best, &DriverQuery);

        // driverVersion is packed differently by each vendor, so the raw value goes out beside the vendor's own string.
        LOG_DISPLAY("GPU driver: {} {} (driverVersion 0x{:08X}, vendor 0x{:04X}, device 0x{:04X}).",
            DriverProperties.driverName, DriverProperties.driverInfo, GDevice->Properties.driverVersion,
            GDevice->Properties.vendorID, GDevice->Properties.deviceID);

        GDevice->Caps.bMeshShaders        = Chosen.bMeshCapable;
        GDevice->MeshRequiredSubgroupSize = Chosen.MeshRequiredSubgroupSize;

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
                GDevice->ComputeRequiredSubgroupSize = ComputeSubgroupWidth;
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
        GDevice->Caps.MaxMeshWorkGroupCount = Math::Min(kMaxMeshGroupsPerDraw,
                                          Math::Min(Chosen.MaxMeshWorkGroupCount, Chosen.MaxMeshWorkGroupTotalCount));

        // AMD reports a higher limit but an indirect mesh draw past 65535 groups wraps to the remainder, dropping meshlets.
        constexpr uint32 AmdVendorId                  = 0x1002u;
        constexpr uint32 kAmdMaxIndirectMeshGroups    = 65535u;
        if (GDevice->Properties.vendorID == AmdVendorId && GDevice->Caps.MaxMeshWorkGroupCount > kAmdMaxIndirectMeshGroups)
        {
            GDevice->Caps.MaxMeshWorkGroupCount = kAmdMaxIndirectMeshGroups;
            LOG_DISPLAY("RHI: mesh draws capped at {} workgroups each, since AMD wraps larger indirect counts.", kAmdMaxIndirectMeshGroups);
        }
    }

    // Aliases compute and transfer onto graphics when the device exposes no dedicated family.
    static void BindQueues(uint32 GraphicsFamily, uint32 ComputeFamily, uint32 TransferFamily)
    {
        VkQueue GraphicsQueue = VK_NULL_HANDLE;
        Vk().GetDeviceQueue(GDevice->Device, GraphicsFamily, 0, &GraphicsQueue);

        VkQueue ComputeQueue = GraphicsQueue;
        uint32  ComputeQueueFamily = GraphicsFamily;
        if (ComputeFamily != Constants::kIndexNoneU32)
        {
            Vk().GetDeviceQueue(GDevice->Device, ComputeFamily, 0, &ComputeQueue);
            ComputeQueueFamily = ComputeFamily;
        }
        else
        {
            LOG_DISPLAY("No dedicated compute queue family; routing compute submissions to the graphics queue.");
        }

        VkQueue TransferQueue = GraphicsQueue;
        uint32  TransferQueueFamily = GraphicsFamily;
        if (TransferFamily != Constants::kIndexNoneU32)
        {
            Vk().GetDeviceQueue(GDevice->Device, TransferFamily, 0, &TransferQueue);
            TransferQueueFamily = TransferFamily;
        }
        else
        {
            LOG_DISPLAY("No dedicated transfer queue family; routing transfer submissions to a shared queue.");
        }

        GDevice->Queues[(uint32)EQueueType::Graphics] = GraphicsQueue;
        GDevice->Queues[(uint32)EQueueType::Compute]  = ComputeQueue;
        GDevice->Queues[(uint32)EQueueType::Transfer] = TransferQueue;

        GDevice->QueueFamilies[(uint32)EQueueType::Graphics] = GraphicsFamily;
        GDevice->QueueFamilies[(uint32)EQueueType::Compute]  = ComputeQueueFamily;
        GDevice->QueueFamilies[(uint32)EQueueType::Transfer] = TransferQueueFamily;

        GDevice->QueueLockIndex[(uint32)EQueueType::Graphics] = (uint32)EQueueType::Graphics;
        GDevice->QueueLockIndex[(uint32)EQueueType::Compute]  = (ComputeFamily != Constants::kIndexNoneU32)
            ? (uint32)EQueueType::Compute  : (uint32)EQueueType::Graphics;
        GDevice->QueueLockIndex[(uint32)EQueueType::Transfer] = (TransferFamily != Constants::kIndexNoneU32)
            ? (uint32)EQueueType::Transfer : (uint32)EQueueType::Graphics;

        uint32 FamilyCount = 0;
        Vk().GetPhysicalDeviceQueueFamilyProperties(GDevice->PhysicsDevice, &FamilyCount, nullptr);
        TVector<VkQueueFamilyProperties> Families(FamilyCount);
        Vk().GetPhysicalDeviceQueueFamilyProperties(GDevice->PhysicsDevice, &FamilyCount, Families.GetData());
        for (uint32 QueueIndex = 0; QueueIndex < 3; ++QueueIndex)
        {
            const uint32 Family = GDevice->QueueFamilies[QueueIndex];
            const bool bKnown = Family < FamilyCount;
            GDevice->bQueueTimestamps[QueueIndex]    = bKnown && Families[Family].timestampValidBits != 0;
            GDevice->bQueueResetsQueries[QueueIndex] = GDevice->bQueueTimestamps[QueueIndex]
                && (Families[Family].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != 0;
        }

        GDevice->NumSharedQueueFamilies = 0;
        GDevice->SharedQueueFamilies[GDevice->NumSharedQueueFamilies++] = GraphicsFamily;
        if (ComputeFamily != Constants::kIndexNoneU32)
        {
            GDevice->SharedQueueFamilies[GDevice->NumSharedQueueFamilies++] = ComputeFamily;
        }
        if (TransferFamily != Constants::kIndexNoneU32)
        {
            GDevice->SharedQueueFamilies[GDevice->NumSharedQueueFamilies++] = TransferFamily;
        }

        LOG_DISPLAY("Queue families: graphics {}, compute {}, transfer {}. Async compute {}, async transfer {}.",
            GraphicsFamily, ComputeQueueFamily, TransferQueueFamily,
            HasDedicatedQueue(EQueueType::Compute)  ? "available" : "unavailable (aliased to graphics)",
            HasDedicatedQueue(EQueueType::Transfer) ? "available" : "unavailable (aliased to graphics)");
    }

    // The queues after the engine's own in Family, created with it by CreateDevice.
    static void BindUserQueues(uint32 Family, uint32 Spare, EQueueType Type)
    {
        for (uint32 Index = 1; Index <= Spare; ++Index)
        {
            FDeviceImpl::FUserQueue& UserQueue = GDevice->UserQueues[GDevice->NumUserQueues++];
            Vk().GetDeviceQueue(GDevice->Device, Family, Index, &UserQueue.Queue);
            UserQueue.Type = Type;
        }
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

        GLogCopies = Global::GCommandLine != nullptr && Global::GCommandLine->Has("logcopies");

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
            if (GSurfaceMaintenance1Available)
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

            for (const Native::FDeviceCreationRequest& Request : GPendingDeviceRequests)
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

        VkPhysicalDeviceFeatures Features10             = {};
        EnableRequiredFeatures(Features10, kRequiredFeatures10);
        Features10.wideLines                            = Supported2.features.wideLines;
        Features10.geometryShader                       = Supported2.features.geometryShader;

        VkPhysicalDeviceVulkan11Features Features11{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
        EnableRequiredFeatures(Features11, kRequiredFeatures11);
        Features11.storageBuffer16BitAccess = Supported11.storageBuffer16BitAccess;

        VkPhysicalDeviceVulkan12Features Features12{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        EnableRequiredFeatures(Features12, kRequiredFeatures12);

        const bool bCaptureReplayRequested = Algo::AnyOf(GPendingDeviceRequests, [](const Native::FDeviceCreationRequest& Request) { return Request.bBufferDeviceAddressCaptureReplay; });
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

        VkPhysicalDeviceVulkan13Features Features13{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        EnableRequiredFeatures(Features13, kRequiredFeatures13);
        Features13.subgroupSizeControl = GDevice->MeshRequiredSubgroupSize != 0 || GDevice->ComputeRequiredSubgroupSize != 0;

        VkPhysicalDeviceVulkan14Features Features14{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES };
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
            GDevice->bDeviceAddressCommands = true;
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

        for (const Native::FDeviceCreationRequest& Request : GPendingDeviceRequests)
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
        PipelineCacheRead.Join();
        CreatePipelineCache(DeviceDesc.PipelineCachePath, PipelineCacheData);

        CreateTransientCommandPools();


        InitializeGPUProfilerContexts();
        RegisterHandleDestructors();
    }

    void Internal::FreeDevice()
    {
        Vk().DeviceWaitIdle(*GDevice);

#if defined(TRACY_ENABLE)
        for (uint32 QueueIndex = 0; QueueIndex < 3; ++QueueIndex)
        {
            if (GTracyOwnedContexts[QueueIndex] != nullptr)
            {
                TracyVkDestroy(GTracyOwnedContexts[QueueIndex]);
                GTracyOwnedContexts[QueueIndex] = nullptr;
            }
            GTracyGPUContexts[QueueIndex] = nullptr;
        }
#endif

        GDevice->Swapchains.Clear();
        GDevice->Surfaces.Clear();
        GDevice->Semaphores.Clear();
        GDevice->Pipelines.Clear();
        GDevice->Textures.Clear();
        GDevice->TextureHeaps.Clear();
        GDevice->CommandLists.Clear();
#if defined(LUMINA_WITH_GPU_PROFILING)
        GDevice->QueryPools.Clear();
#endif

        StopReleaseWorker();

        LOG_INFO("RHI: {} buffers at shutdown ({} pooled pages, {} dedicated).",
                 GDevice->MemoryPages.Num() + GDevice->DedicatedBlocks.Num(), GDevice->MemoryPages.Num(), GDevice->DedicatedBlocks.Num());
#if USING(WITH_EDITOR)
        LOG_INFO("RHI: {} allocations over the session, {} live at peak.", GDevice->MallocCount, GDevice->PeakLiveAllocations);
#endif

        for (TVector<FMemoryBlock>* Blocks : { &GDevice->MemoryPages, &GDevice->DedicatedBlocks })
        {
            for (FMemoryBlock& Block : *Blocks)
            {
                Vk().DestroyBuffer(GDevice->Device, Block.Buffer, Vulkan::HostAllocator());
                GDevice->MemoryAllocator.Free(Block.Memory);
            }
        }
        GDevice->MemoryPages.Reset();
        for (TVector<int32>& Order : GDevice->PageOrder)
        {
            Order.Reset();
        }
        GDevice->DedicatedBlocks.Reset();
        GDevice->AllocationLedger.Reset();
        GMemoryBlockGeneration.fetch_add(1, std::memory_order_release);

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

    // Caller holds HeapMutex and the queue locks, or has otherwise guaranteed the device is idle.
    static void ResetTransientRing(FDeviceImpl::FTransientRing& Ring)
    {
        if (Ring.Used != 0)
        {
            VK_CHECK(Vk().ResetCommandPool(*GDevice, Ring.Pool, 0));
            Ring.Used = 0;
        }
    }

    // After the slot's timelines are waited and before its retire queue drains, so no deferred view is freed first.
    void Internal::ApplyDeferredHeapWrites(uint32 Slot)
    {
        const uint32 Copy = Slot % kFramesInFlight;

        FScopeLock Lock(GDevice->HeapMutex);
        GDevice->TextureHeaps.ForEachLive([&](FTextureHeap& HeapData)
        {
            TVector<FDeferredSampledWrite>& Pending = HeapData.DeferredWrites[Copy];
            if (Pending.IsEmpty())
            {
                return;
            }

            // A level load can register thousands of textures at once, so the writes go out a fixed batch at a time.
            constexpr uint32 kWriteBatch = 256;
            VkDescriptorImageInfo Infos[kWriteBatch];
            VkWriteDescriptorSet  Writes[kWriteBatch];
            uint32 Count = 0;

            for (const FDeferredSampledWrite& Write : Pending)
            {
                const bool bSampler = Write.Sampler != VK_NULL_HANDLE;
                Infos[Count] = bSampler
                    ? VkDescriptorImageInfo{ Write.Sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED }
                    : VkDescriptorImageInfo{ VK_NULL_HANDLE, Write.View, VK_IMAGE_LAYOUT_GENERAL };
                Writes[Count] = VkWriteDescriptorSet
                {
                    .sType              = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .pNext              = nullptr,
                    .dstSet             = HeapData.DescriptorSets[Copy],
                    .dstBinding         = (uint32)(bSampler ? kSamplerBindingSlot : kImageBindingSlot),
                    .dstArrayElement    = Write.Slot,
                    .descriptorCount    = 1,
                    .descriptorType     = bSampler ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                    .pImageInfo         = &Infos[Count],
                    .pBufferInfo        = nullptr,
                    .pTexelBufferView   = nullptr
                };

                if (++Count == kWriteBatch)
                {
                    Vk().UpdateDescriptorSets(*GDevice, Count, Writes, 0, nullptr);
                    Count = 0;
                }
            }

            if (Count > 0)
            {
                Vk().UpdateDescriptorSets(*GDevice, Count, Writes, 0, nullptr);
            }
            Pending.Reset();
            HeapData.DeferredWriteIndex[Copy].Reset();
        });
    }

    // Called once this slot's timelines are waited, when everything recorded into it is known done.
    void Internal::RetireSlot(uint32 Slot)
    {
        for (uint32 QueueIndex = 0; QueueIndex < 3; ++QueueIndex)
        {
            FScopeLock RingLock(GDevice->TransientRingMutexes[QueueIndex]);
            ResetTransientRing(GDevice->TransientRings[QueueIndex][Slot]);
        }

        GDevice->CurrentRetireSlot.store(Slot, std::memory_order_release);

        if (CopyTrafficArmed())
        {
            LogCopyTrafficFrame();
        }
    }

    void WaitDeviceIdle()
    {
        Internal::WaitPendingPresent();
        FAllQueuesLock QueueLock;
        Vk().DeviceWaitIdle(*GDevice);

        for (auto& QueueRings : GDevice->TransientRings)
        {
            for (FDeviceImpl::FTransientRing& Ring : QueueRings)
            {
                ResetTransientRing(Ring);
            }
        }
    }

    uint64 GetSemaphoreValue(FSemaphoreH Semaphore)
    {
        uint64 Value = 0;
        VK_CHECK(Vk().GetSemaphoreCounterValue(*GDevice, GDevice->Semaphores[Semaphore].Semaphore, &Value));
        return Value;
    }

    void WaitSemaphore(FSemaphoreH Semaphore, uint64 Value)
    {
        VkSemaphore VulkanSemaphore = GDevice->Semaphores[Semaphore].Semaphore;
        
        VkSemaphoreWaitInfo WaitInfo
        {
            .sType              = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
            .pNext              = nullptr,
            .flags              = 0,
            .semaphoreCount     = 1,
            .pSemaphores        = &VulkanSemaphore,
            .pValues            = &Value
        };
        
        VK_CHECK(Vk().WaitSemaphores(*GDevice, &WaitInfo, UINT64_MAX));
    }

    static void NameObject(VkObjectType Type, uint64 Handle, const char* Name);

    // Creates the buffer, binds its memory and resolves the device address. Leaves Suballocator null.
    static bool CreateBackingBlock(uint64 Size, EMemoryType Type, FMemoryBlock& Out)
    {
        NoteDriverAllocation();

        VkBufferCreateInfo BufferInfo = {};
        BufferInfo.sType  = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        BufferInfo.size   = Size;
        BufferInfo.usage  = kDefaultBufferUsages;

        if (GDevice->NumSharedQueueFamilies > 1)
        {
            BufferInfo.sharingMode           = VK_SHARING_MODE_CONCURRENT;
            BufferInfo.queueFamilyIndexCount = GDevice->NumSharedQueueFamilies;
            BufferInfo.pQueueFamilyIndices   = GDevice->SharedQueueFamilies.GetData();
        }
        else
        {
            BufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        }

        VkBuffer Buffer = VK_NULL_HANDLE;
        if (Vk().CreateBuffer(GDevice->Device, &BufferInfo, Vulkan::HostAllocator(), &Buffer) != VK_SUCCESS)
        {
            return false;
        }

        Vulkan::FMemoryAllocation Memory;
        if (!GDevice->MemoryAllocator.AllocateBuffer(Buffer, Type, Memory))
        {
            Vk().DestroyBuffer(GDevice->Device, Buffer, Vulkan::HostAllocator());
            return false;
        }

        // GPU-read memory that fell out of the BAR means every shader/transfer read crosses PCIe.
        const VkMemoryPropertyFlags Props = GDevice->MemoryAllocator.GetProperties().memoryTypes[Memory.TypeIndex].propertyFlags;
        if (Type == EMemoryType::CPUWrite && (Props & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0)
        {
            LOG_WARN_ONCE("RHI: CPUWrite allocation ({} KiB) landed in host memory instead of the ReBAR heap (budget pressure or ReBAR disabled). GPU reads of it will cross PCIe.", Size / 1024);
        }

        const VkBufferDeviceAddressInfo AddressInfo
        {
            .sType  = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .pNext  = nullptr,
            .buffer = Buffer,
        };

        Out = FMemoryBlock
        {
            .Buffer       = Buffer,
            .Memory       = Memory,
            .Host         = Memory.Mapped,
            .Device       = Vk().GetBufferDeviceAddress(*GDevice, &AddressInfo),
            .Size         = Size,
            .MemType      = Type
        };

        return true;
    }

    static uint64 PageFreeBytes(int32 PageIndex)
    {
        return GDevice->MemoryPages[PageIndex].Suballocator->GetFreeBytes();
    }

    // Caller holds MemoryMutex exclusively. Indices shift whenever a page comes or goes, so the order is rebuilt then.
    static void RebuildPageOrderLocked()
    {
        for (TVector<int32>& Order : GDevice->PageOrder)
        {
            Order.Reset();
        }
        for (int32 PageIndex = 0; PageIndex < GDevice->MemoryPages.Num(); ++PageIndex)
        {
            GDevice->PageOrder[(uint32)GDevice->MemoryPages[PageIndex].MemType].Add(PageIndex);
        }
        for (TVector<int32>& Order : GDevice->PageOrder)
        {
            Algo::Sort(Order, [](int32 A, int32 B) { return PageFreeBytes(A) < PageFreeBytes(B); });
            for (int32 Slot = 0; Slot < Order.Num(); ++Slot)
            {
                GDevice->MemoryPages[Order[Slot]].OrderSlot = Slot;
            }
        }
    }

    // Caller holds MemoryMutex exclusively. Moves one page to its place after its free space changed.
    static void ReorderPageLocked(int32 PageIndex)
    {
        FMemoryBlock& Page = GDevice->MemoryPages[PageIndex];
        TVector<int32>& Order = GDevice->PageOrder[(uint32)Page.MemType];
        const uint64 FreeBytes = Page.Suballocator->GetFreeBytes();
        int32 Slot = Page.OrderSlot;
        while (Slot > 0 && PageFreeBytes(Order[Slot - 1]) > FreeBytes)
        {
            Order[Slot] = Order[Slot - 1];
            GDevice->MemoryPages[Order[Slot]].OrderSlot = Slot;
            --Slot;
        }
        while (Slot + 1 < Order.Num() && PageFreeBytes(Order[Slot + 1]) < FreeBytes)
        {
            Order[Slot] = Order[Slot + 1];
            GDevice->MemoryPages[Order[Slot]].OrderSlot = Slot;
            ++Slot;
        }
        Order[Slot] = PageIndex;
        Page.OrderSlot = Slot;
    }

    // Caller holds MemoryMutex exclusively.
    static FMemoryBlock* InsertBlockLocked(FMemoryBlock&& Block)
    {
        TVector<FMemoryBlock>& Blocks = Block.Suballocator.IsValid() ? GDevice->MemoryPages : GDevice->DedicatedBlocks;
        const int32 Pos = static_cast<int32>(Algo::LowerBound(Blocks, Block.Device, [](const FMemoryBlock& Existing, GPUPtr Value) { return Existing.Device < Value; }) - Blocks.begin());
        Blocks.Insert(Move(Block), Pos);
        FMemoryBlock* Inserted = &Blocks[Pos];
        if (Inserted->Suballocator.IsValid())
        {
            RebuildPageOrderLocked();
        }

        const uint32 TypeIndex = (uint32)Block.MemType;
        GDevice->HeldBytes[TypeIndex] += Block.Size;
        GDevice->PeakHeldBytes[TypeIndex] = Math::Max(GDevice->PeakHeldBytes[TypeIndex], GDevice->HeldBytes[TypeIndex]);
        GMemoryBlockGeneration.fetch_add(1, std::memory_order_release);
        return Inserted;
    }

    // Caller holds MemoryMutex exclusively. Null when even the smallest page could not be created.
    static FMemoryBlock* CreatePageLocked(EMemoryType Type, uint64 MinimumSize)
    {
        uint64 LargestExisting = 0;
        for (const FMemoryBlock& Existing : GDevice->MemoryPages)
        {
            LargestExisting = Existing.MemType == Type ? Math::Max(LargestExisting, Existing.Size) : LargestExisting;
        }
        const uint64 Floor = Math::Max(MinimumSize, kMinMemoryPageSize);
        uint64 PageSize = Math::Max(Vulkan::GrowingBlockSize(kMemoryPageSize[(uint32)Type], LargestExisting, MinimumSize), Floor);

        FMemoryBlock Page = {};
        while (!CreateBackingBlock(PageSize, Type, Page))
        {
            if (PageSize <= Floor)
            {
                return nullptr;
            }
            PageSize = Math::Max(PageSize / 2, Floor);
        }

        Page.Suballocator = MakeUnique<FRangeAllocator>(PageSize);

        char PageName[kMaxBlockNameLength];
        std::snprintf(PageName, kMaxBlockNameLength, "MemoryPage.%s.%llu",
                      MemoryTypeToString(Type), (unsigned long long)GDevice->MemoryPages.Num());
        NameObject(VK_OBJECT_TYPE_BUFFER, (uint64)Page.Buffer, PageName);

        LOG_INFO("RHI: new {} MiB {} memory page at {:#x}.", PageSize >> 20, MemoryTypeToString(Type), Page.Device);

        return InsertBlockLocked(Move(Page));
    }

    // Caller holds MemoryMutex exclusively.
    static void RecordAllocationLocked(const FGPUAllocation& Allocation, EMemoryType Type, FRangeAllocator* Suballocator, FRangeAllocator::FHandle Range)
    {
        FAllocationRecord& Record = GDevice->AllocationLedger[Allocation.Gpu];
        Record.Device            = Allocation.Gpu;
        Record.Size              = Allocation.Size;
        Record.MemType           = Type;
        Record.Suballocator      = Suballocator;
        Record.Range             = Range;
#if USING(WITH_EDITOR)
        Record.Name[0] = 0;
        ++GDevice->MallocCount;
        ++GDevice->LiveAllocations;
        GDevice->PeakLiveAllocations = Math::Max(GDevice->PeakLiveAllocations, GDevice->LiveAllocations);
#endif
    }

    // Caller holds MemoryMutex exclusively.
    static bool TrySuballocateLocked(FMemoryBlock& Page, uint64 Size, uint64 Reserved, uint64 Alignment, FGPUAllocation& Out)
    {
        FRangeAllocator::FHandle Handle = FRangeAllocator::kInvalidHandle;
        uint64                   Offset = 0;
        if (!Page.Suballocator->Allocate(Reserved, Alignment, Handle, Offset))
        {
            return false;
        }

        // An aligned offset only yields an aligned address when the page base is aligned too.
        const GPUPtr Address = Page.Device + Offset;
        if ((Address % Alignment) != 0)
        {
            Page.Suballocator->Free(Handle);
            return false;
        }

        Out = FGPUAllocation
        {
            .Cpu    = Page.Host != nullptr ? static_cast<std::byte*>(Page.Host) + Offset : nullptr,
            .Gpu    = Address,
            .Size   = Size,
        };
        RecordAllocationLocked(Out, Page.MemType, Page.Suballocator.Get(), Handle);

        return true;
    }

    FGPUAllocation Malloc(uint64 Size, uint64 Alignment, EMemoryType Type)
    {
        LUMINA_MEMORY_SCOPE("RHI");
        // A headless process never makes a device, and assets loading there still ask for GPU memory.
        if (Size == 0 || GDevice == nullptr)
        {
            return {};
        }

        const VkPhysicalDeviceLimits& Limits = GDevice->Properties.limits;
        Alignment = Math::Max<uint64>(Alignment, Math::Max<uint64>(Limits.optimalBufferCopyOffsetAlignment, Limits.nonCoherentAtomSize));
        Alignment = Math::Max<uint64>(Alignment, (uint64)kDefaultAlign);
        const uint64 Reserved = Math::AlignUp(Size, Alignment);

        FGPUAllocation Out = {};

        FWriteScopeLock Lock(GDevice->MemoryMutex);

        if (Reserved < kDedicatedMemoryThreshold)
        {
            // Pages too full to hold Reserved are skipped by the search, and a fragmented page falls through to the next emptiest.
            const TVector<int32>& Order = GDevice->PageOrder[(uint32)Type];
            const auto First = Algo::LowerBound(Order, Reserved, [](int32 PageIndex, uint64 Value) { return PageFreeBytes(PageIndex) < Value; });
            for (auto It = First; It != Order.end(); ++It)
            {
                const int32 PageIndex = *It;
                if (TrySuballocateLocked(GDevice->MemoryPages[PageIndex], Size, Reserved, Alignment, Out))
                {
                    ReorderPageLocked(PageIndex);
                    return Out;
                }
            }

            if (FMemoryBlock* Page = CreatePageLocked(Type, Reserved))
            {
                if (TrySuballocateLocked(*Page, Size, Reserved, Alignment, Out))
                {
                    ReorderPageLocked(static_cast<int32>(Page - GDevice->MemoryPages.GetData()));
                    return Out;
                }
            }
        }

        // Too large to pool, or no page could be created for it.
        FMemoryBlock Block = {};
        if (!CreateBackingBlock(Reserved, Type, Block))
        {
            PanicOutOfGPUMemory(*::Lumina::Format("a {} KiB {} buffer", Reserved / 1024, MemoryTypeToString(Type)), VK_ERROR_OUT_OF_DEVICE_MEMORY);
        }

        Out = FGPUAllocation
        {
            .Cpu    = static_cast<std::byte*>(Block.Host),
            .Gpu    = Block.Device,
            .Size   = Size,
        };
        InsertBlockLocked(Move(Block));
        RecordAllocationLocked(Out, Type, nullptr, FRangeAllocator::kInvalidHandle);

        return Out;
    }

    FGPUAllocation Malloc(uint64 Size, EMemoryType Type)
    {
        return Malloc(Size, kDefaultAlign, Type);
    }

    static void NameObject(VkObjectType Type, uint64 Handle, const char* Name)
    {
        if (Vk().SetDebugUtilsObjectNameEXT == nullptr || Name == nullptr || Handle == 0)
        {
            return;
        }

        const VkDebugUtilsObjectNameInfoEXT Info
        {
            .sType        = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
            .pNext        = nullptr,
            .objectType   = Type,
            .objectHandle = Handle,
            .pObjectName  = Name
        };

        Vk().SetDebugUtilsObjectNameEXT(*GDevice, &Info);
    }

    void SetDebugName(GPUPtr GPU, const char* Name)
    {
        if (GDevice == nullptr)
        {
            return;
        }

        FWriteScopeLock Lock(GDevice->MemoryMutex);

        // A page's buffer is shared, so only a dedicated block's object name describes one allocation.
        const FMemoryBlock* Block = SearchMemory(GPU);
        if (Block != nullptr && !Block->Suballocator.IsValid())
        {
            NameObject(VK_OBJECT_TYPE_BUFFER, (uint64)Block->Buffer, Name);
        }

#if USING(WITH_EDITOR)
        if (auto It = GDevice->AllocationLedger.Find(GPU); It != nullptr)
        {
            CopyBlockName(It->Name, Name);
        }
#endif
    }

    void SetDebugName(FTextureH Texture, const char* Name)
    {
        if (GDevice == nullptr || !IsValid(Texture))
        {
            return;
        }

        FTexture& TextureData = GDevice->Textures[Texture];

        NameObject(VK_OBJECT_TYPE_IMAGE, (uint64)TextureData.Image, Name);

#if USING(WITH_EDITOR)
        FScopeLock Lock(GDevice->TextureLedgerMutex);
        auto It = GDevice->TextureLedger.Find(Texture.Handle);
        if (It != nullptr)
        {
            CopyBlockName(It->Name, Name);
        }
#endif
    }

    // Long enough that a page emptied between two loads is reused rather than released and created again.
    static constexpr uint64 kPageIdleTrimsBeforeRelease = 120;

    // The driver's budget query is not free, so trims only ask it this often.
    static constexpr uint64 kTrimsPerBudgetCheck = 30;

    // Caller holds MemoryMutex exclusively.
    static void ReleasePageLocked(int32 PageIndex)
    {
        const FMemoryBlock Page = Move(GDevice->MemoryPages[PageIndex]);
        GDevice->MemoryPages.RemoveAt(PageIndex);
        RebuildPageOrderLocked();
        GDevice->HeldBytes[(uint32)Page.MemType] -= Page.Size;
        ++GDevice->ReleasedPages;

        QueueRelease({ .Buffer = Page.Buffer, .Memory = Page.Memory });
        GMemoryBlockGeneration.fetch_add(1, std::memory_order_release);

        LOG_INFO("RHI: released an empty {} MiB {} memory page at {:#x}.", Page.Size >> 20, MemoryTypeToString(Page.MemType), Page.Device);
    }

    void TrimMemoryPages()
    {
        if (GDevice == nullptr)
        {
            return;
        }

        Vulkan::FHeapBudget Budgets[VK_MAX_MEMORY_HEAPS];
        const bool bCheckBudget = (GDevice->TrimCount + 1) % kTrimsPerBudgetCheck == 0;
        if (bCheckBudget)
        {
            GDevice->MemoryAllocator.GetHeapBudgets(Budgets);
            GDevice->MemoryAllocator.ReleaseEmptyBlocksOverBudget(Budgets);
        }

        FWriteScopeLock Lock(GDevice->MemoryMutex);
        const uint64 Trim = ++GDevice->TrimCount;

        // One empty page per type stays, so allocation churn around a single page never reaches the driver, unless its heap is over budget.
        bool bKeptSpare[kNumMemoryTypes] = {};
        for (int32 i = GDevice->MemoryPages.Num(); i-- > 0;)
        {
            FMemoryBlock& Page = GDevice->MemoryPages[i];
            if (!Page.Suballocator->IsEmpty())
            {
                Page.EmptySinceTrim = 0;
                continue;
            }

            if (Page.EmptySinceTrim == 0)
            {
                Page.EmptySinceTrim = Trim;
            }

            if (bCheckBudget && Budgets[GDevice->MemoryAllocator.HeapOf(Page.Memory.TypeIndex)].IsOverBudget())
            {
                ReleasePageLocked(i);
                continue;
            }

            const uint32 TypeIndex = (uint32)Page.MemType;
            if (!bKeptSpare[TypeIndex])
            {
                bKeptSpare[TypeIndex] = true;
                continue;
            }

            if (Trim - Page.EmptySinceTrim >= kPageIdleTrimsBeforeRelease)
            {
                ReleasePageLocked(i);
            }
        }
    }

    void GetGPUPoolStats(FGPUPoolStats& Out)
    {
        Out = {};
        if (GDevice == nullptr)
        {
            return;
        }

        FReadScopeLock Lock(GDevice->MemoryMutex);
        for (const FMemoryBlock& Page : GDevice->MemoryPages)
        {
            const uint32 TypeIndex = (uint32)Page.MemType;
            Out.PageBytes[TypeIndex]     += Page.Size;
            Out.PageUsedBytes[TypeIndex] += Page.Suballocator->GetUsedBytes();
            Out.PageCount[TypeIndex]     += 1;
        }
        for (const FMemoryBlock& Block : GDevice->DedicatedBlocks)
        {
            Out.DedicatedBytes[(uint32)Block.MemType] += Block.Size;
        }
        for (uint32 TypeIndex = 0; TypeIndex < kNumMemoryTypes; ++TypeIndex)
        {
            Out.PeakHeldBytes[TypeIndex] = GDevice->PeakHeldBytes[TypeIndex];
        }
        Out.ReleasedPages = GDevice->ReleasedPages;
    }

    void LogGPUPoolStats(FStringView Label)
    {
        FGPUPoolStats Stats;
        GetGPUPoolStats(Stats);

        for (uint32 TypeIndex = 0; TypeIndex < kNumMemoryTypes; ++TypeIndex)
        {
            LOG_DISPLAY("RHI pools [{}] {}: {} pages, {} MiB held, {} MiB used, {} MiB dedicated, {} MiB peak held.",
                Label, MemoryTypeToString((EMemoryType)TypeIndex), Stats.PageCount[TypeIndex],
                Stats.PageBytes[TypeIndex] >> 20, Stats.PageUsedBytes[TypeIndex] >> 20,
                Stats.DedicatedBytes[TypeIndex] >> 20, Stats.PeakHeldBytes[TypeIndex] >> 20);
        }
        LOG_DISPLAY("RHI pools [{}]: {} empty pages released so far.", Label, Stats.ReleasedPages);
        if (GDevice != nullptr)
        {
            GDevice->MemoryAllocator.LogSharedBlocks(Label);
        }
        Upload::LogStats(Label);
    }

    namespace
    {
        FAutoConsoleCommand GMemoryPoolsCommand(
            "RHI.MemoryPools",
            "Log the GPU memory pages, dedicated blocks and peak held bytes per memory type.",
            [] { LogGPUPoolStats("console"); });
    }

    void Internal::DestroyNow(const FGPUAllocation& Allocation)
    {
        if (GDevice == nullptr || Allocation.Gpu == 0)
        {
            return;
        }

        FWriteScopeLock Lock(GDevice->MemoryMutex);

        const auto Found = GDevice->AllocationLedger.Find(Allocation.Gpu);
        if (Found == nullptr)
        {
            LOG_ERROR("RHI: free of {:#x}, which no live allocation starts at.", Allocation.Gpu);
            return;
        }
        const FAllocationRecord Record = (*Found);
        GDevice->AllocationLedger.Remove(Allocation.Gpu);

#if USING(WITH_EDITOR)
        GDevice->LiveAllocations -= GDevice->LiveAllocations != 0 ? 1u : 0u;
        RecordFreedBlockLocked(Record.Device, Record.Size, Record.Name);
#endif

        if (Record.Suballocator != nullptr)
        {
            Record.Suballocator->Free(Record.Range);
            if (const FMemoryBlock* Page = SearchSorted(GDevice->MemoryPages, Record.Device))
            {
                ReorderPageLocked(static_cast<int32>(Page - GDevice->MemoryPages.GetData()));
            }
            return;
        }

        auto It = Algo::LowerBound(GDevice->DedicatedBlocks, Allocation.Gpu, [](const FMemoryBlock& Block, GPUPtr Value) { return Block.Device < Value; });
        if (It != GDevice->DedicatedBlocks.end() && It->Device == Allocation.Gpu)
        {
            GDevice->HeldBytes[(uint32)It->MemType] -= It->Size;
            QueueRelease({ .Buffer = It->Buffer, .Memory = It->Memory });
            GDevice->DedicatedBlocks.RemoveAt(static_cast<int32>(It - GDevice->DedicatedBlocks.begin()));
            GMemoryBlockGeneration.fetch_add(1, std::memory_order_release);
        }
    }

    FString DescribeDeviceAddress(uint64 AddressLow, uint64 AddressHigh)
    {
        #if USING(WITH_EDITOR)
        if (GDevice == nullptr || AddressHigh < AddressLow)
        {
            return {};
        }

        // Past this, the nearest allocation is just whichever was closest in a 40-bit address space.
        constexpr uint64 kNeighborWindow = 64 * Constants::kMiB;

        // try_lock, since a thread stuck mid-Malloc would turn a crash report into a hang.
        FReadScopeLock Lock(GDevice->MemoryMutex, TryToLock);
        if (!Lock.OwnsLock())
        {
            return "allocation ledger was locked by another thread; no attribution";
        }

        const uint64 CurrentSubmit = GDevice->SubmitOrdinal.load(std::memory_order_relaxed);

        // The fault address has only page precision, so an exact-address probe misses by up to a page.
        const auto Overlaps = [&](GPUPtr Base, uint64 Size)
        {
            return Size != 0ull && Base <= AddressHigh && AddressLow < Base + Size;
        };

        const auto NameOf = [](const char* Name) { return (Name != nullptr && Name[0] != '\0') ? Name : "<unnamed>"; };

        // An overrun lands past the end of a buffer and inside nobody, which containment misses.
        struct FNeighbor
        {
            bool        bValid   = false;
            bool        bFreed   = false;
            bool        bPastEnd = false;   // the allocation ends before the fault, an overrun off its end
            uint64      Distance = 0;
            GPUPtr      Base     = 0;
            uint64      Size     = 0;
            uint64      Submit   = 0;
            const char* Name     = nullptr;
        };

        FNeighbor Nearest;

        const auto ConsiderNeighbor = [&](GPUPtr Base, uint64 Size, const char* Name, bool bFreed, uint64 Submit)
        {
            if (Size == 0ull)
            {
                return;
            }

            bool   bPastEnd  = false;
            uint64 Distance  = 0;

            if (Base + Size <= AddressLow)
            {
                bPastEnd = true;
                Distance = AddressLow - (Base + Size);
            }
            else if (Base > AddressHigh)
            {
                Distance = Base - AddressHigh;
            }
            else
            {
                return;   // overlapping, so containment is reported instead
            }

            if (Distance > kNeighborWindow || (Nearest.bValid && Distance >= Nearest.Distance))
            {
                return;
            }

            Nearest = FNeighbor{ true, bFreed, bPastEnd, Distance, Base, Size, Submit, Name };
        };

        // This runs once on a dying device, so clarity beats a clever bound that a large block defeats.
        for (const auto& [Address, Record] : GDevice->AllocationLedger)
        {
            if (Overlaps(Record.Device, Record.Size))
            {
                return FString(*::Lumina::Format("LIVE \"{}\" [{:#x} +{:#x}], fault {:#x} into it",
                                           NameOf(Record.Name), Record.Device, Record.Size,
                                           AddressLow - Record.Device));
            }

            ConsiderNeighbor(Record.Device, Record.Size, Record.Name, false, 0ull);
        }

        for (const FFreedBlock& Entry : GDevice->FreedBlocks)
        {
            if (Overlaps(Entry.Device, Entry.Size))
            {
                return FString(*::Lumina::Format("FREED \"{}\" [{:#x} +{:#x}], fault {:#x} into it, freed {} submit(s) before the loss",
                                           NameOf(Entry.Name), Entry.Device, Entry.Size,
                                           AddressLow - Entry.Device,
                                           CurrentSubmit - Entry.SubmitOrdinal));
            }

            ConsiderNeighbor(Entry.Device, Entry.Size, Entry.Name, true, Entry.SubmitOrdinal);
        }

        if (!Nearest.bValid)
        {
            return FString(*::Lumina::Format("no live or freed allocation within {} MiB",
                                       kNeighborWindow / Constants::kMiB));
        }

        const char* Relation = Nearest.bPastEnd ? "past the end of" : "before the start of";

        if (Nearest.bFreed)
        {
            return FString(*::Lumina::Format("{:#x} {} FREED \"{}\" [{:#x} +{:#x}], freed {} submit(s) before the loss",
                                       Nearest.Distance, Relation, NameOf(Nearest.Name), Nearest.Base, Nearest.Size,
                                       CurrentSubmit - Nearest.Submit));
        }

        return FString(*::Lumina::Format("{:#x} {} LIVE \"{}\" [{:#x} +{:#x}]",
                                   Nearest.Distance, Relation, NameOf(Nearest.Name),
                                   Nearest.Base, Nearest.Size));
        #else
        (void)AddressLow;
        (void)AddressHigh;
        return {};
        #endif
    }

    // A free after the device teardown is a no-op, since everything went with the device.

    void Internal::DestroyNow(FSemaphoreH Semaphore)
    {
        if (GDevice != nullptr)
        {
            GDevice->Semaphores.Erase(Semaphore);
        }
    }

    void Internal::DestroyNow(FPipelineH Pipeline)
    {
        if (GDevice != nullptr)
        {
            GDevice->Pipelines.Erase(Pipeline);
        }
    }

    static void PointSampledSlotAtFallback(FTextureHeap& HeapData, uint32 Slot);

    void Internal::DestroyNow(FTextureH Texture)
    {
        LUMINA_PROFILE_SECTION("RHI::FreeTexture");

        // Indexing ignores the generation, so a stale handle would otherwise destroy whatever texture recycled its entry.
        if (GDevice != nullptr && !GDevice->Textures.IsLive(Texture))
        {
            LOG_ERROR("RHI: destroy of texture handle {:#x} skipped, since that texture is already gone and its entry "
                      "may now belong to a live one. Something retired the same texture twice.", Texture.Handle);
            return;
        }

        if (GDevice != nullptr)
        {
#if USING(WITH_EDITOR)
            // Every release path should unbind first, and if one does not, sample magenta and say so loudly.
            {
                FScopeLock Lock(GDevice->HeapMutex);
                FTexture& TextureData = GDevice->Textures[Texture];
                const uint32 Slot = TextureData.BoundSampledSlot;
                if (Slot != kInvalidHeapSlot)
                {
                    GDevice->TextureHeaps.ForEachLive([&](FTextureHeap& HeapData)
                    {
                        if (Slot < static_cast<uint32>(HeapData.SampledOwners.Num()) && HeapData.SampledOwners[Slot].Handle == Texture.Handle)
                        {
                            LOG_ERROR("RHI: destroying a {}x{} {}-mip texture (format {}) while bindless slot {} still "
                                      "names it. The slot is being repointed at the fallback; whichever release path "
                                      "skipped the unbind is a use-after-free waiting to happen.",
                                TextureData.Desc.Dimension.x, TextureData.Desc.Dimension.y, TextureData.Desc.MipCount,
                                (uint32)TextureData.Desc.Format, Slot);

                            PointSampledSlotAtFallback(HeapData, Slot);
                        }
                    });
                }
            }
#endif

            {
                FScopeLock Lock(GDevice->InitMutex);
                TVector<FTextureH>& Pending = GDevice->UninitializedTextures;
                for (int32 i = 0; i < Pending.Num(); )
                {
                    if (Pending[i].Handle == Texture.Handle)
                    {
                        Pending[i] = Pending.Last();
                        Pending.Pop();
                    }
                    else
                    {
                        ++i;
                    }
                }
                GDevice->PendingImageInits.store((uint32)Pending.Num(), std::memory_order_release);
            }

#if USING(WITH_EDITOR)
            {
                FScopeLock Lock(GDevice->TextureLedgerMutex);
                GDevice->TextureLedger.Remove(Texture.Handle);
            }
#endif

            GDevice->Textures.Erase(Texture);
        }
    }

    void Internal::DestroyNow(FTextureHeapH Heap)
    {
        if (GDevice != nullptr)
        {
#if USING(WITH_EDITOR)
            // Textures outlive the heap at shutdown, so drop the back-references before the tripwire indexes it.
            {
                FScopeLock Lock(GDevice->HeapMutex);
                FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];
                for (FTextureH& Owner : HeapData.SampledOwners)
                {
                    if (IsValid(Owner))
                    {
                        if (FTexture* OwnerData = GDevice->Textures.TryGet(Owner))
                        {
                            OwnerData->BoundSampledSlot = kInvalidHeapSlot;
                        }
                        Owner = {};
                    }
                }
            }
#endif

            GDevice->TextureHeaps.Erase(Heap);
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
            if (static_cast<uint32>(Words.Num()) <= SpvHeaderWords || (GDevice->Properties.vendorID == NvidiaVendorId && !bForced))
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
            VK_CHECK(Vk().CreateShaderModule(*GDevice, &Info, Vulkan::HostAllocator(), &Module));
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

    FPipelineH CreateGraphicsPipeline(const FShaderSource& Vertex, const FShaderSource& Fragment, const FRasterDesc& Desc, TSpan<const FSpecializationConstant> Constants)
    {
        if (GDevice == nullptr)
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
            Vk().DestroyShaderModule(*GDevice, VertModule, Vulkan::HostAllocator());
            Vk().DestroyShaderModule(*GDevice, FragModule, Vulkan::HostAllocator());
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
        
        VkFormat DepthAttachmentFormat   = ConvertFormat(Desc.DepthFormat);
        VkFormat StencilAttachmentFormat = ConvertFormat(Desc.StencilFormat);

        const uint32 ColorTargetCount = static_cast<uint32>(Desc.ColorTargets.Num());

        auto* ColorBlendAttachments = Mark.AllocArray<VkPipelineColorBlendAttachmentState>(ColorTargetCount);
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
            .frontFace               = VK_FRONT_FACE_COUNTER_CLOCKWISE,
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
            VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,
            VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
            VK_DYNAMIC_STATE_STENCIL_OP,
            VK_DYNAMIC_STATE_DEPTH_BOUNDS,
            VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
            VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
            VK_DYNAMIC_STATE_STENCIL_REFERENCE,
            VK_DYNAMIC_STATE_CULL_MODE,
            VK_DYNAMIC_STATE_FRONT_FACE,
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
            .stageCount          = FragModule != VK_NULL_HANDLE ? 2u : 1u,
            .pStages             = Stages,
            .pVertexInputState   = &VertexInputAssembly,
            .pInputAssemblyState = &InputAssemblyState,
            .pTessellationState  = nullptr,
            .pViewportState      = &ViewportState,
            .pRasterizationState = &RasterState,
            .pMultisampleState   = &MultiSampleState,
            .pDepthStencilState  = &DepthStencilState,
            .pColorBlendState    = &ColorBlendStates,
            .pDynamicState       = &DynamicStateInfo,
            .layout              = GDevice->PipelineLayout,
            .renderPass          = VK_NULL_HANDLE,
            .subpass             = 0,
            .basePipelineHandle  = VK_NULL_HANDLE,
            .basePipelineIndex   = 0,
        };
        
        VkPipeline VulkanPipeline;
        VK_CHECK(Vk().CreateGraphicsPipelines(*GDevice, GDevice->PipelineCache, 1, &CreateInfo, Vulkan::HostAllocator(), &VulkanPipeline));
        NameObject(VK_OBJECT_TYPE_PIPELINE, (uint64)VulkanPipeline, Desc.DebugName);

        Vk().DestroyShaderModule(*GDevice, VertModule, Vulkan::HostAllocator());
        if (FragModule != VK_NULL_HANDLE)
        {
            Vk().DestroyShaderModule(*GDevice, FragModule, Vulkan::HostAllocator());
        }

        return GDevice->Pipelines.Emplace(VulkanPipeline, VK_PIPELINE_BIND_POINT_GRAPHICS);
    }

#if defined(LUMINA_WITH_GPU_PROFILING)

    // Shared with the barrier helpers below, so a timestamp never names a stage its queue cannot report.
    static EStageFlags ClampStagesToQueue(EStageFlags Stages, EQueueType Queue);

    // Relaxed, since arming is a coarse mode change rather than a handshake with the recording thread.
    static TAtomic<bool> GTimestampCollection{false};

    void SetTimestampCollection(bool bEnabled)
    {
        GTimestampCollection.store(bEnabled, std::memory_order_relaxed);
    }

    bool IsTimestampCollectionEnabled()
    {
        return GTimestampCollection.load(std::memory_order_relaxed);
    }

    FQueryPoolH CreateTimestampPool(uint32 Capacity)
    {
        if (!GetDeviceCaps().bTimestamps || Capacity == 0)
        {
            return {};
        }

        VkQueryPoolCreateInfo Info
        {
            .sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .pNext      = nullptr,
            .flags      = 0,
            .queryType  = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = Capacity,
            .pipelineStatistics = 0,
        };

        VkQueryPool Pool = VK_NULL_HANDLE;
        VK_CHECK(Vk().CreateQueryPool(*GDevice, &Info, Vulkan::HostAllocator(), &Pool));

        return GDevice->QueryPools.Emplace(FQueryPool{ Pool, Capacity });
    }

    void Internal::DestroyNow(FQueryPoolH Pool)
    {
        if (GDevice == nullptr || !IsValid(Pool))
        {
            return;
        }

        GDevice->QueryPools.Erase(Pool);
    }

    bool ResetTimestamps(FQueryPoolH Pool, uint32 First, uint32 Count)
    {
        if (!GDevice->bHostQueryReset || !IsValid(Pool))
        {
            return false;
        }

        const FQueryPool& Query = GDevice->QueryPools[Pool];
        if (Query.Pool == VK_NULL_HANDLE || First >= Query.Capacity)
        {
            return false;
        }

        const uint32 Clamped = Math::Min(Count, Query.Capacity - First);
        if (Clamped > 0)
        {
            Vk().ResetQueryPool(GDevice->Device, Query.Pool, First, Clamped);
        }
        return true;
    }

    // Clamped rather than asserted, so a profiler that outgrows its pool loses tail samples instead of the frame.
    void CmdResetTimestamps(FCmdListH CL, FQueryPoolH Pool, uint32 First, uint32 Count)
    {
        if (!IsTimestampCollectionEnabled() || !IsValid(Pool))
        {
            return;
        }

        const FQueryPool& Query = GDevice->QueryPools[Pool];
        const FCommandList& List = GDevice->CommandLists[CL];
        // A transfer-only family can neither reset nor be relied on to write, so its scopes read as unavailable.
        if (Query.Pool == VK_NULL_HANDLE || First >= Query.Capacity || !GDevice->bQueueResetsQueries[(uint32)List.Queue])
        {
            return;
        }

        const uint32 Clamped = Math::Min(Count, Query.Capacity - First);
        if (Clamped > 0)
        {
            Vk().CmdResetQueryPool(List.CommandBuffer, Query.Pool, First, Clamped);
        }
    }

    void CmdWriteTimestamp(FCmdListH CL, FQueryPoolH Pool, uint32 Index, EStageFlags Stage)
    {
        if (!IsTimestampCollectionEnabled() || !IsValid(Pool))
        {
            return;
        }

        const FQueryPool& Query = GDevice->QueryPools[Pool];
        FCommandList& List = GDevice->CommandLists[CL];
        const uint32 QueueIndex = (uint32)List.Queue;
        // Without a host reset the query can only have been reset on this queue, which some families cannot do.
        const bool bQueueCanWrite = GDevice->bQueueTimestamps[QueueIndex]
            && (GDevice->bHostQueryReset || GDevice->bQueueResetsQueries[QueueIndex]);
        if (Query.Pool == VK_NULL_HANDLE || Index >= Query.Capacity || !bQueueCanWrite)
        {
            return;
        }

        const VkPipelineStageFlags2 VkStage = ToVkPipelineState(ClampStagesToQueue(Stage, List.Queue));
        Vk().CmdWriteTimestamp2(List.CommandBuffer, VkStage, Query.Pool, Index);
    }

    // No WAIT bit, so an unfinished frame reports not-ready instead of stalling the caller.
    bool ReadTimestamps(FQueryPoolH Pool, uint32 First, uint32 Count, TSpan<uint64> OutTicks)
    {
        if (!IsValid(Pool) || Count == 0 || static_cast<uint32>(OutTicks.Num()) < Count)
        {
            return false;
        }

        const FQueryPool& Query = GDevice->QueryPools[Pool];
        if (Query.Pool == VK_NULL_HANDLE || First >= Query.Capacity || First + Count > Query.Capacity)
        {
            return false;
        }

        struct FTickWithAvailability
        {
            uint64 Tick;
            uint64 Available;
        };
        FMemMark Mark;
        FTickWithAvailability* Results = Mark.AllocArray<FTickWithAvailability>(Count);

        const VkResult Result = Vk().GetQueryPoolResults(*GDevice, Query.Pool, First, Count,
            Count * sizeof(FTickWithAvailability), Results, sizeof(FTickWithAvailability),
            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);

        if (Result != VK_SUCCESS && Result != VK_NOT_READY)
        {
            return false;
        }

        bool bAllAvailable = true;
        for (uint32 i = 0; i < Count; ++i)
        {
            const bool bAvailable = Results[i].Available != 0;
            OutTicks[i] = bAvailable ? Results[i].Tick : kTimestampUnavailable;
            bAllAvailable &= bAvailable;
        }
        return bAllAvailable;
    }

#endif

#if USING(WITH_EDITOR)

    static void LogShaderISACaptureState();

    // Internal representations are opt-in because capturing them makes every pipeline creation slower.
    static VkPipelineCreateFlags PipelineCaptureFlags()
    {
        // Resolved on first use because the command line is not parsed yet when the device is created.
        static const bool bArmOnce = [] {
            GDevice->bCaptureShaderISA = Global::GCommandLine != nullptr && Global::GCommandLine->Has("dumpshaderisa");
            LogShaderISACaptureState();
            return true;
        }();
        (void)bArmOnce;

        VkPipelineCreateFlags Flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
        if (GDevice->bCaptureShaderISA)
        {
            Flags |= VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
        }
        return Flags;
    }

    static VkPipelineCreateFlags PipelineCreateFlags()
    {
        return GDevice->bPipelineStats ? PipelineCaptureFlags() : 0u;
    }

    bool IsShaderISACaptureEnabled()
    {
        return GDevice != nullptr && GDevice->bPipelineStats && GDevice->bCaptureShaderISA;
    }

    // Reported once, since a silent no-op here is indistinguishable from a driver that returned nothing.
    static void LogShaderISACaptureState()
    {
        LOG_DISPLAY("ShaderISA: capture {} (pipeline-executable-properties {}).",
                    GDevice->bCaptureShaderISA ? "ARMED" : "off",
                    GDevice->bPipelineStats ? "available" : "MISSING");
    }

    bool GetPipelineDisassembly(FPipelineH Pipeline, TVector<FString>& Out)
    {
        if (!IsShaderISACaptureEnabled() || Pipeline.Handle == 0)
        {
            return false;
        }

        const FPipeline Resolved = GDevice->Pipelines[Pipeline];
        if (Resolved.Pipeline == VK_NULL_HANDLE)
        {
            return false;
        }

        VkPipelineInfoKHR Info{ .sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = Resolved.Pipeline };

        uint32 ExecutableCount = 0;
        if (Vk().GetPipelineExecutablePropertiesKHR(*GDevice, &Info, &ExecutableCount, nullptr) != VK_SUCCESS || ExecutableCount == 0)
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
            if (Vk().GetPipelineExecutableInternalRepresentationsKHR(*GDevice, &ExecInfo, &ReprCount, nullptr) != VK_SUCCESS || ReprCount == 0)
            {
                continue;
            }

            TVector<VkPipelineExecutableInternalRepresentationKHR> Reprs(ReprCount,
                VkPipelineExecutableInternalRepresentationKHR{ .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR });

            // First call fills the sizes, and the second needs owned storage for each blob.
            if (Vk().GetPipelineExecutableInternalRepresentationsKHR(*GDevice, &ExecInfo, &ReprCount, Reprs.GetData()) != VK_SUCCESS)
            {
                continue;
            }

            TVector<TVector<char>> Storage(ReprCount);
            for (uint32 R = 0; R < ReprCount; ++R)
            {
                Storage[R].SetNum(IntCastChecked<int32>(Reprs[R].dataSize));
                Reprs[R].pData = Storage[R].GetData();
            }

            if (Vk().GetPipelineExecutableInternalRepresentationsKHR(*GDevice, &ExecInfo, &ReprCount, Reprs.GetData()) != VK_SUCCESS)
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
        if (GDevice == nullptr || !GDevice->bPipelineStats || Pipeline.Handle == 0)
        {
            return false;
        }

        const FPipeline Resolved = GDevice->Pipelines[Pipeline];
        if (Resolved.Pipeline == VK_NULL_HANDLE)
        {
            return false;
        }

        VkPipelineInfoKHR Info{ .sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = Resolved.Pipeline };

        uint32 ExecutableCount = 0;
        if (Vk().GetPipelineExecutablePropertiesKHR(*GDevice, &Info, &ExecutableCount, nullptr) != VK_SUCCESS || ExecutableCount == 0)
        {
            return false;
        }

        TVector<VkPipelineExecutablePropertiesKHR> Executables(ExecutableCount,
            VkPipelineExecutablePropertiesKHR{ .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR });
        if (Vk().GetPipelineExecutablePropertiesKHR(*GDevice, &Info, &ExecutableCount, Executables.GetData()) != VK_SUCCESS)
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
            if (Vk().GetPipelineExecutableStatisticsKHR(*GDevice, &ExecInfo, &StatCount, nullptr) != VK_SUCCESS || StatCount == 0)
            {
                continue;
            }

            TVector<VkPipelineExecutableStatisticKHR> Stats(StatCount,
                VkPipelineExecutableStatisticKHR{ .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR });
            if (Vk().GetPipelineExecutableStatisticsKHR(*GDevice, &ExecInfo, &StatCount, Stats.GetData()) != VK_SUCCESS)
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
        if (GDevice == nullptr || GDevice->PipelineCache == VK_NULL_HANDLE || GDevice->PipelineCachePath.IsEmpty())
        {
            return;
        }

        // Two saves racing would interleave their writes into one file.
        FScopeLock Lock(GDevice->PipelineCacheSaveMutex);

        size_t Size = 0;
        if (Vk().GetPipelineCacheData(*GDevice, GDevice->PipelineCache, &Size, nullptr) != VK_SUCCESS || Size == 0)
        {
            return;
        }
        TVector<uint8> Data(IntCastChecked<int32>(Size));
        if (Vk().GetPipelineCacheData(*GDevice, GDevice->PipelineCache, &Size, Data.GetData()) != VK_SUCCESS)
        {
            return;
        }
        Data.SetNum(IntCastChecked<int32>(Size));

        const FString& Path = GDevice->PipelineCachePath;
        const FString Parent = Paths::Parent(FStringView(*Path, Path.Len()), true);
        if (!Parent.IsEmpty())
        {
            Paths::CreateDirectories(FStringView(*Parent, Parent.Len()));
        }
        if (!FileHelper::SaveArrayToFile(Data, FStringView(*Path, Path.Len())))
        {
            LOG_WARN("RHI: could not write the pipeline cache to {}.", Path);
        }
    }

    FPipelineH CreateComputePipeline(const FShaderSource& Compute, TSpan<const FSpecializationConstant> Constants)
    {
        if (GDevice == nullptr)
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
            .requiredSubgroupSize = GDevice->ComputeRequiredSubgroupSize,
        };

        VkComputePipelineCreateInfo Info
        {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .pNext = nullptr,
            .flags = PipelineCreateFlags(),
            .stage =
                {
                    .sType                  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    .pNext                  = GDevice->ComputeRequiredSubgroupSize != 0 ? &ComputeSubgroupSize : nullptr,
                    .flags                  = 0,
                    .stage                  = VK_SHADER_STAGE_COMPUTE_BIT,
                    .module                 = ShaderModule,
                    .pName                  = Compute.EntryPoint.GetData(),
                    .pSpecializationInfo    = &SpecializationInfo
                },
            .layout                 = GDevice->PipelineLayout,
            .basePipelineHandle     = VK_NULL_HANDLE,
            .basePipelineIndex      = 0 
        };
        
        VkPipeline Pipeline{};
        VK_CHECK(Vk().CreateComputePipelines(*GDevice, GDevice->PipelineCache, 1, &Info, Vulkan::HostAllocator(), &Pipeline));

        Vk().DestroyShaderModule(*GDevice, ShaderModule, Vulkan::HostAllocator());

        return GDevice->Pipelines.Emplace(Pipeline, VK_PIPELINE_BIND_POINT_COMPUTE);
    }

    FPipelineH CreateMeshShaderPipeline(const FShaderSource& Task, const FShaderSource& Mesh, const FShaderSource& Fragment, const FRasterDesc& Desc, TSpan<const FSpecializationConstant> Constants)
    {
        if (GDevice == nullptr)
        {
            return {};
        }
        LUMINA_MEMORY_SCOPE("RHI");

        if (!GDevice->Caps.bMeshShaders)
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
            Vk().DestroyShaderModule(*GDevice, TaskModule, Vulkan::HostAllocator());
            Vk().DestroyShaderModule(*GDevice, MeshModule, Vulkan::HostAllocator());
            Vk().DestroyShaderModule(*GDevice, FragModule, Vulkan::HostAllocator());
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
            .requiredSubgroupSize = GDevice->MeshRequiredSubgroupSize,
        };

        Stages[StageCount++] = VkPipelineShaderStageCreateInfo
        {
            .sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext               = GDevice->MeshRequiredSubgroupSize != 0 ? &MeshSubgroupSize : nullptr,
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
            .frontFace               = VK_FRONT_FACE_COUNTER_CLOCKWISE,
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
            VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,
            VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
            VK_DYNAMIC_STATE_STENCIL_OP,
            VK_DYNAMIC_STATE_DEPTH_BOUNDS,
            VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
            VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
            VK_DYNAMIC_STATE_STENCIL_REFERENCE,
            VK_DYNAMIC_STATE_CULL_MODE,
            VK_DYNAMIC_STATE_FRONT_FACE,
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

        // Mesh pipelines have no input assembler, so those state pointers are ignored and left null.
        VkGraphicsPipelineCreateInfo CreateInfo
        {
            .sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext               = &PipelineCreate,
            .flags               = PipelineCreateFlags(),
            .stageCount          = StageCount,
            .pStages             = Stages,
            .pVertexInputState   = nullptr,
            .pInputAssemblyState = nullptr,
            .pTessellationState  = nullptr,
            .pViewportState      = &ViewportState,
            .pRasterizationState = &RasterState,
            .pMultisampleState   = &MultiSampleState,
            .pDepthStencilState  = &DepthStencilState,
            .pColorBlendState    = &ColorBlendStates,
            .pDynamicState       = &DynamicStateInfo,
            .layout              = GDevice->PipelineLayout,
            .renderPass          = VK_NULL_HANDLE,
            .subpass             = 0,
            .basePipelineHandle  = VK_NULL_HANDLE,
            .basePipelineIndex   = 0,
        };

        VkPipeline VulkanPipeline;
        VK_CHECK(Vk().CreateGraphicsPipelines(*GDevice, GDevice->PipelineCache, 1, &CreateInfo, Vulkan::HostAllocator(), &VulkanPipeline));
        NameObject(VK_OBJECT_TYPE_PIPELINE, (uint64)VulkanPipeline, Desc.DebugName);

        if (TaskModule != VK_NULL_HANDLE)
        {
            Vk().DestroyShaderModule(*GDevice, TaskModule, Vulkan::HostAllocator());
        }
        Vk().DestroyShaderModule(*GDevice, MeshModule, Vulkan::HostAllocator());
        if (FragModule != VK_NULL_HANDLE)
        {
            Vk().DestroyShaderModule(*GDevice, FragModule, Vulkan::HostAllocator());
        }

        return GDevice->Pipelines.Emplace(VulkanPipeline, VK_PIPELINE_BIND_POINT_GRAPHICS);
    }

    FSemaphoreH CreateTimelineSemaphore(uint64 Value)
    {
        if (GDevice == nullptr)
        {
            return {};
        }
        VkSemaphoreTypeCreateInfo TypeInfo
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
            .pNext = nullptr,
            .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
            .initialValue = Value
        };
        
        VkSemaphoreCreateInfo Info
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            .pNext = &TypeInfo,
            .flags = 0
        };
        
        VkSemaphore Semaphore;
        Vk().CreateSemaphore(*GDevice, &Info, Vulkan::HostAllocator(), &Semaphore);

        return GDevice->Semaphores.Emplace(Semaphore);
    }

    // Host copies land before any GPU work, so the deferred UNDEFINED transition would be free to discard them.
    static bool HostTransitionToGeneral(VkImage Image, EFormat Format)
    {
        const VkHostImageLayoutTransitionInfo Transition
        {
            .sType            = VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO,
            .image            = Image,
            .oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout        = VK_IMAGE_LAYOUT_GENERAL,
            .subresourceRange = FullSubresourceRange(AspectsForFormat(Format)),
        };

        const VkResult Result = Vk().TransitionImageLayout(GDevice->Device, 1, &Transition);
        if (Result != VK_SUCCESS)
        {
            LOG_ERROR("RHI: host layout transition failed ({}); the image falls back to the deferred GPU init.",
                      Vulkan::VkResultToString(Result));
            return false;
        }
        return true;
    }

    // The startup probe only covers BC7, and the usage bit on an unsupported format makes image creation invalid.
    static bool FormatSupportsHostImageCopy(VkFormat Format)
    {
        VkFormatProperties3 Props3 { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
        VkFormatProperties2 Props2 { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &Props3 };
        Vk().GetPhysicalDeviceFormatProperties2(GDevice->PhysicsDevice, Format, &Props2);
        return (Props3.optimalTilingFeatures & VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT) != 0;
    }

    FTextureH CreateTexture(const FTextureDesc& Desc, GPUPtr Location)
    {
        LUMINA_MEMORY_SCOPE("RHI");
        if (GDevice == nullptr)
        {
            return {};
        }
        const VkFormat Format = ConvertFormat(Desc.Format);
        const VkImageAspectFlags Aspect = GuessImageAspectFlags(Format);

        const VkImageViewType ViewType = ImageViewTypeFor(Desc.Type);
        const VkImageType ImageType = Desc.Type == ETextureType::Tex1D ? VK_IMAGE_TYPE_1D
                                    : Desc.Type == ETextureType::Tex3D ? VK_IMAGE_TYPE_3D
                                    : VK_IMAGE_TYPE_2D;
        const bool bCube = Desc.Type == ETextureType::TexCube || Desc.Type == ETextureType::TexCubeArray;
        const VkImageCreateFlags CreateFlags = bCube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;

        VkImageUsageFlags Usage = 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::Sampled)         ? VK_IMAGE_USAGE_SAMPLED_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::Storage)         ? VK_IMAGE_USAGE_STORAGE_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::ColorAttachment) ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::DepthAttachment) ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::TransferSrc)     ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::TransferDst)     ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0;
        Usage |= EnumHasAnyFlags(Desc.Usage, EImageUsageFlags::HostTransfer)
              && GDevice->Caps.bHostImageCopy
              && FormatSupportsHostImageCopy(Format)                           ? VK_IMAGE_USAGE_HOST_TRANSFER_BIT : 0;

        const uint32 Depth = Desc.Type == ETextureType::Tex3D ? Math::Max(Desc.Dimension.z, 1u) : 1u;

        VkImageCreateInfo Info
        {
            .sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext         = nullptr,
            .flags         = CreateFlags,
            .imageType     = ImageType,
            .format        = Format,
            .extent        = { Desc.Dimension.x, Desc.Dimension.y, Depth },
            .mipLevels     = Math::Max(Desc.MipCount, 1u),
            .arrayLayers   = Math::Max(Desc.LayerCount, 1u),
            .samples       = static_cast<VkSampleCountFlagBits>(Desc.SampleCount == 0 ? 1 : Desc.SampleCount),
            .tiling        = VK_IMAGE_TILING_OPTIMAL,
            .usage         = Usage,
            .sharingMode   = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };

        VkImage Image = VK_NULL_HANDLE;
        Vulkan::FMemoryAllocation Memory;

        // A large image or the first in a new shared block reaches the driver's allocator, a very different spike from the rest.
        VkResult ImageResult;
        {
            LUMINA_PROFILE_SECTION("RHI::CreateImageMemory");
            NoteDriverAllocation();
            ImageResult = Vk().CreateImage(GDevice->Device, &Info, Vulkan::HostAllocator(), &Image);
            if (ImageResult == VK_SUCCESS && !GDevice->MemoryAllocator.AllocateImage(Image, Usage, Memory))
            {
                Vk().DestroyImage(GDevice->Device, Image, Vulkan::HostAllocator());
                Image       = VK_NULL_HANDLE;
                ImageResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
        }
        if (ImageResult != VK_SUCCESS || Image == VK_NULL_HANDLE)
        {
            PanicOutOfGPUMemory(*::Lumina::Format("a {}x{}x{} texture, {} mips, {} layers, format {}",
                Desc.Dimension.x, Desc.Dimension.y, Depth, Info.mipLevels, Info.arrayLayers, (uint32)Format), ImageResult);
        }

        // Storage and attachment views have to be identity, so only a purely sampled image takes the swizzle.
        const bool bSwizzleAllowed = !EnumHasAnyFlags(Desc.Usage,
            EImageUsageFlags::Storage | EImageUsageFlags::ColorAttachment | EImageUsageFlags::DepthAttachment);
        const VkImageView View = CreateImageView(Image, ViewType, Format, FullSubresourceRange(Aspect),
            bSwizzleAllowed ? Desc.Swizzle : ETextureSwizzle::Identity);

        const bool bHostInitialized = (Usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) != 0 && HostTransitionToGeneral(Image, Desc.Format);

        // Host copies check this flag, so it has to say whether one can actually land in this image.
        FTextureDesc StoredDesc = Desc;
        if (!bHostInitialized)
        {
            StoredDesc.Usage &= ~EImageUsageFlags::HostTransfer;
        }

        FTextureH Handle = GDevice->Textures.Emplace(FTexture
        {
            .Image              = Image,
            .DefaultImageView   = View,
            .Memory             = Memory,
            .Desc               = StoredDesc,
        });

        if (!bHostInitialized)
        {
            FScopeLock Lock(GDevice->InitMutex);
            GDevice->UninitializedTextures.Add(Handle);
            GDevice->PendingImageInits.store((uint32)GDevice->UninitializedTextures.Num(), std::memory_order_release);
        }

#if USING(WITH_EDITOR)
        {
            FScopeLock Lock(GDevice->TextureLedgerMutex);
            FTextureRecord& Record = GDevice->TextureLedger[Handle.Handle];
            Record.Size    = Memory.Size;
            Record.Desc    = Desc;
            Record.Name[0] = '\0';   // filled in by SetDebugName, which nearly every site calls
        }
#endif

        return Handle;
    }

    FTextureDesc GetTextureDesc(FTextureH Texture)
    {
        return GDevice->Textures[Texture].Desc;
    }

    FTextureHeapH CreateTextureHeap(uint32 TextureCount, uint32 RWTextureCount, uint32 SamplerCount)
    {
        if (GDevice == nullptr)
        {
            return {};
        }
        TextureCount   = Math::Min(TextureCount, GDevice->SampledHeapCapacity);
        RWTextureCount = Math::Min(RWTextureCount, GDevice->StorageHeapCapacity);
        LUMINA_MEMORY_SCOPE("RHI");
        VkDescriptorSetLayout Layouts[kFramesInFlight];
        for (VkDescriptorSetLayout& Layout : Layouts)
        {
            Layout = GDevice->DescriptorLayout;
        }

        VkDescriptorSetAllocateInfo Info
        {
            .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .pNext              = nullptr,
            .descriptorPool     = GDevice->DescriptorPool,
            .descriptorSetCount = kFramesInFlight,
            .pSetLayouts        = Layouts
        };

        FTextureHeap Heap
        {
            .DescriptorPool         = GDevice->DescriptorPool,
            .SamplerSlots           = FHandleAllocator{SamplerCount},
            .SampledImageSlots      = FHandleAllocator{TextureCount},
            .RWImageSlots           = FHandleAllocator{RWTextureCount},
            .Samplers               = TVector<VkSampler>(static_cast<int32>(SamplerCount), nullptr),
            .SampledOwners          = TVector<FTextureH>(static_cast<int32>(TextureCount), FTextureH{}),
            .RWImageViews           = TVector<VkImageView>(static_cast<int32>(RWTextureCount), nullptr)
        };
        Vk().AllocateDescriptorSets(*GDevice, &Info, Heap.DescriptorSets);

        return GDevice->TextureHeaps.Emplace(Move(Heap));
    }

#if USING(WITH_EDITOR)
    // Caller holds HeapMutex. TryGet rather than indexing, since the previous owner may already be destroyed.
    static void ClearOwnerBackReference(FTextureHeap& HeapData, uint32 Slot)
    {
        const FTextureH Previous = HeapData.SampledOwners[Slot];
        if (FTexture* PreviousData = IsValid(Previous) ? GDevice->Textures.TryGet(Previous) : nullptr)
        {
            if (PreviousData->BoundSampledSlot == Slot)
            {
                PreviousData->BoundSampledSlot = kInvalidHeapSlot;
            }
        }
    }
#endif

    // Sampler slots number separately from image slots, so a write is keyed by its kind as well as its slot.
    static uint64 DeferredWriteKey(uint32 Slot, bool bSampler)
    {
        return (uint64)Slot | ((uint64)bSampler << 32);
    }

    // Caller holds HeapMutex. Each copy takes the write at its own frame slot's next BeginFrame, replacing one already queued.
    static void QueueDeferredWrite(FTextureHeap& HeapData, const FDeferredSampledWrite& Write)
    {
        const uint64 Key = DeferredWriteKey(Write.Slot, Write.Sampler != VK_NULL_HANDLE);
        for (uint32 Copy = 0; Copy < kFramesInFlight; ++Copy)
        {
            TVector<FDeferredSampledWrite>& Writes = HeapData.DeferredWrites[Copy];
            THashMap<uint64, uint32>& Index = HeapData.DeferredWriteIndex[Copy];
            if (const uint32* Existing = Index.Find(Key))
            {
                Writes[*Existing] = Write;
            }
            else
            {
                Index.Add(Key, (uint32)Writes.Num());
                Writes.Add(Write);
            }
        }
    }

    // Caller holds HeapMutex.
    static void DropDeferredWrite(FTextureHeap& HeapData, uint32 Slot, bool bSampler)
    {
        const uint64 Key = DeferredWriteKey(Slot, bSampler);
        for (uint32 Copy = 0; Copy < kFramesInFlight; ++Copy)
        {
            TVector<FDeferredSampledWrite>& Writes = HeapData.DeferredWrites[Copy];
            THashMap<uint64, uint32>& Index = HeapData.DeferredWriteIndex[Copy];

            const auto It = Index.Find(Key);
            if (It == nullptr)
            {
                continue;
            }

            const uint32 At = *It;
            Index.Remove(Key);

            if (At + 1u != (uint32)Writes.Num())
            {
                Writes[At] = Writes.Last();
                Index[DeferredWriteKey(Writes[At].Slot, Writes[At].Sampler != VK_NULL_HANDLE)] = At;
            }
            Writes.Pop();
        }
    }

    // Caller holds HeapMutex. Every copy at once, so only for a slot no in-flight frame reads.
    static void WriteHeapDescriptor(FTextureHeap& HeapData, uint32 Binding, uint32 Slot, VkDescriptorType Type, const VkDescriptorImageInfo& ImageInfo)
    {
        if (Binding == kImageBindingSlot || Binding == kSamplerBindingSlot)
        {
            DropDeferredWrite(HeapData, Slot, Binding == kSamplerBindingSlot);
        }

        VkWriteDescriptorSet Writes[kFramesInFlight];
        for (uint32 Copy = 0; Copy < kFramesInFlight; ++Copy)
        {
            Writes[Copy] = VkWriteDescriptorSet
            {
                .sType              = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext              = nullptr,
                .dstSet             = HeapData.DescriptorSets[Copy],
                .dstBinding         = Binding,
                .dstArrayElement    = Slot,
                .descriptorCount    = 1,
                .descriptorType     = Type,
                .pImageInfo         = &ImageInfo,
                .pBufferInfo        = nullptr,
                .pTexelBufferView   = nullptr
            };
        }

        Vk().UpdateDescriptorSets(*GDevice, kFramesInFlight, Writes, 0, nullptr);
    }

    // Caller holds HeapMutex.
    static void DeferSampledWrite(FTextureHeap& HeapData, uint32 Slot, VkImageView View)
    {
        QueueDeferredWrite(HeapData, FDeferredSampledWrite{ Slot, View });
    }

    // Caller holds HeapMutex.
    static void DeferSamplerWrite(FTextureHeap& HeapData, uint32 Slot, VkSampler Sampler)
    {
        QueueDeferredWrite(HeapData, FDeferredSampledWrite{ Slot, VK_NULL_HANDLE, Sampler });
    }

    // Caller holds HeapMutex. Slot must already be marked occupied.
    static void PointSampledSlotAt(FTextureHeap& HeapData, uint32 Slot, FTextureH Texture, bool bSlotMayBeInFlight)
    {
        // A destroyed texture's entry still holds its freed view, which the GPU would sample long after the memory is gone.
        if (!GDevice->Textures.IsLive(Texture))
        {
            LOG_ERROR("RHI: bindless slot {} was asked to name texture handle {:#x}, which is already destroyed. "
                      "Pointing it at the fallback instead.", Slot, Texture.Handle);
            PointSampledSlotAtFallback(HeapData, Slot);
            return;
        }

        FTexture& TextureData = GDevice->Textures[Texture];

#if USING(WITH_EDITOR)
        ClearOwnerBackReference(HeapData, Slot);
        TextureData.BoundSampledSlot = Slot;
#endif
        HeapData.SampledOwners[Slot] = Texture;

        if (bSlotMayBeInFlight)
        {
            DeferSampledWrite(HeapData, Slot, TextureData.DefaultImageView);
            return;
        }

        const VkDescriptorImageInfo ImageInfo
        {
            .sampler        = VK_NULL_HANDLE,
            .imageView      = TextureData.DefaultImageView,
            .imageLayout    = VK_IMAGE_LAYOUT_GENERAL
        };

        WriteHeapDescriptor(HeapData, kImageBindingSlot, Slot, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, ImageInfo);
    }

    uint32 HeapWriteTexture(FTextureHeapH Heap, FTextureH Texture)
    {
        if (!IsValid(Texture))
        {
            return FHandleAllocator::kInvalidHandle;
        }

        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];

        FScopeLock Lock(GDevice->HeapMutex);
        const uint32 Slot = HeapData.SampledImageSlots.Alloc();
        if (Slot == FHandleAllocator::kInvalidHandle)
        {
            LOG_ERROR("RHI: sampled texture heap exhausted ({} slots); texture not registered.", HeapData.SampledImageSlots.GetCapacity());
            return FHandleAllocator::kInvalidHandle;
        }

        PointSampledSlotAt(HeapData, Slot, Texture, false);

        return Slot;
    }

    void HeapRepointTexture(FTextureHeapH Heap, uint32 Slot, FTextureH Texture)
    {
        if (!IsValid(Texture))
        {
            return;
        }

        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];

        FScopeLock Lock(GDevice->HeapMutex);
        if (Slot >= HeapData.SampledImageSlots.GetCapacity())
        {
            return;
        }

        HeapData.SampledImageSlots.MarkAllocated(Slot);
        PointSampledSlotAt(HeapData, Slot, Texture, true);
    }

    uint32 HeapWriteRWTexture(FTextureHeapH Heap, FTextureH Texture, uint32 Mip)
    {
        if (!IsValid(Texture))
        {
            return FHandleAllocator::kInvalidHandle;
        }

        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];
        const FTexture& TextureData = GDevice->Textures[Texture];

        // Storage views of cube images must be 2D arrays.
        VkImageViewType ViewType = ImageViewTypeFor(TextureData.Desc.Type);
        if (ViewType == VK_IMAGE_VIEW_TYPE_CUBE || ViewType == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY)
        {
            ViewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        }

        const VkImageSubresourceRange MipRange { AspectsForFormat(TextureData.Desc.Format), Mip, 1, 0, VK_REMAINING_ARRAY_LAYERS };
        const VkImageView View = CreateImageView(TextureData.Image, ViewType, ConvertFormat(TextureData.Desc.Format), MipRange);

        FScopeLock Lock(GDevice->HeapMutex);
        const uint32 Slot = HeapData.RWImageSlots.Alloc();
        if (Slot == FHandleAllocator::kInvalidHandle)
        {
            Vk().DestroyImageView(*GDevice, View, Vulkan::HostAllocator());
            LOG_ERROR("RHI: RW texture heap exhausted ({} slots); storage view not registered.", HeapData.RWImageSlots.GetCapacity());
            return FHandleAllocator::kInvalidHandle;
        }

        HeapData.RWImageViews[Slot] = View;

        const VkDescriptorImageInfo ImageInfo
        {
            .sampler        = VK_NULL_HANDLE,
            .imageView      = View,
            .imageLayout    = VK_IMAGE_LAYOUT_GENERAL
        };

        WriteHeapDescriptor(HeapData, kRWImageBindingSlot, Slot, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, ImageInfo);

        return Slot;
    }

    // A request past what the device supports is clamped rather than refused, so one setting fits every GPU.
    static VkSampler CreateVkSampler(const FSamplerDesc& Desc)
    {
        const float Anisotropy = Math::Clamp(Desc.MaxAnisotropy, 1.0f, GDevice->Properties.limits.maxSamplerAnisotropy);

        VkSamplerReductionModeCreateInfo ReductionInfo
        {
            .sType         = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO,
            .pNext         = nullptr,
            .reductionMode = Desc.Reduction == EReduction::Min ? VK_SAMPLER_REDUCTION_MODE_MIN : VK_SAMPLER_REDUCTION_MODE_MAX
        };

        VkSamplerCreateInfo SamplerInfo
        {
            .sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .pNext                   = Desc.Reduction != EReduction::None ? &ReductionInfo : nullptr,
            .flags                   = 0,
            .magFilter               = ToVkFilter(Desc.MagFilter),
            .minFilter               = ToVkFilter(Desc.MinFilter),
            .mipmapMode              = ToVkMipmapMode(Desc.MipFilter),
            .addressModeU            = ToVkAddressMode(Desc.AddressU),
            .addressModeV            = ToVkAddressMode(Desc.AddressV),
            .addressModeW            = ToVkAddressMode(Desc.AddressW),
            .mipLodBias              = Desc.MipBias,
            .anisotropyEnable        = Anisotropy > 1.0f,
            .maxAnisotropy           = Anisotropy,
            .compareEnable           = Desc.CompareOp != EOp::Never,
            .compareOp               = ToVkCompareOp(Desc.CompareOp),
            .minLod                  = 0.0f,
            .maxLod                  = VK_LOD_CLAMP_NONE,
            .borderColor             = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
            .unnormalizedCoordinates = false,
        };

        VkSampler Sampler = VK_NULL_HANDLE;
        VK_CHECK(Vk().CreateSampler(*GDevice, &SamplerInfo, Vulkan::HostAllocator(), &Sampler));
        return Sampler;
    }

    uint32 HeapWriteSampler(FTextureHeapH Heap, const FSamplerDesc& Desc)
    {
        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];

        FScopeLock Lock(GDevice->HeapMutex);
        const uint32 Slot = HeapData.SamplerSlots.Alloc();
        if (Slot == FHandleAllocator::kInvalidHandle)
        {
            LOG_ERROR("RHI: sampler heap exhausted ({} slots); sampler not registered.", HeapData.SamplerSlots.GetCapacity());
            return FHandleAllocator::kInvalidHandle;
        }

        VkSampler Sampler = CreateVkSampler(Desc);

        HeapData.Samplers[Slot] = Sampler;

        const VkDescriptorImageInfo ImageInfo
        {
            .sampler        = Sampler,
            .imageView      = VK_NULL_HANDLE,
            .imageLayout    = VK_IMAGE_LAYOUT_UNDEFINED
        };

        WriteHeapDescriptor(HeapData, kSamplerBindingSlot, Slot, VK_DESCRIPTOR_TYPE_SAMPLER, ImageInfo);

        if (Slot == 0)
        {
            TVector<VkDescriptorImageInfo> SeedInfos;
            SeedInfos.SetNum(HeapData.SamplerSlots.GetCapacity() - 1, VkDescriptorImageInfo
            {
                .sampler        = Sampler,
                .imageView      = VK_NULL_HANDLE,
                .imageLayout    = VK_IMAGE_LAYOUT_UNDEFINED
            });

            for (VkDescriptorSet Set : HeapData.DescriptorSets)
            {
                if (SeedInfos.IsEmpty())
                {
                    break;
                }

                const VkWriteDescriptorSet Write
                {
                    .sType              = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .pNext              = nullptr,
                    .dstSet             = Set,
                    .dstBinding         = kSamplerBindingSlot,
                    .dstArrayElement    = 1,
                    .descriptorCount    = (uint32)SeedInfos.Num(),
                    .descriptorType     = VK_DESCRIPTOR_TYPE_SAMPLER,
                    .pImageInfo         = SeedInfos.GetData(),
                    .pBufferInfo        = nullptr,
                    .pTexelBufferView   = nullptr
                };

                Vk().UpdateDescriptorSets(*GDevice, 1, &Write, 0, nullptr);
            }
        }

        return Slot;
    }

    uint32 GetSampledHeapCapacity()
    {
        return GDevice != nullptr ? GDevice->SampledHeapCapacity : 0u;
    }

    void HeapSetFallbackTexture(FTextureHeapH Heap, FTextureH Texture)
    {
        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];

        FScopeLock Lock(GDevice->HeapMutex);
        HeapData.FallbackView = IsValid(Texture) ? GDevice->Textures[Texture].DefaultImageView : VK_NULL_HANDLE;

        if (HeapData.FallbackView == VK_NULL_HANDLE)
        {
            return;
        }

        // Written in bounded runs, since a heap of a million slots would otherwise stage every descriptor at once.
        constexpr uint32 kFallbackRun = 4096;
        TVector<VkDescriptorImageInfo> ImageInfos;
        ImageInfos.Reserve(kFallbackRun);

        uint32 First = 0;
        auto FlushRun = [&]()
        {
            if (ImageInfos.IsEmpty())
            {
                return;
            }

            for (VkDescriptorSet Set : HeapData.DescriptorSets)
            {
                const VkWriteDescriptorSet Write
                {
                    .sType              = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .pNext              = nullptr,
                    .dstSet             = Set,
                    .dstBinding         = kImageBindingSlot,
                    .dstArrayElement    = First,
                    .descriptorCount    = (uint32)ImageInfos.Num(),
                    .descriptorType     = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                    .pImageInfo         = ImageInfos.GetData(),
                    .pBufferInfo        = nullptr,
                    .pTexelBufferView   = nullptr
                };

                Vk().UpdateDescriptorSets(*GDevice, 1, &Write, 0, nullptr);
            }
            ImageInfos.Reset();
        };

        for (uint32 Slot = 0; Slot < HeapData.SampledImageSlots.GetCapacity(); ++Slot)
        {
            if (HeapData.SampledImageSlots.IsAllocated(Slot))
            {
                // A live slot must keep its own view, so the run breaks here rather than overwriting it.
                FlushRun();
                continue;
            }

            if (ImageInfos.IsEmpty())
            {
                First = Slot;
            }

            ImageInfos.Add(VkDescriptorImageInfo
            {
                .sampler        = VK_NULL_HANDLE,
                .imageView      = HeapData.FallbackView,
                .imageLayout    = VK_IMAGE_LAYOUT_GENERAL
            });

            if (ImageInfos.Num() == kFallbackRun)
            {
                FlushRun();
            }
        }
        FlushRun();
    }

    // Caller holds HeapMutex.
    static void PointSampledSlotAtFallback(FTextureHeap& HeapData, uint32 Slot)
    {
#if USING(WITH_EDITOR)
        ClearOwnerBackReference(HeapData, Slot);
#endif
        HeapData.SampledOwners[Slot] = {};

        if (HeapData.FallbackView != VK_NULL_HANDLE)
        {
            const VkDescriptorImageInfo ImageInfo
            {
                .sampler        = VK_NULL_HANDLE,
                .imageView      = HeapData.FallbackView,
                .imageLayout    = VK_IMAGE_LAYOUT_GENERAL
            };

            WriteHeapDescriptor(HeapData, kImageBindingSlot, Slot, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, ImageInfo);
        }
    }

    void HeapUnbindTexture(FTextureHeapH Heap, uint32 Slot)
    {
        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];

        FScopeLock Lock(GDevice->HeapMutex);
        if (Slot >= static_cast<uint32>(HeapData.SampledOwners.Num()))
        {
            return;
        }

#if USING(WITH_EDITOR)
        ClearOwnerBackReference(HeapData, Slot);
#endif
        HeapData.SampledOwners[Slot] = {};

        if (HeapData.FallbackView != VK_NULL_HANDLE)
        {
            DeferSampledWrite(HeapData, Slot, HeapData.FallbackView);
        }
    }

    void HeapFreeTexture(FTextureHeapH Heap, uint32 Slot)
    {
        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];

        FScopeLock Lock(GDevice->HeapMutex);
        if (Slot >= static_cast<uint32>(HeapData.SampledOwners.Num()))
        {
            return;
        }

        HeapData.SampledImageSlots.Free(Slot);
        PointSampledSlotAtFallback(HeapData, Slot);
    }

    void GetTextureHeapTextures(FTextureHeapH Heap, TVector<FHeapTextureInfo>& OutTextures)
    {
        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];

        FScopeLock Lock(GDevice->HeapMutex);
        // Occupied slots only, so this skips empty words wholesale rather than testing every index.
        HeapData.SampledImageSlots.ForEachAllocated([&](uint32 Slot)
        {
            const FTexture* Owner = GDevice->Textures.TryGet(HeapData.SampledOwners[Slot]);
            if (Owner == nullptr)
            {
                return;
            }
            OutTextures.Add(FHeapTextureInfo
            {
                .Slot = Slot,
                .Desc = Owner->Desc
            });
        });
    }

    void HeapFreeRWTexture(FTextureHeapH Heap, uint32 Slot)
    {
        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];

        FScopeLock Lock(GDevice->HeapMutex);
        if (Slot >= static_cast<uint32>(HeapData.RWImageViews.Num()))
        {
            return;
        }

        // Reached only on the retire fence, so nothing in flight still names the view.
        if (HeapData.RWImageViews[Slot] != VK_NULL_HANDLE)
        {
            Vk().DestroyImageView(*GDevice, HeapData.RWImageViews[Slot], Vulkan::HostAllocator());
            HeapData.RWImageViews[Slot] = VK_NULL_HANDLE;
        }
        HeapData.RWImageSlots.Free(Slot);
    }

    void HeapRewriteSampler(FTextureHeapH Heap, uint32 Slot, const FSamplerDesc& Desc)
    {
        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];
        const VkSampler Sampler = CreateVkSampler(Desc);

        VkSampler Replaced = VK_NULL_HANDLE;
        {
            FScopeLock Lock(GDevice->HeapMutex);
            if (Slot >= static_cast<uint32>(HeapData.Samplers.Num()) || HeapData.Samplers[Slot] == VK_NULL_HANDLE)
            {
                Vk().DestroySampler(*GDevice, Sampler, Vulkan::HostAllocator());
                return;
            }

            Replaced = HeapData.Samplers[Slot];
            HeapData.Samplers[Slot] = Sampler;

            // An in-flight frame still samples through the old one, so each copy switches at its own frame start.
            DeferSamplerWrite(HeapData, Slot, Sampler);
        }

        RetireCallback([Replaced]()
        {
            Vk().DestroySampler(*GDevice, Replaced, Vulkan::HostAllocator());
        });
    }

    void HeapFreeSampler(FTextureHeapH Heap, uint32 Slot)
    {
        FTextureHeap& HeapData = GDevice->TextureHeaps[Heap];

        FScopeLock Lock(GDevice->HeapMutex);
        if (Slot >= static_cast<uint32>(HeapData.Samplers.Num()))
        {
            return;
        }

        if (HeapData.Samplers[Slot] != VK_NULL_HANDLE)
        {
            Vk().DestroySampler(*GDevice, HeapData.Samplers[Slot], Vulkan::HostAllocator());
            HeapData.Samplers[Slot] = VK_NULL_HANDLE;
        }
        HeapData.SamplerSlots.Free(Slot);
    }
    
    static EPresentMode GPresentMode = EPresentMode::Immediate;

    void SetPresentMode(EPresentMode Mode)
    {
        GPresentMode = Mode;
    }

    EPresentMode GetPresentMode()
    {
        return GPresentMode;
    }

    static VkPresentModeKHR ChoosePresentMode(VkSurfaceKHR Surface)
    {
        if (GPresentMode == EPresentMode::FIFO)
        {
            return VK_PRESENT_MODE_FIFO_KHR;
        }

        uint32 Count = 0;
        Vk().GetPhysicalDeviceSurfacePresentModesKHR(GDevice->PhysicsDevice, Surface, &Count, nullptr);
        TVector<VkPresentModeKHR> Modes(Count);
        Vk().GetPhysicalDeviceSurfacePresentModesKHR(GDevice->PhysicsDevice, Surface, &Count, Modes.GetData());

        auto Supports = [&](VkPresentModeKHR Mode)
        {
            for (VkPresentModeKHR M : Modes) 
            { 
                if (M == Mode)
                {
                    return true;
                }
            }
            return false;
        };

        const VkPresentModeKHR Requested = GPresentMode == EPresentMode::Mailbox
            ? VK_PRESENT_MODE_MAILBOX_KHR
            : VK_PRESENT_MODE_IMMEDIATE_KHR;

        if (Supports(Requested))
        {
            return Requested;
        }

        // Both remaining modes render uncapped, so the other one is a closer match than falling back to FIFO.
        const VkPresentModeKHR Alternate = Requested == VK_PRESENT_MODE_MAILBOX_KHR
            ? VK_PRESENT_MODE_IMMEDIATE_KHR
            : VK_PRESENT_MODE_MAILBOX_KHR;

        if (Supports(Alternate))
        {
            return Alternate;
        }

        return VK_PRESENT_MODE_FIFO_KHR;
    }

    static VkSurfaceFormatKHR ChooseSurfaceFormat(const FSwapchain& SC)
    {
        constexpr VkSurfaceFormatKHR SDR { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
        if (!SC.bHDRRequested || !GDevice->bSwapchainColorSpace)
        {
            return SDR;
        }

        uint32 Count = 0;
        Vk().GetPhysicalDeviceSurfaceFormatsKHR(GDevice->PhysicsDevice, SC.Surface, &Count, nullptr);
        TVector<VkSurfaceFormatKHR> Formats(Count);
        Vk().GetPhysicalDeviceSurfaceFormatsKHR(GDevice->PhysicsDevice, SC.Surface, &Count, Formats.GetData());

        for (const VkSurfaceFormatKHR& Candidate : Formats)
        {
            if (Candidate.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && Candidate.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT)
            {
                return Candidate;
            }
        }
        return SDR;
    }

    static bool BuildSwapchainImages(FSwapchain& SC, const FUIntVector2& Extent, VkSwapchainKHR OldSwapchain)
    {
        VkSurfaceCapabilitiesKHR Caps{};
        if (Vk().GetPhysicalDeviceSurfaceCapabilitiesKHR(GDevice->PhysicsDevice, SC.Surface, &Caps) != VK_SUCCESS)
        {
            return false;   // surface transiently unqueryable, caller retries next frame
        }

        VkExtent2D ActualExtent = (Caps.currentExtent.width != UINT32_MAX)
            ? Caps.currentExtent
            : VkExtent2D{ Extent.x, Extent.y };
        ActualExtent.width  = Math::Clamp(ActualExtent.width,  Caps.minImageExtent.width,  Caps.maxImageExtent.width);
        ActualExtent.height = Math::Clamp(ActualExtent.height, Caps.minImageExtent.height, Caps.maxImageExtent.height);

        // A zero-area extent is rejected by AMD, and the reported minimum can also be zero.
        if (ActualExtent.width == 0 || ActualExtent.height == 0)
        {
            return false;
        }

        const VkPresentModeKHR PresentMode = ChoosePresentMode(SC.Surface);

        // An uncapped mode needs a spare image, or the acquire blocks on the one still being scanned out.
        const bool bUncapped = PresentMode == VK_PRESENT_MODE_MAILBOX_KHR || PresentMode == VK_PRESENT_MODE_IMMEDIATE_KHR;
        const uint32 DesiredImages = bUncapped ? (uint32)kFramesInFlight + 1u : (uint32)kFramesInFlight;

        uint32 ImageCount = Math::Max(DesiredImages, Caps.minImageCount);
        if (Caps.maxImageCount != 0)
        {
            ImageCount = Math::Min(ImageCount, Caps.maxImageCount);
        }

        const VkSurfaceFormatKHR SurfaceFormat = ChooseSurfaceFormat(SC);
        const VkFormat Format = SurfaceFormat.format;
        SC.bHDR = SurfaceFormat.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;

        VkSwapchainCreateInfoKHR Info
        {
            .sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface          = SC.Surface,
            .minImageCount    = ImageCount,
            .imageFormat      = Format,
            .imageColorSpace  = SurfaceFormat.colorSpace,
            .imageExtent      = ActualExtent,
            .imageArrayLayers = 1,
            // Transfer source lets a window capture copy the presented image back, where the surface allows it.
            .imageUsage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                              | (Caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT),
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .preTransform     = Caps.currentTransform,
            .compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode      = PresentMode,
            .clipped          = VK_TRUE,
            .oldSwapchain     = OldSwapchain,
        };

        if (Vk().CreateSwapchainKHR(*GDevice, &Info, Vulkan::HostAllocator(), &SC.Swapchain) != VK_SUCCESS)
        {
            SC.Swapchain = VK_NULL_HANDLE;
            return false;   // transient create failure during resize, retried next frame
        }

        SC.Extent = FUIntVector2(ActualExtent.width, ActualExtent.height);

        uint32 Count = 0;
        Vk().GetSwapchainImagesKHR(*GDevice, SC.Swapchain, &Count, nullptr);
        TVector<VkImage> Raw(Count);
        Vk().GetSwapchainImagesKHR(*GDevice, SC.Swapchain, &Count, Raw.GetData());

        FTextureDesc Desc;
        Desc.Type      = ETextureType::Tex2D;
        Desc.Dimension = FUIntVector3(SC.Extent.x, SC.Extent.y, 1);
        Desc.Format    = SC.bHDR ? EFormat::R10G10B10A2_UNORM : EFormat::BGRA8_UNORM;
        Desc.Usage     = EImageUsageFlags::ColorAttachment | EImageUsageFlags::TransferDst;

        SC.Images.Reserve(Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            const VkImageView View = CreateImageView(Raw[i], VK_IMAGE_VIEW_TYPE_2D, Format, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

            SC.Images.Add(GDevice->Textures.Emplace(FTexture
            {
                .Image            = Raw[i],
                .DefaultImageView = View,
                .Desc             = Desc,
            }));
        }

        // Maintenance1 pools its present semaphores on demand, so only the fallback needs one per image.
        const uint32 AcquireCount = Math::Max((uint32)kFramesInFlight, Count);
        SC.PresentSemaphores.SetNum(GDevice->Caps.bSwapchainMaintenance1 ? 0 : Count);
        SC.AcquireSemaphores.SetNum(AcquireCount);

        const VkSemaphoreCreateInfo SemInfo { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        for (VkSemaphore& Semaphore : SC.PresentSemaphores) { VK_CHECK(Vk().CreateSemaphore(*GDevice, &SemInfo, Vulkan::HostAllocator(), &Semaphore)); }
        for (uint32 i = 0; i < AcquireCount; ++i) { VK_CHECK(Vk().CreateSemaphore(*GDevice, &SemInfo, Vulkan::HostAllocator(), &SC.AcquireSemaphores[i])); }

        return true;
    }

    // Blocks on this swapchain's outstanding presents only, which is what replaces the device-wide idle.
    static void WaitSwapchainPresents(FSwapchain& SC)
    {
        TVector<VkFence> Pending;
        for (const FPresentSync& Sync : SC.PresentSyncInFlight)
        {
            Pending.Add(Sync.Fence);
        }

        if (!Pending.IsEmpty())
        {
            Vk().WaitForFences(*GDevice, (uint32)Pending.Num(), Pending.GetData(), VK_TRUE, UINT64_MAX);
            Vk().ResetFences(*GDevice, (uint32)Pending.Num(), Pending.GetData());
        }

        SC.PresentSyncFree.Append(SC.PresentSyncInFlight);
        SC.PresentSyncInFlight.Reset();
    }

    // Presents in flight beyond this are waited on rather than pooled, which bounds a surface that stops presenting.
    constexpr size_t kMaxPresentsInFlight = 16;

    // Recycles pairs whose present has finished, so a present never waits on an earlier present of the same image.
    static FPresentSync TakePresentSync(FSwapchain& SC)
    {
        if (static_cast<size_t>(SC.PresentSyncInFlight.Num()) >= kMaxPresentsInFlight)
        {
            LUMINA_PROFILE_SECTION("Present Pool Wait");
            TVector<VkFence> Pending;
            for (const FPresentSync& Sync : SC.PresentSyncInFlight)
            {
                Pending.Add(Sync.Fence);
            }
            Vk().WaitForFences(*GDevice, (uint32)Pending.Num(), Pending.GetData(), VK_FALSE, UINT64_MAX);
        }

        for (int32 i = 0; i < SC.PresentSyncInFlight.Num();)
        {
            FPresentSync& Sync = SC.PresentSyncInFlight[i];
            if (Vk().GetFenceStatus(*GDevice, Sync.Fence) != VK_SUCCESS)
            {
                ++i;
                continue;
            }

            Vk().ResetFences(*GDevice, 1, &Sync.Fence);
            SC.PresentSyncFree.Add(Sync);
            Sync = SC.PresentSyncInFlight.Last();
            SC.PresentSyncInFlight.Pop();
        }

        if (!SC.PresentSyncFree.IsEmpty())
        {
            const FPresentSync Sync = SC.PresentSyncFree.Last();
            SC.PresentSyncFree.Pop();
            return Sync;
        }

        FPresentSync Sync;
        const VkSemaphoreCreateInfo SemInfo { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        const VkFenceCreateInfo FenceInfo { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        VK_CHECK(Vk().CreateSemaphore(*GDevice, &SemInfo, Vulkan::HostAllocator(), &Sync.Semaphore));
        VK_CHECK(Vk().CreateFence(*GDevice, &FenceInfo, Vulkan::HostAllocator(), &Sync.Fence));
        return Sync;
    }

    static void DestroySwapchainImages(FSwapchain& SC)
    {
        for (FTextureH Image : SC.Images)
        {
            GDevice->Textures.Erase(Image);
        }
        SC.Images.Reset();

        WaitSwapchainPresents(SC);
        for (const FPresentSync& Sync : SC.PresentSyncFree)
        {
            Vk().DestroySemaphore(*GDevice, Sync.Semaphore, Vulkan::HostAllocator());
            Vk().DestroyFence(*GDevice, Sync.Fence, Vulkan::HostAllocator());
        }
        SC.PresentSyncFree.Reset();

        for (VkSemaphore Semaphore : SC.PresentSemaphores)
        {
            Vk().DestroySemaphore(*GDevice, Semaphore, Vulkan::HostAllocator());
        }
        for (VkSemaphore Semaphore : SC.AcquireSemaphores)
        {
            Vk().DestroySemaphore(*GDevice, Semaphore, Vulkan::HostAllocator());
        }
        SC.PresentSemaphores.Reset();
        SC.AcquireSemaphores.Reset();
    }

    FSurfaceH CreateSurface(void* WindowHandle)
    {
        if (GDevice->bHeadless)
        {
            ShowVulkanInitFailure("Headless Device Cannot Present",
                "CreateSurface was called on a device created with FDeviceDesc::bHeadless. That device "
                "requested neither the window-system instance extensions nor VK_KHR_swapchain, so it can "
                "never present. Check for a POSITIONAL FDeviceDesc initializer -- bHeadless is the third "
                "field, and a stray third argument sets it.");
            std::abort();
        }

        FSurface Surface{};

        VK_CHECK(glfwCreateWindowSurface(GDevice->Instance, static_cast<GLFWwindow*>(WindowHandle), Vulkan::HostAllocator(), &Surface.Surface));

        return GDevice->Surfaces.Emplace(Move(Surface));
    }

    void Internal::DestroyNow(FSurfaceH Surface)
    {
        if (GDevice != nullptr)
        {
            GDevice->Surfaces.Erase(Surface);
        }
    }

    FSwapchainH CreateSwapchain(FSurfaceH SurfaceHandle, const FUIntVector2& Extent)
    {
        LUMINA_MEMORY_SCOPE("RHI");
        FSurface& Source = GDevice->Surfaces[SurfaceHandle];

        FSwapchain SC{};
        SC.Surface = Source.Surface;

        Source.Surface = VK_NULL_HANDLE;
        GDevice->Surfaces.Erase(SurfaceHandle);

        BuildSwapchainImages(SC, Extent, VK_NULL_HANDLE);
        SC.AcquireIndex = 0;
        SC.CurrentImageIndex = 0;
        SC.CurrentAcquire = VK_NULL_HANDLE;

        return GDevice->Swapchains.Emplace(Move(SC));
    }

    void Internal::DestroyNow(FSwapchainH Swapchain)
    {
        if (GDevice != nullptr)
        {
            GDevice->Swapchains.Erase(Swapchain);
        }
    }

    void RecreateSwapchain(FSwapchainH Swapchain, const FUIntVector2& Extent)
    {
        Internal::WaitPendingPresent();
        FAllQueuesLock QueueLock;

        FSwapchain& SC = GDevice->Swapchains[Swapchain];
        if (!GDevice->Caps.bSwapchainMaintenance1)
        {
            Vk().DeviceWaitIdle(*GDevice);
        }

        VkSwapchainKHR Old = SC.Swapchain;

        DestroySwapchainImages(SC);
        if (!BuildSwapchainImages(SC, Extent, Old))
        {
            // With no drawable area it is left unbuilt, and callers skip the frame and retry.
            SC.Swapchain = VK_NULL_HANDLE;
            SC.Extent = FUIntVector2(0, 0);
        }

        if (Old != VK_NULL_HANDLE)
        {
            Vk().DestroySwapchainKHR(*GDevice, Old, Vulkan::HostAllocator());
        }

        SC.AcquireIndex = 0;
        SC.CurrentImageIndex = 0;
        SC.CurrentAcquire = VK_NULL_HANDLE;
    }

    FTextureH AcquireNextImage(FSwapchainH Swapchain)
    {
        FSwapchain& SC = GDevice->Swapchains[Swapchain];

        if (SC.Swapchain == VK_NULL_HANDLE || SC.AcquireSemaphores.IsEmpty())
        {
            return {};   // swapchain not built for a zero-area surface, caller retries next frame
        }

        VkSemaphore Acquire = SC.AcquireSemaphores[SC.AcquireIndex];
        const VkResult Result = Vk().AcquireNextImageKHR(*GDevice, SC.Swapchain, UINT64_MAX, Acquire, VK_NULL_HANDLE, &SC.CurrentImageIndex);

        if (Result != VK_SUCCESS && Result != VK_SUBOPTIMAL_KHR)
        {
            SC.CurrentAcquire = VK_NULL_HANDLE;
            return {};   // caller recreates + retries next frame
        }

        SC.CurrentAcquire = Acquire;
        SC.AcquireIndex = (SC.AcquireIndex + 1) % (uint32)SC.AcquireSemaphores.Num();
        return SC.Images[SC.CurrentImageIndex];
    }

    FUIntVector2 GetSwapchainExtent(FSwapchainH Swapchain)
    {
        return GDevice->Swapchains[Swapchain].Extent;
    }

    EFormat GetSwapchainFormat(FSwapchainH Swapchain)
    {
        return GDevice->Swapchains[Swapchain].bHDR ? EFormat::R10G10B10A2_UNORM : EFormat::BGRA8_UNORM;
    }

    void SetSwapchainHDR(FSwapchainH Swapchain, bool bHDR)
    {
        GDevice->Swapchains[Swapchain].bHDRRequested = bHDR;
    }

    bool IsSwapchainHDR(FSwapchainH Swapchain)
    {
        return GDevice->Swapchains[Swapchain].bHDR;
    }

    static void SwapchainImageBarrier(VkCommandBuffer Cmd, VkImage Image, VkImageLayout Old, VkImageLayout New,
                                      VkPipelineStageFlags2 SrcStage, VkAccessFlags2 SrcAccess,
                                      VkPipelineStageFlags2 DstStage, VkAccessFlags2 DstAccess)
    {
        VkImageMemoryBarrier2 Barrier
        {
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext               = nullptr,
            .srcStageMask        = SrcStage,
            .srcAccessMask       = SrcAccess,
            .dstStageMask        = DstStage,
            .dstAccessMask       = DstAccess,
            .oldLayout           = Old,
            .newLayout           = New,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image               = Image,
            .subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };

        VkDependencyInfo Dep { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &Barrier };
        Vk().CmdPipelineBarrier2(Cmd, &Dep);
    }

    // Claims the next one-time command buffer from this queue's ring for the current slot, already begun.
    static VkCommandBuffer BeginTransientCommandBuffer(EQueueType Queue)
    {
        FScopeLock RingLock(GDevice->TransientRingMutexes[(uint32)Queue]);
        const uint32 Slot = GDevice->CurrentRetireSlot.load(std::memory_order_acquire);
        FDeviceImpl::FTransientRing& Ring = GDevice->TransientRings[(uint32)Queue][Slot];

        if (Ring.Used == static_cast<uint32>(Ring.Buffers.Num()))
        {
            VkCommandBufferAllocateInfo AllocInfo = {};
            AllocInfo.sType                 = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            AllocInfo.level                 = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            AllocInfo.commandBufferCount    = 1;
            AllocInfo.commandPool           = Ring.Pool;

            VkCommandBuffer Grown = VK_NULL_HANDLE;
            VK_CHECK(Vk().AllocateCommandBuffers(*GDevice, &AllocInfo, &Grown));
            Ring.Buffers.Add(Grown);
        }

        VkCommandBuffer Buffer = Ring.Buffers[Ring.Used++];

        const VkCommandBufferBeginInfo BeginInfo
        {
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pNext              = nullptr,
            .flags              = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            .pInheritanceInfo   = nullptr
        };
        Vk().BeginCommandBuffer(Buffer, &BeginInfo);
        return Buffer;
    }

    // Both submit paths must call this, since a target created this frame is still UNDEFINED until it runs.
    static VkCommandBuffer DrainPendingImageInits(EQueueType Queue)
    {
        LUMINA_PROFILE_SCOPE();
        // Images are EXCLUSIVE and a layout transition is a write, so only the graphics family may claim them.
        const bool bOwnFamily = Queue == EQueueType::Transfer || (Queue == EQueueType::Compute && HasDedicatedQueue(EQueueType::Compute));
        if (bOwnFamily || GDevice->PendingImageInits.load(std::memory_order_acquire) == 0)
        {
            return VK_NULL_HANDLE;
        }

        TVector<FTextureH> UninitializedTextures;
        {
            FScopeLock Lock(GDevice->InitMutex);
            swap(UninitializedTextures, GDevice->UninitializedTextures);
            GDevice->PendingImageInits.store(0, std::memory_order_release);
        }

        if (UninitializedTextures.IsEmpty())
        {
            return VK_NULL_HANDLE;
        }

        // A level load can create thousands of images between submits, so the barriers go out a fixed batch at a time.
        constexpr uint32 kBarrierBatch = 256;
        VkImageMemoryBarrier2 Barriers[kBarrierBatch];
        uint32 BarrierCount = 0;

        // Claimed on the first batch, so a drain whose textures were all destroyed submits nothing.
        VkCommandBuffer TransitionBuffer = VK_NULL_HANDLE;

        auto FlushBarriers = [&]()
        {
            if (BarrierCount == 0)
            {
                return;
            }
            if (TransitionBuffer == VK_NULL_HANDLE)
            {
                TransitionBuffer = BeginTransientCommandBuffer(Queue);
            }

            const VkDependencyInfo DependencyInfo
            {
                .sType                      = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .pNext                      = nullptr,
                .dependencyFlags            = 0,
                .memoryBarrierCount         = 0,
                .pMemoryBarriers            = nullptr,
                .bufferMemoryBarrierCount   = 0,
                .pBufferMemoryBarriers      = nullptr,
                .imageMemoryBarrierCount    = BarrierCount,
                .pImageMemoryBarriers       = Barriers
            };
            Vk().CmdPipelineBarrier2(TransitionBuffer, &DependencyInfo);
            BarrierCount = 0;
        };

        for (FTextureH Handle : UninitializedTextures)
        {
            const FTexture* Texture = GDevice->Textures.TryGet(Handle);
            if (Texture == nullptr)
            {
                continue;
            }

            Barriers[BarrierCount++] =
            {
                .sType                  = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .pNext                  = nullptr,
                .srcStageMask           = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                .srcAccessMask          = 0,
                .dstStageMask           = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .dstAccessMask          = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                .oldLayout              = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout              = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex    = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex    = VK_QUEUE_FAMILY_IGNORED,
                .image                  = Texture->Image,
                .subresourceRange       = FullSubresourceRange(AspectsForFormat(Texture->Desc.Format)),
            };

            if (BarrierCount == kBarrierBatch)
            {
                FlushBarriers();
            }
        }
        FlushBarriers();

        if (TransitionBuffer != VK_NULL_HANDLE)
        {
            Vk().EndCommandBuffer(TransitionBuffer);
        }
        return TransitionBuffer;
    }

    void CmdSwapchainBarrierToRender(FCmdListH CL, FSwapchainH Swapchain)
    {
        FSwapchain& SC = GDevice->Swapchains[Swapchain];
        const FTexture& Image = GDevice->Textures[SC.Images[SC.CurrentImageIndex]];
        
        // Chained to the acquire wait's stages, which include transfer for the game build's blit.
        SwapchainImageBarrier(GDevice->CommandLists[CL].CommandBuffer, Image.Image,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    }

    void SubmitSwapchainFrame(FSwapchainH Swapchain, FCmdListH FinalCommandList, FSemaphoreH FrameSignal, uint64 FrameSignalValue,
                              FSemaphoreH ExtraWait, uint64 ExtraWaitValue)
    {
        FSwapchain& SC = GDevice->Swapchains[Swapchain];
        FCommandList& CL = GDevice->CommandLists[FinalCommandList];

        const FTexture& Image = GDevice->Textures[SC.Images[SC.CurrentImageIndex]];

        // The game build fills the image with a blit, which is a transfer write rather than an attachment write.
        SwapchainImageBarrier(CL.CommandBuffer, Image.Image,
            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);

#if defined(TRACY_ENABLE)
        // Drain available GPU timestamps and reset their queries on this frame's final buffer.
        if (GTracyGPUContext)
        {
            TracyVkCollect(GTracyGPUContext, CL.CommandBuffer);
        }
#endif

        // Present submits outside RHI::Submit, so the open-list count would never come back down.
        if (CL.bOpen)
        {
            CL.bOpen = false;
            GDevice->OpenCommandLists[(uint32)CL.Queue].fetch_sub(1, std::memory_order_release);
        }

        Vk().EndCommandBuffer(CL.CommandBuffer);

        const FPresentSync Sync = GDevice->Caps.bSwapchainMaintenance1
            ? TakePresentSync(SC)
            : FPresentSync{ SC.PresentSemaphores[SC.CurrentImageIndex], VK_NULL_HANDLE };
        const VkSemaphore PresentSem = Sync.Semaphore;

        FScopeLock SubmitLock(QueueLockFor(EQueueType::Graphics));

        VkCommandBuffer TransitionBuffer = DrainPendingImageInits(EQueueType::Graphics);

        VkSemaphoreSubmitInfo WaitInfos[2] {};
        uint32 WaitCount = 0;
        if (SC.CurrentAcquire != VK_NULL_HANDLE)
        {
            WaitInfos[WaitCount++] =
            {
                .sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .pNext     = nullptr,
                .semaphore = SC.CurrentAcquire,
                .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            };
        }
        if (IsValid(ExtraWait) && ExtraWaitValue != 0)
        {
            WaitInfos[WaitCount++] =
            {
                .sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .pNext     = nullptr,
                .semaphore = GDevice->Semaphores[ExtraWait].Semaphore,
                .value     = ExtraWaitValue,
                .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            };
        }

        VkSemaphoreSubmitInfo SignalInfos[2]
        {
            { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = PresentSem, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT },
            { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = GDevice->Semaphores[FrameSignal].Semaphore, .value = FrameSignalValue, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT },
        };

        const uint32 TransitionCount = TransitionBuffer != VK_NULL_HANDLE ? 1u : 0u;

        VkCommandBufferSubmitInfo CmdInfos[2]
        {
            { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = TransitionBuffer, .deviceMask = 1 },
            { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = CL.CommandBuffer, .deviceMask = 1 },
        };

        VkSubmitInfo2 Submit
        {
            .sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
            .pNext                    = nullptr,
            .flags                    = 0, 
            .waitSemaphoreInfoCount   = WaitCount,
            .pWaitSemaphoreInfos      = WaitInfos,
            .commandBufferInfoCount   = 1 + TransitionCount,
            .pCommandBufferInfos      = TransitionCount != 0 ? CmdInfos : &CmdInfos[1],
            .signalSemaphoreInfoCount = 2,
            .pSignalSemaphoreInfos    = SignalInfos,
        };

        VkQueue GraphicsQueue = GDevice->Queues[(uint32)EQueueType::Graphics];
        VK_CHECK(Vk().QueueSubmit2(GraphicsQueue, 1, &Submit, VK_NULL_HANDLE));
        SC.SubmittedSync = Sync;
    }

    bool QueueSwapchainPresent(FSwapchainH Swapchain)
    {
        FSwapchain& SC = GDevice->Swapchains[Swapchain];
        const FPresentSync Sync = SC.SubmittedSync;
        const VkSemaphore PresentSem = Sync.Semaphore;
        const VkFence PresentFence = Sync.Fence;

        FScopeLock PresentLock(QueueLockFor(EQueueType::Graphics));
        VkQueue GraphicsQueue = GDevice->Queues[(uint32)EQueueType::Graphics];

        const VkSwapchainPresentFenceInfoKHR PresentFenceInfo
        {
            .sType          = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR,
            .pNext          = nullptr,
            .swapchainCount = 1,
            .pFences        = &PresentFence,
        };

        VkPresentInfoKHR PresentInfo
        {
            .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .pNext              = PresentFence != VK_NULL_HANDLE ? &PresentFenceInfo : nullptr,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores    = &PresentSem,
            .swapchainCount     = 1,
            .pSwapchains        = &SC.Swapchain,
            .pImageIndices      = &SC.CurrentImageIndex,
            .pResults           = nullptr
        };

        const VkResult Result = Vk().QueuePresentKHR(GraphicsQueue, &PresentInfo);
        if (PresentFence != VK_NULL_HANDLE)
        {
            // An out-of-date present is taken not to signal its fence, so that pair goes straight back to the pool.
            (Result == VK_ERROR_OUT_OF_DATE_KHR ? SC.PresentSyncFree : SC.PresentSyncInFlight).Add(Sync);
        }
        return Result == VK_SUCCESS;
    }

    // Seeding null makes a missed CmdSetSceneRoot a null deref instead of a wild pointer into a previous frame's memory.
    static void SeedSceneRoot(VkCommandBuffer Buffer, EQueueType Type)
    {
        if (Type == EQueueType::Transfer)
        {
            return;
        }

        const VkDeviceAddress Null[4] { 0, 0, 0, 0 };
        Vk().CmdPushConstants(Buffer, GDevice->PipelineLayout, VK_SHADER_STAGE_ALL,
                           sizeof(VkDeviceAddress), sizeof(Null), Null);
    }

    FCmdListH OpenCommandList(EQueueType Type)
    {
        LUMINA_PROFILE_SCOPE();
        LUMINA_MEMORY_SCOPE("RHI");
        static constexpr VkCommandBufferBeginInfo BeginInfo
        {
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pNext              = nullptr,
            .flags              = 0,
            .pInheritanceInfo   = nullptr
        };

        FCmdListH Handle;
        {
            FScopeLock Lock(GDevice->CommandPoolMutex);
            TVector<FCmdListH>& FreeList = GDevice->FreeCommandLists[(uint32)Type];
            if (!FreeList.IsEmpty())
            {
                Handle = FreeList.Last();
                FreeList.Pop();
            }
        }

        if (!IsValid(Handle))
        {
            VkCommandPoolCreateInfo Info
            {
                .sType              = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .pNext              = nullptr,
                // No per-buffer reset bit, since the whole pool is reset and the bit can cost drivers their pool fast path.
                .flags              = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
                .queueFamilyIndex   = GDevice->QueueFamilies[(uint32)Type]
            };

            VkCommandPool Pool = VK_NULL_HANDLE;
            VK_CHECK(Vk().CreateCommandPool(*GDevice, &Info, Vulkan::HostAllocator(), &Pool));

            VkCommandBufferAllocateInfo BufferInfo = {};
            BufferInfo.sType                = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            BufferInfo.level                = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            BufferInfo.commandBufferCount   = 1;
            BufferInfo.commandPool          = Pool;

            VkCommandBuffer Buffer = VK_NULL_HANDLE;
            VK_CHECK(Vk().AllocateCommandBuffers(*GDevice, &BufferInfo, &Buffer));

            Handle = GDevice->CommandLists.Emplace(FCommandList
            {
                .CommandBuffer = Buffer,
                .Pool          = Pool,
                .Queue         = Type,
            });
        }

        FCommandList& CommandList = GDevice->CommandLists[Handle];
        ForgetBoundState(CommandList);
#if defined(TRACY_ENABLE)
        CommandList.GPUZoneDepth = 0;
#endif
        CommandList.BreadcrumbDepth = 0;
#if defined(LUMINA_WITH_GPU_PROFILING)
        CommandList.ProfilerDepth = 0;
#endif
        CommandList.bOpen = true;
        CommandList.bGraphicsPipelineBound = false;
        CommandList.bComputePipelineBound  = false;
#if !defined(LE_SHIPPING)
        CommandList.NumDraws      = 0;
        CommandList.NumDispatches = 0;
#endif
        GDevice->OpenCommandLists[(uint32)Type].fetch_add(1, std::memory_order_release);

        // A recycled list's pool was already reset by ResetCommandList.
        Vk().BeginCommandBuffer(CommandList.CommandBuffer, &BeginInfo);
        SeedSceneRoot(CommandList.CommandBuffer, Type);

        return Handle;
    }

    void ResetCommandList(FCmdListH CommandList)
    {
        LUMINA_PROFILE_SCOPE();
        FCommandList& List = GDevice->CommandLists[CommandList];

        // A reset without a submit discards the recording, so it can never name anything.
        if (List.bOpen)
        {
            List.bOpen = false;
            GDevice->OpenCommandLists[(uint32)List.Queue].fetch_sub(1, std::memory_order_release);
        }

        // The pool belongs to this list alone, so only the free list push needs the lock.
        VK_CHECK(Vk().ResetCommandPool(*GDevice, List.Pool, 0));

        FScopeLock Lock(GDevice->CommandPoolMutex);
        GDevice->FreeCommandLists[(uint32)List.Queue].Add(CommandList);
    }

#if !defined(LE_SHIPPING)
    void Internal::AddCommandCounts(FCmdListH CommandList, uint32& InOutDraws, uint32& InOutDispatches)
    {
        const FCommandList& List = GDevice->CommandLists[CommandList];
        InOutDraws      += List.NumDraws;
        InOutDispatches += List.NumDispatches;
    }
#endif

    uint32 GetOpenCommandListCount(EQueueType Queue)
    {
        if (GDevice == nullptr)
        {
            return 0;
        }
        return GDevice->OpenCommandLists[(uint32)Queue].load(std::memory_order_acquire);
    }

    void Internal::LockQueue(EQueueType Queue)
    {
        QueueLockFor(Queue).lock();
    }

    void Internal::UnlockQueue(EQueueType Queue)
    {
        QueueLockFor(Queue).unlock();
    }

    static void SubmitToQueue(VkQueue VulkanQueue, EQueueType Queue, bool bUserQueue, TSpan<const FCmdListH> CommandLists,
                              TSpan<const FSemaphoreInfo> Waits, TSpan<const FSemaphoreInfo> Signals)
    {
        LUMINA_PROFILE_SCOPE();

        FMemMark Scratch;

        auto* SignalInfos = Scratch.AllocArray<VkSemaphoreSubmitInfo>(Signals.Num());
        auto* WaitInfos   = Scratch.AllocArray<VkSemaphoreSubmitInfo>(Waits.Num());

        VkCommandBuffer TransitionBuffer = DrainPendingImageInits(Queue);

        for (int32 i = 0; i < Signals.Num(); ++i)
        {
            const FSemaphoreInfo& Signal = Signals[i];
            VkSemaphore VulkanSemaphore = GDevice->Semaphores[Signal.Semaphore];

            VkSemaphoreSubmitInfo& SubmitInfo = SignalInfos[i];

            SubmitInfo.sType       = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            SubmitInfo.pNext       = nullptr;
            SubmitInfo.semaphore   = VulkanSemaphore;
            SubmitInfo.value       = Signal.Value;
            SubmitInfo.stageMask   = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            SubmitInfo.deviceIndex = 0;
        }

        for (int32 i = 0; i < Waits.Num(); ++i)
        {
            const FSemaphoreInfo& Wait = Waits[i];
            VkSemaphore VulkanSemaphore = GDevice->Semaphores[Wait.Semaphore];

            VkSemaphoreSubmitInfo& SubmitInfo = WaitInfos[i];

            SubmitInfo.sType       = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            SubmitInfo.pNext       = nullptr;
            SubmitInfo.semaphore   = VulkanSemaphore;
            SubmitInfo.value       = Wait.Value;
            SubmitInfo.stageMask   = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            SubmitInfo.deviceIndex = 0;
        }

        const uint32 TransitionCount = TransitionBuffer != VK_NULL_HANDLE ? 1u : 0u;
        const uint32 TotalCommandBuffers = static_cast<uint32>(CommandLists.Num()) + TransitionCount;

        auto* CommandSubmitInfos = Scratch.AllocArray<VkCommandBufferSubmitInfo>(TotalCommandBuffers);

        if (TransitionCount != 0)
        {
            CommandSubmitInfos[0].sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
            CommandSubmitInfos[0].pNext         = nullptr;
            CommandSubmitInfos[0].deviceMask    = 1;
            CommandSubmitInfos[0].commandBuffer = TransitionBuffer;
        }

        for (int32 i = 0; i < CommandLists.Num(); ++i)
        {
            FCommandList& CommandList = GDevice->CommandLists[CommandLists[i]];
            ASSERT(!bUserQueue || CommandList.Queue == Queue, "A user queue takes only command lists opened for its own queue type.");

            // Cleared after the caller took its submit lock, so the drain samples one consistent pair.
            if (CommandList.bOpen)
            {
                CommandList.bOpen = false;
                GDevice->OpenCommandLists[(uint32)Queue].fetch_sub(1, std::memory_order_release);
            }

            // A user queue never collects, since the engine queue of its type owns that context.
            #if defined(TRACY_ENABLE)
            if (Queue != EQueueType::Graphics
                && !bUserQueue
                && i + 1 == CommandLists.Num()
                && GTracyOwnedContexts[(uint32)Queue] != nullptr)
            {
                TracyVkCollect(GTracyOwnedContexts[(uint32)Queue], CommandList.CommandBuffer);
            }
            #endif

            Vk().EndCommandBuffer(CommandList.CommandBuffer);

            VkCommandBufferSubmitInfo& SubmitInfo = CommandSubmitInfos[TransitionCount + i];

            SubmitInfo.sType            = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
            SubmitInfo.pNext            = nullptr;
            SubmitInfo.deviceMask       = 1;
            SubmitInfo.commandBuffer    = CommandList.CommandBuffer;
        }

        VkSubmitInfo2 SubmitInfo
        {
            .sType                      = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
            .pNext                      = nullptr,
            .flags                      = 0,
            .waitSemaphoreInfoCount     = static_cast<uint32>(Waits.Num()),
            .pWaitSemaphoreInfos        = WaitInfos,
            .commandBufferInfoCount     = TotalCommandBuffers,
            .pCommandBufferInfos        = CommandSubmitInfos,
            .signalSemaphoreInfoCount   = static_cast<uint32>(Signals.Num()),
            .pSignalSemaphoreInfos      = SignalInfos
        };

#if !defined(LE_SHIPPING)
        if (!bUserQueue)
        {
            // Flat and fixed, since a hash map here rehashes and allocates while the queue lock is held.
            struct FSignalHighWater { uint64 Native; uint64 Value; };
            // One table per queue lock, which the caller holds, so the check needs no lock of its own.
            static FSignalHighWater HighestSignaled[3][16] = {};

            for (const FSemaphoreInfo& Signal : Signals)
            {
                const uint64 Native = (uint64)GDevice->Semaphores[Signal.Semaphore].Semaphore;

                FSignalHighWater* Entry = nullptr;
                for (FSignalHighWater& Candidate : HighestSignaled[GDevice->QueueLockIndex[(uint32)Queue]])
                {
                    if (Candidate.Native == Native || Candidate.Native == 0)
                    {
                        Candidate.Native = Native;
                        Entry = &Candidate;
                        break;
                    }
                }

                // More distinct timelines than the table holds, so the check lapses rather than allocating.
                if (Entry == nullptr)
                {
                    continue;
                }

                uint64& High = Entry->Value;
                if (Signal.Value <= High && High != 0)
                {
                    LOG_ERROR("Timeline regression: native {:#x} signaled {} on queue {}, already at {}. "
                              "{} command list(s), {} wait(s).",
                        Native, Signal.Value, (uint32)Queue, High, CommandLists.Num(), Waits.Num());
                }
                else
                {
                    High = Signal.Value;
                }
            }
        }
#endif

#if USING(WITH_EDITOR)
        // Incremented before the submit, so a block freed during recording reads the right ordinal.
        GDevice->SubmitOrdinal.fetch_add(1, std::memory_order_relaxed);
#endif

        // A frame's first submit runs 3 to 4 times slower on cold driver caches, and a warm-up submit only adds to that.
        VK_CHECK(Vk().QueueSubmit2(VulkanQueue, 1, &SubmitInfo, VK_NULL_HANDLE));
    }

    void Internal::Submit(EQueueType Queue, TSpan<const FCmdListH> CommandLists, TSpan<const FSemaphoreInfo> Waits, TSpan<const FSemaphoreInfo> Signals)
    {
        SubmitToQueue(GDevice->Queues[(uint32)Queue], Queue, false, CommandLists, Waits, Signals);
    }

    uint32 Internal::GetUserQueueCount()
    {
        return GDevice != nullptr ? GDevice->NumUserQueues : 0;
    }

    EQueueType Internal::GetUserQueueType(uint32 Slot)
    {
        return GDevice->UserQueues[Slot].Type;
    }

    void Internal::LockUserQueue(uint32 Slot)
    {
        GDevice->UserQueues[Slot].Mutex.lock();
    }

    void Internal::UnlockUserQueue(uint32 Slot)
    {
        GDevice->UserQueues[Slot].Mutex.unlock();
    }

    void Internal::SubmitUserQueue(uint32 Slot, TSpan<const FCmdListH> CommandLists, TSpan<const FSemaphoreInfo> Waits, TSpan<const FSemaphoreInfo> Signals)
    {
        const FDeviceImpl::FUserQueue& UserQueue = GDevice->UserQueues[Slot];
        SubmitToQueue(UserQueue.Queue, UserQueue.Type, true, CommandLists, Waits, Signals);
    }

    void CmdMemcpy(FCmdListH CL, FGPURange Dest, FGPURange Source)
    {
        DEBUG_ASSERT(Dest.Size >= Source.Size, "CmdMemcpy destination is smaller than the source range.");
        const uint64 Size = Source.Size;
        if (CopyTrafficArmed())
        {
            RecordBufferCopy(Source.Address, Dest.Address, Size);
        }
        if (UseAddressCommands())
        {
            const VkDeviceMemoryCopyKHR Region
            {
                .sType    = VK_STRUCTURE_TYPE_DEVICE_MEMORY_COPY_KHR,
                .srcRange = AddressRange(Source.Address, Size),
                .srcFlags = kEngineAddressFlags,
                .dstRange = AddressRange(Dest.Address, Size),
                .dstFlags = kEngineAddressFlags,
            };
            const VkCopyDeviceMemoryInfoKHR Info
            {
                .sType       = VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_INFO_KHR,
                .regionCount = 1,
                .pRegions    = &Region,
            };
            Vk().CmdCopyMemoryKHR(GDevice->CommandLists[CL].CommandBuffer, &Info);
            return;
        }

        FBufferRange DestRange, SourceRange;
        if (!ResolveBuffers(Dest.Address, DestRange, Source.Address, SourceRange))
        {
            return;
        }

        VkBufferCopy Region
        {
            .srcOffset  = SourceRange.Offset,
            .dstOffset  = DestRange.Offset,
            .size       = Size
        };

        auto* VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;

        if (GLogCopies)
        {
            LOG_TRACE("CmdMemcpy: dst=0x{:016X} off={} size={} (src=0x{:016X} off={})",
                (uint64)DestRange.Buffer, (uint64)DestRange.Offset, (uint64)Size, (uint64)SourceRange.Buffer, (uint64)SourceRange.Offset);
        }

        Vk().CmdCopyBuffer(VkCmdBuf, SourceRange.Buffer, DestRange.Buffer, 1, &Region);
    }

    static void CmdMemcpyBatchChunk(FCmdListH CL, TSpan<const FBufferCopy> Copies)
    {
        FMemMark Mark;
        if (CopyTrafficArmed())
        {
            FReadScopeLock Lock(GDevice->MemoryMutex);
            for (const FBufferCopy& Copy : Copies)
            {
                if (Copy.Source.Size != 0)
                {
                    RecordBufferCopyLocked(Copy.Source.Address, Copy.Dest.Address, Copy.Source.Size);
                }
            }
        }

        if (UseAddressCommands())
        {
            // One region per copy, no per-copy resolve and no run merging, since the addresses are the regions.
            auto* AddressRegions = Mark.AllocArray<VkDeviceMemoryCopyKHR>(Copies.Num());

            uint32 Count = 0;
            for (const FBufferCopy& Copy : Copies)
            {
                if (Copy.Source.Size == 0)
                {
                    continue;
                }

                AddressRegions[Count++] = VkDeviceMemoryCopyKHR
                {
                    .sType    = VK_STRUCTURE_TYPE_DEVICE_MEMORY_COPY_KHR,
                    .srcRange = AddressRange(Copy.Source.Address, Copy.Source.Size),
                    .srcFlags = kEngineAddressFlags,
                    .dstRange = AddressRange(Copy.Dest.Address, Copy.Source.Size),
                    .dstFlags = kEngineAddressFlags,
                };
            }

            if (Count != 0)
            {
                const VkCopyDeviceMemoryInfoKHR Info
                {
                    .sType       = VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_INFO_KHR,
                    .regionCount = Count,
                    .pRegions    = AddressRegions,
                };
                Vk().CmdCopyMemoryKHR(GDevice->CommandLists[CL].CommandBuffer, &Info);
            }
            return;
        }

        auto* Regions = Mark.AllocArray<VkBufferCopy>(Copies.Num());
        auto* Sources = Mark.AllocArray<VkBuffer>(Copies.Num());
        auto* Dests   = Mark.AllocArray<VkBuffer>(Copies.Num());

        SIZE_T Resolved = 0;
        {
            // One lock for the whole batch, where the per-copy entry point takes it once each.
            FReadScopeLock Lock(GDevice->MemoryMutex);
            for (const FBufferCopy& Copy : Copies)
            {
                FBufferRange DestRange, SourceRange;
                if (Copy.Source.Size == 0 || !ResolveBufferLocked(Copy.Dest.Address, DestRange) || !ResolveBufferLocked(Copy.Source.Address, SourceRange))
                {
                    continue;
                }

                Sources[Resolved] = SourceRange.Buffer;
                Dests[Resolved]   = DestRange.Buffer;
                Regions[Resolved] = VkBufferCopy
                {
                    .srcOffset = SourceRange.Offset,
                    .dstOffset = DestRange.Offset,
                    .size      = Copy.Source.Size
                };
                ++Resolved;
            }
        }

        auto* VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;

        // A run is the maximal span sharing both buffers, which is what vkCmdCopyBuffer can take at once.
        for (SIZE_T First = 0; First < Resolved; )
        {
            SIZE_T Last = First + 1;
            while (Last < Resolved && Sources[Last] == Sources[First] && Dests[Last] == Dests[First])
            {
                ++Last;
            }

            Vk().CmdCopyBuffer(VkCmdBuf, Sources[First], Dests[First], (uint32)(Last - First), Regions + First);
            First = Last;
        }
    }

    void CmdMemcpyBatch(FCmdListH CL, TSpan<const FBufferCopy> Copies)
    {
        // Each chunk's region arrays come from one scratch block, which caps how many copies fit at once.
        constexpr int32 kCopiesPerChunk = 2048;
        for (int32 First = 0; First < Copies.Num(); First += kCopiesPerChunk)
        {
            const int32 Count = Math::Min(kCopiesPerChunk, Copies.Num() - First);
            CmdMemcpyBatchChunk(CL, TSpan<const FBufferCopy>(Copies.GetData() + First, Count));
        }
    }

    void CmdMemset(FCmdListH CL, FGPURange Dest, uint32 Value)
    {
        const uint64 Size = Dest.Size;
        // Same 4-multiple rule as vkCmdFillBuffer, and the range must not name the tail bytes it cannot write.
        const uint64 AddressFillSize = Size & ~3ull;
        if (AddressFillSize == 0)
        {
            return;
        }
        if (CopyTrafficArmed())
        {
            RecordBufferWrite(ECopyTraffic::Fill, Dest.Address, AddressFillSize);
        }

        if (UseAddressCommands())
        {
            const VkDeviceAddressRangeKHR Range = AddressRange(Dest.Address, AddressFillSize);
            Vk().CmdFillMemoryKHR(GDevice->CommandLists[CL].CommandBuffer, &Range, kEngineAddressFlags, Value);
            return;
        }

        FBufferRange DestRange;
        if (!ResolveBuffer(Dest.Address, DestRange))
        {
            return;
        }

        // vkCmdFillBuffer requires a 4-multiple size (VUID-vkCmdFillBuffer-size-00028).
        const uint64 FillSize = Size & ~3ull;
        if (FillSize == 0)
        {
            return;
        }

        auto* VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdFillBuffer(VkCmdBuf, DestRange.Buffer, DestRange.Offset, FillSize, Value);
    }

    void CmdMemzero(FCmdListH CL, FGPURange Dest)
    {
        CmdMemset(CL, Dest, 0u);
    }

    void CmdWriteMemory(FCmdListH CL, FGPURange Dest, const void* Data)
    {
        const uint64 Size = Dest.Size;
        ASSERT(Size <= kMaxInlineWrite, "CmdWriteMemory is for inline writes (<= 64 KiB); stage larger data through CmdMemcpy");
        ASSERT((Dest.Address & 3) == 0 && (Size & 3) == 0, "vkCmdUpdateBuffer needs 4-byte aligned offset and size");
        if (CopyTrafficArmed())
        {
            RecordBufferWrite(ECopyTraffic::HostToDevice, Dest.Address, Size);
        }

        if (UseAddressCommands())
        {
            const VkDeviceAddressRangeKHR Range = AddressRange(Dest.Address, Size);
            Vk().CmdUpdateMemoryKHR(GDevice->CommandLists[CL].CommandBuffer, &Range, kEngineAddressFlags, Size, Data);
            return;
        }

        FBufferRange DestRange;
        if (!ResolveBuffer(Dest.Address, DestRange))
        {
            return;
        }

        auto* VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdUpdateBuffer(VkCmdBuf, DestRange.Buffer, DestRange.Offset, Size, Data);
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

    void CmdCopyTexture(FCmdListH CL, FTextureH Source, const FTextureSlice& SourceSlice, FTextureH Dest, const FTextureSlice& DestSlice)
    {
        const FTexture& SourceTexture = GDevice->Textures[Source];
        const FTexture& DestTexture   = GDevice->Textures[Dest];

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
        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdCopyImage(VkCmdBuf, SourceTexture.Image, VK_IMAGE_LAYOUT_GENERAL, DestTexture.Image, VK_IMAGE_LAYOUT_GENERAL, 1, &Region);
    }

    // Always resolves a buffer, since the address command wants a byte range this signature does not carry.
    void CmdCopyMemoryToTexture(FCmdListH CL, FGPURange SourceRangeIn, uint32 RowLength, FTextureH Dest, const FTextureSlice& Slice)
    {
        const GPUPtr Source = SourceRangeIn.Address;
        FBufferRange SourceRange;
        if (!ResolveBuffer(Source, SourceRange))
        {
            return;
        }

        const FTexture& DestTexture = GDevice->Textures[Dest];

        const uint8 BlockW = RHI::Format::Info(DestTexture.Desc.Format).BlockSize;
        const uint32 RowLengthBlocks = (BlockW > 1) ? Math::AlignUp(RowLength, (uint32)BlockW) : RowLength;

        // imageOffset has no clamp, so an offset already outside the subresource is dropped.
        VkExtent3D Extent = SliceExtent(DestTexture, Slice);
        {
            const FTextureDesc& Desc = DestTexture.Desc;
            const uint32 DepthDim = (Desc.Type == ETextureType::Tex3D) ? Math::Max(Desc.Dimension.z, 1u) : 1u;

            const uint32 MipW = Math::Max(Desc.Dimension.x >> Slice.Mip, 1u);
            const uint32 MipH = Math::Max(Desc.Dimension.y >> Slice.Mip, 1u);
            const uint32 MipD = Math::Max(DepthDim >> Slice.Mip, 1u);

            if (Slice.Offset.x >= MipW || Slice.Offset.y >= MipH || Slice.Offset.z >= MipD)
            {
                LOG_ERROR("RHI: dropped a texture copy whose offset ({}, {}, {}) is outside mip {} "
                          "({}x{}x{}). The caller's mip dimensions disagree with the image's own chain.",
                    Slice.Offset.x, Slice.Offset.y, Slice.Offset.z, Slice.Mip, MipW, MipH, MipD);
                return;
            }

            Extent.width  = Math::Min(Extent.width,  MipW - Slice.Offset.x);
            Extent.height = Math::Min(Extent.height, MipH - Slice.Offset.y);
            Extent.depth  = Math::Min(Extent.depth,  MipD - Slice.Offset.z);
        }

        // A shorter row is out of spec and surfaces only as a device-lost with a write fault at address 0.
        if (RowLengthBlocks != 0 && RowLengthBlocks < Extent.width)
        {
            LOG_ERROR("RHI: dropped a texture copy with an out-of-spec region (rowLength {} < extent width {}, mip {}). "
                      "Pass the mip's own dimensions to Upload.", RowLengthBlocks, Extent.width, Slice.Mip);
            return;
        }

        VkBufferImageCopy Region
        {
            .bufferOffset       = SourceRange.Offset,
            .bufferRowLength    = RowLengthBlocks,
            .bufferImageHeight  = 0,
            .imageSubresource   = SliceLayers(DestTexture, Slice),
            .imageOffset        = { (int32)Slice.Offset.x, (int32)Slice.Offset.y, (int32)Slice.Offset.z },
            .imageExtent        = Extent
        };

        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        if (CopyTrafficArmed())
        {
            bool bHostSource;
            {
                FReadScopeLock Lock(GDevice->MemoryMutex);
                bHostSource = IsHostMemoryLocked(Source);
            }
            RecordTextureCopy(bHostSource ? ECopyTraffic::HostToDevice : ECopyTraffic::DeviceToDevice, Dest,
                              TextureRegionBytes(DestTexture, Extent, Slice.LayerCount));
        }
        Vk().CmdCopyBufferToImage(VkCmdBuf, SourceRange.Buffer, DestTexture.Image, VK_IMAGE_LAYOUT_GENERAL, 1, &Region);
    }

    bool HostCopyToTextureUnsynchronized(FTextureH Dest, const FTextureSlice& Slice, const void* Data, uint32 RowLength)
    {
        if (!GetDeviceCaps().bHostImageCopy || Data == nullptr || !IsValid(Dest))
        {
            return false;
        }

        const FTexture& DestTexture = GDevice->Textures[Dest];

        // Copying into an image that never asked for the usage bit is undefined, so refuse rather than risk it.
        if (!EnumHasAnyFlags(DestTexture.Desc.Usage, EImageUsageFlags::HostTransfer))
        {
            LOG_ERROR("RHI: dropped a host texture copy into an image created without EImageUsageFlags::HostTransfer.");
            return false;
        }

        const uint8 BlockW = RHI::Format::Info(DestTexture.Desc.Format).BlockSize;
        const uint32 RowLengthBlocks = (BlockW > 1) ? Math::AlignUp(RowLength, (uint32)BlockW) : RowLength;

        // Clamped exactly as CmdCopyMemoryToTexture does, since the two paths take the same callers' extents.
        VkExtent3D Extent = SliceExtent(DestTexture, Slice);
        {
            const FTextureDesc& Desc = DestTexture.Desc;
            const uint32 DepthDim = (Desc.Type == ETextureType::Tex3D) ? Math::Max(Desc.Dimension.z, 1u) : 1u;

            const uint32 MipW = Math::Max(Desc.Dimension.x >> Slice.Mip, 1u);
            const uint32 MipH = Math::Max(Desc.Dimension.y >> Slice.Mip, 1u);
            const uint32 MipD = Math::Max(DepthDim >> Slice.Mip, 1u);

            if (Slice.Offset.x >= MipW || Slice.Offset.y >= MipH || Slice.Offset.z >= MipD)
            {
                LOG_ERROR("RHI: dropped a host texture copy whose offset ({}, {}, {}) is outside mip {} "
                          "({}x{}x{}). The caller's mip dimensions disagree with the image's own chain.",
                    Slice.Offset.x, Slice.Offset.y, Slice.Offset.z, Slice.Mip, MipW, MipH, MipD);
                return false;
            }

            Extent.width  = Math::Min(Extent.width,  MipW - Slice.Offset.x);
            Extent.height = Math::Min(Extent.height, MipH - Slice.Offset.y);
            Extent.depth  = Math::Min(Extent.depth,  MipD - Slice.Offset.z);
        }

        if (RowLengthBlocks != 0 && RowLengthBlocks < Extent.width)
        {
            LOG_ERROR("RHI: dropped a host texture copy with an out-of-spec region (rowLength {} < extent width {}, "
                      "mip {}). Pass the mip's own dimensions to Upload.", RowLengthBlocks, Extent.width, Slice.Mip);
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
        const VkResult Result = Vk().CopyMemoryToImage(*GDevice, &Info);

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

    // Legacy path only, for the same missing-byte-range reason as CmdCopyMemoryToTexture.
    void CmdCopyTextureToMemory(FCmdListH CL, FTextureH Source, const FTextureSlice& Slice, FGPURange DestRangeIn, uint32 RowLength)
    {
        const GPUPtr Dest = DestRangeIn.Address;
        FBufferRange DestRange;
        if (!ResolveBuffer(Dest, DestRange))
        {
            return;
        }

        const FTexture& SourceTexture = GDevice->Textures[Source];

        // Block-compressed formats need the row length block-aligned, as in CmdCopyMemoryToTexture.
        const uint8 BlockW = RHI::Format::Info(SourceTexture.Desc.Format).BlockSize;
        const uint32 RowLengthBlocks = (BlockW > 1) ? Math::AlignUp(RowLength, (uint32)BlockW) : RowLength;

        VkBufferImageCopy Region
        {
            .bufferOffset       = DestRange.Offset,
            .bufferRowLength    = RowLengthBlocks,
            .bufferImageHeight  = 0,
            .imageSubresource   = SliceLayers(SourceTexture, Slice),
            .imageOffset        = { (int32)Slice.Offset.x, (int32)Slice.Offset.y, (int32)Slice.Offset.z },
            .imageExtent        = SliceExtent(SourceTexture, Slice)
        };

        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        if (CopyTrafficArmed())
        {
            FReadScopeLock Lock(GDevice->MemoryMutex);
            RecordCopyTraffic(IsHostMemoryLocked(Dest) ? ECopyTraffic::DeviceToHost : ECopyTraffic::DeviceToDevice,
                              TextureRegionBytes(SourceTexture, Region.imageExtent, Slice.LayerCount), LedgerNameLocked(Dest));
        }
        Vk().CmdCopyImageToBuffer(VkCmdBuf, SourceTexture.Image, VK_IMAGE_LAYOUT_GENERAL, DestRange.Buffer, 1, &Region);
    }

    void CmdBlitTexture(FCmdListH CL, FTextureH Source, const FTextureSlice& SourceSlice, FTextureH Dest, const FTextureSlice& DestSlice, EFilter Filter)
    {
        const FTexture& SourceTexture = GDevice->Textures[Source];
        const FTexture& DestTexture   = GDevice->Textures[Dest];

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

        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdBlitImage(VkCmdBuf, SourceTexture.Image, VK_IMAGE_LAYOUT_GENERAL, DestTexture.Image, VK_IMAGE_LAYOUT_GENERAL, 1, &Region, ToVkFilter(Filter));
    }

    void CmdResolveTexture(FCmdListH CL, FTextureH Source, FTextureH Dest)
    {
        const FTexture& SourceTexture = GDevice->Textures[Source];
        const FTexture& DestTexture   = GDevice->Textures[Dest];

        VkImageResolve Region
        {
            .srcSubresource = SliceLayers(SourceTexture, {}),
            .srcOffset      = { 0, 0, 0 },
            .dstSubresource = SliceLayers(DestTexture, {}),
            .dstOffset      = { 0, 0, 0 },
            .extent         = SliceExtent(SourceTexture, {})
        };

        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdResolveImage(VkCmdBuf, SourceTexture.Image, VK_IMAGE_LAYOUT_GENERAL, DestTexture.Image, VK_IMAGE_LAYOUT_GENERAL, 1, &Region);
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
        const FTexture& TextureData = GDevice->Textures[Texture];
        if (CopyTrafficArmed())
        {
            RecordTextureClear(Texture, TextureData);
        }
        const VkImageAspectFlags Aspect = AspectsForFormat(TextureData.Desc.Format);
        const VkImageSubresourceRange Range = FullSubresourceRange(Aspect);

        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;

        if (Aspect & VK_IMAGE_ASPECT_COLOR_BIT)
        {
            VkClearColorValue Clear;
            Clear.float32[0] = Value[0];
            Clear.float32[1] = Value[1];
            Clear.float32[2] = Value[2];
            Clear.float32[3] = Value[3];

            Vk().CmdClearColorImage(VkCmdBuf, TextureData.Image, VK_IMAGE_LAYOUT_GENERAL, &Clear, 1, &Range);
        }
        else
        {
            const VkClearDepthStencilValue Clear { Value[0], static_cast<uint32>(Value[1]) };
            Vk().CmdClearDepthStencilImage(VkCmdBuf, TextureData.Image, VK_IMAGE_LAYOUT_GENERAL, &Clear, 1, &Range);
        }
    }

    void CmdClearTextureUInt(FCmdListH CL, FTextureH Texture, const uint32 Value[4])
    {
        const FTexture& TextureData = GDevice->Textures[Texture];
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

        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdClearColorImage(VkCmdBuf, TextureData.Image, VK_IMAGE_LAYOUT_GENERAL, &Clear, 1, &Range);
    }

    static EStageFlags ClampStagesToQueue(EStageFlags Stages, EQueueType Queue)
    {
        // The mesh stage bit is only legal once the feature is enabled, and callers barrier it blindly.
        if (!GDevice->Caps.bMeshShaders)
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
        const EQueueType Queue = GDevice->CommandLists[CL].Queue;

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
        
        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdPipelineBarrier2(VkCmdBuf, &DepInfo);
    }

    static void CmdQueueOwnershipTransfer(FCmdListH CL, FTextureH Texture, EQueueType From, EQueueType To, bool bRelease)
    {
        const uint32 FromFamily = GDevice->QueueFamilies[(uint32)From];
        const uint32 ToFamily   = GDevice->QueueFamilies[(uint32)To];
        const FTexture* Tex     = GDevice->Textures.TryGet(Texture);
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
        Vk().CmdPipelineBarrier2(GDevice->CommandLists[CL].CommandBuffer, &DepInfo);
    }

    void CmdReleaseTexture(FCmdListH CL, FTextureH Texture, EQueueType ToQueue)
    {
        CmdQueueOwnershipTransfer(CL, Texture, GDevice->CommandLists[CL].Queue, ToQueue, true);
    }

    void CmdAcquireTexture(FCmdListH CL, FTextureH Texture, EQueueType FromQueue)
    {
        CmdQueueOwnershipTransfer(CL, Texture, FromQueue, GDevice->CommandLists[CL].Queue, false);
    }

    EQueueType GetCommandListQueue(FCmdListH CL)
    {
        return GDevice->CommandLists[CL].Queue;
    }

    void CmdBeginRenderPass(FCmdListH CL, const FRenderPassDesc& Desc)
    {
        LUMINA_PROFILE_SCOPE();
        FCommandList& List = GDevice->CommandLists[CL];
        VkCommandBuffer VkCmdBuf = List.CommandBuffer;

        FMemMark Mark;
        const uint32 ColorCount = static_cast<uint32>(Desc.ColorAttachments.Num());
        auto* ColorInfos = Mark.AllocArray<VkRenderingAttachmentInfo>(ColorCount);

        for (uint32 i = 0; i < ColorCount; ++i)
        {
            const FRenderAttachment& Attachment = Desc.ColorAttachments[i];
            const bool bResolve = IsValid(Attachment.ResolveTexture);

            ColorInfos[i].sType                 = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            ColorInfos[i].pNext                 = nullptr;
            ColorInfos[i].imageView             = GDevice->Textures[Attachment.Texture].DefaultImageView;
            ColorInfos[i].imageLayout           = VK_IMAGE_LAYOUT_GENERAL;
            ColorInfos[i].resolveMode           = bResolve ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_NONE;
            ColorInfos[i].resolveImageView      = bResolve ? GDevice->Textures[Attachment.ResolveTexture].DefaultImageView : VK_NULL_HANDLE;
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
            DepthInfo.imageView                     = GDevice->Textures[Desc.DepthAttachment.Texture].DefaultImageView;
            DepthInfo.imageLayout                   = VK_IMAGE_LAYOUT_GENERAL;
            DepthInfo.resolveMode                   = bResolve ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE;
            DepthInfo.resolveImageView              = bResolve ? GDevice->Textures[Desc.DepthAttachment.ResolveTexture].DefaultImageView : VK_NULL_HANDLE;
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
            StencilInfo.imageView                       = GDevice->Textures[Desc.StencilAttachment.Texture].DefaultImageView;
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

        Vk().CmdBeginRendering(VkCmdBuf, &RenderingInfo);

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
        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdEndRendering(VkCmdBuf);
    }

    void CmdSetTextureHeap(FCmdListH CL, FTextureHeapH Heap)
    {
        const FCommandList& List = GDevice->CommandLists[CL];
        const uint32 Copy = GDevice->CurrentRetireSlot.load(std::memory_order_acquire) % kFramesInFlight;
        auto* DescriptorSet = GDevice->TextureHeaps[Heap].DescriptorSets[Copy];

        if (List.Queue == EQueueType::Transfer)
        {
            return;
        }
        if (List.Queue == EQueueType::Graphics)
        {
            Vk().CmdBindDescriptorSets(List.CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, GDevice->PipelineLayout, 0, 1, &DescriptorSet, 0, nullptr);
        }
        Vk().CmdBindDescriptorSets(List.CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, GDevice->PipelineLayout, 0, 1, &DescriptorSet, 0, nullptr);
    }

    static bool IsSameStencil(const FStencil& A, const FStencil& B)
    {
        return A.Test == B.Test && A.FailOp == B.FailOp && A.PassOp == B.PassOp && A.DepthFailOp == B.DepthFailOp && A.Reference == B.Reference;
    }

    static bool IsSameDepthStencil(const FDepthStencilDesc& A, const FDepthStencilDesc& B)
    {
        return A.DepthMode == B.DepthMode && A.DepthTest == B.DepthTest
            && A.DepthBias == B.DepthBias && A.DepthBiasSlopeFactor == B.DepthBiasSlopeFactor && A.DepthBiasClamp == B.DepthBiasClamp
            && A.StencilReadMask == B.StencilReadMask && A.StencilWriteMask == B.StencilWriteMask
            && IsSameStencil(A.StencilFront, B.StencilFront) && IsSameStencil(A.StencilBack, B.StencilBack);
    }

    void CmdSetDepthStencil(FCmdListH CL, const FDepthStencilDesc& State)
    {
        FCommandList& List = GDevice->CommandLists[CL];
        if (List.bDepthStencilSet && IsSameDepthStencil(List.CurrentDepthStencil, State))
        {
            return;
        }
        List.CurrentDepthStencil = State;
        List.bDepthStencilSet    = true;
        auto* VkCmdBuf = List.CommandBuffer;
        
        Vk().CmdSetDepthWriteEnable(VkCmdBuf, EnumHasAnyFlags(State.DepthMode, EDepthFlags::Write));
        Vk().CmdSetDepthTestEnable(VkCmdBuf, EnumHasAnyFlags(State.DepthMode, EDepthFlags::Read));
        Vk().CmdSetDepthCompareOp(VkCmdBuf, ToVkCompareOp(State.DepthTest));
        Vk().CmdSetDepthBias(VkCmdBuf, State.DepthBias, State.DepthBiasClamp, State.DepthBiasSlopeFactor);
        Vk().CmdSetDepthBoundsTestEnable(VkCmdBuf, VK_FALSE);
        Vk().CmdSetDepthBounds(VkCmdBuf, 0.0f, 1.0f);

        const bool bStencilEnabled = State.StencilFront.Test != EOp::Always || State.StencilBack.Test != EOp::Always;
        Vk().CmdSetStencilTestEnable(VkCmdBuf, bStencilEnabled);
        Vk().CmdSetStencilOp(VkCmdBuf, VK_STENCIL_FACE_FRONT_BIT,
            ToVkStencilOp(State.StencilFront.FailOp),
            ToVkStencilOp(State.StencilFront.PassOp),
            ToVkStencilOp(State.StencilFront.DepthFailOp),
            ToVkCompareOp(State.StencilFront.Test));
        
        Vk().CmdSetStencilReference(VkCmdBuf, VK_STENCIL_FACE_FRONT_BIT, State.StencilFront.Reference);
        
        Vk().CmdSetStencilOp(VkCmdBuf, VK_STENCIL_FACE_BACK_BIT, 
            ToVkStencilOp(State.StencilBack.FailOp),
            ToVkStencilOp(State.StencilBack.PassOp),
            ToVkStencilOp(State.StencilBack.DepthFailOp),
            ToVkCompareOp(State.StencilBack.Test));   
        
        Vk().CmdSetStencilReference(VkCmdBuf, VK_STENCIL_FACE_BACK_BIT, State.StencilBack.Reference);
        Vk().CmdSetStencilWriteMask(VkCmdBuf, VK_STENCIL_FACE_FRONT_AND_BACK, State.StencilWriteMask);
        Vk().CmdSetStencilCompareMask(VkCmdBuf, VK_STENCIL_FACE_FRONT_AND_BACK, State.StencilReadMask);
    }

    void CmdSetFrontFace(FCmdListH CL, EFrontFace Front)
    {
        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdSetFrontFace(VkCmdBuf, ToVkFrontFace(Front));
    }

    void CmdSetCullMode(FCmdListH CL, ECullMode Mode)
    {
        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdSetCullMode(VkCmdBuf, ToVkCullModeFlags(Mode));
    }

    void CmdSetLineWidth(FCmdListH CL, float Width)
    {
        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        Vk().CmdSetLineWidth(VkCmdBuf, Width);
    }

    void CmdSetPipeline(FCmdListH CL, FPipelineH Pipeline)
    {
        FCommandList& List = GDevice->CommandLists[CL];
        const FPipeline PL = Pipeline.Handle != 0 ? GDevice->Pipelines[Pipeline] : FPipeline{};
        if (PL.Pipeline == VK_NULL_HANDLE)
        {
            // The bind point of a pipeline that never built is unknown, so neither kind may run until a real bind.
            List.bGraphicsPipelineBound = false;
            List.bComputePipelineBound  = false;
            return;
        }
        const bool bCompute = PL.BindPoint == VK_PIPELINE_BIND_POINT_COMPUTE;
        VkPipeline& Bound = bCompute ? List.BoundComputePipeline : List.BoundGraphicsPipeline;
        if (Bound != PL.Pipeline)
        {
            Vk().CmdBindPipeline(List.CommandBuffer, PL.BindPoint, PL.Pipeline);
            Bound = PL.Pipeline;
        }
        (bCompute ? List.bComputePipelineBound : List.bGraphicsPipelineBound) = true;
    }

    void CmdSetScissor(FCmdListH CL, const FRect& Rect)
    {
        VkRect2D Scissor = {};
        Scissor.offset.x = (int32)Rect.MinX;
        Scissor.offset.y = (int32)Rect.MinY;
        Scissor.extent.width = Math::Abs(Rect.MaxX - Rect.MinX);
        Scissor.extent.height = Math::Abs(Rect.MaxY - Rect.MinY);
        
        SetScissor(GDevice->CommandLists[CL], Scissor);
    }

    void CmdSetViewportArray(FCmdListH CL, TSpan<const FRect> Rects)
    {
        constexpr uint32 kMaxViewportArray = 16;
        const uint32 Count = (uint32)Rects.Num();
        ASSERT(static_cast<unsigned int>(Count) > 0u && Count <= kMaxViewportArray && static_cast<uint32_t>(Count) <= GDevice->Properties.limits.maxViewports);

        VkViewport Viewports[kMaxViewportArray];
        VkRect2D   Scissors[kMaxViewportArray];
        for (uint32 i = 0; i < Count; ++i)
        {
            const FRect& Rect = Rects[i];
            Viewports[i] = VkViewport{ (float)Rect.MinX, (float)Rect.MinY, (float)Rect.MaxX - (float)Rect.MinX, (float)Rect.MaxY - (float)Rect.MinY, 0.0f, 1.0f };
            Scissors[i]  = VkRect2D{ { (int32)Rect.MinX, (int32)Rect.MinY },
                                     { (uint32)Math::Abs(Rect.MaxX - Rect.MinX), (uint32)Math::Abs(Rect.MaxY - Rect.MinY) } };
        }

        FCommandList& List = GDevice->CommandLists[CL];
        List.CurrentViewport = kUnsetViewport;
        List.CurrentScissor  = kUnsetScissor;
        Vk().CmdSetViewportWithCount(List.CommandBuffer, Count, Viewports);
        Vk().CmdSetScissorWithCount(List.CommandBuffer, Count, Scissors);
    }

    void CmdSetViewport(FCmdListH CL, const FRect& Rect)
    {
        VkViewport Viewport = {};
        Viewport.x        = static_cast<float>(Rect.MinX);
        Viewport.y        = static_cast<float>(Rect.MinY);
        Viewport.width    = static_cast<float>(Rect.MaxX) - static_cast<float>(Rect.MinX);
        Viewport.height   = static_cast<float>(Rect.MaxY) - static_cast<float>(Rect.MinY);
        Viewport.minDepth = 0.0f;
        Viewport.maxDepth = 1.0f;
        
        SetViewport(GDevice->CommandLists[CL], Viewport);
    }

    // Skipped while the same range and type are bound, so a run of draws from one buffer binds once.
    static bool BindIndexBuffer(FCommandList& CommandList, FGPURange Indices, EIndexType IndexType)
    {
        const VkIndexType VulkanIndexType = ToVkIndexType(IndexType);
        if (Indices.Address == CommandList.CurrentIndexBuffer && Indices.Size == CommandList.CurrentIndexSize
            && VulkanIndexType == CommandList.CurrentIndexType)
        {
            return true;
        }

        // The address form needs the range size, which every engine index range carries.
        if (UseAddressCommands() && Indices.Size != 0)
        {
            const VkBindIndexBuffer3InfoKHR Info
            {
                .sType        = VK_STRUCTURE_TYPE_BIND_INDEX_BUFFER_3_INFO_KHR,
                .addressRange = AddressRange(Indices.Address, Indices.Size),
                .addressFlags = kEngineAddressFlags,
                .indexType    = VulkanIndexType,
            };
            Vk().CmdBindIndexBuffer3KHR(CommandList.CommandBuffer, &Info);
        }
        else
        {
            FBufferRange Range;
            if (!ResolveBuffer(Indices.Address, Range))
            {
                return false;
            }
            Vk().CmdBindIndexBuffer(CommandList.CommandBuffer, Range.Buffer, Range.Offset, VulkanIndexType);
        }

        CommandList.CurrentIndexBuffer = Indices.Address;
        CommandList.CurrentIndexSize   = Indices.Size;
        CommandList.CurrentIndexType   = VulkanIndexType;
        return true;
    }

    void CmdSetSceneRoot(FCmdListH CL, const FSceneBindings& Bindings)
    {
        DEBUG_ASSERT(IsRootAligned(Bindings.Root) && IsRootAligned(Bindings.SceneData) && IsRootAligned(Bindings.Instances) && IsRootAligned(Bindings.Lights),
                     "Scene root pointers must sit on a 16-byte boundary.");
        const VkDeviceAddress Addresses[4]
        {
            (VkDeviceAddress)Bindings.Root,      (VkDeviceAddress)Bindings.SceneData,
            (VkDeviceAddress)Bindings.Instances, (VkDeviceAddress)Bindings.Lights
        };
        Vk().CmdPushConstants(GDevice->CommandLists[CL].CommandBuffer, GDevice->PipelineLayout,
                           VK_SHADER_STAGE_ALL, sizeof(VkDeviceAddress), sizeof(Addresses), Addresses);
    }

    void CmdDispatch(FCmdListH CL, GPUPtr DrawArgs, uint32 GroupX, uint32 GroupY, uint32 GroupZ)
    {
        if (!GDevice->CommandLists[CL].bComputePipelineBound)
        {
            return;
        }
        CountDispatch(GDevice->CommandLists[CL]);

        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        PushDrawArgs(VkCmdBuf, DrawArgs);

        Vk().CmdDispatch(VkCmdBuf, GroupX, GroupY, GroupZ);
    }

    void CmdDraw(FCmdListH CL, GPUPtr DrawArgs, uint32 VertexCount, uint32 InstanceCount, uint32 FirstVertex, uint32 FirstInstance)
    {
        if (!GDevice->CommandLists[CL].bGraphicsPipelineBound)
        {
            return;
        }
        CountDraw(GDevice->CommandLists[CL]);

        auto VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        PushDrawArgs(VkCmdBuf, DrawArgs);
        
        Vk().CmdDraw(VkCmdBuf, VertexCount, InstanceCount, FirstVertex, FirstInstance);
    }

    void CmdDrawIndexed(FCmdListH CL, FGPURange Indices, GPUPtr DrawArgs, uint32 IndexCount, uint32 InstanceCount, uint32 FirstIndex, int32 VertexOffset, uint32 FirstInstance, EIndexType IndexType)
    {
        if (!GDevice->CommandLists[CL].bGraphicsPipelineBound)
        {
            return;
        }
        CountDraw(GDevice->CommandLists[CL]);

        auto& CommandList           = GDevice->CommandLists[CL];
        VkCommandBuffer VkCmdBuf    = CommandList.CommandBuffer;

        if (!BindIndexBuffer(CommandList, Indices, IndexType))
        {
            return;
        }

        PushDrawArgs(VkCmdBuf, DrawArgs);

        Vk().CmdDrawIndexed(VkCmdBuf, IndexCount, InstanceCount, FirstIndex, VertexOffset, FirstInstance);
    }

    void CmdDrawIndirect(FCmdListH CL, GPUPtr Args, FGPURange Arguments, uint32 DrawCount, uint32 Stride)
    {
        if (!GDevice->CommandLists[CL].bGraphicsPipelineBound)
        {
            return;
        }
        CountDraw(GDevice->CommandLists[CL]);

        DEBUG_ASSERT((uint64)DrawCount * Stride <= Arguments.Size, "Indirect draw reads past its argument range.");
        const GPUPtr IndirectBuffer = Arguments.Address;
        const uint32 Offset = 0;
        VkCommandBuffer VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;

        if (UseAddressCommands())
        {
            PushDrawArgs(VkCmdBuf, Args);

            const VkDrawIndirect2InfoKHR Info = StridedDrawInfo(IndirectBuffer + Offset, DrawCount, Stride);
            Vk().CmdDrawIndirect2KHR(VkCmdBuf, &Info);
            return;
        }

        FBufferRange Indirect;
        if (!ResolveBuffer(IndirectBuffer, Indirect))
        {
            return;
        }

        PushDrawArgs(VkCmdBuf, Args);
        Vk().CmdDrawIndirect(VkCmdBuf, Indirect.Buffer, Indirect.Offset + Offset, DrawCount, Stride);
    }

    void CmdDispatchIndirect(FCmdListH CL, GPUPtr Args, FGPURange Arguments)
    {
        if (!GDevice->CommandLists[CL].bComputePipelineBound)
        {
            return;
        }
        CountDispatch(GDevice->CommandLists[CL]);

        DEBUG_ASSERT(sizeof(FDispatchIndirectArguments) <= Arguments.Size, "Indirect dispatch reads past its argument range.");
        const GPUPtr IndirectBuffer = Arguments.Address;
        const uint32 Offset = 0;
        VkCommandBuffer VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;

        if (UseAddressCommands())
        {
            PushDrawArgs(VkCmdBuf, Args);

            const VkDispatchIndirect2InfoKHR Info
            {
                .sType        = VK_STRUCTURE_TYPE_DISPATCH_INDIRECT_2_INFO_KHR,
                .addressRange = AddressRange(IndirectBuffer + Offset, sizeof(VkDispatchIndirectCommand)),
                .addressFlags = kEngineAddressFlags,
            };
            Vk().CmdDispatchIndirect2KHR(VkCmdBuf, &Info);
            return;
        }

        FBufferRange Indirect;
        if (!ResolveBuffer(IndirectBuffer, Indirect))
        {
            return;
        }

        PushDrawArgs(VkCmdBuf, Args);
        Vk().CmdDispatchIndirect(VkCmdBuf, Indirect.Buffer, Indirect.Offset + Offset);
    }

    void CmdDrawIndexedIndirect(FCmdListH CL, FGPURange Indices, GPUPtr Args, FGPURange Arguments, uint32 DrawCount, uint32 Stride, EIndexType IndexType)
    {
        if (!GDevice->CommandLists[CL].bGraphicsPipelineBound)
        {
            return;
        }
        CountDraw(GDevice->CommandLists[CL]);

        DEBUG_ASSERT((uint64)DrawCount * Stride <= Arguments.Size, "Indexed indirect draw reads past its argument range.");
        const GPUPtr IndirectBuffer = Arguments.Address;
        const uint32 Offset = 0;
        FCommandList& CommandList = GDevice->CommandLists[CL];
        VkCommandBuffer VkCmdBuf  = CommandList.CommandBuffer;

        if (!BindIndexBuffer(CommandList, Indices, IndexType))
        {
            return;
        }

        if (UseAddressCommands())
        {
            PushDrawArgs(VkCmdBuf, Args);

            const VkDrawIndirect2InfoKHR Info = StridedDrawInfo(IndirectBuffer + Offset, DrawCount, Stride);
            Vk().CmdDrawIndexedIndirect2KHR(VkCmdBuf, &Info);
            return;
        }

        FBufferRange Indirect;
        if (!ResolveBuffer(IndirectBuffer, Indirect))
        {
            return;
        }

        PushDrawArgs(VkCmdBuf, Args);
        Vk().CmdDrawIndexedIndirect(VkCmdBuf, Indirect.Buffer, Indirect.Offset + Offset, DrawCount, Stride);
    }

    void CmdDrawMeshTasks(FCmdListH CL, GPUPtr DrawArgs, uint32 GroupCountX, uint32 GroupCountY, uint32 GroupCountZ)
    {
        if (!GDevice->CommandLists[CL].bGraphicsPipelineBound)
        {
            return;
        }
        CountDraw(GDevice->CommandLists[CL]);

        VkCommandBuffer VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        PushDrawArgs(VkCmdBuf, DrawArgs);

        Vk().CmdDrawMeshTasksEXT(VkCmdBuf, GroupCountX, GroupCountY, GroupCountZ);
    }

    void CmdDrawMeshTasksIndirect(FCmdListH CL, GPUPtr DrawArgs, FGPURange Arguments, uint32 DrawCount, uint32 Stride)
    {
        if (!GDevice->CommandLists[CL].bGraphicsPipelineBound)
        {
            return;
        }
        CountDraw(GDevice->CommandLists[CL]);

        DEBUG_ASSERT((uint64)DrawCount * Stride <= Arguments.Size, "Mesh task indirect draw reads past its argument range.");
        const GPUPtr IndirectBuffer = Arguments.Address;
        const uint32 Offset = 0;
        VkCommandBuffer VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;

        if (UseAddressCommands())
        {
            PushDrawArgs(VkCmdBuf, DrawArgs);

            const VkDrawIndirect2InfoKHR Info = StridedDrawInfo(IndirectBuffer + Offset, DrawCount, Stride);
            Vk().CmdDrawMeshTasksIndirect2EXT(VkCmdBuf, &Info);
            return;
        }

        FBufferRange Indirect;
        if (!ResolveBuffer(IndirectBuffer, Indirect))
        {
            return;
        }

        PushDrawArgs(VkCmdBuf, DrawArgs);
        Vk().CmdDrawMeshTasksIndirectEXT(VkCmdBuf, Indirect.Buffer, Indirect.Offset + Offset, DrawCount, Stride);
    }

    void CmdDrawIndirectCount(FCmdListH CL, GPUPtr Args, FGPURange Arguments, FGPURange CountRange, uint32 MaxDrawCount, uint32 Stride)
    {
        if (!GDevice->CommandLists[CL].bGraphicsPipelineBound)
        {
            return;
        }
        CountDraw(GDevice->CommandLists[CL]);

        DEBUG_ASSERT((uint64)MaxDrawCount * Stride <= Arguments.Size, "Indirect count draw reads past its argument range.");
        DEBUG_ASSERT(sizeof(uint32) <= CountRange.Size, "Indirect count draw reads past its count range.");
        const GPUPtr IndirectBuffer = Arguments.Address;
        const GPUPtr CountBuffer    = CountRange.Address;
        VkCommandBuffer VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;

        if (UseAddressCommands())
        {
            PushDrawArgs(VkCmdBuf, Args);

            const VkDrawIndirectCount2InfoKHR Info
            {
                .sType             = VK_STRUCTURE_TYPE_DRAW_INDIRECT_COUNT_2_INFO_KHR,
                .addressRange      = StridedRange(IndirectBuffer, (uint64)MaxDrawCount * Stride, Stride),
                .addressFlags      = kEngineAddressFlags,
                .countAddressRange = AddressRange(CountBuffer, sizeof(uint32)),
                .countAddressFlags = kEngineAddressFlags,
                .maxDrawCount      = MaxDrawCount,
            };
            Vk().CmdDrawIndirectCount2KHR(VkCmdBuf, &Info);
            return;
        }

        FBufferRange Indirect, Count;
        if (!ResolveBuffers(IndirectBuffer, Indirect, CountBuffer, Count))
        {
            return;
        }

        PushDrawArgs(VkCmdBuf, Args);
        Vk().CmdDrawIndirectCount(VkCmdBuf, Indirect.Buffer, Indirect.Offset, Count.Buffer, Count.Offset, MaxDrawCount, Stride);
    }

    void CmdDrawMeshTasksIndirectCount(FCmdListH CL, GPUPtr DrawArgs, FGPURange Arguments, FGPURange CountRange, uint32 MaxDrawCount, uint32 Stride)
    {
        if (!GDevice->CommandLists[CL].bGraphicsPipelineBound)
        {
            return;
        }
        CountDraw(GDevice->CommandLists[CL]);

        DEBUG_ASSERT((uint64)MaxDrawCount * Stride <= Arguments.Size, "Mesh task indirect count draw reads past its argument range.");
        DEBUG_ASSERT(sizeof(uint32) <= CountRange.Size, "Mesh task indirect count reads past its count range.");
        
        const GPUPtr IndirectBuffer     = Arguments.Address;
        const GPUPtr CountBuffer        = CountRange.Address;
        constexpr uint32 Offset         = 0;
        constexpr uint32 CountOffset    = 0;
        
        VkCommandBuffer VkCmdBuf = GDevice->CommandLists[CL].CommandBuffer;
        if (UseAddressCommands())
        {
            PushDrawArgs(VkCmdBuf, DrawArgs);
            
            const VkDrawIndirectCount2InfoKHR Info
            {
                .sType             = VK_STRUCTURE_TYPE_DRAW_INDIRECT_COUNT_2_INFO_KHR,
                .addressRange      = StridedRange(IndirectBuffer + Offset, (uint64)MaxDrawCount * Stride, Stride),
                .addressFlags      = kEngineAddressFlags,
                .countAddressRange = AddressRange(CountBuffer + CountOffset, sizeof(uint32)),
                .countAddressFlags = kEngineAddressFlags,
                .maxDrawCount      = MaxDrawCount,
            };
            Vk().CmdDrawMeshTasksIndirectCount2EXT(VkCmdBuf, &Info);
            return;
        }

        FBufferRange Indirect, Count;
        if (!ResolveBuffers(IndirectBuffer, Indirect, CountBuffer, Count))
        {
            return;
        }

        PushDrawArgs(VkCmdBuf, DrawArgs);
        Vk().CmdDrawMeshTasksIndirectCountEXT(VkCmdBuf, Indirect.Buffer, Indirect.Offset + Offset, Count.Buffer, Count.Offset + CountOffset, MaxDrawCount, Stride);
    }

#if !defined(LE_SHIPPING)
    void CmdBeginDebugLabel(FCmdListH CL, const char* Name)
    {
        #ifdef LUMINA_WITH_GPU_PROFILING
        if (Vk().CmdBeginDebugUtilsLabelEXT != nullptr)
        {
            VkDebugUtilsLabelEXT Label
            {
                .sType      = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
                .pNext      = nullptr,
                .pLabelName = Name,
                .color      = { 0.0f, 0.0f, 0.0f, 0.0f }
            };

            Vk().CmdBeginDebugUtilsLabelEXT(GDevice->CommandLists[CL].CommandBuffer, &Label);
        }
        #endif
    }

    void CmdEndDebugLabel(FCmdListH CL)
    {
        #ifdef LUMINA_WITH_GPU_PROFILING
        if (Vk().CmdEndDebugUtilsLabelEXT != nullptr)
        {
            Vk().CmdEndDebugUtilsLabelEXT(GDevice->CommandLists[CL].CommandBuffer);
        }
        #endif
    }

    void CmdBeginMarker(FCmdListH CL, const char* Name)
    {
        FCommandList& List = GDevice->CommandLists[CL];

        if (List.BreadcrumbDepth < FGpuBreadcrumbs::MaxDepth)
        {
            List.BreadcrumbStack[List.BreadcrumbDepth] =
                GDevice->Breadcrumbs.Begin(List.CommandBuffer, Name, List.BreadcrumbDepth);
        }
        ++List.BreadcrumbDepth;

        CmdBeginDebugLabel(CL, Name);

        #ifdef LUMINA_WITH_GPU_PROFILING
        {
            const uint32 Depth  = List.ProfilerDepth;
            const int32  Parent = Depth > 0 && Depth <= kMaxProfilerDepth ? List.ProfilerScopes[Depth - 1] : Constants::kIndexNone;
            const int32  Scope  = FGPUProfiler::Get().BeginScope(CL, Name, Parent, (int32)Depth);
            if (Depth < kMaxProfilerDepth)
            {
                List.ProfilerScopes[Depth] = Scope;
            }
            ++List.ProfilerDepth;
        }
        #endif

#if defined(TRACY_ENABLE)
        tracy::VkCtx* ZoneContext = GTracyGPUContexts[(uint32)List.Queue];
        if (ZoneContext != nullptr && List.GPUZoneDepth < kMaxGPUZoneDepth)
        {
            void* Slot = &List.GPUZoneStack[List.GPUZoneDepth * sizeof(tracy::VkCtxScope)];
            Memory::ConstructAt(static_cast<tracy::VkCtxScope*>(Slot), ZoneContext, 0u, __FILE__, sizeof(__FILE__) - 1,
                "GPUMarker", 9, Name, strlen(Name), List.CommandBuffer, true);
        }
        ++List.GPUZoneDepth;
#endif
    }

    void CmdEndMarker(FCmdListH CL)
    {
        FCommandList& List = GDevice->CommandLists[CL];

#if defined(LUMINA_WITH_GPU_PROFILING)
        if (List.ProfilerDepth > 0)
        {
            --List.ProfilerDepth;
            if (List.ProfilerDepth < kMaxProfilerDepth)
            {
                FGPUProfiler::Get().EndScope(CL, List.ProfilerScopes[List.ProfilerDepth]);
            }
        }
#endif

        if (List.BreadcrumbDepth > 0)
        {
            --List.BreadcrumbDepth;
            if (List.BreadcrumbDepth < FGpuBreadcrumbs::MaxDepth)
            {
                GDevice->Breadcrumbs.End(List.CommandBuffer, List.BreadcrumbStack[List.BreadcrumbDepth]);
            }
        }

        #if defined(TRACY_ENABLE)
        if (List.GPUZoneDepth > 0)
        {
            --List.GPUZoneDepth;
            if (GTracyGPUContexts[(uint32)List.Queue] != nullptr && List.GPUZoneDepth < kMaxGPUZoneDepth)
            {
                void* Slot = &List.GPUZoneStack[List.GPUZoneDepth * sizeof(tracy::VkCtxScope)];
                static_cast<tracy::VkCtxScope*>(Slot)->~VkCtxScope();
            }
        }
        #endif

        CmdEndDebugLabel(CL);
    }
#endif

}

namespace Lumina::Vulkan
{
    const FApi& GetApi()
    {
        return RHI::Vk();
    }
}
