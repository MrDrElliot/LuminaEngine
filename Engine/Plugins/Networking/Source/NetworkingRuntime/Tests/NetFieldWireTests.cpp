#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <limits>

#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Core/Serialization/NetArchive.h"
#include "World/Entity/Components/VehicleComponent.h"

namespace
{
    using namespace Lumina;

    FProperty* FieldOf(CStruct* Struct, const char* Name)
    {
        RegisterPendingTypes();
        return Struct->GetProperty(FName(Name));
    }

    uint32 BitsOf(FProperty* Field, void* Value)
    {
        TVector<uint8> Bytes;
        FNetArchive Writer(Bytes);
        Field->NetSerialize(Writer, Value);
        return static_cast<uint32>(Writer.TellBits());
    }

    TVector<uint8> Write(FProperty* Field, void* Value)
    {
        TVector<uint8> Bytes;
        FNetArchive Writer(Bytes);
        Field->NetSerialize(Writer, Value);
        return Bytes;
    }

    void Read(FProperty* Field, const TVector<uint8>& Bytes, void* Value)
    {
        FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
        Field->NetSerialize(Reader, Value);
    }

    // Each value sits between bits of its own, so one written over its neighbor or read from it shows.
    TEST(NetFieldWire, BitsOfAnyLengthCrossFromAnyPlace)
    {
        const uint64 Pattern[2] = { 0xD1B54A32D192ED03u, 0x9E3779B97F4A7C15u };
        for (uint32 Before = 0; Before < 8; ++Before)
        {
            for (uint32 Length = 1; Length <= 128; ++Length)
            {
                TVector<uint8> Bytes;
                FNetArchive Writer(Bytes);
                uint64 Ones = ~uint64(0);
                uint64 Sent[2] = { Pattern[0], Pattern[1] };
                Writer.SerializeBits(&Ones, Before);
                Writer.SerializeBits(Sent, Length);
                Writer.SerializeBits(&Ones, 5);
                ASSERT_EQ(Writer.TellBits(), static_cast<int64>(Before + Length + 5));

                FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
                uint64 Skipped = 0, After = 0;
                uint64 Got[2] = {};
                Reader.SerializeBits(&Skipped, Before);
                Reader.SerializeBits(Got, Length);
                Reader.SerializeBits(&After, 5);
                EXPECT_EQ(Skipped, (uint64(1) << Before) - 1u);
                EXPECT_EQ(After, 31u);
                for (uint32 Bit = 0; Bit < 128; ++Bit)
                {
                    const bool bSent = Bit < Length && ((Pattern[Bit >> 6] >> (Bit & 63)) & 1u) != 0;
                    ASSERT_EQ(((Got[Bit >> 6] >> (Bit & 63)) & 1u) != 0, bSent) << "bit " << Bit << " of " << Length << " after " << Before;
                }
                EXPECT_FALSE(Reader.HasError());
            }
        }
    }

    TEST(NetFieldWire, AnEnumTakesTheBitsOfItsLargestValueAndNeverArrivesUnnamed)
    {
        FProperty* const Steering = FieldOf(SVehicleComponent::StaticStruct(), "Steering");
        ASSERT_NE(Steering, nullptr);
        CEnum* const Enum = static_cast<FEnumProperty*>(Steering)->GetEnum();
        uint64 Largest = 0;
        for (const auto& Named : Enum->Names) { Largest = Math::Max(Largest, Named.Value); }

        EVehicleSteering Sent = EVehicleSteering::Skid;
        EXPECT_EQ(BitsOf(Steering, &Sent), static_cast<uint32>(std::bit_width(Largest)));
        EVehicleSteering Got = EVehicleSteering::Wheels;
        Read(Steering, Write(Steering, &Sent), &Got);
        EXPECT_EQ(Got, EVehicleSteering::Skid);

        // Cut to the bits there are, this would read as another value.
        EVehicleSteering Unnamed = static_cast<EVehicleSteering>(0x80 | static_cast<uint8>(EVehicleSteering::Skid));
        Read(Steering, Write(Steering, &Unnamed), &Got);
        EXPECT_EQ(Got, static_cast<EVehicleSteering>(0));

        const TVector<uint8> Hostile(1, 0xFF);
        Read(Steering, Hostile, &Got);
        EXPECT_FALSE(Enum->GetNameAtValue(static_cast<uint64>(Got)).IsNone());
    }

    template<typename T>
    uint32 PackedBits(T Value)
    {
        uint64 Packed = 0;
        if constexpr (std::is_signed_v<T>) { Packed = ZigZag(Value); }
        else                               { Packed = Value; }
        TVector<uint8> Bytes;
        FNetArchive Writer(Bytes);
        Writer.SerializePacked(Packed, sizeof(T) * 8);

        uint64 Got = 0;
        FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
        Reader.SerializePacked(Got, sizeof(T) * 8);
        EXPECT_EQ(Got, Packed);
        EXPECT_FALSE(Reader.HasError());
        return static_cast<uint32>(Writer.TellBits());
    }

    TEST(NetFieldWire, ANumberTakesTheBitsItNeeds)
    {
        EXPECT_EQ(PackedBits(int32(0)), 6u);
        EXPECT_EQ(PackedBits(int32(-1)), 6u);
        EXPECT_EQ(PackedBits(int32(3)), 7u);
        EXPECT_EQ(PackedBits(uint32(1000)), 5u + 9u);
        EXPECT_EQ(PackedBits(uint16(40000)), 4u + 15u);
        EXPECT_EQ(PackedBits(TNumericLimits<uint64>::Max()), 6u + 63u);
        EXPECT_EQ(PackedBits(TNumericLimits<int64>::Min()), 6u + 63u);
        for (int32 Value : { TNumericLimits<int32>::Min(), -12345, 7, TNumericLimits<int32>::Max() }) { PackedBits(Value); }
        for (int16 Value : { TNumericLimits<int16>::Min(), int16(-1), TNumericLimits<int16>::Max() })
        {
            PackedBits(Value);
            EXPECT_EQ(UnZigZag(ZigZag(Value)), Value);
        }
    }

    TEST(NetFieldWire, AFieldMaskIsABitEachOrTheNumbersOfAFew)
    {
        for (const uint32 Count : { 1u, 3u, 8u, 9u, 30u, 64u, 200u })
        {
            for (const uint32 Step : { 1u, 2u, 7u, 300u })
            {
                TVector<uint8> Sent((Count + 7u) / 8u, 0), Got((Count + 7u) / 8u, 0xFF);
                for (uint32 Field = Count - 1; Field < Count; Field -= Step) { Sent[Field >> 3] |= static_cast<uint8>(1u << (Field & 7)); }

                TVector<uint8> Bytes;
                FNetArchive Writer(Bytes);
                Writer.SerializeFieldMask(Sent, Count);
                EXPECT_LE(Writer.TellBits(), Count + 1);
                if (Step == 300u && Count >= 30u) { EXPECT_LE(Writer.TellBits(), 1 + 2 * std::bit_width(Count)); }

                FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
                Reader.SerializeFieldMask(Got, Count);
                EXPECT_FALSE(Reader.HasError());
                EXPECT_EQ(Reader.TellBits(), Writer.TellBits());
                EXPECT_EQ(Sent, Got) << Count << " by " << Step;
            }
        }
    }

    TEST(NetFieldWire, AMaskThatNamesAFieldThereIsNotFails)
    {
        // By number, one field, number 31 of 20.
        TVector<uint8> Bytes;
        FNetArchive Writer(Bytes);
        bool bByNumber = true;
        uint32 One = 1, Number = 31;
        Writer.SerializeBit(bByNumber);
        Writer.SerializeBits(&One, 5);
        Writer.SerializeBits(&Number, 5);

        TVector<uint8> Mask(3, 0);
        FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
        Reader.SerializeFieldMask(Mask, 20);
        EXPECT_TRUE(Reader.HasError());
    }

    TEST(NetFieldWire, AnEmptyListTakesAByte)
    {
        FProperty* const Wheels = FieldOf(SVehicleComponent::StaticStruct(), "Wheels");
        ASSERT_NE(Wheels, nullptr);
        TVector<SVehicleWheel> None;
        EXPECT_EQ(Write(Wheels, &None).Num(), 1);
    }

    TEST(NetFieldWire, AWheelsStateStaysWhereItIsWorkedOut)
    {
        SVehicleWheel Setup;
        Setup.Radius = 0.42f;
        SVehicleWheel Rolling = Setup;
        Rolling.bGrounded    = true;
        Rolling.Compression  = 0.5f;
        Rolling.SpinAngle    = 200.0f;
        Rolling.SlipSpeed    = 3.0f;
        Rolling.ContactPoint = FVector3(1.0f, 2.0f, 3.0f);

        FProperty* const Wheels = FieldOf(SVehicleComponent::StaticStruct(), "Wheels");
        TVector<SVehicleWheel> Still{ Setup }, Turning{ Rolling };
        EXPECT_EQ(Write(Wheels, &Still), Write(Wheels, &Turning));
    }

    TEST(NetFieldWire, AQuantizedFloatIsAFewStepsAndKeepsWhatDoesNotFit)
    {
        FProperty* const Steer = FieldOf(SVehicleComponent::StaticStruct(), "Steer");
        ASSERT_NE(Steer, nullptr);

        for (float Sent : { 0.0f, 0.5f, -0.25f, 1.0f, -1.0f, 0.337f })
        {
            const TVector<uint8> Bytes = Write(Steer, &Sent);
            EXPECT_LE(BitsOf(Steer, &Sent), 12u) << Sent;
            float Got = 9.0f;
            Read(Steer, Bytes, &Got);
            EXPECT_NEAR(Got, Sent, 0.0051f);
        }

        float Before = 0.501f, After = 0.5032f;
        EXPECT_EQ(Write(Steer, &Before), Write(Steer, &After)) << "less than a step is no news";

        for (float Sent : { 3.0e20f, -std::numeric_limits<float>::infinity() })
        {
            float Got = 0.0f;
            Read(Steer, Write(Steer, &Sent), &Got);
            EXPECT_EQ(Got, Sent);
        }
        float Wrong = std::numeric_limits<float>::quiet_NaN(), Got = 0.0f;
        Read(Steer, Write(Steer, &Wrong), &Got);
        EXPECT_TRUE(std::isnan(Got));

        const TVector<uint8> Bytes = Write(Steer, &Wrong);
        FNetArchive FromClient(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
        FromClient.bFiniteOnly = true;
        Steer->NetSerialize(FromClient, &Got);
        EXPECT_TRUE(FromClient.HasError()) << "a host never takes one from a client";
    }
}
