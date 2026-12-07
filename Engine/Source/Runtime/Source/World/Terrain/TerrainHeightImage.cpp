#include "RuntimePCH.h"
#include "TerrainHeightImage.h"
#include "Tools/Import/ImportHelpers.h"

namespace Lumina
{
    bool FTerrainHeightImage::Load(FStringView FilePath, FString& OutError)
    {
        Width  = 0;
        Height = 0;
        Heights.Reset();

        const TOptional<Import::Textures::FTextureImportResult> Decoded = Import::Textures::ImportTexture(FilePath, false);
        if (!Decoded.IsSet() || Decoded->Pixels.IsEmpty())
        {
            OutError = "Could not decode image (unsupported, corrupt, or empty file).";
            return false;
        }
        const int32 W = (int32)Decoded->Dimensions.x;
        const int32 H = (int32)Decoded->Dimensions.y;
        if (W < 2 || H < 2)
        {
            OutError = "Image is too small to be a heightmap (needs at least 2x2).";
            return false;
        }

        int32 Bytes    = 1;
        int32 Channels = 1;
        switch (Decoded->Format)
        {
            case EFormat::R8_UNORM:                                Bytes = 1; Channels = 1; break;
            case EFormat::RG8_UNORM:                               Bytes = 1; Channels = 2; break;
            case EFormat::RGBA8_UNORM: case EFormat::SRGBA8_UNORM: Bytes = 1; Channels = 4; break;
            case EFormat::R16_UNORM:                               Bytes = 2; Channels = 1; break;
            case EFormat::RG16_UNORM:                              Bytes = 2; Channels = 2; break;
            case EFormat::RGBA16_UNORM:                            Bytes = 2; Channels = 4; break;
            case EFormat::R32_FLOAT:                               Bytes = 4; Channels = 1; break;
            case EFormat::RG32_FLOAT:                              Bytes = 4; Channels = 2; break;
            case EFormat::RGB32_FLOAT:                             Bytes = 4; Channels = 3; break;
            case EFormat::RGBA32_FLOAT:                            Bytes = 4; Channels = 4; break;
            default:
                OutError = "Unsupported pixel format for a heightmap.";
                return false;
        }
        if (Decoded->Pixels.Num() < int64(W) * Channels * Bytes * H)
        {
            OutError = "Decoded pixel buffer is smaller than its reported dimensions.";
            return false;
        }

        const uint8* Base = Decoded->Pixels.GetData();
        Heights.SetNum(W * H);
        for (int32 Index = 0; Index < W * H; ++Index)
        {
            const int64 Sample = int64(Index) * Channels;
            switch (Bytes)
            {
                case 1:  Heights[Index] = float(Base[Sample]) / 255.0f; break;
                case 2:  Heights[Index] = float(reinterpret_cast<const uint16*>(Base)[Sample]) / 65535.0f; break;
                default: Heights[Index] = Math::Clamp(reinterpret_cast<const float*>(Base)[Sample], 0.0f, 1.0f); break;
            }
        }
        Width  = W;
        Height = H;
        return true;
    }

    float FTerrainHeightImage::Sample(float U, float V) const
    {
        if (Heights.IsEmpty())
        {
            return 0.0f;
        }
        const float Fx = Math::Saturate(U) * float(Width - 1);
        const float Fy = Math::Saturate(V) * float(Height - 1);
        const int32 X0 = int32(Fx);
        const int32 Y0 = int32(Fy);
        const int32 X1 = Math::Min(X0 + 1, Width - 1);
        const int32 Y1 = Math::Min(Y0 + 1, Height - 1);
        const float Top    = Math::Mix(Heights[Y0 * Width + X0], Heights[Y0 * Width + X1], Fx - float(X0));
        const float Bottom = Math::Mix(Heights[Y1 * Width + X0], Heights[Y1 * Width + X1], Fx - float(X0));
        return Math::Mix(Top, Bottom, Fy - float(Y0));
    }
}
