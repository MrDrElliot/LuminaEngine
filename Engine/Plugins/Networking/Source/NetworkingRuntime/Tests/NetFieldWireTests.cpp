#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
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

    TEST(NetFieldWire, AnEnumTakesAByteAndNeverArrivesUnnamed)
    {
        FProperty* const Steering = FieldOf(SVehicleComponent::StaticStruct(), "Steering");
        ASSERT_NE(Steering, nullptr);

        EVehicleSteering Sent = EVehicleSteering::Skid;
        TVector<uint8> Bytes = Write(Steering, &Sent);
        EXPECT_EQ(Bytes.Num(), 1);
        EVehicleSteering Got = EVehicleSteering::Wheels;
        Read(Steering, Bytes, &Got);
        EXPECT_EQ(Got, EVehicleSteering::Skid);

        Bytes[0] = 200;
        Read(Steering, Bytes, &Got);
        EXPECT_EQ(Got, static_cast<EVehicleSteering>(0));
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
            EXPECT_LE(Bytes.Num(), 2) << Sent;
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
    }
}
