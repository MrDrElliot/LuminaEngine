#include <gtest/gtest.h>
#include "Core/Reflection/PropertyTypeTraits.h"

#include "Agent/AgentTool.h"
#include "Agent/AgentToolMarshal.h"
#include "Agent/AgentToolSchema.h"
#include "Core/Object/InstancedStruct.h"
#include "Animation/AnimNotifyDefaults.h"
#include "Assets/AssetTypes/Animation/Montage/AnimationMontage.h"
#include "Audio/AudioTypes.h"
#include "Scripting/EntityScript.h"
#include "Core/Reflection/Type/Properties/ClassProperty.h"
#include "Core/Reflection/Type/Properties/SoftObjectProperty.h"
#include "Containers/ContainerOps.h"
#include "Containers/Optional.h"
#include "Core/Object/PropertyArena.h"
#include "Core/Object/SoftObjectPtr.h"
#include "Core/Reflection/Type/Properties/MapProperty.h"
#include "Core/Reflection/Type/Properties/OptionalProperty.h"
#include "Core/Reflection/Type/Properties/StringProperty.h"
#include "Core/Reflection/Type/Properties/SubStructProperty.h"
#include "World/Entity/Components/AudioSourceComponent.h"
#include "World/Entity/Components/DebugVisualizerComponent.h"
#include "World/Entity/Components/LifetimeComponent.h"
#include "World/Entity/Components/MeshComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/World.h"

using namespace Lumina;
using namespace Lumina::Agent;

namespace AgentToolMarshalTestsInternal
{
    FJsonValue ParseJson(const char* Text)
    {
        FJsonValue Out;
        EXPECT_TRUE(FJsonValue::Parse(Text, Out));
        return Out;
    }

    // Reflection is off for this module, so every fixture is a type the engine already reflects and exports.
    FMarshalResult ReadInto(FInstancedStruct& Instance, const char* Json)
    {
        return ReadStruct(ParseJson(Json), Instance.GetScriptStruct(), Instance.GetMutableMemory());
    }
}

using namespace AgentToolMarshalTestsInternal;

TEST(AgentToolMarshal, AScalarIsApplied)
{
    FInstancedStruct Instance(SLifetimeComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Lifetime":2.5})");

    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_FLOAT_EQ(static_cast<SLifetimeComponent*>(Instance.GetMutableMemory())->Lifetime, 2.5f);
}

TEST(AgentToolMarshal, AStringIsApplied)
{
    FInstancedStruct Instance(SNameComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Name":"Torch"})");

    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_EQ(static_cast<SNameComponent*>(Instance.GetMutableMemory())->Name, FName("Torch"));
}

TEST(AgentToolMarshal, ABoolIsApplied)
{
    FInstancedStruct Instance(SMeshComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"bCastShadow":false})");

    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_FALSE(static_cast<SMeshComponent*>(Instance.GetMutableMemory())->bCastShadow);
}

// An omitted field is how a caller says "leave it alone", so the constructed default has to survive.
TEST(AgentToolMarshal, AnOmittedFieldKeepsItsDefault)
{
    FInstancedStruct Instance(SMeshComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const bool Before = static_cast<SMeshComponent*>(Instance.GetMutableMemory())->bReceiveShadow;

    const FMarshalResult Result = ReadInto(Instance, R"({"bCastShadow":false})");

    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_EQ(static_cast<SMeshComponent*>(Instance.GetMutableMemory())->bReceiveShadow, Before);
}

TEST(AgentToolMarshal, AnEmptyObjectLeavesEverythingAtItsDefault)
{
    FInstancedStruct Instance(SLifetimeComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, "{}");
    EXPECT_TRUE(Result.IsValid()) << *Result.Error;
}

TEST(AgentToolMarshal, ANestedStructIsApplied)
{
    FInstancedStruct Instance(SAudioOcclusion::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"bEnabled":true,"LowPassFrequency":900.0})");

    ASSERT_TRUE(Result.IsValid()) << *Result.Error;

    const SAudioOcclusion* Typed = static_cast<SAudioOcclusion*>(Instance.GetMutableMemory());
    EXPECT_TRUE(Typed->bEnabled);
    EXPECT_FLOAT_EQ(Typed->LowPassFrequency, 900.0f);
}

// A misspelled field would otherwise be dropped, leaving the caller sure it had been applied.
TEST(AgentToolMarshal, AnUnknownFieldIsRefusedByName)
{
    FInstancedStruct Instance(SLifetimeComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Lifetim":2.5})");

    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Lifetim"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, AWrongTypeIsRefusedByPath)
{
    FInstancedStruct Instance(SLifetimeComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Lifetime":"soon"})");

    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Lifetime"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, ANonObjectIsRefused)
{
    FInstancedStruct Instance(SLifetimeComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, "[1,2,3]");
    EXPECT_FALSE(Result.IsValid());
}

TEST(AgentToolMarshal, ANullInstanceIsRefused)
{
    const FMarshalResult Result = ReadStruct(FJsonValue::MakeObject(), nullptr, nullptr);
    EXPECT_FALSE(Result.IsValid());
}

// A float field must not silently swallow a string, which is what the raw archive would do.
TEST(AgentToolMarshal, AWrongTypeInANestedStructNamesTheWholePath)
{
    FInstancedStruct Instance(SAudioOcclusion::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"LowPassFrequency":true})");

    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("LowPassFrequency"), Constants::kIndexNone);
}

// An invalid enum name would otherwise resolve to whatever the lookup falls back to.
TEST(AgentToolMarshal, AnUnknownEnumNameIsRefusedAndListsTheChoices)
{
    FInstancedStruct Instance(SAudioSourceComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Bus":"NotARealBus"})");

    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Bus"), Constants::kIndexNone);
    EXPECT_NE(Result.Error.Find("SFX"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, AValidEnumNameIsApplied)
{
    FInstancedStruct Instance(SAudioSourceComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Bus":"Music"})");

    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_EQ(static_cast<SAudioSourceComponent*>(Instance.GetMutableMemory())->Bus, EAudioBus::Music);
}

TEST(AgentToolMarshal, FlagsAreAppliedWithOrWithoutSpaces)
{
    FInstancedStruct Instance(SDebugVisualizerComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());
    const SDebugVisualizerComponent& Visualizer = *static_cast<SDebugVisualizerComponent*>(Instance.GetMutableMemory());

    FMarshalResult Result = ReadInto(Instance, R"({"Parts":"Axes | Trail"})");
    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_EQ(Visualizer.Parts, EDebugEntityParts::Axes | EDebugEntityParts::Trail);

    Result = ReadInto(Instance, R"({"Parts":"Name|Bounds"})");
    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_EQ(Visualizer.Parts, EDebugEntityParts::Name | EDebugEntityParts::Bounds);
}

TEST(AgentToolMarshal, AnUnknownFlagIsRefusedByName)
{
    FInstancedStruct Instance(SDebugVisualizerComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Parts":"Axes | Wings"})");

    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Wings"), Constants::kIndexNone);
    EXPECT_NE(Result.Error.Find("Hierarchy"), Constants::kIndexNone);
}

// The marshaller has to refuse exactly what the schema refuses, or the two halves drift apart.
TEST(AgentToolMarshal, AnUnsupportedFieldIsRefusedEvenWhenSupplied)
{
    FInstancedStruct Instance(SAudioSourceComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Sound":"/Game/Audio/Beep"})");

    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Sound"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, WritingProducesTheFieldsBack)
{
    FInstancedStruct Instance(SLifetimeComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    static_cast<SLifetimeComponent*>(Instance.GetMutableMemory())->Lifetime = 7.25f;

    FJsonValue Out;
    const FMarshalResult Result = WriteStruct(Instance.GetScriptStruct(), Instance.GetMutableMemory(), Out);

    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    ASSERT_TRUE(Out.Contains("Lifetime"));
    EXPECT_FLOAT_EQ(Out["Lifetime"].AsFloat(), 7.25f);
}

// Read then write then read has to land on the same values, or a result cannot be trusted.
TEST(AgentToolMarshal, AStructSurvivesARoundTrip)
{
    FInstancedStruct First(SAudioOcclusion::StaticStruct());
    ASSERT_TRUE(First.IsValid());

    ASSERT_TRUE(ReadInto(First, R"({"bEnabled":true,"LowPassFrequency":1234.0,"InterpTime":0.75})").IsValid());

    FJsonValue Written;
    ASSERT_TRUE(WriteStruct(First.GetScriptStruct(), First.GetMutableMemory(), Written).IsValid());

    FInstancedStruct Second(SAudioOcclusion::StaticStruct());
    ASSERT_TRUE(Second.IsValid());
    ASSERT_TRUE(ReadStruct(Written, Second.GetScriptStruct(), Second.GetMutableMemory()).IsValid());

    const SAudioOcclusion* A = static_cast<SAudioOcclusion*>(First.GetMutableMemory());
    const SAudioOcclusion* B = static_cast<SAudioOcclusion*>(Second.GetMutableMemory());

    EXPECT_EQ(A->bEnabled, B->bEnabled);
    EXPECT_FLOAT_EQ(A->LowPassFrequency, B->LowPassFrequency);
    EXPECT_FLOAT_EQ(A->InterpTime, B->InterpTime);
}

TEST(AgentToolMarshal, WritingANullInstanceIsRefused)
{
    FJsonValue Out;
    const FMarshalResult Result = WriteStruct(nullptr, nullptr, Out);

    EXPECT_FALSE(Result.IsValid());
}

// An object reference travels as its asset GUID, so a caller can look the asset back up.
TEST(AgentToolMarshal, AnObjectReferenceIsSchemaExpressible)
{
    const FSchemaResult Result = GeneratePropertySchema(
        SAudioSourceComponent::StaticStruct()->GetProperty(FName("Sound")));

    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_EQ(Result.Schema["type"], "string");

    ASSERT_TRUE(Result.Schema.Contains("description"));
    const FStringView Description = Result.Schema["description"].AsString();
    EXPECT_NE(Description.Find("GUID"), Constants::kIndexNone);
    EXPECT_NE(Description.Find("CSoundBase"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, AStructHoldingAnObjectReferenceIsNowDescribable)
{
    const FSchemaResult Result = GenerateSchema(SAudioSourceComponent::StaticStruct());

    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_TRUE(Result.Schema["properties"].Contains("Sound"));
}

// An empty string is how a caller clears a reference, and it must not be read as a bad GUID.
TEST(AgentToolMarshal, AnEmptyObjectReferenceClearsIt)
{
    FInstancedStruct Instance(SAudioSourceComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Sound":""})");

    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_EQ(static_cast<SAudioSourceComponent*>(Instance.GetMutableMemory())->Sound.Get(), nullptr);
}

TEST(AgentToolMarshal, AMalformedGuidIsRefusedByPath)
{
    FInstancedStruct Instance(SAudioSourceComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Sound":"not-a-guid"})");

    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Sound"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, ANonStringObjectReferenceIsRefused)
{
    FInstancedStruct Instance(SAudioSourceComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Sound":12345})");
    EXPECT_FALSE(Result.IsValid());
}

// A well formed GUID naming nothing has to say so rather than silently leaving the reference null.
TEST(AgentToolMarshal, AnUnresolvableGuidIsReported)
{
    FInstancedStruct Instance(SAudioSourceComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance,
        R"({"Sound":"1D9B7A44-0000-4000-8000-000000000001"})");

    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Sound"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, ANullReferenceWritesAsAnEmptyString)
{
    FInstancedStruct Instance(SAudioSourceComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    FJsonValue Out;
    ASSERT_TRUE(WriteStruct(Instance.GetScriptStruct(), Instance.GetMutableMemory(), Out).IsValid());

    ASSERT_TRUE(Out.Contains("Sound"));
    ASSERT_TRUE(Out["Sound"].IsString());
    EXPECT_TRUE(Out["Sound"].AsString().IsEmpty());
}

// An array of references is the common case for material overrides, so it travels element by element.
TEST(AgentToolMarshal, AnArrayOfObjectReferencesIsDescribableAndEmptyByDefault)
{
    const FSchemaResult Schema = GeneratePropertySchema(
        SMeshComponent::StaticStruct()->GetProperty(FName("MaterialOverrides")));

    ASSERT_TRUE(Schema.IsValid()) << *Schema.Error;
    EXPECT_EQ(Schema.Schema["type"], "array");
    EXPECT_EQ(Schema.Schema["items"]["type"], "string");

    FInstancedStruct Instance(SMeshComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"MaterialOverrides":[]})");
    ASSERT_TRUE(Result.IsValid()) << *Result.Error;
    EXPECT_EQ(static_cast<SMeshComponent*>(Instance.GetMutableMemory())->MaterialOverrides.Num(), 0u);
}

TEST(AgentToolMarshal, AMalformedGuidInsideAnArrayNamesItsIndex)
{
    FInstancedStruct Instance(SMeshComponent::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"MaterialOverrides":["","nope"]})");

    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("[1]"), Constants::kIndexNone);
}

// Container and reference kinds, built from descriptors the way generated code builds them.

namespace AgentToolMarshalTestsInternal
{
    constexpr FPropertyDesc GNameToIntMap{ .Name = "Table", .Type = PropertyTypeOf<THashMap<FName, int32>> };
    constexpr FPropertyDesc GOptionalFloat{ .Name = "Regen", .Type = PropertyTypeOf<TOptional<float>> };
    constexpr FPropertyDesc GNotifySubStruct{ .Name = "NotifyType", .Type = PropertyTypeOf<TSubStructOf<SAnimNotify>> };
    constexpr FPropertyDesc GStartupMap{ .Name = "GameStartupMap", .Type = PropertyTypeOf<TSoftObjectPtr<CWorld>> };
    constexpr FPropertyDesc GScriptClass{ .Name = "ScriptClass", .Type = PropertyTypeOf<TSubclassOf<CEntityScript>> };

    struct FContainerFixtures
    {
        FPropertyArena      Arena;
        TVector<FProperty*> Collected;

        template<typename TProperty>
        TProperty* Build(const FPropertyDesc& Desc)
        {
            return static_cast<TProperty*>(ConstructProperty(FPropertyOwner{ &Arena, nullptr, nullptr, &Collected }, Desc));
        }

        FMapProperty* NameToIntMap()              { return Build<FMapProperty>(GNameToIntMap); }
        FOptionalProperty* OptionalFloat()        { return Build<FOptionalProperty>(GOptionalFloat); }
        FSubStructProperty* NotifySubStruct()     { return Build<FSubStructProperty>(GNotifySubStruct); }
        FSoftObjectProperty* StartupMap()         { return Build<FSoftObjectProperty>(GStartupMap); }
        FClassProperty* ScriptClass()             { return Build<FClassProperty>(GScriptClass); }
    };
}

using namespace AgentToolMarshalTestsInternal;

TEST(AgentToolMarshal, ASoftObjectPathIsAppliedAndWrittenBack)
{
    FContainerFixtures Fixtures;
    FSoftObjectProperty* Property = Fixtures.StartupMap();

    FSoftObjectPath Path;
    const FMarshalResult Read = ReadProperty("/Game/Content/Maps/GameWorld.lasset", Property, &Path, "GameStartupMap");
    ASSERT_TRUE(Read.IsValid()) << *Read.Error;
    EXPECT_EQ(Path.GetPath(), FString("/Game/Content/Maps/GameWorld.lasset"));

    FJsonValue Out;
    ASSERT_TRUE(WriteProperty(Property, &Path, Out).IsValid());
    EXPECT_EQ(Out, "/Game/Content/Maps/GameWorld.lasset");
}

TEST(AgentToolMarshal, ASoftObjectRefusesANonString)
{
    FContainerFixtures Fixtures;
    FSoftObjectProperty* Property = Fixtures.StartupMap();

    const FMarshalResult Result = ValidatePropertyValue(42, Property, "GameStartupMap");
    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("GameStartupMap"), Constants::kIndexNone);
}

// A GUID that names nothing must say so, since the path form would otherwise be stored as-is.
TEST(AgentToolMarshal, ASoftObjectGuidNamingNothingIsReported)
{
    FContainerFixtures Fixtures;
    FSoftObjectProperty* Property = Fixtures.StartupMap();

    const FMarshalResult Result = ValidatePropertyValue("1D9B7A44-0000-4000-8000-000000000001", Property, "GameStartupMap");
    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("GUID"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, AClassIsResolvedByName)
{
    // The lookup goes by name, so the class has to exist before it runs.
    StaticClass<CEntityScript>();

    FContainerFixtures Fixtures;
    FClassProperty* Property = Fixtures.ScriptClass();

    CClass* Value = nullptr;
    const FMarshalResult Read = ReadProperty("CEntityScript", Property, &Value, "ScriptClass");
    ASSERT_TRUE(Read.IsValid()) << *Read.Error;
    ASSERT_NE(Value, nullptr);
    EXPECT_EQ(Value->GetName(), FName("CEntityScript"));

    FJsonValue Out;
    ASSERT_TRUE(WriteProperty(Property, &Value, Out).IsValid());
    EXPECT_EQ(Out, "CEntityScript");
}

TEST(AgentToolMarshal, AClassOutsideTheConstraintIsRefused)
{
    StaticClass<CEntityScript>();
    StaticClass<CWorld>();

    FContainerFixtures Fixtures;
    FClassProperty* Property = Fixtures.ScriptClass();

    const FMarshalResult Result = ValidatePropertyValue("CWorld", Property, "ScriptClass");
    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("subclass"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, AnUnknownClassNameIsRefused)
{
    FContainerFixtures Fixtures;
    FClassProperty* Property = Fixtures.ScriptClass();

    const FMarshalResult Result = ValidatePropertyValue("CNoSuchClass", Property, "ScriptClass");
    EXPECT_FALSE(Result.IsValid());
}

TEST(AgentToolMarshal, ASubStructIsResolvedByName)
{
    // Reflected types register on first use, and nothing else in this process has asked for this one yet.
    SAnimNotify_Log::StaticStruct();

    FContainerFixtures Fixtures;
    FSubStructProperty* Property = Fixtures.NotifySubStruct();

    CStruct* Value = nullptr;
    const FMarshalResult Read = ReadProperty("SAnimNotify_Log", Property, &Value, "NotifyType");
    ASSERT_TRUE(Read.IsValid()) << *Read.Error;
    EXPECT_EQ(Value, SAnimNotify_Log::StaticStruct());
}

TEST(AgentToolMarshal, ASubStructOutsideTheConstraintIsRefused)
{
    SLifetimeComponent::StaticStruct();

    FContainerFixtures Fixtures;
    FSubStructProperty* Property = Fixtures.NotifySubStruct();

    const FMarshalResult Result = ValidatePropertyValue("SLifetimeComponent", Property, "NotifyType");
    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("derive"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, AnOptionalTakesNullAsReset)
{
    FContainerFixtures Fixtures;
    FOptionalProperty* Property = Fixtures.OptionalFloat();

    TOptional<float> Value(1.0f);
    const FMarshalResult Read = ReadProperty(nullptr, Property, &Value, "Regen");
    ASSERT_TRUE(Read.IsValid()) << *Read.Error;
    EXPECT_FALSE(Value.IsSet());
}

TEST(AgentToolMarshal, AnOptionalTakesABareValueAsEngaged)
{
    FContainerFixtures Fixtures;
    FOptionalProperty* Property = Fixtures.OptionalFloat();

    TOptional<float> Value;
    const FMarshalResult Read = ReadProperty(2.5, Property, &Value, "Regen");
    ASSERT_TRUE(Read.IsValid()) << *Read.Error;
    ASSERT_TRUE(Value.IsSet());
    EXPECT_FLOAT_EQ(*Value, 2.5f);
}

TEST(AgentToolMarshal, AnOptionalRoundTripsItsRecordForm)
{
    FContainerFixtures Fixtures;
    FOptionalProperty* Property = Fixtures.OptionalFloat();

    TOptional<float> Value;
    const FMarshalResult Read = ReadProperty(ParseJson(R"({"Engaged":true,"Value":3.0})"), Property, &Value, "Regen");
    ASSERT_TRUE(Read.IsValid()) << *Read.Error;
    ASSERT_TRUE(Value.IsSet());
    EXPECT_FLOAT_EQ(*Value, 3.0f);

    FJsonValue Out;
    ASSERT_TRUE(WriteProperty(Property, &Value, Out).IsValid());
    EXPECT_EQ(Out["Engaged"], true);
    EXPECT_FLOAT_EQ(Out["Value"].AsFloat(), 3.0f);
}

TEST(AgentToolMarshal, AnOptionalWithAWrongInnerTypeNamesThePath)
{
    FContainerFixtures Fixtures;
    FOptionalProperty* Property = Fixtures.OptionalFloat();

    const FMarshalResult Result = ValidatePropertyValue("soon", Property, "Regen");
    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Regen.Value"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, AMapTakesAnObject)
{
    FContainerFixtures Fixtures;
    FMapProperty* Property = Fixtures.NameToIntMap();

    THashMap<FName, int32> Value;
    const FMarshalResult Read = ReadProperty(ParseJson(R"({"A":1,"B":2})"), Property, &Value, "Table");
    ASSERT_TRUE(Read.IsValid()) << *Read.Error;
    ASSERT_EQ(Value.Num(), 2u);
    EXPECT_EQ(Value[FName("A")], 1);
    EXPECT_EQ(Value[FName("B")], 2);
}

TEST(AgentToolMarshal, AMapTakesAFlatArrayAndWritesOneBack)
{
    FContainerFixtures Fixtures;
    FMapProperty* Property = Fixtures.NameToIntMap();

    THashMap<FName, int32> Value;
    const FMarshalResult Read = ReadProperty(ParseJson(R"(["C",3])"), Property, &Value, "Table");
    ASSERT_TRUE(Read.IsValid()) << *Read.Error;
    ASSERT_EQ(Value.Num(), 1u);
    EXPECT_EQ(Value[FName("C")], 3);

    FJsonValue Out;
    ASSERT_TRUE(WriteProperty(Property, &Value, Out).IsValid());
    ASSERT_TRUE(Out.IsArray());
    ASSERT_EQ(Out.Num(), 2);
    EXPECT_EQ(Out[0], "C");
    EXPECT_EQ(Out[1], 3);
}

TEST(AgentToolMarshal, AMapWithAnOddArrayIsRefused)
{
    FContainerFixtures Fixtures;
    FMapProperty* Property = Fixtures.NameToIntMap();

    const FMarshalResult Result = ValidatePropertyValue(ParseJson(R"(["C"])"), Property, "Table");
    EXPECT_FALSE(Result.IsValid());
}

TEST(AgentToolMarshal, AMapWithAWrongValueTypeNamesItsIndex)
{
    FContainerFixtures Fixtures;
    FMapProperty* Property = Fixtures.NameToIntMap();

    const FMarshalResult Result = ValidatePropertyValue(ParseJson(R"({"A":"one"})"), Property, "Table");
    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Table[1]"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, AnInstancedStructIsAppliedByTypeName)
{
    SAnimNotify_Log::StaticStruct();

    FInstancedStruct Instance(SAnimMontageNotify::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance,
        R"({"Notify":{"StructType":"SAnimNotify_Log","Data":{"Message":"hello"}}})");
    ASSERT_TRUE(Result.IsValid()) << *Result.Error;

    const SAnimMontageNotify* Typed = static_cast<SAnimMontageNotify*>(Instance.GetMutableMemory());
    ASSERT_EQ(Typed->Notify.GetScriptStruct(), SAnimNotify_Log::StaticStruct());
    EXPECT_EQ(static_cast<const SAnimNotify_Log*>(Typed->Notify.GetMemory())->Message, FString("hello"));

    FJsonValue Out;
    ASSERT_TRUE(WriteStruct(Instance.GetScriptStruct(), Instance.GetMutableMemory(), Out).IsValid());
    EXPECT_EQ(Out["Notify"]["StructType"], "SAnimNotify_Log");
    EXPECT_EQ(Out["Notify"]["Data"]["Message"], "hello");
}

TEST(AgentToolMarshal, AnInstancedStructWithAnUnknownTypeIsRefused)
{
    FInstancedStruct Instance(SAnimMontageNotify::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance, R"({"Notify":{"StructType":"SNoSuchNotify","Data":{}}})");
    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Notify"), Constants::kIndexNone);
}

// The struct the type picks is validated field by field, so a typo inside Data is caught before the archive.
TEST(AgentToolMarshal, AnInstancedStructValidatesItsDataFields)
{
    SAnimNotify_Log::StaticStruct();

    FInstancedStruct Instance(SAnimMontageNotify::StaticStruct());
    ASSERT_TRUE(Instance.IsValid());

    const FMarshalResult Result = ReadInto(Instance,
        R"({"Notify":{"StructType":"SAnimNotify_Log","Data":{"Mesage":"typo"}}})");
    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("Notify.Data.Mesage"), Constants::kIndexNone);
}

TEST(AgentToolMarshal, ADelegateIsRefusedAsNotSettable)
{
    FProperty* Property = SRigidBodyComponent::StaticStruct()->GetProperty(FName("OnWake"));
    ASSERT_NE(Property, nullptr);

    const FMarshalResult Result = ValidatePropertyValue(FJsonValue::MakeObject(), Property, "OnWake");
    ASSERT_FALSE(Result.IsValid());
    EXPECT_NE(Result.Error.Find("delegate"), Constants::kIndexNone);
}

// A model reads every byte of a result, so what it could assume is left out and floats print as the float they are.
TEST(AgentToolMarshal, CompactResultDropsEmptyValuesAndFloatNoise)
{
    FJsonValue Result;
    ASSERT_TRUE(FJsonValue::Parse(R"({"Name":"Sun","Parent":"","bRoot":false,"bLit":true,"Tags":[],"Count":0,
                                     "Inner":{"Note":"","Value":1},"Rows":[{"Id":"a","Prefab":""},{"Id":""}]})", Result));
    Result.Set("Intensity", FJsonValue(static_cast<double>(0.96f)));

    Agent::CompactResult(nullptr, Result);

    EXPECT_EQ(FString(Result["Name"].AsString()), FString("Sun"));
    EXPECT_TRUE(Result["bLit"].AsBool());
    EXPECT_EQ(Result["Count"].AsInt32(-1), 0) << "zero is a real value, not an empty one";
    for (const char* Gone : { "Parent", "bRoot", "Tags" })
    {
        EXPECT_FALSE(Result.Contains(FStringView(Gone))) << Gone;
    }
    EXPECT_FALSE(Result["Inner"].Contains("Note"));
    ASSERT_EQ(Result["Rows"].Num(), 2) << "array elements keep their positions";
    EXPECT_FALSE(Result["Rows"][0].Contains("Prefab"));
    EXPECT_TRUE(Result["Rows"][1].IsObject());
    EXPECT_NE(Result.ToString().Find("\"Intensity\":0.96"), Constants::kIndexNone) << Result.ToString();
}
