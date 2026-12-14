#include <gtest/gtest.h>

#include "Assets/AssetTypes/Textures/Texture.h"
#include "Assets/Factories/TextureFactory/TextureFactory.h"
#include "Containers/String.h"
#include "Containers/StringFormat.h"
#include "Core/Object/ObjectCore.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Renderer/TextureData.h"
#include "Tools/Image/ImageWrite.h"

using namespace Lumina;

namespace
{
    constexpr uint8 kTiltedRed   = 204;
    constexpr uint8 kTiltedGreen = 128;

    // Decodes the first texel of one BC4 half block.
    float DecodeFirstBC4Texel(const uint8* Block)
    {
        const float E0 = float(Block[0]);
        const float E1 = float(Block[1]);
        const uint32 Index = Block[2] & 0x7u;
        if (Index == 0) return E0;
        if (Index == 1) return E1;
        if (E0 > E1) return (float(8 - Index) * E0 + float(Index - 1) * E1) / 7.0f;
        if (Index == 6) return 0.0f;
        if (Index == 7) return 255.0f;
        return (float(6 - Index) * E0 + float(Index - 1) * E1) / 5.0f;
    }

    FString WriteUniformNormalPng(uint32 Size)
    {
        TVector<uint8> Pixels;
        Pixels.SetNum(IntCastChecked<int32>(Size * Size * 3));
        for (uint32 i = 0; i < Size * Size; ++i)
        {
            Pixels[i * 3 + 0] = kTiltedRed;
            Pixels[i * 3 + 1] = kTiltedGreen;
            Pixels[i * 3 + 2] = 230;
        }
        const FString Path = Format("{}/NormalMapCook_{}_normal.png", Filesystem::GetTempDirectory(), FGuid::New().ToString());
        EXPECT_TRUE(ImageWrite::WritePngFile(*Path, Size, Size, 3, Pixels.GetData(), Size * 3));
        return Path;
    }
}

TEST(NormalMapCook, NormalSuffixesClassifyAsNormalMaps)
{
    for (const char* Name : { "Rock_N.png", "Rock_Normal.png", "rock_nrm.tga", "Rock_norm.png" })
    {
        EXPECT_EQ(CTextureFactory::ClassifyColorSpaceByFilename(Name), ETextureColorSpace::NormalMap) << Name;
    }
    EXPECT_EQ(CTextureFactory::ClassifyColorSpaceByFilename("Rock_ORM.png"), ETextureColorSpace::PackedData);
    EXPECT_EQ(CTextureFactory::ClassifyColorSpaceByFilename("Rock_BaseColor.png"), ETextureColorSpace::SRGB);
}

// Red and green must land in the two BC5 halves, which basisu's BC5 got wrong by packing red and alpha.
TEST(NormalMapCook, SixteenBitSourcesReadAsLinearUnlessNamedAsColor)
{
    EXPECT_EQ(CTextureFactory::ClassifyColorSpaceByFilename("Terrain_Mask.png", true), ETextureColorSpace::Linear);
    EXPECT_EQ(CTextureFactory::ClassifyColorSpaceByFilename("Terrain_Mask.png", false), ETextureColorSpace::SRGB);
    EXPECT_EQ(CTextureFactory::ClassifyColorSpaceByFilename("Rock_BaseColor.png", true), ETextureColorSpace::SRGB);
    EXPECT_EQ(CTextureFactory::ClassifyColorSpaceByFilename("Rock_Albedo.png", true), ETextureColorSpace::SRGB);
    EXPECT_EQ(CTextureFactory::ClassifyColorSpaceByFilename("Rock_Normal.png", true), ETextureColorSpace::NormalMap);
    EXPECT_EQ(CTextureFactory::ClassifyColorSpaceByFilename("Rock_ORM.png", true), ETextureColorSpace::PackedData);
}

TEST(NormalMapCook, NormalMapsCookToBC5HoldingRedAndGreen)
{
    const FString Path = WriteUniformNormalPng(16);

    CTexture* Texture = NewObjectUnowned<CTexture>();
    Texture->TextureResource = MakeUnique<FTextureResource>();
    ASSERT_TRUE(CTextureFactory::CookLayerFromFile(Texture, *Path, ETextureColorSpace::NormalMap));

    const FTextureResource& Resource = *Texture->TextureResource;
    EXPECT_EQ(Resource.ImageDescription.Format, EFormat::BC5_UNORM);
    ASSERT_GT(Resource.Mips.Num(), 1);

    for (const FTextureResource::FMip& Mip : Resource.Mips)
    {
        ASSERT_GE(Mip.Pixels.Num(), 16);
        EXPECT_NEAR(DecodeFirstBC4Texel(&Mip.Pixels[0]), float(kTiltedRed), 1.5f) << "mip " << Mip.Width;
        EXPECT_NEAR(DecodeFirstBC4Texel(&Mip.Pixels[8]), float(kTiltedGreen), 1.5f) << "mip " << Mip.Width;
    }

    (void)Filesystem::RemoveFile(Path);
}
