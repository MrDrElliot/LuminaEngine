#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <random>
#include <vector>

#include "Core/Math/Scalar.h"
#include "Renderer/BlockCompression.h"

namespace BlockCompressionTests
{
    using namespace Lumina;
    using namespace Lumina::BlockCompression;

    constexpr EEffort kEfforts[] = { EEffort::Fast, EEffort::Normal, EEffort::High, EEffort::Highest };
    constexpr uint32 kSide = 64;
    constexpr uint32 kBlockBytes = kTexelsPerBlock * 4;

    // Smooth ramps, soft noise and a hard-edged disc, so every kind of block turns up.
    std::vector<uint8> MakeImage(bool bAlpha)
    {
        std::mt19937 Random(7);
        std::vector<uint8> Out(kSide * kSide * 4);
        for (uint32 Y = 0; Y < kSide; ++Y)
        {
            for (uint32 X = 0; X < kSide; ++X)
            {
                uint8* Texel = &Out[(Y * kSide + X) * 4];
                const float Dx = float(X) - 30.0f;
                const float Dy = float(Y) - 34.0f;
                const bool bDisc = Dx * Dx + Dy * Dy < 300.0f;
                const int32 Noise = X > kSide / 2 ? int32(Random() % 24) - 12 : 0;
                Texel[0] = (uint8)Math::Clamp((bDisc ? 210 : int32(X) * 3) + Noise, 0, 255);
                Texel[1] = (uint8)Math::Clamp((bDisc ? 60 : 200 - int32(Y) * 2) + Noise / 2, 0, 255);
                Texel[2] = (uint8)Math::Clamp((bDisc ? int32(Y) * 4 : 90) - Noise, 0, 255);
                Texel[3] = bAlpha ? (uint8)Math::Clamp(int32(Y) * 5 - 20, 0, 255) : 255;
            }
        }
        return Out;
    }

    void ReadBlock(const std::vector<uint8>& Image, uint32 Bx, uint32 By, uint8* Out)
    {
        for (uint32 Row = 0; Row < kBlockSide; ++Row)
        {
            std::memcpy(Out + Row * kBlockSide * 4, &Image[((By * kBlockSide + Row) * kSide + Bx * kBlockSide) * 4], kBlockSide * 4);
        }
    }

    float DecibelsOf(EFormat Format, const std::vector<uint8>& Image, const TVector<uint8>& Encoded, int32 Channels)
    {
        const uint32 Blocks = kSide / kBlockSide;
        const uint32 Bytes = (uint32)Encoded.Num() / (Blocks * Blocks);
        double Squares = 0.0;
        for (uint32 Block = 0; Block < Blocks * Blocks; ++Block)
        {
            uint8 Source[kBlockBytes];
            uint8 Decoded[kBlockBytes];
            ReadBlock(Image, Block % Blocks, Block / Blocks, Source);
            EXPECT_TRUE(DecodeBlock(Format, &Encoded[(int32)(Block * Bytes)], Decoded));
            for (uint32 i = 0; i < kBlockBytes; ++i)
            {
                const double Delta = int32(i % 4) < Channels ? double(Source[i]) - double(Decoded[i]) : 0.0;
                Squares += Delta * Delta;
            }
        }
        return (float)(10.0 * std::log10(255.0 * 255.0 * kSide * kSide * Channels / Math::Max(Squares, 1e-9)));
    }
}

using namespace BlockCompressionTests;

// Each hash covers 4096 random blocks of one mode, captured from the Basis Universal reference decoder.
TEST(BlockCompression, BC7DecodesEveryModeLikeTheReference)
{
    constexpr uint64 kExpected[8] =
    {
        0x8A2D612245887543ull, 0x3ABF5FCD1DBB26B8ull, 0x00F9E40721543170ull, 0xE8FA65255211A10Eull,
        0x031867E8A4A3430Cull, 0xEE1C35504671D2B5ull, 0x39580B90C5C8C858ull, 0x47917F04C1E6ADE3ull
    };
    for (uint32 Mode = 0; Mode < 8; ++Mode)
    {
        std::mt19937 Random(1000 + Mode);
        uint64 Hash = 14695981039346656037ull;
        for (int32 i = 0; i < 4096; ++i)
        {
            uint32 Block[4];
            for (uint32& Word : Block)
            {
                Word = Random();
            }
            Block[0] = (Block[0] & ~((2u << Mode) - 1)) | (1u << Mode);

            uint8 Texels[kBlockBytes];
            ASSERT_TRUE(DecodeBlock(EFormat::BC7_UNORM, reinterpret_cast<const uint8*>(Block), Texels));
            for (uint8 Value : Texels)
            {
                Hash = (Hash ^ Value) * 1099511628211ull;
            }
        }
        EXPECT_EQ(Hash, kExpected[Mode]) << "mode " << Mode;
    }
}

TEST(BlockCompression, BC7ReservedBlocksDecodeToNothing)
{
    const uint8 Block[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
    uint8 Texels[kBlockBytes];
    std::memset(Texels, 77, sizeof(Texels));
    ASSERT_TRUE(DecodeBlock(EFormat::BC7_UNORM, Block, Texels));
    for (uint8 Value : Texels)
    {
        EXPECT_EQ(Value, 0);
    }
}

TEST(BlockCompression, OtherFormatsHaveNoDecoder)
{
    const uint8 Block[16] = {};
    uint8 Texels[kBlockBytes];
    EXPECT_FALSE(DecodeBlock(EFormat::RGBA8_UNORM, Block, Texels));
}

TEST(BlockCompression, BC7KeepsEveryFlatColorExact)
{
    for (EEffort Effort : kEfforts)
    {
        for (uint32 Value = 0; Value < 256; ++Value)
        {
            for (uint32 Alpha : { 255u, Value })
            {
                const uint8 Color[4] = { (uint8)Value, (uint8)(255 - Value), (uint8)(Value * 7), (uint8)Alpha };
                uint8 Texels[kBlockBytes];
                for (uint32 i = 0; i < kBlockBytes; ++i)
                {
                    Texels[i] = Color[i % 4];
                }
                uint8 Block[16];
                uint8 Decoded[kBlockBytes];
                EncodeBC7Block(Texels, Effort, Block);
                ASSERT_TRUE(DecodeBlock(EFormat::BC7_UNORM, Block, Decoded));
                ASSERT_EQ(std::memcmp(Texels, Decoded, sizeof(Texels)), 0) << "value " << Value << " alpha " << Alpha;
            }
        }
    }
}

// An alpha of 254 fails a full-opacity test, so an opaque texture must not lose even one step.
TEST(BlockCompression, OpaqueBlocksStayExactlyOpaque)
{
    std::mt19937 Random(3);
    for (EEffort Effort : kEfforts)
    {
        for (int32 i = 0; i < 400; ++i)
        {
            const uint32 Range = 1u << (Random() % 9);
            const uint32 Base = Random() % (257 - Range);
            uint8 Texels[kBlockBytes];
            for (uint32 k = 0; k < kBlockBytes; ++k)
            {
                Texels[k] = k % 4 == 3 ? 255 : (uint8)(Base + Random() % Range);
            }
            for (EFormat Format : { EFormat::BC7_UNORM, EFormat::BC1_UNORM })
            {
                uint8 Block[16];
                uint8 Decoded[kBlockBytes];
                Format == EFormat::BC7_UNORM ? EncodeBC7Block(Texels, Effort, Block) : EncodeBC1Block(Texels, Effort, Block);
                ASSERT_TRUE(DecodeBlock(Format, Block, Decoded));
                for (uint32 k = 3; k < kBlockBytes; k += 4)
                {
                    ASSERT_EQ(Decoded[k], 255);
                }
            }
        }
    }
}

// Two unrelated color pairs side by side only fit when the encoder splits the block between them.
TEST(BlockCompression, BC7SplitsBlocksThatHoldTwoColorPairs)
{
    constexpr uint8 kColors[4][3] = { { 220, 30, 30 }, { 30, 200, 60 }, { 40, 40, 230 }, { 230, 210, 40 } };
    for (bool bSideBySide : { true, false })
    {
        uint8 Texels[kBlockBytes];
        for (uint32 i = 0; i < kTexelsPerBlock; ++i)
        {
            const uint32 X = i % kBlockSide;
            const uint32 Y = i / kBlockSide;
            const uint32 Color = (bSideBySide ? X / 2 : Y / 2) * 2 + (X + Y) % 2;
            std::memcpy(&Texels[i * 4], kColors[Color], 3);
            Texels[i * 4 + 3] = 255;
        }
        for (EEffort Effort : kEfforts)
        {
            uint8 Block[16];
            uint8 Decoded[kBlockBytes];
            EncodeBC7Block(Texels, Effort, Block);
            ASSERT_TRUE(DecodeBlock(EFormat::BC7_UNORM, Block, Decoded));
            for (uint32 i = 0; i < kBlockBytes; ++i)
            {
                ASSERT_NEAR(Decoded[i], Texels[i], 2) << "effort " << (int32)Effort << " value " << i;
            }
        }
    }
}

TEST(BlockCompression, MoreEffortLooksAtLeastAsGood)
{
    struct FCase
    {
        EFormat Format;
        bool    bAlpha;
        float   Floor;
    };
    constexpr float kNoise = 0.05f;
    for (const FCase& Case : { FCase{ EFormat::BC7_UNORM, false, 45.5f }, FCase{ EFormat::BC7_UNORM, true, 43.8f }, FCase{ EFormat::BC1_UNORM, false, 39.4f } })
    {
        const std::vector<uint8> Image = MakeImage(Case.bAlpha);
        float Previous = Case.Floor;
        for (EEffort Effort : kEfforts)
        {
            const float Decibels = DecibelsOf(Case.Format, Image, Encode(Case.Format, Image.data(), kSide, kSide, Effort), Case.bAlpha ? 4 : 3);
            EXPECT_GE(Decibels, Previous - kNoise) << "effort " << (int32)Effort << " alpha " << Case.bAlpha;
            Previous = Decibels;
        }
    }
}

TEST(BlockCompression, BC4HoldsFlatValuesAndBothExtremes)
{
    for (EEffort Effort : kEfforts)
    {
        for (int32 Value = 0; Value < 256; ++Value)
        {
            float Values[kTexelsPerBlock];
            for (uint32 i = 0; i < kTexelsPerBlock; ++i)
            {
                Values[i] = i == 0 ? 0.0f : i == 1 ? 255.0f : (float)Value;
            }
            uint8 Block[8];
            uint8 Decoded[kBlockBytes];
            EncodeBC4Block(Values, Effort, Block);
            ASSERT_TRUE(DecodeBlock(EFormat::BC4_UNORM, Block, Decoded));
            for (uint32 i = 0; i < kTexelsPerBlock; ++i)
            {
                ASSERT_EQ(Decoded[i * 4], (uint8)Values[i]) << "value " << Value;
            }
        }
    }
}

TEST(BlockCompression, PartialBlocksRepeatTheLastRowAndColumn)
{
    constexpr uint32 kWidth = 5;
    constexpr uint32 kHeight = 3;
    const std::vector<uint8> Image = MakeImage(true);
    std::vector<uint8> Small(kWidth * kHeight * 4);
    std::vector<uint8> Padded(8 * 4 * 4);
    for (uint32 Y = 0; Y < 4; ++Y)
    {
        for (uint32 X = 0; X < 8; ++X)
        {
            const uint8* Texel = &Image[(Math::Min(Y, kHeight - 1) * kSide + Math::Min(X, kWidth - 1)) * 4];
            std::memcpy(&Padded[(Y * 8 + X) * 4], Texel, 4);
            if (X < kWidth && Y < kHeight)
            {
                std::memcpy(&Small[(Y * kWidth + X) * 4], Texel, 4);
            }
        }
    }
    for (EFormat Format : { EFormat::BC7_UNORM, EFormat::BC1_UNORM })
    {
        const TVector<uint8> Partial = Encode(Format, Small.data(), kWidth, kHeight, EEffort::Normal);
        const TVector<uint8> Whole = Encode(Format, Padded.data(), 8, 4, EEffort::Normal);
        ASSERT_EQ(Partial.Num(), Whole.Num());
        EXPECT_EQ(std::memcmp(Partial.GetData(), Whole.GetData(), Whole.Num()), 0);
    }
}

TEST(BlockCompression, AWholeImageMatchesItsBlocksOneByOne)
{
    const std::vector<uint8> Image = MakeImage(true);
    const TVector<uint8> Encoded = Encode(EFormat::BC7_UNORM, Image.data(), kSide, kSide, EEffort::Normal);
    constexpr uint32 kBlocks = kSide / kBlockSide;
    ASSERT_EQ(Encoded.Num(), (int32)(kBlocks * kBlocks * 16));
    for (uint32 Block = 0; Block < kBlocks * kBlocks; ++Block)
    {
        uint8 Texels[kBlockBytes];
        uint8 Expected[16];
        ReadBlock(Image, Block % kBlocks, Block / kBlocks, Texels);
        EncodeBC7Block(Texels, EEffort::Normal, Expected);
        ASSERT_EQ(std::memcmp(&Encoded[(int32)(Block * 16)], Expected, 16), 0) << "block " << Block;
    }
}
