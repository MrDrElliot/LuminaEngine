#pragma once

#include "Containers/StaticArray.h"
#include "Renderer/API/Vulkan/VulkanLoader.h"
#include "Renderer/RHI.h"

namespace Lumina
{
    struct FormatMapping
    {
        EFormat  Format;
        VkFormat vkFormat;
    };

    inline const TArray<FormatMapping, static_cast<size_t>(EFormat::COUNT)> FormatMap = { {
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

    inline VkFormat ConvertFormat(EFormat Format)
    {
        DEBUG_ASSERT(Format < EFormat::COUNT);
        DEBUG_ASSERT(FormatMap[static_cast<uint32>(Format)].Format == Format);

        return FormatMap[static_cast<uint32>(Format)].vkFormat;
    }

    inline VkImageAspectFlags GuessImageAspectFlags(VkFormat Format)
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

namespace Lumina::RHI
{
    constexpr VkAccessFlags2 ToVkAccess(EAccessFlags Flags)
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

    constexpr VkPipelineStageFlags2 ToVkPipelineState(EStageFlags Flags)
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

    inline VkImageAspectFlags AspectsForFormat(EFormat Format)
    {
        return GuessImageAspectFlags(ConvertFormat(Format));
    }

    constexpr VkAttachmentLoadOp ToVkLoadOp(ELoadOp Op)
    {
        switch (Op)
        {
            case ELoadOp::Load:  return VK_ATTACHMENT_LOAD_OP_LOAD;
            case ELoadOp::Clear: return VK_ATTACHMENT_LOAD_OP_CLEAR;
            default:             return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }
    }

    constexpr VkAttachmentStoreOp ToVkStoreOp(EStoreOp Op)
    {
        switch (Op)
        {
            case EStoreOp::Store:   return VK_ATTACHMENT_STORE_OP_STORE;
            case EStoreOp::Discard: return VK_ATTACHMENT_STORE_OP_DONT_CARE;
            default:                return VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }
    }

    constexpr VkCullModeFlags ToVkCullModeFlags(ECullMode CullMode)
    {
        switch (CullMode)
        {
            case ECullMode::Front:  return VK_CULL_MODE_FRONT_BIT;
            case ECullMode::Back:   return VK_CULL_MODE_BACK_BIT;
            case ECullMode::None:   return VK_CULL_MODE_NONE;
        }

        return VK_CULL_MODE_FLAG_BITS_MAX_ENUM;
    }

    constexpr VkFrontFace ToVkFrontFace(EFrontFace FrontFace)
    {
        switch (FrontFace)
        {
            case EFrontFace::CCW: return VK_FRONT_FACE_COUNTER_CLOCKWISE;
            case EFrontFace::CW: return VK_FRONT_FACE_CLOCKWISE;
        }
        return VK_FRONT_FACE_MAX_ENUM;
    }

    constexpr VkStencilOp ToVkStencilOp(EStencilOp Op)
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

    constexpr VkCompareOp ToVkCompareOp(EOp Op)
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

    constexpr VkBlendFactor ToVkBlendFactor(EFactor Factor)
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

    constexpr VkBlendOp ToVkBlendOp(EBlend Blend)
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

    constexpr VkIndexType ToVkIndexType(EIndexType Type)
    {
        return Type == EIndexType::Uint16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    }

    constexpr VkFilter ToVkFilter(EFilter Filter)
    {
        return Filter == EFilter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    }

    constexpr VkSamplerMipmapMode ToVkMipmapMode(EFilter Filter)
    {
        return Filter == EFilter::Nearest ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
    }

    constexpr VkSamplerAddressMode ToVkAddressMode(EAddressMode Mode)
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

    constexpr VkPrimitiveTopology ToVkTopology(ETopology Topology)
    {
        switch (Topology)
        {
            case ETopology::TriangleList:   return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            case ETopology::TriangleStrip:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
            case ETopology::LineList:       return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        }

        return VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    }

    inline VkImageViewType ImageViewTypeFor(ETextureType Type)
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

    constexpr VkImageSubresourceRange FullSubresourceRange(VkImageAspectFlags Aspect)
    {
        return { Aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    }
}
