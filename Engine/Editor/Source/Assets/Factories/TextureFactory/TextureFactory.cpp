#include "EditorPCH.h"
#include "TextureFactory.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Assets/AssetTypes/Textures/TextureRenderTarget.h"
#include "Core/Object/Package/Package.h"
#include "Core/Object/Package/Thumbnail/PackageThumbnail.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"
#include "Renderer/BlockCompression.h"
#include "Renderer/RenderManager.h"
#include "Renderer/RendererUtils.h"
#include "Renderer/RHITexture.h"
#include "TaskSystem/TaskSystem.h"
#include "Tools/Import/TextureImport.h"
#include "Thumbnails/ThumbnailUtils.h"
#include "Core/Math/Math.h"
#include "Core/Math/SIMD/VFloat4.h"
#include "Log/Log.h"
#include "TextureAtlasFactory.h"

namespace Lumina
{
    TStrongObjectPtr<CObject> CTextureFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CTexture>(Package, Name);
    }

    static bool HasPerTexelAdjustments(const CTexture* Texture);

    // Enforces the texture group's mip policy on an already-cooked resource.
    static void ApplyTextureGroupMipPolicy(CTexture* Texture)
    {
        if (Texture == nullptr || Texture->TextureResource == nullptr)
        {
            return;
        }
        if (Texture->GetResolvedPolicy().bGenerateMips)
        {
            return;
        }

        FTextureResource& Resource = *Texture->TextureResource;
        if (Resource.Mips.Num() > 1)
        {
            Resource.Mips.SetNum(1);
        }
        Resource.ImageDescription.NumMips = 1;
    }

    // A plain 2x2 average in linear radiance, which is correct for HDR since there is no gamma to undo.
    static void DownsampleEnvironmentMip(const TVector<float>& Src, uint32 SrcW, uint32 SrcH,
                                         TVector<float>& Dst, uint32& DstW, uint32& DstH)
    {
        DstW = Math::Max(SrcW >> 1, 1u);
        DstH = Math::Max(SrcH >> 1, 1u);
        Dst.SetNum(IntCastChecked<int32>(static_cast<int64>(DstW) * DstH * 4));

        for (uint32 y = 0; y < DstH; ++y)
        {
            const uint32 sy0 = Math::Min(y * 2u, SrcH - 1u);
            const uint32 sy1 = Math::Min(sy0 + 1u, SrcH - 1u);
            for (uint32 x = 0; x < DstW; ++x)
            {
                const uint32 sx0 = Math::Min(x * 2u, SrcW - 1u);
                const uint32 sx1 = Math::Min(sx0 + 1u, SrcW - 1u);

                const float* P00 = &Src[(sy0 * SrcW + sx0) * 4];
                const float* P01 = &Src[(sy0 * SrcW + sx1) * 4];
                const float* P10 = &Src[(sy1 * SrcW + sx0) * 4];
                const float* P11 = &Src[(sy1 * SrcW + sx1) * 4];

                float* D = &Dst[(y * DstW + x) * 4];
                for (int c = 0; c < 4; ++c)
                {
                    D[c] = (P00[c] + P01[c] + P10[c] + P11[c]) * 0.25f;
                }
            }
        }
    }
    
    static bool CookEnvironmentTexture(CTexture* Texture, const Import::Textures::FTextureImportResult& Source,
                                       bool bCreateGPUResource = true)
    {
        const uint32 Width  = Source.Dimensions.x;
        const uint32 Height = Source.Dimensions.y;
        const uint64 NumTexels = uint64(Width) * uint64(Height);
        if (NumTexels == 0)
        {
            return false;
        }

        // Source is always float32 here; only float-format files reach this path.
        uint32 SrcChannels = 0;
        switch (Source.Format)
        {
            case EFormat::R32_FLOAT:    SrcChannels = 1; break;
            case EFormat::RG32_FLOAT:   SrcChannels = 2; break;
            case EFormat::RGB32_FLOAT:  SrcChannels = 3; break;
            case EFormat::RGBA32_FLOAT: SrcChannels = 4; break;
            default:
                LOG_WARN("CookEnvironmentTexture: '{0}' isn't a float source; Environment color space requires .hdr",
                         *Texture->GetName());
                return false;
        }

        // The adjustment stack quantizes to 8 bits, which is the one thing this path exists to avoid.
        if (HasPerTexelAdjustments(Texture))
        {
            LOG_WARN("TextureFactory: '{0}' is an HDR source; its per-texel adjustments are ignored because "
                     "applying them would quantize the radiances to 8 bits.", *Texture->GetName());
        }

        const float* SrcFloats = reinterpret_cast<const float*>(Source.Pixels.GetData());
        
        auto Sanitize = [](float X) -> float
        {
            if (!std::isfinite(X))
            {
                return 0.0f;
            }
            return Math::Clamp(X, 0.0f, 64000.0f);
        };

        // Mip 0 as a packed RGBA-float32 working buffer; each subsequent mip box-downsamples the prior.
        TVector<float> MipFloat(IntCastChecked<int32>(static_cast<int64>(NumTexels) * 4));
        for (int32 i = 0, Limit = IntCastChecked<int32>(NumTexels); i < Limit; ++i)
        {
            const float* Src = SrcFloats + i * SrcChannels;
            float* D = &MipFloat[i * 4];
            D[0] = Sanitize(SrcChannels >= 1 ? Src[0] : 0.0f);
            D[1] = Sanitize(SrcChannels >= 2 ? Src[1] : 0.0f);
            D[2] = Sanitize(SrcChannels >= 3 ? Src[2] : 0.0f);
            D[3] = SrcChannels >= 4 ? Src[3] : 1.0f;
        }

        const uint32 MaxDim  = Math::Max(Width, Height);
        const uint32 NumMips = (uint32)std::floor(std::log2((float)MaxDim)) + 1u;

        FTextureResource::FDescription ImageDescription;
        ImageDescription.Format  = EFormat::RGBA16_FLOAT;
        ImageDescription.Extent  = FUIntVector2(Width, Height);
        ImageDescription.NumMips = (uint8)NumMips;

        if (!Texture->TextureResource)
        {
            Texture->TextureResource = MakeUnique<FTextureResource>();
        }

        Texture->TextureResource->ImageDescription = ImageDescription;
        Texture->TextureResource->Mips.Reset();
        Texture->TextureResource->Mips.SetNum(NumMips);

        uint32 MipW = Width, MipH = Height;
        TVector<float> NextFloat;
        for (uint32 MipIndex = 0; MipIndex < NumMips; ++MipIndex)
        {
            const int64 MipTexels = static_cast<int64>(MipW) * MipH;

            // RGBA16F packs two uint32 per pixel, (R,G) low half and (B,A) high half, eight bytes per pixel.
            TVector<uint32> Halves(IntCastChecked<int32>(MipTexels * 2));
            for (int32 i = 0, Limit = IntCastChecked<int32>(MipTexels); i < Limit; ++i)
            {
                const float* P = &MipFloat[i * 4];
                Halves[i * 2 + 0] = Math::PackHalf2x16(FVector2(P[0], P[1]));
                Halves[i * 2 + 1] = Math::PackHalf2x16(FVector2(P[2], P[3]));
            }

            const uint32 RowPitch   = MipW * 8u;
            const uint32 SlicePitch = RowPitch * MipH;

            FTextureResource::FMip& Mip = Texture->TextureResource->Mips[MipIndex];
            Mip.Width      = MipW;
            Mip.Height     = MipH;
            Mip.RowPitch   = RowPitch;
            Mip.Depth      = 1;
            Mip.SlicePitch = SlicePitch;
            Mip.Pixels.Reset();
            Mip.Pixels.Append(reinterpret_cast<uint8*>(Halves.GetData()),
                              reinterpret_cast<uint8*>(Halves.GetData()) + SlicePitch);

            if (MipIndex + 1u < NumMips)
            {
                uint32 NextW, NextH;
                DownsampleEnvironmentMip(MipFloat, MipW, MipH, NextFloat, NextW, NextH);
                MipFloat = Move(NextFloat);
                MipW = NextW;
                MipH = NextH;
            }
        }
        
        ApplyTextureGroupMipPolicy(Texture);
        const uint32 UploadMips = (uint32)Texture->TextureResource->Mips.Num();

        if (!bCreateGPUResource)
        {
            return true;
        }

        // A re-cook must keep the published ResourceID, same as CookTexturePixels.
        const FString DebugName = "Texture." + Texture->GetName().ToString();
        RHI::Textures::Recreate(Texture->TextureResource->NewTexture, RHI::FTexture2DDesc
        {
            .Width  = Width,
            .Height = Height,
            .Mips   = UploadMips,
            .Format = EFormat::RGBA16_FLOAT,
            .DebugName = *DebugName,
        });
        for (uint32 i = 0; i < UploadMips; ++i)
        {
            const FTextureResource::FMip& Mip = Texture->TextureResource->Mips[i];
            RHI::Textures::Upload(Texture->TextureResource->NewTexture, i, Mip.Pixels.GetData(), Mip.Pixels.Num(), Mip.Width, Mip.Width, Mip.Height);
        }

        // Skipping this leaves the swap unarmed forever, so the slot never changes residency again.
        RHI::Textures::CommitRecreate(Texture->TextureResource->NewTexture);
        Texture->OnFullyUploadedExternally();

        return true;
    }

    static bool NormalizeToRGBA8(Import::Textures::FTextureImportResult& Result)
    {
        const int64 PixelCount = static_cast<int64>(Result.Dimensions.x) * Result.Dimensions.y;
        if (PixelCount == 0)
        {
            return false;
        }

        // Channel count + bytes-per-channel of the source layout; gray sources replicate into RGB.
        uint32 Channels = 0;
        uint32 BytesPerChannel = 1;
        switch (Result.Format)
        {
            case EFormat::RGBA8_UNORM:
            case EFormat::SRGBA8_UNORM:
                return Result.Pixels.Num() >= PixelCount * 4;
            case EFormat::R8_UNORM:     Channels = 1; break;
            case EFormat::RG8_UNORM:    Channels = 2; break;
            case EFormat::R16_UNORM:    Channels = 1; BytesPerChannel = 2; break;
            case EFormat::RG16_UNORM:   Channels = 2; BytesPerChannel = 2; break;
            case EFormat::RGBA16_UNORM: Channels = 4; BytesPerChannel = 2; break;
            default:
                return false;
        }

        if (Result.Pixels.Num() < PixelCount * Channels * BytesPerChannel)
        {
            return false;
        }

        TVector<uint8> Converted(IntCastChecked<int32>(PixelCount * 4));
        for (int32 i = 0, Limit = IntCastChecked<int32>(PixelCount); i < Limit; ++i)
        {
            uint8 Value[4];
            for (uint32 c = 0; c < Channels; ++c)
            {
                // 16-bit sources keep the high byte (little-endian uint16).
                const int64 Offset = (static_cast<int64>(i) * Channels + c) * BytesPerChannel;
                Value[c] = Result.Pixels[Offset + BytesPerChannel - 1];
            }

            uint8* Out = &Converted[i * 4];
            switch (Channels)
            {
                case 1: Out[0] = Out[1] = Out[2] = Value[0]; Out[3] = 0xFF;      break;  // gray
                case 2: Out[0] = Out[1] = Out[2] = Value[0]; Out[3] = Value[1];  break;  // gray + alpha
                case 4: Out[0] = Value[0]; Out[1] = Value[1]; Out[2] = Value[2]; Out[3] = Value[3]; break;
            }
        }

        Result.Pixels = Move(Converted);
        Result.Format = EFormat::RGBA8_UNORM;
        return true;
    }
    
    // True when the texture asks for an edit that rewrites individual texels of an RGBA8 source.
    static bool HasPerTexelAdjustments(const CTexture* Texture)
    {
        return Texture->bFlipGreenChannel
            || Texture->bChromaKey
            || Texture->bCompressWithoutAlpha
            || Texture->AdjustBrightness      != 1.0f
            || Texture->AdjustBrightnessCurve != 1.0f
            || Texture->AdjustRGBCurve        != 1.0f
            || Texture->AdjustSaturation      != 1.0f
            || Texture->AdjustVibrance        != 0.0f
            || Texture->AdjustHue             != 0.0f
            || Texture->AdjustMinAlpha        != 0.0f
            || Texture->AdjustMaxAlpha        != 1.0f;
    }

    // Every source edit, including the ones that apply to any pixel layout.
    static bool HasSourceAdjustments(const CTexture* Texture)
    {
        return Texture->bFlipVertical || Texture->bFlipHorizontal || HasPerTexelAdjustments(Texture);
    }

    static void RGBToHSV(float R, float G, float B, float& H, float& S, float& V)
    {
        const float MaxC  = Math::Max(R, Math::Max(G, B));
        const float MinC  = Math::Min(R, Math::Min(G, B));
        const float Delta = MaxC - MinC;

        V = MaxC;
        S = (MaxC > 0.0f) ? (Delta / MaxC) : 0.0f;

        if (Delta <= 0.0f)
        {
            H = 0.0f;
            return;
        }

        if (MaxC == R)      { H = 60.0f * std::fmod((G - B) / Delta, 6.0f); }
        else if (MaxC == G) { H = 60.0f * (((B - R) / Delta) + 2.0f); }
        else                { H = 60.0f * (((R - G) / Delta) + 4.0f); }

        if (H < 0.0f)
        {
            H += 360.0f;
        }
    }

    static void HSVToRGB(float H, float S, float V, float& R, float& G, float& B)
    {
        H = std::fmod(H, 360.0f);
        if (H < 0.0f)
        {
            H += 360.0f;
        }

        const float C = V * S;
        const float X = C * (1.0f - std::fabs(std::fmod(H / 60.0f, 2.0f) - 1.0f));
        const float M = V - C;

        float Rp = 0.0f, Gp = 0.0f, Bp = 0.0f;
        if      (H <  60.0f) { Rp = C; Gp = X; }
        else if (H < 120.0f) { Rp = X; Gp = C; }
        else if (H < 180.0f) { Gp = C; Bp = X; }
        else if (H < 240.0f) { Gp = X; Bp = C; }
        else if (H < 300.0f) { Rp = X; Bp = C; }
        else                 { Rp = C; Bp = X; }

        R = Rp + M;
        G = Gp + M;
        B = Bp + M;
    }

    // Per-texel source edits on an RGBA8 buffer, in place, before block compression.
    static void ApplySourceAdjustments(const CTexture* Texture, TVector<uint8>& Pixels, int64 PixelCount)
    {
        if (!HasPerTexelAdjustments(Texture))
        {
            return;
        }

        const bool bHue         = Texture->AdjustHue             != 0.0f;
        const bool bSaturation  = Texture->AdjustSaturation      != 1.0f;
        const bool bBrightness  = Texture->AdjustBrightness      != 1.0f;
        const bool bBrightCurve = Texture->AdjustBrightnessCurve != 1.0f;
        const bool bRGBCurve    = Texture->AdjustRGBCurve        != 1.0f;
        const bool bVibrance    = Texture->AdjustVibrance        >  0.0f;
        const bool bAlphaRange  = Texture->AdjustMinAlpha != 0.0f || Texture->AdjustMaxAlpha != 1.0f;
        const bool bHSV         = bHue || bSaturation || bBrightness || bBrightCurve;

        const FVector3 Key       = Texture->ChromaKeyColor;
        const float    KeyThresh = Texture->ChromaKeyThreshold;

        auto Quantize = [](float X)
        {
            return (uint8)Math::Clamp(Math::RoundToInt(Math::Clamp(X, 0.0f, 1.0f) * 255.0f), 0, 255);
        };

        for (int32 i = 0, Limit = IntCastChecked<int32>(PixelCount); i < Limit; ++i)
        {
            uint8* Texel = &Pixels[i * 4];

            float R = Texel[0] / 255.0f;
            float G = Texel[1] / 255.0f;
            float B = Texel[2] / 255.0f;
            float A = Texel[3] / 255.0f;

            if (Texture->bFlipGreenChannel)
            {
                G = 1.0f - G;
            }

            if (Texture->bChromaKey)
            {
                const float DR = R - Key.x;
                const float DG = G - Key.y;
                const float DB = B - Key.z;
                if ((DR * DR + DG * DG + DB * DB) <= (KeyThresh * KeyThresh))
                {
                    Texel[0] = Texel[1] = Texel[2] = Texel[3] = 0;
                    continue;
                }
            }

            if (bHSV)
            {
                float H, S, V;
                RGBToHSV(R, G, B, H, S, V);

                H += Texture->AdjustHue;
                S  = Math::Clamp(S * Texture->AdjustSaturation, 0.0f, 1.0f);
                V  = Math::Clamp(V * Texture->AdjustBrightness, 0.0f, 1.0f);

                if (bBrightCurve)
                {
                    V = std::pow(V, Texture->AdjustBrightnessCurve);
                }

                HSVToRGB(H, S, V, R, G, B);
            }

            if (bVibrance)
            {
                const float Luma = 0.2126f * R + 0.7152f * G + 0.0722f * B;
                const float MaxC = Math::Max(R, Math::Max(G, B));
                const float MinC = Math::Min(R, Math::Min(G, B));

                // Weighted by how UNsaturated the texel already is, so vivid colors are left alone.
                const float Boost = Texture->AdjustVibrance * (1.0f - (MaxC - MinC));

                R = Luma + (R - Luma) * (1.0f + Boost);
                G = Luma + (G - Luma) * (1.0f + Boost);
                B = Luma + (B - Luma) * (1.0f + Boost);
            }

            if (bRGBCurve)
            {
                R = std::pow(Math::Max(R, 0.0f), Texture->AdjustRGBCurve);
                G = std::pow(Math::Max(G, 0.0f), Texture->AdjustRGBCurve);
                B = std::pow(Math::Max(B, 0.0f), Texture->AdjustRGBCurve);
            }

            if (bAlphaRange)
            {
                A = Texture->AdjustMinAlpha + A * (Texture->AdjustMaxAlpha - Texture->AdjustMinAlpha);
            }

            if (Texture->bCompressWithoutAlpha)
            {
                A = 1.0f;
            }

            Texel[0] = Quantize(R);
            Texel[1] = Quantize(G);
            Texel[2] = Quantize(B);
            Texel[3] = Quantize(A);
        }
    }

    // Encoder effort. Higher settings cost cook time only; the stored format and size do not change.
    static BlockCompression::EEffort EffortFor(ETextureCompressionQuality Quality)
    {
        switch (Quality)
        {
        case ETextureCompressionQuality::Fastest: return BlockCompression::EEffort::Fast;
        case ETextureCompressionQuality::High:    return BlockCompression::EEffort::High;
        case ETextureCompressionQuality::Highest: return BlockCompression::EEffort::Highest;
        default:                                  return BlockCompression::EEffort::Normal;
        }
    }

    // Source edits that apply to every pixel layout, so they run ahead of the format branch.
    static void PrepareSource(const CTexture* Texture, Import::Textures::FTextureImportResult& Result)
    {
        if (Texture->bFlipVertical)
        {
            Import::Textures::FlipImportResultVertical(Result);
        }

        if (Texture->bFlipHorizontal)
        {
            Import::Textures::FlipImportResultHorizontal(Result);
        }

        const uint32 MaxDimension = Texture->GetResolvedPolicy().MaxDimension;
        const FUIntVector2 Target = Import::Textures::ClampToMaxDimension(Result.Dimensions, MaxDimension);
        if (Target.x != Result.Dimensions.x || Target.y != Result.Dimensions.y)
        {
            LOG_INFO("TextureFactory: '{0}' capped from {1}x{2} to {3}x{4} by MaxTextureSize.",
                     *Texture->GetName(), Result.Dimensions.x, Result.Dimensions.y, Target.x, Target.y);
            Import::Textures::ResizeImportResult(Result, Target);
        }
    }

    static float CoverageAtScale(const TVector<float>& Alpha, float Scale, float Cutoff)
    {
        size_t Passing = 0;
        for (float A : Alpha)
        {
            Passing += (A * Scale >= Cutoff) ? 1 : 0;
        }
        return Alpha.IsEmpty() ? 0.0f : float(Passing) / float(Alpha.Num());
    }

    // Coverage only rises with the scale, and of the scales that restore the target the one nearest 1 moves alpha least, since an opaque texel scaled to the cutoff dithers away.
    static float FindCoverageScale(const TVector<float>& Alpha, float Cutoff, float TargetCoverage)
    {
        constexpr float MaxScale = 16.0f;
        const float CoverageAtOne = CoverageAtScale(Alpha, 1.0f, Cutoff);
        if (CoverageAtOne == TargetCoverage)
        {
            return 1.0f;
        }

        const bool bRaise = CoverageAtOne < TargetCoverage;
        float Low  = bRaise ? 1.0f : 0.0f;
        float High = bRaise ? MaxScale : 1.0f;
        for (int32 Step = 0; Step < 20; ++Step)
        {
            const float Mid = (Low + High) * 0.5f;
            const float Coverage = CoverageAtScale(Alpha, Mid, Cutoff);
            if (bRaise ? Coverage < TargetCoverage : Coverage <= TargetCoverage)
            {
                Low = Mid;
            }
            else
            {
                High = Mid;
            }
        }
        return bRaise ? High : Low;
    }

    // Cutout art usually leaves white or black behind its mask, which filtering drags into the visible edge, so hidden texels take the color of the nearest visible ones.
    static void BleedColorIntoCutout(TVector<uint8>& Pixels, FUIntVector2 Dimensions, float Cutoff)
    {
        struct FLevel
        {
            uint32 Width = 0;
            uint32 Height = 0;
            TVector<FVector4> Texels;
        };

        const uint8 Threshold = (uint8)Math::Clamp(Math::RoundToInt(Cutoff * 255.0f), 1, 255);
        TVector<FLevel> Levels;
        FLevel& Base = Levels.EmplaceGetRef();
        Base.Width = Dimensions.x;
        Base.Height = Dimensions.y;
        Base.Texels.SetNum(IntCastChecked<int32>(static_cast<int64>(Base.Width) * Base.Height));
        bool bAnyHidden = false;
        for (int32 i = 0; i < Base.Texels.Num(); ++i)
        {
            const uint8* Texel = &Pixels[i * 4];
            const float Weight = Texel[3] >= Threshold ? 1.0f : 0.0f;
            bAnyHidden |= Weight == 0.0f;
            Base.Texels[i] = FVector4(Texel[0] * Weight, Texel[1] * Weight, Texel[2] * Weight, Weight);
        }
        if (!bAnyHidden)
        {
            return;
        }

        // Pull, so each coarser texel averages whatever visible color lies under it.
        while (Levels.Last().Width > 1 || Levels.Last().Height > 1)
        {
            const FLevel& Fine = Levels.Last();
            FLevel Coarse;
            Coarse.Width = Math::Max(1u, Fine.Width / 2);
            Coarse.Height = Math::Max(1u, Fine.Height / 2);
            Coarse.Texels.SetNum(IntCastChecked<int32>(static_cast<int64>(Coarse.Width) * Coarse.Height));
            for (uint32 Y = 0; Y < Coarse.Height; ++Y)
            {
                for (uint32 X = 0; X < Coarse.Width; ++X)
                {
                    FVector4 Sum(0.0f);
                    for (uint32 Tap = 0; Tap < 4; ++Tap)
                    {
                        const uint32 SX = Math::Min(X * 2 + (Tap & 1), Fine.Width - 1);
                        const uint32 SY = Math::Min(Y * 2 + (Tap >> 1), Fine.Height - 1);
                        Sum += Fine.Texels[SY * Fine.Width + SX];
                    }
                    Coarse.Texels[Y * Coarse.Width + X] = Sum;
                }
            }
            Levels.Add(Move(Coarse));
        }

        // Push, so an empty texel inherits the nearest coarser level that saw any color.
        for (int32 L = Levels.Num() - 1; L-- > 0;)
        {
            FLevel& Fine = Levels[L];
            const FLevel& Coarse = Levels[L + 1];
            for (uint32 Y = 0; Y < Fine.Height; ++Y)
            {
                for (uint32 X = 0; X < Fine.Width; ++X)
                {
                    FVector4& Texel = Fine.Texels[Y * Fine.Width + X];
                    if (Texel.w <= 0.0f)
                    {
                        const FVector4& Parent = Coarse.Texels[Math::Min(Y / 2, Coarse.Height - 1) * Coarse.Width + Math::Min(X / 2, Coarse.Width - 1)];
                        Texel = Parent.w > 0.0f ? Parent / Parent.w : Parent;
                    }
                }
            }
        }

        for (int32 i = 0; i < Base.Texels.Num(); ++i)
        {
            uint8* Texel = &Pixels[i * 4];
            if (Texel[3] < Threshold && Levels[0].Texels[i].w > 0.0f)
            {
                const FVector4& Filled = Levels[0].Texels[i];
                Texel[0] = (uint8)Math::Clamp(Math::RoundToInt(Filled.x / Filled.w), 0, 255);
                Texel[1] = (uint8)Math::Clamp(Math::RoundToInt(Filled.y / Filled.w), 0, 255);
                Texel[2] = (uint8)Math::Clamp(Math::RoundToInt(Filled.z / Filled.w), 0, 255);
            }
        }
    }

    static float SRGBToLinear(float C)
    {
        return C <= 0.04045f ? C / 12.92f : std::pow((C + 0.055f) / 1.055f, 2.4f);
    }

    static float LinearToSRGB(float C)
    {
        C = Math::Clamp(C, 0.0f, 1.0f);
        return C <= 0.0031308f ? C * 12.92f : 1.055f * std::pow(C, 1.0f / 2.4f) - 0.055f;
    }

    static float SRGB8ToLinear(uint8 Value)
    {
        static const TArray<float, 256> Table = []
        {
            TArray<float, 256> Out;
            for (int32 i = 0; i < 256; ++i)
            {
                Out[i] = SRGBToLinear(float(i) / 255.0f);
            }
            return Out;
        }();
        return Table[Value];
    }

    struct FRGBA8Level
    {
        uint32         Width  = 0;
        uint32         Height = 0;
        TVector<uint8> Texels;
    };

    // A box-filtered chain down to 1x1, each level's alpha scaled so an alpha test keeps mip 0's coverage.
    static void AddCoveragePreservingMips(TVector<FRGBA8Level>& Levels, bool bSRGB, float Cutoff)
    {
        const TVector<uint8>& Pixels = Levels[0].Texels;
        auto ToLinear = [bSRGB](uint8 Value) { return bSRGB ? SRGB8ToLinear(Value) : Value / 255.0f; };
        auto ToStored = [bSRGB](float C) -> uint8
        {
            return (uint8)Math::RoundToInt(Math::Clamp(bSRGB ? LinearToSRGB(C) : C, 0.0f, 1.0f) * 255.0f);
        };

        uint32 Width = Levels[0].Width;
        uint32 Height = Levels[0].Height;
        TVector<FVector3> Color(IntCastChecked<int32>(static_cast<int64>(Width) * Height));
        TVector<float> Alpha(IntCastChecked<int32>(static_cast<int64>(Width) * Height));
        for (int32 i = 0; i < Color.Num(); ++i)
        {
            const uint8* Texel = &Pixels[i * 4];
            Color[i] = FVector3(ToLinear(Texel[0]), ToLinear(Texel[1]), ToLinear(Texel[2]));
            Alpha[i] = Texel[3] / 255.0f;
        }

        const float TargetCoverage = CoverageAtScale(Alpha, 1.0f, Cutoff);

        while (Width > 1 || Height > 1)
        {
            const uint32 NextWidth = Math::Max(1u, Width / 2);
            const uint32 NextHeight = Math::Max(1u, Height / 2);
            TVector<FVector3> NextColor(IntCastChecked<int32>(static_cast<int64>(NextWidth) * NextHeight));
            TVector<float> NextAlpha(IntCastChecked<int32>(static_cast<int64>(NextWidth) * NextHeight));

            for (uint32 Y = 0; Y < NextHeight; ++Y)
            {
                const uint32 Y0 = Math::Min(Y * 2, Height - 1);
                const uint32 Y1 = Math::Min(Y * 2 + 1, Height - 1);
                for (uint32 X = 0; X < NextWidth; ++X)
                {
                    const uint32 X0 = Math::Min(X * 2, Width - 1);
                    const uint32 X1 = Math::Min(X * 2 + 1, Width - 1);
                    const uint32 Taps[4] = { Y0 * Width + X0, Y0 * Width + X1, Y1 * Width + X0, Y1 * Width + X1 };

                    // Weighting color by alpha keeps the invisible texels around a cutout from bleeding into its edge.
                    FVector3 Weighted(0.0f);
                    FVector3 Plain(0.0f);
                    float AlphaSum = 0.0f;
                    for (uint32 Tap : Taps)
                    {
                        Weighted += Color[Tap] * Alpha[Tap];
                        Plain += Color[Tap];
                        AlphaSum += Alpha[Tap];
                    }

                    const uint32 Out = Y * NextWidth + X;
                    NextColor[Out] = AlphaSum > 1e-4f ? Weighted / AlphaSum : Plain * 0.25f;
                    NextAlpha[Out] = AlphaSum * 0.25f;
                }
            }

            Width = NextWidth;
            Height = NextHeight;
            Color = Move(NextColor);
            Alpha = Move(NextAlpha);

            const float Scale = FindCoverageScale(Alpha, Cutoff, TargetCoverage);
            TVector<uint8> Stored(Color.Num() * 4);
            for (int32 i = 0; i < Color.Num(); ++i)
            {
                Stored[i * 4 + 0] = ToStored(Color[i].x);
                Stored[i * 4 + 1] = ToStored(Color[i].y);
                Stored[i * 4 + 2] = ToStored(Color[i].z);
                Stored[i * 4 + 3] = (uint8)Math::RoundToInt(Math::Clamp(Alpha[i] * Scale, 0.0f, 1.0f) * 255.0f);
            }

            Levels.Emplace(Width, Height, Move(Stored));
        }
    }

    enum class EMipTexels : uint8
    {
        Linear,
        SRGB,
        Normal,
    };

    enum class EMipFilter : uint8
    {
        Box,
        // A Kaiser-windowed sinc, which keeps color sharper but rings on hard edges.
        Kaiser,
    };

    // The source texels each output texel reads along one axis, which wrap around past either end.
    struct FMipAxis
    {
        int32          Taps = 0;
        TVector<int32> First;
        TVector<float> Weights;
    };

    static float KaiserSinc(float Distance)
    {
        constexpr float kSupport = 3.0f;
        constexpr float kShape   = 4.122588f;
        auto Bessel = [](float X)
        {
            float Sum = 1.0f;
            float Term = 1.0f;
            for (int32 k = 1; k < 24; ++k)
            {
                const float Half = X / (2.0f * k);
                Term *= Half * Half;
                Sum += Term;
            }
            return Sum;
        };

        Distance = Math::Abs(Distance);
        if (Distance >= kSupport)
        {
            return 0.0f;
        }
        const float Angle = Distance * Math::Pi<float>();
        const float Sinc  = Angle < 1e-4f ? 1.0f : Math::Sin(Angle) / Angle;
        const float Ratio = Distance / kSupport;
        return Sinc * Bessel(kShape * Math::Sqrt(1.0f - Ratio * Ratio)) / Bessel(kShape);
    }

    static FMipAxis BuildMipAxis(uint32 SourceSize, uint32 Size, EMipFilter Filter)
    {
        const float Scale = Filter == EMipFilter::Box ? 2.0f : float(SourceSize) / float(Size);
        const float Reach = Filter == EMipFilter::Box ? 1.0f : 3.0f * Scale;

        FMipAxis Axis;
        Axis.Taps = 2 * (int32)Math::Ceil(Reach);
        Axis.First.SetNum((int32)Size);
        Axis.Weights.SetNum((int32)Size * Axis.Taps);
        for (int32 i = 0; i < (int32)Size; ++i)
        {
            const float Center = (float(i) + 0.5f) * Scale - 0.5f;
            Axis.First[i] = (int32)Math::Floor(Center) + 1 - Axis.Taps / 2;

            float* const Weights = &Axis.Weights[i * Axis.Taps];
            float Total = 0.0f;
            for (int32 Tap = 0; Tap < Axis.Taps; ++Tap)
            {
                Weights[Tap] = Filter == EMipFilter::Box ? 1.0f : KaiserSinc((float(Axis.First[i] + Tap) - Center) / Scale);
                Total += Weights[Tap];
            }
            for (int32 Tap = 0; Tap < Axis.Taps; ++Tap)
            {
                Weights[Tap] /= Total;
            }
        }
        return Axis;
    }

    static SIMD::VFloat4 LoadMipTexel(const uint8* Texel, EMipTexels Kind)
    {
        switch (Kind)
        {
        case EMipTexels::SRGB:
            return SIMD::VFloat4(SRGB8ToLinear(Texel[0]), SRGB8ToLinear(Texel[1]), SRGB8ToLinear(Texel[2]), Texel[3] / 255.0f);
        case EMipTexels::Normal:
        {
            const float X = float(Texel[0]) / 127.5f - 1.0f;
            const float Y = float(Texel[1]) / 127.5f - 1.0f;
            return SIMD::VFloat4(X, Y, Math::Sqrt(Math::Max(0.0f, 1.0f - X * X - Y * Y)), 0.0f);
        }
        default:
            return SIMD::VFloat4(Texel[0], Texel[1], Texel[2], Texel[3]) * SIMD::VFloat4(1.0f / 255.0f);
        }
    }

    static void StoreMipTexel(SIMD::VFloat4 Value, EMipTexels Kind, uint8* Out)
    {
        LUMINA_SIMD_ALIGN16 float Lanes[4];
        Value.StoreAligned(Lanes);
        if (Kind == EMipTexels::Normal)
        {
            // Averaged as unit vectors and renormalized, so distant mips keep their bumps instead of flattening.
            const FVector3 Sum(Lanes[0], Lanes[1], Lanes[2]);
            const FVector3 N = Math::Length(Sum) > 1e-6f ? Math::Normalize(Sum) : FVector3(0.0f, 0.0f, 1.0f);
            for (int32 Channel = 0; Channel < 3; ++Channel)
            {
                Lanes[Channel] = N[Channel] * 0.5f + 0.5f;
            }
            Lanes[3] = 1.0f;
        }
        for (int32 Channel = 0; Channel < 4; ++Channel)
        {
            const float Stored = Kind == EMipTexels::SRGB && Channel < 3 ? LinearToSRGB(Lanes[Channel]) : Math::Clamp(Lanes[Channel], 0.0f, 1.0f);
            Out[Channel] = (uint8)Math::RoundToInt(Stored * 255.0f);
        }
    }

    // Averaged in linear light for an sRGB source, since a gamma-space average darkens every mip.
    static FRGBA8Level DownsampleRGBA8(const FRGBA8Level& Source, EMipTexels Kind, EMipFilter Filter)
    {
        using SIMD::VFloat4;

        FRGBA8Level Next;
        Next.Width  = Math::Max(1u, Source.Width / 2);
        Next.Height = Math::Max(1u, Source.Height / 2);
        Next.Texels.SetNum(IntCastChecked<int32>(static_cast<int64>(Next.Width) * Next.Height * 4));

        const FMipAxis Across = BuildMipAxis(Source.Width, Next.Width, Filter);
        const FMipAxis Down   = BuildMipAxis(Source.Height, Next.Height, Filter);
        auto Wrap = [](int32 Index, uint32 Size) { return (uint32)(((Index % (int32)Size) + (int32)Size) % (int32)Size); };

        constexpr uint32 kRowsPerTask = 16;
        Jobs::ParallelForOrSerial((Next.Height + kRowsPerTask - 1) / kRowsPerTask, 2, [&](uint32 Task)
        {
            const uint32 FirstRow = Task * kRowsPerTask;
            const uint32 LastRow  = Math::Min(FirstRow + kRowsPerTask, Next.Height) - 1;
            const int32 FirstSource = Down.First[(int32)FirstRow];
            const int32 SourceRows  = Down.First[(int32)LastRow] + Down.Taps - FirstSource;

            // Each source row is widened once with its wrapped ends, then narrowed for every output row that reads it.
            const int32 FirstTexel = Across.First[0];
            TVector<VFloat4> Wide(Across.First.Last() + Across.Taps - FirstTexel);
            TVector<VFloat4> Narrow(SourceRows * (int32)Next.Width);
            for (int32 Row = 0; Row < SourceRows; ++Row)
            {
                const uint8* const Texels = &Source.Texels[IntCastChecked<int32>(static_cast<int64>(Wrap(FirstSource + Row, Source.Height)) * Source.Width * 4)];
                for (int32 i = 0; i < Wide.Num(); ++i)
                {
                    Wide[i] = LoadMipTexel(Texels + Wrap(FirstTexel + i, Source.Width) * 4, Kind);
                }
                for (int32 X = 0; X < (int32)Next.Width; ++X)
                {
                    const VFloat4* const Taps = &Wide[Across.First[X] - FirstTexel];
                    const float* const Weights = &Across.Weights[X * Across.Taps];
                    VFloat4 Sum = VFloat4::Zero();
                    for (int32 Tap = 0; Tap < Across.Taps; ++Tap)
                    {
                        Sum = MulAdd(Taps[Tap], VFloat4(Weights[Tap]), Sum);
                    }
                    Narrow[Row * (int32)Next.Width + X] = Sum;
                }
            }

            for (uint32 Y = FirstRow; Y <= LastRow; ++Y)
            {
                const VFloat4* const Rows  = &Narrow[(Down.First[(int32)Y] - FirstSource) * (int32)Next.Width];
                const float* const Weights = &Down.Weights[(int32)Y * Down.Taps];
                uint8* const Out = &Next.Texels[IntCastChecked<int32>(static_cast<int64>(Y) * Next.Width * 4)];
                for (uint32 X = 0; X < Next.Width; ++X)
                {
                    VFloat4 Sum = VFloat4::Zero();
                    for (int32 Tap = 0; Tap < Down.Taps; ++Tap)
                    {
                        Sum = MulAdd(Rows[(uint32)Tap * Next.Width + X], VFloat4(Weights[Tap]), Sum);
                    }
                    StoreMipTexel(Sum, Kind, Out + X * 4);
                }
            }
        }, 1);
        return Next;
    }

    // One BC4 block per listed channel, so BC4 takes one channel and BC5 takes red then green.
    static TVector<uint8> EncodeBC4Channels(const FRGBA8Level& Level, TSpan<const uint32> Channels, bool bLinearizeColor, BlockCompression::EEffort Effort)
    {
        const uint32 BlocksX = (Level.Width + 3) / 4;
        const uint32 BlocksY = (Level.Height + 3) / 4;
        const uint32 BlockBytes = 8u * (uint32)Channels.Num();
        TVector<uint8> Encoded(IntCastChecked<int32>(static_cast<int64>(BlocksX) * BlocksY * BlockBytes));

        Jobs::ParallelFor(BlocksY, [&](uint32 By)
        {
            for (uint32 Bx = 0; Bx < BlocksX; ++Bx)
            {
                uint8* Block = &Encoded[(By * BlocksX + Bx) * BlockBytes];
                for (int32 Slot = 0; Slot < Channels.Num(); ++Slot)
                {
                    const uint32 Channel = Channels[Slot];
                    const bool bLinearize = bLinearizeColor && Channel < 3;

                    float Values[16];
                    for (uint32 Ty = 0; Ty < 4; ++Ty)
                    {
                        const uint32 Y = Math::Min(By * 4 + Ty, Level.Height - 1);
                        for (uint32 Tx = 0; Tx < 4; ++Tx)
                        {
                            const uint32 X = Math::Min(Bx * 4 + Tx, Level.Width - 1);
                            const uint8 Value = Level.Texels[(Y * Level.Width + X) * 4 + Channel];
                            Values[Ty * 4 + Tx] = bLinearize ? SRGB8ToLinear(Value) * 255.0f : float(Value);
                        }
                    }
                    BlockCompression::EncodeBC4Block(Values, Effort, Block + Slot * 8);
                }
            }
        });
        return Encoded;
    }

    static TVector<uint8> ExtractR8(const FRGBA8Level& Level, bool bLinearize)
    {
        TVector<uint8> Out(IntCastChecked<int32>(static_cast<int64>(Level.Width) * Level.Height));
        for (int32 i = 0; i < Out.Num(); ++i)
        {
            const uint8 Value = Level.Texels[i * 4];
            Out[i] = bLinearize ? (uint8)Math::RoundToInt(SRGB8ToLinear(Value) * 255.0f) : Value;
        }
        return Out;
    }

    // Shared tail of every cook, so a recook keeps the ResourceID materials have already baked.
    static bool PublishCookedMips(CTexture* Texture, bool bCreateGPUResource)
    {
        ApplyTextureGroupMipPolicy(Texture);
        if (!bCreateGPUResource)
        {
            return true;
        }

        const FTextureResource::FDescription& Desc = Texture->TextureResource->ImageDescription;
        const uint32 UploadMips = (uint32)Texture->TextureResource->Mips.Num();
        const FString DebugName = "Texture." + Texture->GetName().ToString();
        RHI::Textures::Recreate(Texture->TextureResource->NewTexture, RHI::FTexture2DDesc
        {
            .Width  = Desc.Extent.x,
            .Height = Desc.Extent.y,
            .Mips   = UploadMips,
            .Format = Desc.Format,
            .DebugName = *DebugName,
            .Swizzle = Desc.Swizzle,
        });
        for (uint32 i = 0; i < UploadMips; ++i)
        {
            const FTextureResource::FMip& Mip = Texture->TextureResource->Mips[i];
            if (!Mip.Pixels.IsEmpty())
            {
                RHI::Textures::Upload(Texture->TextureResource->NewTexture, i, Mip.Pixels.GetData(), Mip.Pixels.Num(), Mip.Width, Mip.Width, Mip.Height);
            }
        }

        // Skipping this leaves the swap unarmed forever, so the slot never changes residency again.
        RHI::Textures::CommitRecreate(Texture->TextureResource->NewTexture);
        Texture->OnFullyUploadedExternally();
        return true;
    }

    static void ResetCookedResource(CTexture* Texture, EFormat Format, ETextureSwizzle Swizzle, FUIntVector2 Extent, uint32 NumMips)
    {
        if (!Texture->TextureResource)
        {
            Texture->TextureResource = MakeUnique<FTextureResource>();
        }

        FTextureResource::FDescription Desc;
        Desc.Format  = Format;
        Desc.Swizzle = Swizzle;
        Desc.Extent  = Extent;
        Desc.NumMips = (uint8)NumMips;

        Texture->TextureResource->ImageDescription = Desc;
        Texture->TextureResource->Mips.Reset();
        Texture->TextureResource->Mips.SetNum(NumMips);
    }

    static void StoreMip(CTexture* Texture, uint32 MipIndex, uint32 Width, uint32 Height, uint32 RowPitch, TVector<uint8>&& Bytes)
    {
        FTextureResource::FMip& Mip = Texture->TextureResource->Mips[MipIndex];
        Mip.Width      = Width;
        Mip.Height     = Height;
        Mip.Depth      = 1;
        Mip.RowPitch   = RowPitch;
        Mip.SlicePitch = (uint32)Bytes.Num();
        Mip.Pixels     = Move(Bytes);
    }

    static bool IsFloatSourceFormat(EFormat Format)
    {
        return Format == EFormat::R32_FLOAT || Format == EFormat::RG32_FLOAT || Format == EFormat::RGB32_FLOAT || Format == EFormat::RGBA32_FLOAT;
    }

    static bool IsSixteenBitSourceFormat(EFormat Format)
    {
        return Format == EFormat::R16_UNORM || Format == EFormat::RG16_UNORM || Format == EFormat::RGBA16_UNORM;
    }

    // The first channel at the source's own precision, so a 16-bit or float heightmap keeps its steps.
    static bool ReadFirstChannel(const Import::Textures::FTextureImportResult& Source, TVector<float>& Out)
    {
        const int64 Texels = static_cast<int64>(Source.Dimensions.x) * Source.Dimensions.y;
        uint32 Stride = 0;
        uint32 Bytes  = 1;
        switch (Source.Format)
        {
        case EFormat::R8_UNORM:     Stride = 1; break;
        case EFormat::RG8_UNORM:    Stride = 2; break;
        case EFormat::RGBA8_UNORM:
        case EFormat::SRGBA8_UNORM: Stride = 4; break;
        case EFormat::R16_UNORM:    Stride = 1; Bytes = 2; break;
        case EFormat::RG16_UNORM:   Stride = 2; Bytes = 2; break;
        case EFormat::RGBA16_UNORM: Stride = 4; Bytes = 2; break;
        case EFormat::R32_FLOAT:    Stride = 1; Bytes = 4; break;
        case EFormat::RG32_FLOAT:   Stride = 2; Bytes = 4; break;
        case EFormat::RGB32_FLOAT:  Stride = 3; Bytes = 4; break;
        case EFormat::RGBA32_FLOAT: Stride = 4; Bytes = 4; break;
        default:
            return false;
        }

        if (Texels == 0 || Source.Pixels.Num() < Texels * Stride * Bytes)
        {
            return false;
        }

        Out.SetNum(IntCastChecked<int32>(Texels));
        for (int64 i = 0; i < Texels; ++i)
        {
            const uint8* Texel = &Source.Pixels[i * Stride * Bytes];
            if (Bytes == 1)
            {
                Out[static_cast<int32>(i)] = float(Texel[0]) / 255.0f;
            }
            else if (Bytes == 2)
            {
                uint16 Value;
                Memory::Memcpy(&Value, Texel, sizeof(Value));
                Out[static_cast<int32>(i)] = float(Value) / 65535.0f;
            }
            else
            {
                float Value;
                Memory::Memcpy(&Value, Texel, sizeof(Value));
                Out[static_cast<int32>(i)] = std::isfinite(Value) ? Math::Clamp(Value, -65504.0f, 65504.0f) : 0.0f;
            }
        }
        return true;
    }

    static bool CookHalfFloatTexture(CTexture* Texture, const Import::Textures::FTextureImportResult& Source, bool bCreateGPUResource)
    {
        TVector<float> Level;
        if (!ReadFirstChannel(Source, Level))
        {
            LOG_ERROR("TextureFactory: '{0}' has an unsupported pixel layout for HalfFloat (format {1}).",
                      *Texture->GetName(), (uint32)Source.Format);
            return false;
        }

        if (HasPerTexelAdjustments(Texture))
        {
            LOG_WARN("TextureFactory: '{0}' cooks as HalfFloat, which ignores per-texel adjustments to keep the source's precision.",
                     *Texture->GetName());
        }

        const bool bLinearize = Texture->IsSRGB() && !IsFloatSourceFormat(Source.Format);
        if (bLinearize)
        {
            for (float& Value : Level)
            {
                Value = SRGBToLinear(Value);
            }
        }

        uint32 Width = Source.Dimensions.x;
        uint32 Height = Source.Dimensions.y;
        const bool bGenerateMips = Texture->GetResolvedPolicy().bGenerateMips;
        uint32 NumMips = 1;
        if (bGenerateMips)
        {
            for (uint32 Size = Math::Max(Width, Height); Size > 1; Size /= 2)
            {
                ++NumMips;
            }
        }

        ResetCookedResource(Texture, EFormat::R16_FLOAT, ETextureSwizzle::Grayscale, Source.Dimensions, NumMips);

        for (uint32 MipIndex = 0; MipIndex < NumMips; ++MipIndex)
        {
            TVector<uint8> Bytes(IntCastChecked<int32>(static_cast<int64>(Width) * Height * 2));
            for (int32 i = 0, Limit = IntCastChecked<int32>(static_cast<int64>(Width) * Height); i < Limit; ++i)
            {
                const uint16 Half = (uint16)(Math::PackHalf2x16(FVector2(Level[i], 0.0f)) & 0xFFFFu);
                Memory::Memcpy(&Bytes[i * 2], &Half, sizeof(Half));
            }
            StoreMip(Texture, MipIndex, Width, Height, Width * 2, Move(Bytes));

            if (MipIndex + 1 < NumMips)
            {
                const uint32 NextWidth = Math::Max(1u, Width / 2);
                const uint32 NextHeight = Math::Max(1u, Height / 2);
                TVector<float> Next(IntCastChecked<int32>(static_cast<int64>(NextWidth) * NextHeight));
                for (uint32 Y = 0; Y < NextHeight; ++Y)
                {
                    const uint32 Y0 = Math::Min(Y * 2, Height - 1);
                    const uint32 Y1 = Math::Min(Y * 2 + 1, Height - 1);
                    for (uint32 X = 0; X < NextWidth; ++X)
                    {
                        const uint32 X0 = Math::Min(X * 2, Width - 1);
                        const uint32 X1 = Math::Min(X * 2 + 1, Width - 1);
                        Next[Y * NextWidth + X] = 0.25f * (Level[Y0 * Width + X0] + Level[Y0 * Width + X1]
                                                                 + Level[Y1 * Width + X0] + Level[Y1 * Width + X1]);
                    }
                }
                Level = Move(Next);
                Width = NextWidth;
                Height = NextHeight;
            }
        }

        return PublishCookedMips(Texture, bCreateGPUResource);
    }

    // An 8-bit source widened to float, so an HDR setting on an ordinary image still cooks.
    static void PromoteToFloat(const CTexture* Texture, Import::Textures::FTextureImportResult& Source)
    {
        const int64 Texels = static_cast<int64>(Source.Dimensions.x) * Source.Dimensions.y;
        const bool bSRGB = Texture->IsSRGB();
        TVector64<uint8> Floats(Texels * 4 * static_cast<int64>(sizeof(float)));
        float* Out = reinterpret_cast<float*>(Floats.GetData());
        for (int64 i = 0; i < Texels; ++i)
        {
            for (uint32 Channel = 0; Channel < 4; ++Channel)
            {
                const uint8 Value = Source.Pixels[i * 4 + Channel];
                Out[i * 4 + Channel] = (bSRGB && Channel < 3) ? SRGB8ToLinear(Value) : float(Value) / 255.0f;
            }
        }
        Source.Pixels = Move(Floats);
        Source.Format = EFormat::RGBA32_FLOAT;
    }

    // A normal map only needs two channels, since the shader rebuilds the third.
    static ETextureCompressionSettings ResolveCompressionSettings(const CTexture* Texture, ETextureColorSpace ColorSpace)
    {
        if (ColorSpace == ETextureColorSpace::NormalMap && Texture->CompressionSettings == ETextureCompressionSettings::Default)
        {
            return ETextureCompressionSettings::TwoChannel;
        }
        return Texture->CompressionSettings;
    }

    static bool CookTexturePixels(CTexture* Texture, TVector<uint8>&& Pixels, FUIntVector2 Dimensions, ETextureColorSpace ColorSpace, bool bCreateGPUResource = true)
    {
        const int64 RequiredBytes = static_cast<int64>(Dimensions.x) * Dimensions.y * 4;
        if (RequiredBytes == 0 || Pixels.Num() < RequiredBytes)
        {
            LOG_ERROR("CookTexturePixels: '{0}' pixel buffer ({1} bytes) doesn't cover {2}x{3} RGBA8 ({4} bytes); refusing to cook.",
                      *Texture->GetName(), Pixels.Num(), Dimensions.x, Dimensions.y, RequiredBytes);
            return false;
        }

        ApplySourceAdjustments(Texture, Pixels, static_cast<int64>(Dimensions.x) * Dimensions.y);

        const bool bSRGB = ColorSpace == ETextureColorSpace::SRGB;
        EFormat Format = EFormat::UNKNOWN;
        ETextureSwizzle Swizzle = ETextureSwizzle::Identity;
        switch (ResolveCompressionSettings(Texture, ColorSpace))
        {
        case ETextureCompressionSettings::Grayscale:             Format = EFormat::BC4_UNORM; Swizzle = ETextureSwizzle::Grayscale; break;
        case ETextureCompressionSettings::Alpha:                 Format = EFormat::BC4_UNORM; Swizzle = ETextureSwizzle::Alpha; break;
        case ETextureCompressionSettings::TwoChannel:            Format = EFormat::BC5_UNORM; break;
        case ETextureCompressionSettings::GrayscaleUncompressed: Format = EFormat::R8_UNORM; Swizzle = ETextureSwizzle::Grayscale; break;
        case ETextureCompressionSettings::UserInterface2D:       Format = bSRGB ? EFormat::SRGBA8_UNORM : EFormat::RGBA8_UNORM; break;
        case ETextureCompressionSettings::NoAlpha:               Format = bSRGB ? EFormat::BC1_UNORM_SRGB : EFormat::BC1_UNORM; break;
        default:                                                 Format = bSRGB ? EFormat::BC7_UNORM_SRGB : EFormat::BC7_UNORM; break;
        }

        const bool bPreserveCoverage = Texture->bPreserveAlphaCoverage && !Texture->bCompressWithoutAlpha;
        if (bPreserveCoverage)
        {
            BleedColorIntoCutout(Pixels, Dimensions, Texture->AlphaCoverageCutoff);
        }

        TVector<FRGBA8Level> Levels;
        Levels.Emplace(Dimensions.x, Dimensions.y, Move(Pixels));
        if (Texture->GetResolvedPolicy().bGenerateMips)
        {
            if (bPreserveCoverage)
            {
                AddCoveragePreservingMips(Levels, bSRGB, Texture->AlphaCoverageCutoff);
            }
            const bool bColorBlocks = Format == EFormat::BC1_UNORM || Format == EFormat::BC1_UNORM_SRGB || Format == EFormat::BC7_UNORM || Format == EFormat::BC7_UNORM_SRGB;
            const EMipFilter Filter = bColorBlocks ? EMipFilter::Kaiser : EMipFilter::Box;
            const EMipTexels Kind   = bSRGB ? EMipTexels::SRGB : ColorSpace == ETextureColorSpace::NormalMap && !bColorBlocks ? EMipTexels::Normal : EMipTexels::Linear;
            while (Levels.Last().Width > 1 || Levels.Last().Height > 1)
            {
                FRGBA8Level Next = DownsampleRGBA8(Levels.Last(), Kind, Filter);
                Levels.Add(Move(Next));
            }
        }

        ResetCookedResource(Texture, Format, Swizzle, Dimensions, (uint32)Levels.Num());

        const BlockCompression::EEffort Effort = EffortFor(Texture->CompressionQuality);
        constexpr uint32 RedOnly[]   = { 0 };
        constexpr uint32 AlphaOnly[] = { 3 };
        constexpr uint32 RedGreen[]  = { 0, 1 };
        for (int32 MipIndex = 0; MipIndex < Levels.Num(); ++MipIndex)
        {
            FRGBA8Level& Level = Levels[MipIndex];
            TVector<uint8> Bytes;
            uint32 RowPitch = (Level.Width + 3) / 4 * RHI::Format::BytesPerBlock(Format);
            switch (Format)
            {
            case EFormat::BC4_UNORM:
                Bytes = Swizzle == ETextureSwizzle::Alpha
                    ? EncodeBC4Channels(Level, TSpan<const uint32>(AlphaOnly), false, Effort)
                    : EncodeBC4Channels(Level, TSpan<const uint32>(RedOnly), bSRGB, Effort);
                break;
            case EFormat::BC5_UNORM:
                Bytes = EncodeBC4Channels(Level, TSpan<const uint32>(RedGreen), bSRGB, Effort);
                break;
            case EFormat::R8_UNORM:
                Bytes = ExtractR8(Level, bSRGB);
                RowPitch = Level.Width;
                break;
            case EFormat::RGBA8_UNORM:
            case EFormat::SRGBA8_UNORM:
                Bytes = Move(Level.Texels);
                RowPitch = Level.Width * 4;
                break;
            default:
                Bytes = BlockCompression::Encode(Format, Level.Texels.GetData(), Level.Width, Level.Height, Effort);
                break;
            }
            StoreMip(Texture, MipIndex, Level.Width, Level.Height, RowPitch, Move(Bytes));
        }

        return PublishCookedMips(Texture, bCreateGPUResource);
    }

    static uint32 ReadU32LE(const uint8* P)
    {
        return (uint32)P[0] | ((uint32)P[1] << 8) | ((uint32)P[2] << 16) | ((uint32)P[3] << 24);
    }

    // DDS magic "DDS " + a full DDS_HEADER (124B); the smallest valid file is magic(4)+header(124).
    static bool LooksLikeDDS(TSpan<const uint8> Data)
    {
        return Data.Num() >= 128 && Data[0] == 'D' && Data[1] == 'D' && Data[2] == 'S' && Data[3] == ' ';
    }

    // Maps the DDS format to EFormat and uploads the blocks VERBATIM, losslessly, with no recompress.
    static bool CookDDS(CTexture* Texture, TSpan<const uint8> Data, ETextureColorSpace ColorSpace,
                        bool bCreateGPUResource = true)
    {
        if (!LooksLikeDDS(Data))
        {
            return false;
        }

        const uint8* Bytes = Data.GetData();
        const uint32 Height   = ReadU32LE(Bytes + 12);   // DDS_HEADER.dwHeight
        const uint32 Width    = ReadU32LE(Bytes + 16);   // DDS_HEADER.dwWidth
        uint32       MipCount = ReadU32LE(Bytes + 28);   // DDS_HEADER.dwMipMapCount
        const uint32 FourCC   = ReadU32LE(Bytes + 84);   // DDS_HEADER.ddspf.dwFourCC

        if (Width == 0 || Height == 0)
        {
            return false;
        }
        MipCount = Math::Max(1u, MipCount);

        auto MakeFourCC = [](char A, char B, char C, char D) -> uint32
        {
            return (uint32)(uint8)A | ((uint32)(uint8)B << 8) | ((uint32)(uint8)C << 16) | ((uint32)(uint8)D << 24);
        };

        const bool bSRGB = (ColorSpace == ETextureColorSpace::SRGB);
        EFormat Format   = EFormat::UNKNOWN;
        size_t  DataOffset = 128;   // magic(4) + DDS_HEADER(124)

        if (FourCC == MakeFourCC('D', 'X', '1', '0'))
        {
            // DDS_HEADER_DXT10 (20B) follows; dxgiFormat is its first field. Pixel data then starts at 148.
            if (Data.Num() < 148)
            {
                return false;
            }
            const uint32 DXGI = ReadU32LE(Bytes + 128);
            DataOffset = 148;
            switch (DXGI)
            {
                case 70: case 71: case 72: Format = bSRGB ? EFormat::BC1_UNORM_SRGB : EFormat::BC1_UNORM; break;
                case 73: case 74: case 75: Format = bSRGB ? EFormat::BC2_UNORM_SRGB : EFormat::BC2_UNORM; break;
                case 76: case 77: case 78: Format = bSRGB ? EFormat::BC3_UNORM_SRGB : EFormat::BC3_UNORM; break;
                case 79: case 80:          Format = EFormat::BC4_UNORM; break;
                case 81:                   Format = EFormat::BC4_SNORM; break;
                case 82: case 83:          Format = EFormat::BC5_UNORM; break;
                case 84:                   Format = EFormat::BC5_SNORM; break;
                case 94: case 95:          Format = EFormat::BC6H_UFLOAT; break;
                case 96:                   Format = EFormat::BC6H_SFLOAT; break;
                case 97: case 98: case 99: Format = bSRGB ? EFormat::BC7_UNORM_SRGB : EFormat::BC7_UNORM; break;
                default: return false;     // uncompressed / unsupported DX10 format
            }
        }
        else if (FourCC == MakeFourCC('D', 'X', 'T', '1'))                                          { Format = bSRGB ? EFormat::BC1_UNORM_SRGB : EFormat::BC1_UNORM; }
        else if (FourCC == MakeFourCC('D', 'X', 'T', '3'))                                          { Format = bSRGB ? EFormat::BC2_UNORM_SRGB : EFormat::BC2_UNORM; }
        else if (FourCC == MakeFourCC('D', 'X', 'T', '5'))                                          { Format = bSRGB ? EFormat::BC3_UNORM_SRGB : EFormat::BC3_UNORM; }
        else if (FourCC == MakeFourCC('A', 'T', 'I', '1') || FourCC == MakeFourCC('B', 'C', '4', 'U')) { Format = EFormat::BC4_UNORM; }
        else if (FourCC == MakeFourCC('B', 'C', '4', 'S'))                                          { Format = EFormat::BC4_SNORM; }
        else if (FourCC == MakeFourCC('A', 'T', 'I', '2') || FourCC == MakeFourCC('B', 'C', '5', 'U')) { Format = EFormat::BC5_UNORM; }
        else if (FourCC == MakeFourCC('B', 'C', '5', 'S'))                                          { Format = EFormat::BC5_SNORM; }
        else
        {
            return false;   // uncompressed / legacy-RGB DDS not handled here
        }

        const uint32 BytesPerBlock = RHI::Format::BytesPerBlock(Format);
        if (BytesPerBlock == 0)
        {
            return false;
        }

        if (!Texture->TextureResource)
        {
            Texture->TextureResource = MakeUnique<FTextureResource>();
        }
        Texture->TextureResource->Mips.Reset();
        Texture->TextureResource->Mips.Reserve(MipCount);

        size_t Offset     = DataOffset;
        uint32 StoredMips = 0;
        for (uint32 m = 0; m < MipCount; ++m)
        {
            const uint32 MipW    = Math::Max(1u, Width  >> m);
            const uint32 MipH    = Math::Max(1u, Height >> m);
            const uint32 BlocksX = Math::Max(1u, (MipW + 3u) / 4u);
            const uint32 BlocksY = Math::Max(1u, (MipH + 3u) / 4u);
            const size_t MipSize = (size_t)BlocksX * BlocksY * BytesPerBlock;

            if (Offset + MipSize > static_cast<size_t>(Data.Num()))
            {
                break;   // truncated file, keep whatever mips parsed cleanly
            }

            FTextureResource::FMip Mip;
            Mip.Width      = MipW;
            Mip.Height     = MipH;
            Mip.Depth      = 1;
            Mip.RowPitch   = BlocksX * BytesPerBlock;
            Mip.SlicePitch = (uint32)MipSize;
            Mip.Pixels.Reset();
            Mip.Pixels.Append(Bytes + Offset, Bytes + Offset + MipSize);
            Texture->TextureResource->Mips.Add(Move(Mip));

            Offset += MipSize;
            ++StoredMips;
        }

        if (StoredMips == 0)
        {
            return false;
        }

        FTextureResource::FDescription Desc;
        Desc.Format  = Format;
        Desc.Extent  = FUIntVector2(Width, Height);
        Desc.NumMips = (uint8)StoredMips;
        if (Format == EFormat::BC4_UNORM)
        {
            Desc.Swizzle = ETextureSwizzle::Grayscale;
            Texture->CompressionSettings = ETextureCompressionSettings::Grayscale;
        }
        Texture->TextureResource->ImageDescription = Desc;

        return PublishCookedMips(Texture, bCreateGPUResource);
    }

    // Cooked mips and the LDR cook count in int32, and the float cook stores eight bytes a texel in its mips.
    static bool FitsWorkingBuffers(const CTexture* Texture, FUIntVector2 Dimensions, uint64 BytesPerTexel)
    {
        if (static_cast<uint64>(Dimensions.x) * Dimensions.y * BytesPerTexel <= static_cast<uint64>(TNumericLimits<int32>::Max()))
        {
            return true;
        }
        LOG_ERROR("TextureFactory: '{0}' is {1}x{2}, too large for the cook's in-memory buffers.", *Texture->GetName(), Dimensions.x, Dimensions.y);
        return false;
    }

    // Filename suffix heuristic for Auto; falls back to SRGB. Editable in the inspector for misclassifications.
    static bool CookImportedSource(CTexture* Texture, Import::Textures::FTextureImportResult& Source, bool bCreateGPUResource)
    {
        const bool bFloatCook = Texture->CompressionSettings == ETextureCompressionSettings::HalfFloat
            || Texture->CompressionSettings == ETextureCompressionSettings::HDR
            || Texture->ColorSpace == ETextureColorSpace::Environment;
        if (!FitsWorkingBuffers(Texture, Source.Dimensions, bFloatCook ? 8 : 4))
        {
            return false;
        }

        if (Texture->CompressionSettings == ETextureCompressionSettings::HalfFloat)
        {
            return CookHalfFloatTexture(Texture, Source, bCreateGPUResource);
        }

        const bool bFloatSource = IsFloatSourceFormat(Source.Format);
        if (Texture->ColorSpace == ETextureColorSpace::Environment || Texture->CompressionSettings == ETextureCompressionSettings::HDR)
        {
            if (!bFloatSource)
            {
                if (!NormalizeToRGBA8(Source))
                {
                    return false;
                }
                PromoteToFloat(Texture, Source);
            }
            return CookEnvironmentTexture(Texture, Source, bCreateGPUResource);
        }

        if (!NormalizeToRGBA8(Source))
        {
            LOG_ERROR("TextureFactory: '{0}' has an unsupported pixel layout for the cook (format {1}, {2}x{3}).",
                      *Texture->GetName(), (uint32)Source.Format, Source.Dimensions.x, Source.Dimensions.y);
            return false;
        }

        return CookTexturePixels(Texture, TVector<uint8>(Move(Source.Pixels)), Source.Dimensions, Texture->ColorSpace, bCreateGPUResource);
    }

    ETextureColorSpace CTextureFactory::ClassifyColorSpaceByFilename(FStringView Path, bool bSixteenBitSource)
    {
        FString Stem(Path.GetData(), Path.Len());

        // Lowercase first so .HDR/.hdr both match.
        for (char& C : Stem)
        {
            if (C >= 'A' && C <= 'Z') C = (char)(C + ('a' - 'A'));
        }

        // Route .hdr to Environment before suffix heuristics run.
        if (Stem.EndsWith(".hdr"))
        {
            return ETextureColorSpace::Environment;
        }

        // Strip extension before suffix match.
        const int32 DotPos = Stem.FindLastOf('.');
        if (DotPos != Constants::kIndexNone)
        {
            Stem.SetLen(DotPos);
        }

        auto EndsWith = [&Stem](const char* Suffix)
        {
            return Stem.EndsWith(Suffix);
        };

        if (EndsWith("_n") || EndsWith("_normal") || EndsWith("_norm") || EndsWith("_nrm"))
            return ETextureColorSpace::NormalMap;

        if (EndsWith("_orm") || EndsWith("_arm") || EndsWith("_mra") || EndsWith("_rmo") ||
            EndsWith("_mro") || EndsWith("_rma") || EndsWith("_amr") ||
            EndsWith("_metalroughness") || EndsWith("_metallicroughness") ||
            EndsWith("_metalrough") || EndsWith("_mr") || EndsWith("_rm"))
            return ETextureColorSpace::PackedData;

        if (EndsWith("_r") || EndsWith("_rough") || EndsWith("_roughness") ||
            EndsWith("_m") || EndsWith("_metal") || EndsWith("_metallic") ||
            EndsWith("_ao") || EndsWith("_occ") || EndsWith("_occlusion") ||
            EndsWith("_h") || EndsWith("_height") || EndsWith("_disp") || EndsWith("_displacement"))
            return ETextureColorSpace::Linear;

        const bool bNamedAsColor = EndsWith("_basecolor") || EndsWith("_albedo") || EndsWith("_diffuse") || EndsWith("_diff") ||
            EndsWith("_color") || EndsWith("_col") || EndsWith("_d") || EndsWith("_emissive") || EndsWith("_emission");
        if (bSixteenBitSource && !bNamedAsColor)
            return ETextureColorSpace::Linear;

        return ETextureColorSpace::SRGB;
    }
    
#if USING(WITH_EDITOR)
    // Narkowicz 2015 ACES filmic fit, then sRGB OETF + quantize. Tonemaps one linear-HDR channel to 8-bit.
    static uint8 HdrChannelToSRGB8(float Linear)
    {
        constexpr float a = 2.51f, b = 0.03f, c = 2.43f, d = 0.59f, e = 0.14f;
        const float Mapped = (Linear * (a * Linear + b)) / (Linear * (c * Linear + d) + e);
        return (uint8)Math::Clamp(Math::RoundToInt(LinearToSRGB(Mapped) * 255.0f), 0, 255);
    }

    // Float sources are tonemapped so they no longer clip to white, while 8-bit sources pass through.
    static void CreatePackageThumbnail(CTexture* Texture, const Import::Textures::FTextureImportResult& Source)
    {
        const uint32 Width  = Source.Dimensions.x;
        const uint32 Height = Source.Dimensions.y;
        if (Width == 0 || Height == 0 || Source.Pixels.IsEmpty())
        {
            return;
        }

        uint32 FloatChannels = 0;
        switch (Source.Format)
        {
            case EFormat::R32_FLOAT:    FloatChannels = 1; break;
            case EFormat::RG32_FLOAT:   FloatChannels = 2; break;
            case EFormat::RGB32_FLOAT:  FloatChannels = 3; break;
            case EFormat::RGBA32_FLOAT: FloatChannels = 4; break;
            default:                    FloatChannels = 0; break;
        }

        const uint8* RGBA8Source = nullptr;
        TVector<uint8> Converted;

        if (FloatChannels > 0)
        {
            if (Source.Pixels.Num() < static_cast<int64>(Width) * Height * FloatChannels * static_cast<int64>(sizeof(float)))
            {
                return;
            }

            const float* Src = reinterpret_cast<const float*>(Source.Pixels.GetData());
            Converted.SetNum(IntCastChecked<int32>(static_cast<int64>(Width) * Height * 4));
            for (size_t i = 0; i < (size_t)Width * Height; ++i)
            {
                const float* P = Src + i * FloatChannels;
                const float R = P[0];
                const float G = (FloatChannels >= 2) ? P[1] : P[0];
                const float B = (FloatChannels >= 3) ? P[2] : P[0];

                uint8* Dst = Converted.GetData() + i * 4;
                Dst[0] = HdrChannelToSRGB8(R);
                Dst[1] = HdrChannelToSRGB8(G);
                Dst[2] = HdrChannelToSRGB8(B);
                Dst[3] = 255;
            }
            RGBA8Source = Converted.GetData();
        }
        else
        {
            // LDR import path already produced RGBA8.
            if (Source.Pixels.Num() < static_cast<int64>(Width) * Height * 4)
            {
                return;
            }
            RGBA8Source = Source.Pixels.GetData();
        }

        ThumbnailUtils::StoreDownsampledRGBA(*Texture->GetPackage()->GetPackageThumbnail(),
            RGBA8Source, Width, Height, (size_t)Width * 4);
    }
#endif

    bool CTextureFactory::RecoverSourceImage(CTexture* Texture, Import::Textures::FTextureImportResult& OutResult)
    {
        if (Texture->TextureResource == nullptr || Texture->TextureResource->Mips.IsEmpty())
        {
            return false;
        }

        // The top mip is the first thing the streamer evicts, and it is exactly the one needed here.
        Texture->MakeStreamedMipsResident();

        const FTextureResource::FMip& Mip = Texture->TextureResource->Mips[0];
        const EFormat Format = Texture->TextureResource->ImageDescription.Format;

        const uint32 Width  = Mip.Width;
        const uint32 Height = Mip.Height;
        if (Width == 0 || Height == 0 || Mip.Pixels.IsEmpty())
        {
            return false;
        }

        OutResult.Dimensions = FUIntVector2(Width, Height);

        if (Format == EFormat::RGBA16_FLOAT)
        {
            const int64 Texels = static_cast<int64>(Width) * Height;
            if (Mip.Pixels.Num() < Texels * 8)
            {
                return false;
            }

            OutResult.Format = EFormat::RGBA32_FLOAT;
            OutResult.Pixels.SetNum(Texels * 4 * static_cast<int64>(sizeof(float)));

            const uint32* Halves = reinterpret_cast<const uint32*>(Mip.Pixels.GetData());
            float* Floats = reinterpret_cast<float*>(OutResult.Pixels.GetData());
            for (int64 i = 0; i < Texels; ++i)
            {
                const FVector2 RG = Math::UnpackHalf2x16(Halves[i * 2 + 0]);
                const FVector2 BA = Math::UnpackHalf2x16(Halves[i * 2 + 1]);
                Floats[i * 4 + 0] = RG.x;
                Floats[i * 4 + 1] = RG.y;
                Floats[i * 4 + 2] = BA.x;
                Floats[i * 4 + 3] = BA.y;
            }
            return true;
        }

        if (Format == EFormat::RGBA8_UNORM || Format == EFormat::SRGBA8_UNORM)
        {
            const int64 Required = static_cast<int64>(Width) * Height * 4;
            if (Mip.Pixels.Num() < Required)
            {
                return false;
            }

            OutResult.Format = EFormat::RGBA8_UNORM;
            OutResult.Pixels.Reset();
            OutResult.Pixels.Append(Mip.Pixels.begin(), Mip.Pixels.begin() + Required);
            return true;
        }

        const ETextureSwizzle Swizzle = Texture->TextureResource->ImageDescription.Swizzle;
        const int64 Texels = static_cast<int64>(Width) * Height;

        // The cook linearized color for formats with no sRGB variant, so an sRGB texture gets its gamma back here.
        static const TArray<uint8, 256> GLinearToSRGB8 = []
        {
            TArray<uint8, 256> Table;
            for (int32 i = 0; i < 256; ++i)
            {
                Table[i] = (uint8)Math::RoundToInt(LinearToSRGB(float(i) / 255.0f) * 255.0f);
            }
            return Table;
        }();
        const bool bRestoreGamma = Texture->IsSRGB() && Swizzle != ETextureSwizzle::Alpha;
        auto Color = [&](uint8 Value) { return bRestoreGamma ? GLinearToSRGB8[Value] : Value; };

        auto WriteTexel = [&](int64 Index, uint8 R, uint8 G, uint8 B, uint8 A)
        {
            uint8* Out = &OutResult.Pixels[Index * 4];
            switch (Swizzle)
            {
            case ETextureSwizzle::Grayscale: Out[0] = Out[1] = Out[2] = Color(R); Out[3] = 0xFF; break;
            case ETextureSwizzle::Alpha:     Out[0] = Out[1] = Out[2] = 0xFF; Out[3] = R; break;
            case ETextureSwizzle::Identity:  Out[0] = R; Out[1] = G; Out[2] = B; Out[3] = A; break;
            }
        };

        OutResult.Format = EFormat::RGBA8_UNORM;
        OutResult.Pixels.SetNum(Texels * 4);

        if (Format == EFormat::R8_UNORM)
        {
            if (Mip.Pixels.Num() < Texels)
            {
                return false;
            }
            for (int64 i = 0; i < Texels; ++i)
            {
                WriteTexel(i, Mip.Pixels[static_cast<int32>(i)], 0, 0, 0xFF);
            }
            return true;
        }

        if (Format == EFormat::R16_FLOAT)
        {
            if (Mip.Pixels.Num() < Texels * 2)
            {
                return false;
            }
            for (int64 i = 0; i < Texels; ++i)
            {
                uint16 Half;
                Memory::Memcpy(&Half, &Mip.Pixels[static_cast<int32>(i * 2)], sizeof(Half));
                const float Value = Math::UnpackHalf2x16((uint32)Half).x;
                WriteTexel(i, (uint8)Math::RoundToInt(Math::Clamp(Value, 0.0f, 1.0f) * 255.0f), 0, 0, 0xFF);
            }
            return true;
        }

        const bool bLinearColor = Format == EFormat::BC5_UNORM;
        const uint32 BlocksX = (Width  + 3u) / 4u;
        const uint32 BlocksY = (Height + 3u) / 4u;
        const uint32 BytesPerBlock = RHI::Format::BytesPerBlock(Format);

        if (Mip.Pixels.Num() < static_cast<int64>(BlocksX) * BlocksY * BytesPerBlock)
        {
            return false;
        }

        for (uint32 By = 0; By < BlocksY; ++By)
        {
            for (uint32 Bx = 0; Bx < BlocksX; ++Bx)
            {
                uint8 Block[BlockCompression::kTexelsPerBlock * 4];
                const uint8* Source = Mip.Pixels.GetData() + ((uint64)By * BlocksX + Bx) * BytesPerBlock;
                if (!BlockCompression::DecodeBlock(Format, Source, Block))
                {
                    return false;
                }

                for (uint32 Ty = 0; Ty < 4; ++Ty)
                {
                    const uint32 Y = By * 4 + Ty;
                    if (Y >= Height)
                    {
                        break;
                    }

                    for (uint32 Tx = 0; Tx < 4; ++Tx)
                    {
                        const uint32 X = Bx * 4 + Tx;
                        if (X >= Width)
                        {
                            break;
                        }

                        const uint8* Texel = &Block[(Ty * 4 + Tx) * 4];
                        const int64 Index = static_cast<int64>(Y) * Width + X;
                        if (bLinearColor)
                        {
                            WriteTexel(Index, Color(Texel[0]), Color(Texel[1]), 0, 0xFF);
                        }
                        else
                        {
                            WriteTexel(Index, Texel[0], Texel[1], Texel[2], Texel[3]);
                        }
                    }
                }
            }
        }

        return true;
    }

    bool CTextureFactory::CookIntoTexture(CTexture* Texture, const Import::Textures::FTextureCookRequest& Request)
    {
        if (Texture == nullptr)
        {
            return false;
        }

        if (!Texture->TextureResource)
        {
            Texture->TextureResource = MakeUnique<FTextureResource>();
        }

        // Embedded bytes have no file, so SourcePath is only a color-space name hint and is not persisted.
        const bool bEmbedded = !Request.EmbeddedBytes.IsEmpty();
        const FFixedString& SourcePath = Request.SourcePath;

        // DDS holds pre-compressed blocks stb_image cannot read, so pass them straight through to the GPU.
        {
            auto HasDDSExtension = [](const FFixedString& P) -> bool
            {
                const int32 N = P.Len();
                if (N < 4) { return false; }
                const char* S = *P;
                return S[N - 4] == '.'
                    && (S[N - 3] == 'd' || S[N - 3] == 'D')
                    && (S[N - 2] == 'd' || S[N - 2] == 'D')
                    && (S[N - 1] == 's' || S[N - 1] == 'S');
            };

            TVector<uint8>     DDSStorage;
            TSpan<const uint8> DDSBytes;
            if (bEmbedded)
            {
                DDSBytes = Request.EmbeddedBytes;
            }
            else if (HasDDSExtension(SourcePath) && FileHelper::LoadFileToArray(DDSStorage, *SourcePath))
            {
                DDSBytes = TSpan<const uint8>(DDSStorage.GetData(), DDSStorage.Num());
            }

            if (LooksLikeDDS(DDSBytes))
            {
                const ETextureColorSpace Role = (Request.ColorSpace != ETextureColorSpace::Auto)
                    ? Request.ColorSpace
                    : ClassifyColorSpaceByFilename(*SourcePath);
                Texture->ColorSpace = Role;

                // Editing finished BCn blocks means a decode/re-encode, so the edits are declined out loud.
                if (HasSourceAdjustments(Texture) || Texture->GetResolvedPolicy().MaxDimension > 0)
                {
                    LOG_WARN("TextureFactory: '{0}' is a DDS passthrough; its source adjustments and size cap "
                             "are ignored because the file is already block-compressed.", *SourcePath);
                }

                if (!CookDDS(Texture, DDSBytes, Role, Request.bCreateGPUResource))
                {
                    LOG_WARN("TextureFactory: unsupported DDS format for '{}'.", *SourcePath);
                    return false;
                }

                if (!bEmbedded)
                {
                    Texture->SourcePath = FString(*SourcePath);
                }
                return true;
            }
        }

        // Read once and KEPT rather than handed to stb as a path, since these become the stored source.
        TVector<uint8> SourceBytes;
        if (bEmbedded)
        {
            SourceBytes.Reset();
            SourceBytes.Append(Request.EmbeddedBytes.begin(), Request.EmbeddedBytes.end());
        }
        else if (!FileHelper::LoadFileToArray(SourceBytes, *SourcePath))
        {
            LOG_ERROR("TextureFactory: could not read '{0}'.", *SourcePath);
            return false;
        }

        TOptional<Import::Textures::FTextureImportResult> MaybeResult =
            Import::Textures::ImportTexture(TSpan<const uint8>(SourceBytes.GetData(), SourceBytes.Num()), false);

        if (!MaybeResult.IsSet())
        {
            return false;
        }

        Texture->SourceFile.Reset();
        Texture->SourceFile.Bytes = Move(SourceBytes);

        if (Request.AlphaCoverageCutoff > 0.0f)
        {
            Texture->bPreserveAlphaCoverage = true;
            Texture->AlphaCoverageCutoff    = Request.AlphaCoverageCutoff;
        }

        PrepareSource(Texture, MaybeResult.GetValue());

        const Import::Textures::FTextureImportResult& Result = MaybeResult.GetValue();

        // A new texture starts as SRGB rather than Auto, so an Auto request classifies by filename unconditionally.
        Texture->ColorSpace = Request.ColorSpace != ETextureColorSpace::Auto
            ? Request.ColorSpace
            : ClassifyColorSpaceByFilename(*SourcePath, IsSixteenBitSourceFormat(Result.Format));

        // Float data has to take the Environment path, since the block formats would clamp it.
        if (IsFloatSourceFormat(Result.Format) && Texture->CompressionSettings != ETextureCompressionSettings::HalfFloat)
        {
            Texture->ColorSpace = ETextureColorSpace::Environment;
        }

        // A one-channel file would spend three quarters of a BC7 block on copies of the same value.
        const bool bSingleChannelSource = Result.Format == EFormat::R8_UNORM || Result.Format == EFormat::R16_UNORM;
        if (bSingleChannelSource && Texture->CompressionSettings == ETextureCompressionSettings::Default)
        {
            Texture->CompressionSettings = ETextureCompressionSettings::Grayscale;
        }

        #if USING(WITH_EDITOR)
        CreatePackageThumbnail(Texture, Result);
        #endif

        if (!bEmbedded)
        {
            Texture->SourcePath = FString(*SourcePath);
        }

        return CookImportedSource(Texture, MaybeResult.GetValue(), Request.bCreateGPUResource);
    }

    bool CTextureFactory::CookLayerFromFile(CTexture* Scratch, FStringView SourcePath, ETextureColorSpace ColorSpace,
                                            FUIntVector2 TargetSize)
    {
        if (Scratch == nullptr || Scratch->TextureResource == nullptr)
        {
            return false;
        }
        
        const FFixedString Path(SourcePath.GetData(), SourcePath.Len());
        TOptional<Import::Textures::FTextureImportResult> MaybeResult = Import::Textures::ImportTexture(Path, false, TargetSize);
        if (!MaybeResult.IsSet())
        {
            LOG_ERROR("TextureFactory: could not load '{0}' as an array layer.", *Path);
            return false;
        }

        Import::Textures::FTextureImportResult& Result = MaybeResult.GetValue();

        PrepareSource(Scratch, Result);

        const bool bIsFloatSource =
            Result.Format == EFormat::R32_FLOAT    ||
            Result.Format == EFormat::RG32_FLOAT   ||
            Result.Format == EFormat::RGB32_FLOAT  ||
            Result.Format == EFormat::RGBA32_FLOAT;
        if (bIsFloatSource)
        {
            LOG_ERROR("TextureFactory: '{0}' is a float/HDR source; array layers must be LDR.", *Path);
            return false;
        }

        if (!NormalizeToRGBA8(Result))
        {
            LOG_ERROR("TextureFactory: '{0}' has an unsupported pixel layout for the cook (format {1}, {2}x{3}).",
                      *Path, (uint32)Result.Format, Result.Dimensions.x, Result.Dimensions.y);
            return false;
        }

        if (!FitsWorkingBuffers(Scratch, Result.Dimensions, 4))
        {
            return false;
        }

        return CookTexturePixels(Scratch, TVector<uint8>(Move(Result.Pixels)), Result.Dimensions, ColorSpace, /*bCreateGPUResource*/ false);
    }

    TStrongObjectPtr<CTexture> CTextureFactory::CreateSolidColorTexture(FStringView Path, uint8 R, uint8 G, uint8 B, uint8 A, ETextureColorSpace ColorSpace)
    {
        TStrongObjectPtr<CTexture> Texture(CFactory::CreateNewOf<CTexture>(Path));
        if (!Texture)
        {
            return {};
        }

        Texture->SetFlag(OF_NeedsPostLoad);
        Texture->ColorSpace = ColorSpace;
        if (!Texture->TextureResource)
        {
            Texture->TextureResource = MakeUnique<FTextureResource>();
        }

        // 4x4 (not 1x1) so the block-compression encoder always has a full BC block to work with.
        constexpr uint32 Dim = 4;
        TVector<uint8> Pixels(Dim * Dim * 4);
        for (uint32 i = 0; i < Dim * Dim; ++i)
        {
            Pixels[i * 4 + 0] = R;
            Pixels[i * 4 + 1] = G;
            Pixels[i * 4 + 2] = B;
            Pixels[i * 4 + 3] = A;
        }

        const FUIntVector2 Extent(Dim, Dim);
        if (!CookTexturePixels(Texture.Get(), Move(Pixels), Extent, ColorSpace))
        {
            CFactory::DiscardNew(Texture.Get());
            return {};
        }

        return Texture;
    }

    bool CTextureFactory::LoadSourceImage(CTexture* Texture, Import::Textures::FTextureImportResult& OutResult, bool& bOutRecoveredFromCook)
    {
        bOutRecoveredFromCook = false;
        if (Texture == nullptr)
        {
            return false;
        }

        TOptional<Import::Textures::FTextureImportResult> MaybeResult;

        // The file on disk wins when present, since the user may have edited it since the import.
        if (!Texture->SourcePath.IsEmpty())
        {
            MaybeResult = Import::Textures::ImportTexture(Texture->SourcePath, false);
        }

        // Then the copy the import kept. Same pristine bytes, so settings stay absolute with the file gone.
        if (!MaybeResult.IsSet() && Texture->LoadSourceFileBytes())
        {
            MaybeResult = Import::Textures::ImportTexture(
                TSpan<const uint8>(Texture->SourceFile.Bytes.GetData(), Texture->SourceFile.Bytes.Num()), false);
        }

        if (MaybeResult.IsSet())
        {
            OutResult = Move(MaybeResult.GetValue());
            return true;
        }

        // Last resort, for an asset imported before the source was kept.
        if (!RecoverSourceImage(Texture, OutResult))
        {
            const uint32 CookedFormat = Texture->TextureResource
                ? (uint32)Texture->TextureResource->ImageDescription.Format : 0u;
            LOG_ERROR("TextureFactory: '{0}' has no readable source and its cooked format ({1}) "
                      "cannot be decoded back to an image.", *Texture->GetName(), CookedFormat);
            return false;
        }

        bOutRecoveredFromCook = true;
        return true;
    }

    bool CTextureFactory::DecodeAdjustedImage(CTexture* Texture, Import::Textures::FTextureImportResult& OutResult)
    {
        bool bRecoveredFromCook = false;
        if (!LoadSourceImage(Texture, OutResult, bRecoveredFromCook))
        {
            return false;
        }

        // Recovered pixels already carry the last cook's flips, size cap and adjustments.
        if (!bRecoveredFromCook)
        {
            PrepareSource(Texture, OutResult);
        }

        if (!NormalizeToRGBA8(OutResult))
        {
            LOG_ERROR("TextureFactory: '{0}' has an unsupported pixel layout (format {1}).",
                      *Texture->GetName(), (uint32)OutResult.Format);
            return false;
        }

        if (!bRecoveredFromCook)
        {
            TVector<uint8> Pixels(Move(OutResult.Pixels));
            ApplySourceAdjustments(Texture, Pixels, static_cast<int64>(OutResult.Dimensions.x) * OutResult.Dimensions.y);
            OutResult.Pixels = Move(Pixels);
        }
        return true;
    }

    bool CTextureFactory::Recook(CTexture* Texture)
    {
        // An atlas has no source of its own, so it cooks again from the textures it packs.
        if (CTextureAtlas* Atlas = Cast<CTextureAtlas>(Texture))
        {
            return CTextureAtlasFactory::Rebuild(Atlas);
        }

        Import::Textures::FTextureImportResult Source;
        bool bRecoveredFromCook = false;
        if (!LoadSourceImage(Texture, Source, bRecoveredFromCook))
        {
            return false;
        }

        if (bRecoveredFromCook)
        {
            // Block-compressed pixels have already lost information, so re-encoding them loses more.
            if (RHI::Format::Info(Texture->TextureResource->ImageDescription.Format).BlockSize > 1)
            {
                LOG_WARN("TextureFactory::Recook: '{0}' is re-cooking from its own compressed blocks; this is a second "
                         "compression generation. Reimport it to give the asset a stored source.",
                         *Texture->GetName());
            }

            // The recovered pixels already carry the last cook's adjustments, so a new pass compounds.
            if (HasSourceAdjustments(Texture))
            {
                LOG_WARN("TextureFactory::Recook: '{0}' has source adjustments and no stored source; they apply on "
                         "top of the already-cooked pixels rather than replacing the previous pass. Reimport it "
                         "to make them absolute.", *Texture->GetName());
            }
        }

        if (!CookFromSource(Texture, Source))
        {
            return false;
        }

        CTextureAtlasFactory::RebuildAtlasesUsing(Texture);
        return true;
    }

    bool CTextureFactory::CookFromSource(CTexture* Texture, Import::Textures::FTextureImportResult& Source)
    {
        if (Texture == nullptr)
        {
            return false;
        }

        PrepareSource(Texture, Source);

        // Auto resolves like a fresh import would.
        if (Texture->ColorSpace == ETextureColorSpace::Auto)
        {
            Texture->ColorSpace = ClassifyColorSpaceByFilename(Texture->SourcePath, IsSixteenBitSourceFormat(Source.Format));
        }

        // Float-source data must stay on the Environment path even if the user changed ColorSpace.
        if (IsFloatSourceFormat(Source.Format) && Texture->CompressionSettings != ETextureCompressionSettings::HalfFloat)
        {
            Texture->ColorSpace = ETextureColorSpace::Environment;
        }

        if (!CookImportedSource(Texture, Source, true))
        {
            return false;
        }

        if (CPackage* Package = Texture->GetPackage())
        {
            Package->MarkDirty();
        }

        return true;
    }

}
