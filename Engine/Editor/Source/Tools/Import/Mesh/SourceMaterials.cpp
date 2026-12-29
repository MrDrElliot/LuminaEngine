#include "EditorPCH.h"
#include "SourceMaterials.h"

#include "Log/Log.h"
#include "TaskSystem/TaskSystem.h"
#include "Tools/Import/MeshImporter.h"
#include "Tools/Import/SourceScene.h"
#include "Tools/Import/TextureImport.h"

namespace Lumina::Import::Mesh
{
    namespace
    {
        // Compression leaves alpha a little short of either end.
        constexpr uint8 kSolidAlpha = 248;
        constexpr uint8 kHoleAlpha  = 8;

        uint32 BytesPerPixelWithAlpha(EFormat Format)
        {
            switch (Format)
            {
            case EFormat::RG8_UNORM:    return 2;
            case EFormat::RG16_UNORM:
            case EFormat::RGBA8_UNORM:  return 4;
            case EFormat::RGBA16_UNORM: return 8;
            default:                    return 0;
            }
        }

        // The lowest alpha in the image, or nothing when it could not be decoded.
        TOptional<uint8> FindLowestAlpha(const FSourceImage& Image)
        {
            const TOptional<Textures::FTextureImportResult> Decoded = Image.IsEmbedded()
                ? Textures::ImportTexture(Image.Bytes, false)
                : Textures::ImportTexture(Image.ResolvedPath, false);
            if (!Decoded.IsSet())
            {
                return NullOpt;
            }

            uint8 Lowest = 255;
            // Alpha is the last channel, and little-endian, so its high byte ends the pixel.
            if (const uint32 Stride = BytesPerPixelWithAlpha(Decoded->Format); Stride != 0)
            {
                for (int64 Offset = Stride - 1; Offset < Decoded->Pixels.Num() && Lowest > 0; Offset += Stride)
                {
                    Lowest = Math::Min(Lowest, Decoded->Pixels[Offset]);
                }
            }
            return Lowest;
        }

        EImportSampler WithFilter(EImportSampler Sampler, bool bSmooth)
        {
            switch (Sampler)
            {
            case EImportSampler::PointWrap:   return bSmooth ? EImportSampler::LinearWrap : Sampler;
            case EImportSampler::PointClamp:  return bSmooth ? EImportSampler::LinearClamp : Sampler;
            case EImportSampler::LinearWrap:
            case EImportSampler::AnisoWrap:   return bSmooth ? Sampler : EImportSampler::PointWrap;
            case EImportSampler::LinearClamp:
            case EImportSampler::AnisoClamp:  return bSmooth ? Sampler : EImportSampler::PointClamp;
            default:                          return Sampler;
            }
        }
    }

    void SettleTransparency(FMeshImportData& Data, float CutoutThreshold)
    {
        Jobs::ParallelFor((uint32)Data.Materials.Num(), [&](uint32 Index)
        {
            FMeshImportMaterial& Material = Data.Materials[Index];
            if (Material.AlphaMode != EImportAlphaMode::Blend || Material.BaseColorFactor.w < 1.0f)
            {
                return;
            }

            const bool bTextured = Data.Images.IsValidIndex(Material.BaseColorImage);
            const TOptional<uint8> Lowest = bTextured ? FindLowestAlpha(Data.Images[Material.BaseColorImage]) : TOptional<uint8>(uint8(255));
            if (!Lowest.IsSet())
            {
                LOG_WARN("[Import] the texture of '{}' could not be read, so the material stays see-through as the source marks it.", Material.Name);
            }
            else if (*Lowest >= kSolidAlpha)
            {
                Material.AlphaMode = EImportAlphaMode::Opaque;
            }
            else if (*Lowest < kHoleAlpha)
            {
                Material.AlphaMode   = EImportAlphaMode::Mask;
                Material.AlphaCutoff = CutoutThreshold;
            }
        }, 1);
    }

    void SetTextureFilter(FMeshImportMaterial& Material, EImportTextureFilter Filter)
    {
        if (Filter == EImportTextureFilter::AsAuthored)
        {
            return;
        }
        for (EImportSampler& Sampler : Material.Samplers)
        {
            Sampler = WithFilter(Sampler, Filter == EImportTextureFilter::Smooth);
        }
    }
}
