#include <gtest/gtest.h>

#include "Assets/AssetTypes/Textures/Texture.h"
#include "Containers/String.h"
#include "Core/Object/ObjectCore.h"
#include "Renderer/TextureData.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompiler.h"

using namespace Lumina;

namespace
{
    FString EmitSampleColorSpace(EFormat CookedFormat, ETextureColorSpace CookedColorSpace, EMaterialSampleColorSpace Requested)
    {
        CTexture* Texture = NewObjectUnowned<CTexture>();
        Texture->ColorSpace = CookedColorSpace;
        Texture->TextureResource = MakeUnique<FTextureResource>();
        Texture->TextureResource->ImageDescription.Format = CookedFormat;

        FMaterialCompiler Compiler;
        Compiler.SetStage(EMaterialCompileStage::Pixel);
        Compiler.ApplySampleColorSpace("Sample", Texture, Requested);
        return Compiler.GetActiveChunk();
    }

    bool SampleCodeContains(const FString& Code, const char* Needle)
    {
        return Code.Find(Needle) != Constants::kIndexNone;
    }
}

TEST(MaterialSampleColorSpace, FromTextureLeavesColorTexturesUntouched)
{
    EXPECT_TRUE(EmitSampleColorSpace(EFormat::BC7_UNORM_SRGB, ETextureColorSpace::SRGB, EMaterialSampleColorSpace::FromTexture).IsEmpty());
    EXPECT_TRUE(EmitSampleColorSpace(EFormat::BC7_UNORM, ETextureColorSpace::Linear, EMaterialSampleColorSpace::FromTexture).IsEmpty());
}

TEST(MaterialSampleColorSpace, LinearImportReadAsSRGBIsDecoded)
{
    const FString Code = EmitSampleColorSpace(EFormat::BC7_UNORM, ETextureColorSpace::Linear, EMaterialSampleColorSpace::SRGB);
    EXPECT_TRUE(SampleCodeContains(Code, "Sample.rgb = TextureSRGBToLinear(Sample.rgb);"));
}

TEST(MaterialSampleColorSpace, SRGBImportReadAsLinearIsReencoded)
{
    const FString Code = EmitSampleColorSpace(EFormat::BC7_UNORM_SRGB, ETextureColorSpace::SRGB, EMaterialSampleColorSpace::Linear);
    EXPECT_TRUE(SampleCodeContains(Code, "Sample.rgb = TextureLinearToSRGB(Sample.rgb);"));
}

TEST(MaterialSampleColorSpace, MatchingOverrideAddsNoConversion)
{
    EXPECT_TRUE(EmitSampleColorSpace(EFormat::BC7_UNORM_SRGB, ETextureColorSpace::SRGB, EMaterialSampleColorSpace::SRGB).IsEmpty());
    EXPECT_TRUE(EmitSampleColorSpace(EFormat::BC7_UNORM, ETextureColorSpace::Linear, EMaterialSampleColorSpace::Linear).IsEmpty());
}

TEST(MaterialSampleColorSpace, NormalMapsRebuildZ)
{
    const FString Cooked = EmitSampleColorSpace(EFormat::BC5_UNORM, ETextureColorSpace::NormalMap, EMaterialSampleColorSpace::FromTexture);
    EXPECT_TRUE(SampleCodeContains(Cooked, "Sample.b = sqrt("));
    EXPECT_FALSE(SampleCodeContains(Cooked, "TextureLinearToSRGB"));

    const FString Overridden = EmitSampleColorSpace(EFormat::BC7_UNORM_SRGB, ETextureColorSpace::SRGB, EMaterialSampleColorSpace::NormalMap);
    EXPECT_TRUE(SampleCodeContains(Overridden, "Sample.rgb = TextureLinearToSRGB(Sample.rgb);"));
    EXPECT_TRUE(SampleCodeContains(Overridden, "Sample.b = sqrt("));
}
