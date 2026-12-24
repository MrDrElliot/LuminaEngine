#include <gtest/gtest.h>

#include "Assets/AssetTypes/Textures/Texture.h"
#include "Assets/Factories/TextureFactory/TextureFactory.h"
#include "Containers/String.h"
#include "Containers/StringFormat.h"
#include "Core/Object/ObjectCore.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Renderer/BlockCompression.h"
#include "Renderer/TextureData.h"
#include "Tools/Image/ImageWrite.h"
#include "Tools/Import/TextureImport.h"

using namespace Lumina;

namespace TextureCookTests
{
    template<typename TColorAt>
    CTexture* Cook(uint32 Width, uint32 Height, ETextureCompressionSettings Settings, ETextureColorSpace ColorSpace, TColorAt&& ColorAt)
    {
        TVector<uint8> Pixels(IntCastChecked<int32>(Width * Height * 4));
        for (uint32 i = 0; i < Width * Height; ++i)
        {
            const FUIntVector4 Color = ColorAt(i % Width, i / Width);
            for (int32 Channel = 0; Channel < 4; ++Channel)
            {
                Pixels[(int32)i * 4 + Channel] = (uint8)Color[Channel];
            }
        }
        const FString Path = Format("{}/TextureCook_{}.png", Filesystem::GetTempDirectory(), FGuid::New().ToString());
        EXPECT_TRUE(ImageWrite::WritePngFile(*Path, Width, Height, 4, Pixels.GetData(), Width * 4));

        CTexture* Texture = NewObjectUnowned<CTexture>();
        Texture->TextureResource = MakeUnique<FTextureResource>();
        Texture->CompressionSettings = Settings;
        EXPECT_TRUE(CTextureFactory::CookLayerFromFile(Texture, *Path, ColorSpace));
        (void)Filesystem::RemoveFile(Path);
        return Texture;
    }

    FUIntVector4 DecodeTexel(const FTextureResource& Resource, int32 MipIndex, uint32 X, uint32 Y)
    {
        const FTextureResource::FMip& Mip = Resource.Mips[MipIndex];
        const uint32 BlockBytes = RHI::Format::BytesPerBlock(Resource.ImageDescription.Format);
        uint8 Texels[BlockCompression::kTexelsPerBlock * 4] = {};
        EXPECT_TRUE(BlockCompression::DecodeBlock(Resource.ImageDescription.Format, &Mip.Pixels[(int32)(Y / 4 * Mip.RowPitch + X / 4 * BlockBytes)], Texels));
        const uint8* Texel = &Texels[(Y % 4 * 4 + X % 4) * 4];
        return FUIntVector4(Texel[0], Texel[1], Texel[2], Texel[3]);
    }
}

using namespace TextureCookTests;

TEST(TextureCook, ColorTexturesCookToAFullBC7Chain)
{
    const CTexture* Texture = Cook(20, 12, ETextureCompressionSettings::Default, ETextureColorSpace::SRGB,
        [](uint32 X, uint32 Y) { return FUIntVector4(X * 12, Y * 20, 90, 255 - X); });
    const FTextureResource& Resource = *Texture->TextureResource;
    EXPECT_EQ(Resource.ImageDescription.Format, EFormat::BC7_UNORM_SRGB);
    EXPECT_EQ(Resource.ImageDescription.Extent, FUIntVector2(20, 12));

    const FUIntVector2 Sizes[] = { { 20, 12 }, { 10, 6 }, { 5, 3 }, { 2, 1 }, { 1, 1 } };
    ASSERT_EQ(Resource.Mips.Num(), 5);
    ASSERT_EQ(Resource.ImageDescription.NumMips, 5);
    for (int32 i = 0; i < Resource.Mips.Num(); ++i)
    {
        const FTextureResource::FMip& Mip = Resource.Mips[i];
        const uint32 BlocksX = (Sizes[i].x + 3) / 4;
        const uint32 BlocksY = (Sizes[i].y + 3) / 4;
        EXPECT_EQ(Mip.Width, Sizes[i].x);
        EXPECT_EQ(Mip.Height, Sizes[i].y);
        EXPECT_EQ(Mip.RowPitch, BlocksX * 16);
        EXPECT_EQ(Mip.Pixels.Num(), (int32)(BlocksX * BlocksY * 16));
    }
}

TEST(TextureCook, TexturesWithoutAlphaCookToBC1)
{
    const CTexture* Texture = Cook(16, 16, ETextureCompressionSettings::NoAlpha, ETextureColorSpace::Linear,
        [](uint32 X, uint32 Y) { return FUIntVector4(X * 8, Y * 8, 64, 10); });
    const FTextureResource& Resource = *Texture->TextureResource;
    EXPECT_EQ(Resource.ImageDescription.Format, EFormat::BC1_UNORM);
    ASSERT_EQ(Resource.Mips.Num(), 5);
    EXPECT_EQ(Resource.Mips[0].Pixels.Num(), 4 * 4 * 8);
    EXPECT_EQ(DecodeTexel(Resource, 0, 5, 9).w, 255u);
}

TEST(TextureCook, AFlatColorSurvivesEveryMip)
{
    const FUIntVector4 Color(201, 34, 97, 143);
    for (ETextureColorSpace ColorSpace : { ETextureColorSpace::SRGB, ETextureColorSpace::Linear })
    {
        const CTexture* Texture = Cook(24, 40, ETextureCompressionSettings::Default, ColorSpace, [&](uint32, uint32) { return Color; });
        for (int32 i = 0; i < Texture->TextureResource->Mips.Num(); ++i)
        {
            EXPECT_EQ(DecodeTexel(*Texture->TextureResource, i, 0, 0), Color) << "mip " << i;
        }
    }
}

TEST(TextureCook, ColorMipsAverageInLinearLight)
{
    auto Checker = [](uint32 X, uint32 Y) { const uint32 V = (X + Y) % 2 * 255; return FUIntVector4(V, V, V, 255); };
    const CTexture* Color = Cook(32, 32, ETextureCompressionSettings::Default, ETextureColorSpace::SRGB, Checker);
    const CTexture* Data  = Cook(32, 32, ETextureCompressionSettings::Default, ETextureColorSpace::Linear, Checker);
    for (int32 Mip = 1; Mip < Color->TextureResource->Mips.Num(); ++Mip)
    {
        EXPECT_NEAR(DecodeTexel(*Color->TextureResource, Mip, 0, 0).x, 188.0, 1.0) << "mip " << Mip;
        EXPECT_NEAR(DecodeTexel(*Data->TextureResource, Mip, 0, 0).x, 128.0, 1.0) << "mip " << Mip;
    }
}

TEST(TextureCook, ACookedTextureDecodesBackToItsSource)
{
    auto Ramp = [](uint32 X, uint32 Y) { return FUIntVector4(X * 6, 255 - Y * 6, 40, 255); };
    for (ETextureCompressionSettings Settings : { ETextureCompressionSettings::Default, ETextureCompressionSettings::NoAlpha })
    {
        CTexture* Texture = Cook(30, 18, Settings, ETextureColorSpace::SRGB, Ramp);
        Import::Textures::FTextureImportResult Image;
        ASSERT_TRUE(CTextureFactory::RecoverSourceImage(Texture, Image));
        ASSERT_EQ(Image.Dimensions, FUIntVector2(30, 18));
        for (uint32 i = 0; i < 30 * 18; ++i)
        {
            const FUIntVector4 Expected = Ramp(i % 30, i / 30);
            for (int32 Channel = 0; Channel < 4; ++Channel)
            {
                ASSERT_NEAR((double)Image.Pixels[(int64)i * 4 + Channel], (double)Expected[Channel], 12.0) << "texel " << i << " channel " << Channel;
            }
        }
    }
}
