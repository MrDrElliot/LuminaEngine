#include <gtest/gtest.h>

#include "Tools/Image/RectPacker.h"

using namespace Lumina;

namespace
{
    bool Overlaps(FUIntVector2 PosA, FUIntVector2 SizeA, FUIntVector2 PosB, FUIntVector2 SizeB, uint32 Padding)
    {
        const int64 Pad = Padding;
        return (int64)PosA.x - Pad < (int64)PosB.x + SizeB.x + Pad && (int64)PosB.x - Pad < (int64)PosA.x + SizeA.x + Pad
            && (int64)PosA.y - Pad < (int64)PosB.y + SizeB.y + Pad && (int64)PosB.y - Pad < (int64)PosA.y + SizeA.y + Pad;
    }
}

TEST(RectPacker, PacksMixedSizesWithoutOverlapInsideTheSheet)
{
    TVector<FUIntVector2> Sizes;
    for (uint32 i = 0; i < 40; ++i)
    {
        Sizes.Add(FUIntVector2(8 + (i * 37) % 90, 6 + (i * 53) % 70));
    }

    RectPacker::FPackSettings Settings;
    Settings.Padding = 2;
    Settings.Alignment = 4;
    TOptional<RectPacker::FPackResult> Result = RectPacker::Pack(Sizes, Settings);
    ASSERT_TRUE(Result.IsSet());
    ASSERT_EQ(Result->Positions.Num(), Sizes.Num());
    EXPECT_EQ(Result->Size.x & (Result->Size.x - 1), 0u);
    EXPECT_EQ(Result->Size.y & (Result->Size.y - 1), 0u);

    for (int32 i = 0; i < Sizes.Num(); ++i)
    {
        const FUIntVector2 Pos = Result->Positions[i];
        EXPECT_GE(Pos.x, Settings.Padding);
        EXPECT_GE(Pos.y, Settings.Padding);
        EXPECT_LE(Pos.x + Sizes[i].x + Settings.Padding, Result->Size.x);
        EXPECT_LE(Pos.y + Sizes[i].y + Settings.Padding, Result->Size.y);
        for (int32 j = i + 1; j < Sizes.Num(); ++j)
        {
            // Padding on both sides means neighbors keep twice the padding between their content.
            EXPECT_FALSE(Overlaps(Pos, Sizes[i], Result->Positions[j], Sizes[j], Settings.Padding)) << i << " and " << j;
        }
    }
}

TEST(RectPacker, FourEqualSquaresFillTheSmallestSheet)
{
    const TVector<FUIntVector2> Sizes = { FUIntVector2(64), FUIntVector2(64), FUIntVector2(64), FUIntVector2(64) };
    TOptional<RectPacker::FPackResult> Result = RectPacker::Pack(Sizes, RectPacker::FPackSettings{});
    ASSERT_TRUE(Result.IsSet());
    EXPECT_EQ(Result->Size, FUIntVector2(128));
}

TEST(RectPacker, RefusesWhatCannotFitTheMaximum)
{
    RectPacker::FPackSettings Settings;
    Settings.MaxSize = 128;
    const TVector<FUIntVector2> TooWide = { FUIntVector2(200, 10) };
    EXPECT_FALSE(RectPacker::Pack(TooWide, Settings).IsSet());

    const TVector<FUIntVector2> TooMany = { FUIntVector2(100), FUIntVector2(100) };
    EXPECT_FALSE(RectPacker::Pack(TooMany, Settings).IsSet());
}

TEST(RectPacker, NonPowerOfTwoSheetsStayTight)
{
    RectPacker::FPackSettings Settings;
    Settings.bPowerOfTwo = false;
    const TVector<FUIntVector2> Sizes = { FUIntVector2(100, 60) };
    TOptional<RectPacker::FPackResult> Result = RectPacker::Pack(Sizes, Settings);
    ASSERT_TRUE(Result.IsSet());
    EXPECT_EQ(Result->Size, FUIntVector2(100, 60));
}
