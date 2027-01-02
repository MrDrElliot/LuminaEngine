#include <gtest/gtest.h>

#include "Core/Object/Class.h"
#include "Core/Serialization/NetArchive.h"
#include "Containers/Vector.h"
#include "World/Entity/Components/SimpleAnimationComponent.h"

// Namespaced because the unity build merges this file with others that do "using namespace Lumina".
namespace LuminaNetSyncFieldTests
{
    using Lumina::CStruct;
    using Lumina::FNetArchive;
    using Lumina::FNetFieldValues;
    using Lumina::SSimpleAnimationComponent;
    using Lumina::TVector;
    using Lumina::uint8;
    using Lumina::uint32;

    CStruct* AnimStruct()
    {
        return SSimpleAnimationComponent::StaticStruct();
    }

    // What a component whose fields all changed contributes, which is the mask and then those fields.
    TVector<uint8> BuildBlock(const FNetFieldValues& Values)
    {
        TVector<uint8> Mask((Values.Num() + 7u) / 8u, 0);
        for (uint32 Field = 0; Field < Values.Num(); ++Field) { Mask[Field >> 3] |= static_cast<uint8>(1u << (Field & 7)); }

        TVector<uint8> Block;
        FNetArchive Writer(Block);
        Writer.SerializeFieldMask(Mask, Values.Num());
        for (uint32 Field = 0; Field < Values.Num(); ++Field) { Values.Write(Writer, Field); }
        return Block;
    }

    FNetFieldValues ValuesOf(SSimpleAnimationComponent& Component)
    {
        FNetFieldValues Values;
        TVector<uint8>  Unused;
        AnimStruct()->NetSerializeSyncFlat(FNetArchive(Unused), &Component, Values);
        return Values;
    }

    SSimpleAnimationComponent MakeSource()
    {
        SSimpleAnimationComponent Component;
        Component.CurrentTime    = 12.5f;   // not replicated; must not survive the round trip
        Component.PlaybackSpeed  = 2.75f;
        Component.bLooping       = false;
        Component.bPlaying       = false;
        return Component;
    }

    TEST(NetSyncField, EachFieldBeginsOnAByteAndKnowsItsBits)
    {
        SSimpleAnimationComponent Source = MakeSource();
        const FNetFieldValues Values = ValuesOf(Source);
        ASSERT_EQ(Values.Num(), static_cast<uint32>(AnimStruct()->GetNetFields().Num()));
        ASSERT_GT(Values.Num(), 0u);

        uint32 Start = 0;
        bool bHasBool = false;
        for (uint32 Field = 0; Field < Values.Num(); ++Field)
        {
            EXPECT_EQ(Values.StartOf(Field), Start);
            Start += static_cast<uint32>(Values.Of(Field).Num());
            bHasBool |= Values.BitsOf(Field) == 1u;
        }
        EXPECT_EQ(Start, static_cast<uint32>(Values.Bytes.Num()));
        EXPECT_TRUE(bHasBool) << "a bool is one bit";
    }

    TEST(NetSyncField, RoundTripsEverySyncField)
    {
        SSimpleAnimationComponent Source = MakeSource();
        const FNetFieldValues Values = ValuesOf(Source);
        const TVector<uint8>  Block  = BuildBlock(Values);

        uint32 Bits = Values.Num();
        for (uint32 Field = 0; Field < Values.Num(); ++Field) { Bits += Values.BitsOf(Field); }
        EXPECT_LE(static_cast<uint32>(Block.Num()), (Bits + 1u + 7u) / 8u) << "nothing pads one field from the next";

        SSimpleAnimationComponent Target;
        TVector<uint8> Mask((Values.Num() + 7u) / 8u, 0);
        FNetArchive Reader(Block.GetData(), Block.Num());
        Reader.SerializeFieldMask(Mask, Values.Num());
        AnimStruct()->NetReadSyncMasked(Reader, &Target, Mask.GetData());

        EXPECT_FALSE(Reader.HasError());
        EXPECT_FLOAT_EQ(Target.PlaybackSpeed, Source.PlaybackSpeed);
        EXPECT_EQ(Target.bLooping, Source.bLooping);
        EXPECT_EQ(Target.bPlaying, Source.bPlaying);

        // CurrentTime carries no Sync flag, so it keeps the target's own value.
        EXPECT_FLOAT_EQ(Target.CurrentTime, SSimpleAnimationComponent{}.CurrentTime);
    }

    TEST(NetSyncField, OnlyTheFieldThatChangedDiffers)
    {
        SSimpleAnimationComponent Source = MakeSource();
        const FNetFieldValues Before = ValuesOf(Source);
        const FNetFieldValues Again  = ValuesOf(Source);
        Source.PlaybackSpeed += 1.0f;
        const FNetFieldValues After = ValuesOf(Source);

        uint32 Differing = 0;
        for (uint32 Field = 0; Field < Before.Num(); ++Field)
        {
            EXPECT_TRUE(Before.IsSame(Field, Again));
            Differing += Before.IsSame(Field, After) ? 0u : 1u;
        }
        EXPECT_EQ(Differing, 1u);
    }
}
