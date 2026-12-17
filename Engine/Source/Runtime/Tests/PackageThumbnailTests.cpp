#include <gtest/gtest.h>

#include "Core/Object/Package/Thumbnail/PackageThumbnail.h"
#include "Core/Serialization/MemoryArchiver.h"

namespace Lumina
{
    namespace
    {
        void FillGradient(FPackageThumbnail& Thumbnail, uint32 Size)
        {
            Thumbnail.ImageWidth  = Size;
            Thumbnail.ImageHeight = Size;
            Thumbnail.ImageData.SetNum(Size * Size * 4);
            for (int32 i = 0; i < Thumbnail.ImageData.Num(); ++i)
            {
                Thumbnail.ImageData[i] = (uint8)(i * 7);
            }
        }
    }

    TEST(PackageThumbnail, ALoadedThumbnailStaysEncodedUntilDecoded)
    {
        FPackageThumbnail Source;
        FillGradient(Source, 16);

        TVector<uint8> Bytes;
        FMemoryWriter Writer(Bytes);
        Source.Serialize(Writer);

        FPackageThumbnail Loaded;
        FMemoryReader Reader(Bytes);
        Loaded.Serialize(Reader);

        EXPECT_TRUE(Loaded.ImageData.IsEmpty());
        EXPECT_TRUE(Loaded.HasImage());
        ASSERT_TRUE(Loaded.DecodePixels());
        EXPECT_EQ(Loaded.ImageWidth, 16u);
        EXPECT_TRUE(Loaded.ImageData == Source.ImageData);

        Loaded.ReleaseDecodedPixels();
        EXPECT_TRUE(Loaded.ImageData.IsEmpty());
        EXPECT_TRUE(Loaded.HasImage());
    }

    TEST(PackageThumbnail, ResavingAnUndecodedThumbnailKeepsItsImage)
    {
        FPackageThumbnail Source;
        FillGradient(Source, 8);

        TVector<uint8> First;
        FMemoryWriter FirstWriter(First);
        Source.Serialize(FirstWriter);

        FPackageThumbnail Loaded;
        FMemoryReader FirstReader(First);
        Loaded.Serialize(FirstReader);

        TVector<uint8> Second;
        FMemoryWriter SecondWriter(Second);
        Loaded.Serialize(SecondWriter);
        EXPECT_TRUE(First == Second);
    }
}
