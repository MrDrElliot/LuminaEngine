#include <gtest/gtest.h>

#include "Core/Object/Class.h"
#include "Core/Object/InstancedStruct.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/LifetimeProbeTestTypes.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Serialization/NetArchive.h"
#include "Networking/NetSchema.h"
#include "Scripting/ScriptableTest.h"
#include "Scripting/ScriptTypeRegistry.h"
#include "World/Entity/Components/StateTreeComponent.h"
#include "World/Entity/Components/TransformComponent.h"

using namespace Lumina;

namespace
{
    constexpr uint32 kFormat = 7;

    // Stands in for a peer whose build declares Property otherwise.
    struct FOtherBuild
    {
        FOtherBuild(FProperty* InProperty, EPropertyFlags Flags) : Property(InProperty), Declared(InProperty->Flags) { Set(Declared | Flags); }
        ~FOtherBuild() { Set(Declared); }

        void Set(EPropertyFlags Flags) { Property->Flags = Flags; Property->GetOwnerStruct()->Link(); }

        FProperty*     Property;
        EPropertyFlags Declared;
    };

    // Stands in for a build that sends Struct, which this one leaves on the peer that added it.
    struct FSentComponent
    {
        explicit FSentComponent(CStruct* InStruct) : Struct(InStruct) { Struct->Metadata.AddValue("Replicated", ""); Struct->Link(); }
        ~FSentComponent() { Struct->Metadata.RemoveValue("Replicated"); Struct->Link(); }

        CStruct* Struct;
    };

    FProperty* FirstCrossing(const CStruct* Struct)
    {
        for (FProperty* Property : Struct->GetProperties())
        {
            if (Property->IsNetSerialized())
            {
                return Property;
            }
        }
        return nullptr;
    }
}

TEST(NetSchema, TheSameTypesAgreeAndSurviveTheWire)
{
    RegisterPendingTypes();
    FNetSchema Sent = FNetSchema::Build(kFormat);
    EXPECT_EQ(Sent, FNetSchema::Build(kFormat));
    EXPECT_NE(Sent.Components, 0u);
    EXPECT_NE(Sent.Scripts, 0u);

    TVector<uint8> Bytes;
    FNetArchive Writer(Bytes);
    Sent.Serialize(Writer);
    FNetSchema Received;
    FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
    Received.Serialize(Reader);
    EXPECT_FALSE(Reader.HasError());
    EXPECT_EQ(Received, Sent);
    EXPECT_TRUE(Sent.Difference(Received).IsEmpty());
}

TEST(NetSchema, AFieldOnlyOnePeerSendsIsAComponentDifference)
{
    RegisterPendingTypes();
    const FNetSchema Mine = FNetSchema::Build(kFormat);
    FProperty* Field = FirstCrossing(STransformComponent::StaticStruct());
    ASSERT_NE(Field, nullptr);

    const FOtherBuild Build(Field, EPropertyFlags::NoSerialize);
    const FNetSchema Theirs = FNetSchema::Build(kFormat);
    EXPECT_NE(Mine.Components, Theirs.Components);
    EXPECT_EQ(Mine.Scripts, Theirs.Scripts);
    EXPECT_NE(Mine.GetHash(), Theirs.GetHash());
    EXPECT_EQ(Mine.Difference(Theirs), "component fields");
}

TEST(NetSchema, ASyncFieldOnlyOnePeerHasIsAScriptDifference)
{
    RegisterPendingTypes();
    const FNetSchema Mine = FNetSchema::Build(kFormat);
    FProperty* Values = CEntityScriptTest::StaticClass()->GetProperty("Values");
    ASSERT_NE(Values, nullptr);
    ASSERT_FALSE(Values->IsSync());

    const FOtherBuild Build(Values, EPropertyFlags::Sync);
    const FNetSchema Theirs = FNetSchema::Build(kFormat);
    EXPECT_NE(Mine.Scripts, Theirs.Scripts);
    EXPECT_EQ(Mine.Components, Theirs.Components);
}

// The field's own type is only the base, and a peer reads whichever struct under it the sender put there.
TEST(NetSchema, AStructThatAFieldMayHoldCountsAsItsType)
{
    RegisterPendingTypes();
    const TSpan<CStruct* const> Choices = SStateTreeParametersBase::StaticStruct()->GetDerivedStructs();
    FProperty* Field = nullptr;
    for (CStruct* Choice : Choices)
    {
        Field = Field != nullptr ? Field : FirstCrossing(Choice);
    }
    ASSERT_NE(Field, nullptr);

    const FSentComponent Sent(SStateTreeComponent::StaticStruct());
    const FNetSchema Mine = FNetSchema::Build(kFormat);
    const FOtherBuild Build(Field, EPropertyFlags::NoSerialize);
    EXPECT_NE(Mine.Components, FNetSchema::Build(kFormat).Components);
}

TEST(NetSchema, OnlyWhatIsSentHasToMatch)
{
    RegisterPendingTypes();
    CStruct* const Local = SStateTreeComponent::StaticStruct();
    ASSERT_FALSE(Local->IsReplicated());
    const FNetSchema Mine = FNetSchema::Build(kFormat);
    {
        const FOtherBuild Build(FirstCrossing(Local), EPropertyFlags::NoSerialize);
        EXPECT_EQ(Mine, FNetSchema::Build(kFormat));
    }
    const FSentComponent Sent(Local);
    EXPECT_NE(Mine.Components, FNetSchema::Build(kFormat).Components);
}

// Each level costs its sender a few bytes and this peer a few hundred of stack.
TEST(NetSchema, AStructNestedInItselfTooDeeplyFailsThePacketAndNotTheStack)
{
    RegisterPendingTypes();
    CStruct* const Struct = SLifetimeProbeComponent::StaticStruct();
    FName Identity = StructIdentity(Struct);
    SLifetimeProbeComponent Level;
    TVector<uint8> Bytes;
    FNetArchive Writer(Bytes);
    for (int32 Depth = 0; Depth < 20000; ++Depth)
    {
        for (FProperty* Field : Struct->GetProperties())
        {
            if (Field->GetPropertyName() == FName("Payload"))
            {
                break;
            }
            Field->NetSerialize(Writer, Field->GetValuePtr<void>(&Level));
        }
        Writer << Identity;
    }

    SLifetimeProbeComponent Arrived;
    FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
    Struct->NetSerializeAll(Reader, &Arrived);
    EXPECT_TRUE(Reader.HasError());

    int32 Nested = 0;
    for (const SLifetimeProbeComponent* Held = &Arrived; Held != nullptr; Held = Held->Payload.GetPtr<SLifetimeProbeComponent>())
    {
        ++Nested;
    }
    EXPECT_GT(Nested, 10) << "what a game would nest by hand still arrives";
    EXPECT_LT(Nested, 100);
}

TEST(NetSchema, AnotherWireFormatIsNamed)
{
    RegisterPendingTypes();
    const FNetSchema Mine   = FNetSchema::Build(kFormat);
    const FNetSchema Theirs = FNetSchema::Build(kFormat + 1);
    EXPECT_NE(Mine, Theirs);
    EXPECT_EQ(Mine.Difference(Theirs), "wire format");
}
