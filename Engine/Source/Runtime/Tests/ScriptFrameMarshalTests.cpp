#include <gtest/gtest.h>

#include "Containers/Name.h"
#include "Core/Math/Math.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectArray.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectBase.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/SoftObjectPtr.h"
#include "Assets/AssetTypes/Animation/AnimationGraph/AnimationGraph.h"
#include "Core/Object/ScriptClass.h"
#include "Containers/ContainerOps.h"
#include "Containers/Vector.h"
#include "Core/Templates/Optional.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Serialization/NetArchive.h"
#include "Networking/NetSession.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/OptionalProperty.h"
#include "Paths/Paths.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Scripting/ScriptCallback.h"
#include "Scripting/ScriptFunctionMint.h"
#include "Scripting/ScriptStruct.h"
#include "Scripting/ScriptableObject.h"
#include "Scripting/ScriptableTest.h"
#include "Assets/AssetTypes/Curve/CurveAsset.h"
#include "Assets/AssetTypes/Curve/Gradient.h"
#include "HierarchicalTags/HierarchicalTag.h"
#include "Scripting/InteropTestLibrary.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/SplineComponent.h"
#include "Scripting/DotNet/ExportSignature.h"
#include "Core/Delegates/ScriptDelegate.h"
#include "Core/Object/InstancedStruct.h"
#include "Scripting/ScriptDelegateTestTypes.h"
#include "ScriptTestUtil.h"
#include "SaveGame/SaveGameEvents.h"
#include "World/ECS/EventQueue.h"
#include "World/Entity/Components/BuoyancyComponent.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/World.h"
#include "World/Subsystems/SpawnSubsystem.h"
#include "World/Subsystems/TweenManager.h"
#include "World/Subsystems/TimerManager.h"
#include "World/Subsystems/TimerSubsystem.h"

using namespace Lumina;

// Drives the managed FrameMarshal against a real minted frame, where slot and mirror widths have to agree.
namespace
{
    using FReadVector3Fn   = int32(*)(void*, const void*, float*);
    using FWriteVector3Fn  = int32(*)(void*, const void*, float, float, float);
    using FReadByteEnumFn  = int32(*)(void*, const void*);
    using FWriteByteEnumFn = int32(*)(void*, const void*, int32);
    using FReadEntityFn    = int32(*)(void*, const void*, uint32*);
    using FBindMismatchFn  = int32(*)(const void*);
    using FMakeTargetFn    = void*(*)();
    using FFreeTargetFn    = void(*)(void*);
    using FDirectionFn     = uint32(*)(int32);
    using FInvokeFn        = void(*)(void*, const void*, void*);
    using FReadOptionalFn  = int32(*)(void*, const void*, float*);
    using FWriteOptionalFn = int32(*)(void*, const void*, int32, float);
    using FReadVectorFn    = int32(*)(void*, const void*, float*);
    using FAppendVectorFn  = int32(*)(void*, const void*, float);
    using FBindMapFn       = int32(*)(const void*);
    using FResolveKindFn   = int32(*)(int32*);
    using FDescribedFn     = int32(*)(uint8*);
    using FVecIntsFn       = int32(*)(int32, int32*, int32*, int32*);
    using FStringBindFn    = int32(*)(int32, int32*, int32*, int32*);
    using FVecEntitiesFn   = int32(*)(int32, uint32*);
    using FVecStructsFn    = int32(*)(int32, float*);
    using FHandleRoundTripFn = uint64(*)(uint64);
    using FObjectArrayFn     = int32(*)(int32, int32*);
    using FClassHandleFn     = int32(*)();
    using FStrongReturnFn    = int32(*)(int64*);
    using FBindCallbackFn  = uint64(*)();
    using FCallbackResFn   = uint64(*)(int32*);
    using FBindWrapperFn   = void*(*)(void*);
    using FProbeWrapperFn  = int32(*)(void*, int32*);
    using FFreeWrapperFn   = void(*)(void*);
    using FHasInvokerFn    = int32(*)(int32);
    using FSoftPathElementFn = int32(*)(void*, int32*);
    using FSlotMarshalFn     = int32(*)(void*, void*, int32*, int32*);
    using FOptionalSlotFn    = int32(*)(void*, const void*, float, float*);
    using FCacheClearFn      = int32(*)(const void*, const void*, int32*);
    using FKindsAgreeFn      = int32(*)();
    using FOpaqueArgFn       = float(*)(void*);
    using FSignatureCheckFn  = int32(*)(int32*);
    using FSlotViewFn        = int32(*)(const void*, void*, int32);
    using FMapRoundTripFn    = int32(*)(void*);
    using FOptRoundTripFn    = int32(*)(void*);
    using FContinuationFn    = int32(*)(int32*, int32*);
    using FPendingAwaitFn    = int32(*)(int32*);
    using FAsyncStateFn      = int32(*)(uint64, int32);
    using FAsyncGateFn       = int32(*)();

    Scripting::FScriptExportField ParamField(const char* Name, EPropertyTypeFlags Kind, EPropertyFlags Direction)
    {
        Scripting::FScriptExportField Field;
        Field.Name = FName(Name);
        Field.Type = MakeShared<Scripting::FScriptExportType>();
        Field.Type->Kind = Kind;
        Field.Flags = (uint32)Direction;
        return Field;
    }

    Scripting::FScriptExportField EntityField(const char* Name)
    {
        return ScriptTest::ScalarField(Name, EPropertyTypeFlags::Entity);
    }

    Scripting::FScriptExportField ByteEnumField(const char* Name, const char* EnumName)
    {
        Scripting::FScriptExportField Field;
        Field.Name = FName(Name);
        Field.Type = MakeShared<Scripting::FScriptExportType>();
        Field.Type->Kind = EPropertyTypeFlags::Enum;
        Field.Type->EnumName = FName(EnumName);
        Field.Type->EnumUnderlying = EPropertyTypeFlags::UInt8;
        ScriptTest::PublishEnum(EnumName, EPropertyTypeFlags::UInt8,
            { {FName("Zero"), 0}, {FName("One"), 1}, {FName("Two"), 2}, {FName("Highest"), 255} });
        return Field;
    }

    Scripting::FScriptExportField VectorField(const char* Name, EPropertyTypeFlags Element)
    {
        Scripting::FScriptExportField Field;
        Field.Name = FName(Name);
        Field.Type = MakeShared<Scripting::FScriptExportType>();
        Field.Type->Kind = EPropertyTypeFlags::Vector;
        Field.Type->ElementType = MakeShared<Scripting::FScriptExportType>();
        Field.Type->ElementType->Kind = Element;
        return Field;
    }

    Scripting::FScriptExportField OptionalField(const char* Name, EPropertyTypeFlags Payload)
    {
        Scripting::FScriptExportField Field;
        Field.Name = FName(Name);
        Field.Type = MakeShared<Scripting::FScriptExportType>();
        Field.Type->Kind = EPropertyTypeFlags::Optional;
        Field.Type->ElementType = MakeShared<Scripting::FScriptExportType>();
        Field.Type->ElementType->Kind = Payload;
        return Field;
    }

    Scripting::FScriptExportField NativeStructField(const char* Name, const char* NativeType)
    {
        Scripting::FScriptExportField Field;
        Field.Name = FName(Name);
        Field.Type = MakeShared<Scripting::FScriptExportType>();
        Field.Type->Kind = EPropertyTypeFlags::Struct;
        Field.Type->NativeName = FName(NativeType);
        return Field;
    }

    void NoOpThunk(const FFunction&, void*, void*)
    {
    }

    FFunction* MintFrame(const char* ClassName, const Scripting::FScriptExportSchema& ParamSchema,
        const char* FunctionName = "Marshal", int32 ReturnIndex = -1)
    {
        static const bool bReflectionReady = [] { RegisterPendingTypes(); return true; }();
        (void)bReflectionReady;

        CScriptClass* Class = FScriptableRegistry::Mint(ClassName, "CScriptableTest");
        if (Class == nullptr)
        {
            return nullptr;
        }

        Scripting::FScriptExportSchema Properties;
        Properties.Fields.Add(ScriptTest::ScalarField("Anchor", EPropertyTypeFlags::Int32));
        Scripting::AppendScriptPropertiesToClass(Class, Properties);

        CScriptStruct* Record = Cast<CScriptStruct>(Class->LayoutRecord.Get());
        if (Record == nullptr)
        {
            return nullptr;
        }

        FFunction* Function = Scripting::MintScriptFunction(*Class, *Record, FName(FunctionName),
            ParamSchema, ReturnIndex, &NoOpThunk);

        Class->Link();
        Class->GetDefaultObject();
        return Function;
    }
}

class FFrameMarshalTest : public ::testing::Test
{
public:

    static void SetUpTestSuite()
    {
        Paths::InitializePaths();
        DotNet::Initialize();
    }

    static void TearDownTestSuite()
    {
        if (DotNet::IsInitialized())
        {
            DotNet::Shutdown();
        }
    }

    void SetUp() override
    {
        if (!DotNet::IsInitialized())
        {
            GTEST_SKIP() << "the managed host did not start in this process";
        }
    }
};

TEST_F(FFrameMarshalTest, AStructMirrorIsReadFromItsFrameSlot)
{
    auto* Read = (FReadVector3Fn)DotNet::ResolveManagedExport("Test_FrameReadVector3");
    ASSERT_NE(Read, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(NativeStructField("Where", "FVector3"));

    FFunction* Function = MintFrame("FrameMarshal_ReadVector", Params);
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];

    FFunctionFrame Frame(*Function);
    *Slot->GetValuePtr<FVector3>(Frame.GetMemory()) = FVector3(1.0f, 2.0f, 3.0f);

    float Managed[3] = {0.0f, 0.0f, 0.0f};
    ASSERT_EQ(Read(Frame.GetMemory(), Slot, Managed), 1) << "the mirror was refused by the binder";

    EXPECT_FLOAT_EQ(Managed[0], 1.0f);
    EXPECT_FLOAT_EQ(Managed[1], 2.0f);
    EXPECT_FLOAT_EQ(Managed[2], 3.0f);
}

TEST_F(FFrameMarshalTest, AStructMirrorIsWrittenBackIntoItsFrameSlot)
{
    auto* Write = (FWriteVector3Fn)DotNet::ResolveManagedExport("Test_FrameWriteVector3");
    ASSERT_NE(Write, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(NativeStructField("Where", "FVector3"));

    FFunction* Function = MintFrame("FrameMarshal_WriteVector", Params);
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];

    FFunctionFrame Frame(*Function);
    ASSERT_EQ(Write(Frame.GetMemory(), Slot, 4.0f, 5.0f, 6.0f), 1);

    const FVector3& Value = *Slot->GetValuePtr<FVector3>(Frame.GetMemory());
    EXPECT_FLOAT_EQ(Value.x, 4.0f);
    EXPECT_FLOAT_EQ(Value.y, 5.0f);
    EXPECT_FLOAT_EQ(Value.z, 6.0f);
}

TEST_F(FFrameMarshalTest, AByteEnumIsReadAtItsOwnWidth)
{
    auto* Read = (FReadByteEnumFn)DotNet::ResolveManagedExport("Test_FrameReadByteEnum");
    ASSERT_NE(Read, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ByteEnumField("Channel", "FrameMarshal_Channel"));
    Params.Fields.Add(ScriptTest::ScalarField("After", EPropertyTypeFlags::UInt8));

    FFunction* Function = MintFrame("FrameMarshal_ReadEnum", Params);
    ASSERT_NE(Function, nullptr);

    FProperty* Channel = Function->GetParams()[0];
    FProperty* After   = Function->GetParams()[1];

    ASSERT_EQ(After->Offset, Channel->Offset + 1u) << "the neighbour has to abut the enum to be a witness";

    FFunctionFrame Frame(*Function);
    *Channel->GetValuePtr<uint8>(Frame.GetMemory()) = 2;
    *After->GetValuePtr<uint8>(Frame.GetMemory()) = 0xFFu;

    EXPECT_EQ(Read(Frame.GetMemory(), Channel), 2) << "the read took in the neighbouring byte";
}

// A four-byte write into a one-byte slot lands on whatever follows, which is the whole point of this one.
TEST_F(FFrameMarshalTest, AByteEnumWriteStaysInsideItsSlot)
{
    auto* Write = (FWriteByteEnumFn)DotNet::ResolveManagedExport("Test_FrameWriteByteEnum");
    ASSERT_NE(Write, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ByteEnumField("Channel", "FrameMarshal_WriteChannel"));
    Params.Fields.Add(ScriptTest::ScalarField("After", EPropertyTypeFlags::UInt8));

    FFunction* Function = MintFrame("FrameMarshal_WriteEnum", Params);
    ASSERT_NE(Function, nullptr);

    FProperty* Channel = Function->GetParams()[0];
    FProperty* After   = Function->GetParams()[1];

    ASSERT_EQ(After->Offset, Channel->Offset + 1u) << "the neighbour has to abut the enum to be a witness";

    FFunctionFrame Frame(*Function);
    *After->GetValuePtr<uint8>(Frame.GetMemory()) = 0xABu;

    ASSERT_EQ(Write(Frame.GetMemory(), Channel, 255), 1);

    EXPECT_EQ(*Channel->GetValuePtr<uint8>(Frame.GetMemory()), 255u);
    EXPECT_EQ(*After->GetValuePtr<uint8>(Frame.GetMemory()), 0xABu) << "the write reached past its slot";
}

TEST_F(FFrameMarshalTest, AnEntityHandleCrossesAsItsPackedId)
{
    auto* Read = (FReadEntityFn)DotNet::ResolveManagedExport("Test_FrameReadEntity");
    ASSERT_NE(Read, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(EntityField("Who"));

    FFunction* Function = MintFrame("FrameMarshal_ReadEntity", Params);
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];

    FFunctionFrame Frame(*Function);
    *Slot->GetValuePtr<uint32>(Frame.GetMemory()) = 0x00123456u;

    uint32 Managed = 0;
    ASSERT_EQ(Read(Frame.GetMemory(), Slot, &Managed), 1);
    EXPECT_EQ(Managed, 0x00123456u);
}

TEST_F(FFrameMarshalTest, ASlotTooNarrowForItsMirrorIsRefused)
{
    auto* Bind = (FBindMismatchFn)DotNet::ResolveManagedExport("Test_FrameBindMismatchedWidth");
    ASSERT_NE(Bind, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ScriptTest::ScalarField("NotAVector", EPropertyTypeFlags::Float));

    FFunction* Function = MintFrame("FrameMarshal_Mismatch", Params);
    ASSERT_NE(Function, nullptr);

    EXPECT_EQ(Bind(Function->GetParams()[0]), 0) << "a 4-byte slot accepted a 12-byte mirror";
}

// Both sides look a reflected function up by name, so an overload is refused where it is declared.
TEST_F(FFrameMarshalTest, AnOverloadedScriptFunctionIsRefusedWhereItIsDeclared)
{
    auto* Described = (FDescribedFn)DotNet::ResolveManagedExport("Test_DescribedFunctionCount");
    ASSERT_NE(Described, nullptr);

    uint8 bAmbiguousDescribed = 1;
    const int32 Count = Described(&bAmbiguousDescribed);

    EXPECT_EQ(bAmbiguousDescribed, 0) << "an overloaded name was described and would mint twice";
    EXPECT_EQ(Count, 1) << "the distinctly named function should still be described";
}

// An override shares its parent's storage, so the subclass schema must not add a second copy of the property.
TEST_F(FFrameMarshalTest, AnOverriddenPropertyStaysInItsParentsSchema)
{
    using FCountsFn = void(*)(int32*, int32*, int32*, int32*);
    auto* Counts = (FCountsFn)DotNet::ResolveManagedExport("Test_OverriddenPropertySchemaCounts");
    ASSERT_NE(Counts, nullptr);

    int32 Override = -1, Own = -1, Inherited = -1, AbstractOverride = -1;
    Counts(&Override, &Own, &Inherited, &AbstractOverride);

    EXPECT_EQ(Override, 0) << "an override of a stored property was minted again on the subclass";
    EXPECT_EQ(Own, 1) << "the subclass's own property should still be minted";
    EXPECT_EQ(Inherited, 0) << "an inherited property belongs to the parent's minted class";
    EXPECT_EQ(AbstractOverride, 1) << "an abstract property has no storage, so its override must be minted";
}

TEST_F(FFrameMarshalTest, AParameterCarriesItsDirectionOntoTheMintedProperty)
{
    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ParamField("In", EPropertyTypeFlags::Int32, EPropertyFlags::None));
    Params.Fields.Add(ParamField("Out", EPropertyTypeFlags::Int32, EPropertyFlags::OutParam));
    Params.Fields.Add(ParamField("Both", EPropertyTypeFlags::Int32,
        EPropertyFlags::OutParam | EPropertyFlags::RefParam));

    FFunction* Function = MintFrame("FrameMarshal_Direction", Params);
    ASSERT_NE(Function, nullptr);

    const TSpan<FProperty* const> All = Function->GetParams();
    ASSERT_EQ(All.Num(), 3);

    EXPECT_FALSE(All[0]->IsOutParam());
    EXPECT_TRUE(All[1]->IsOutParam());
    EXPECT_FALSE(All[1]->IsRefParam()) << "an out parameter does not carry its incoming value";
    EXPECT_TRUE(All[2]->IsOutParam());
    EXPECT_TRUE(All[2]->IsRefParam());
}

// Pins out, ref and in against what the C# compiler emits rather than what this layer assumes.
TEST_F(FFrameMarshalTest, ManagedParameterDirectionsAreClassifiedFromTheSignature)
{
    auto* Direction = (FDirectionFn)DotNet::ResolveManagedExport("Test_ParameterDirection");
    ASSERT_NE(Direction, nullptr);

    const uint32 Out = (uint32)EPropertyFlags::OutParam;
    const uint32 Ref = (uint32)(EPropertyFlags::OutParam | EPropertyFlags::RefParam);

    EXPECT_EQ(Direction(0), 0u) << "a plain parameter is an input";
    EXPECT_EQ(Direction(1), Out);
    EXPECT_EQ(Direction(2), Ref);
    EXPECT_EQ(Direction(3), 0u) << "C# in is by-ref but read-only";
}

TEST_F(FFrameMarshalTest, AnOutParameterComesBackThroughTheFrame)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(Invoke, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ParamField("In", EPropertyTypeFlags::Int32, EPropertyFlags::None));
    Params.Fields.Add(ParamField("Out", EPropertyTypeFlags::Int32, EPropertyFlags::OutParam));

    FFunction* Function = MintFrame("FrameMarshal_Out", Params, "MarshalOut");
    ASSERT_NE(Function, nullptr);

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    FFunctionFrame Frame(*Function);
    Frame.At<int32>(0) = 21;
    Frame.At<int32>(1) = 0;

    Invoke(Target, Function, Frame.GetMemory());

    EXPECT_EQ(Frame.At<int32>(1), 42) << "the out argument was not written back into the frame";

    FreeTarget(Target);
}

TEST_F(FFrameMarshalTest, ARefParameterIsReadInAndWrittenBack)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(Invoke, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ParamField("Value", EPropertyTypeFlags::Int32,
        EPropertyFlags::OutParam | EPropertyFlags::RefParam));

    FFunction* Function = MintFrame("FrameMarshal_Ref", Params, "MarshalRef");
    ASSERT_NE(Function, nullptr);

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    FFunctionFrame Frame(*Function);
    Frame.At<int32>(0) = 10;

    Invoke(Target, Function, Frame.GetMemory());

    EXPECT_EQ(Frame.At<int32>(0), 15) << "a ref argument has to carry its incoming value in and the new one out";

    FreeTarget(Target);
}

// A reflected TOptional<float>, whose ops the Reflector baked, is the only real optional slot to bind against.
namespace
{
    FFunction* FindOptionalEcho()
    {
        static const bool bReflectionReady = [] { RegisterPendingTypes(); return true; }();
        (void)bReflectionReady;

        return CScriptableTest::StaticClass()->FindFunction(FName("OnEchoOptional"));
    }
}

TEST_F(FFrameMarshalTest, AnEngagedOptionalCrossesAsItsPayload)
{
    auto* Read = (FReadOptionalFn)DotNet::ResolveManagedExport("Test_FrameReadOptional");
    ASSERT_NE(Read, nullptr);

    FFunction* Function = FindOptionalEcho();
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];
    ASSERT_EQ(Slot->GetType(), EPropertyTypeFlags::Optional);

    FFunctionFrame Frame(*Function);
    Frame.At<TOptional<float>>(0) = 7.5f;

    float Payload = 0.0f;
    EXPECT_EQ(Read(Frame.GetMemory(), Slot, &Payload), 1);
    EXPECT_FLOAT_EQ(Payload, 7.5f);
}

TEST_F(FFrameMarshalTest, AnUnsetOptionalCrossesAsNull)
{
    auto* Read = (FReadOptionalFn)DotNet::ResolveManagedExport("Test_FrameReadOptional");
    ASSERT_NE(Read, nullptr);

    FFunction* Function = FindOptionalEcho();
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];

    FFunctionFrame Frame(*Function);
    Frame.At<TOptional<float>>(0).Reset();

    float Payload = -1.0f;
    EXPECT_EQ(Read(Frame.GetMemory(), Slot, &Payload), 0);
    EXPECT_FLOAT_EQ(Payload, -1.0f) << "nothing should have been written for an unset optional";
}

TEST_F(FFrameMarshalTest, WritingAnOptionalEngagesTheFrameSlot)
{
    auto* Write = (FWriteOptionalFn)DotNet::ResolveManagedExport("Test_FrameWriteOptional");
    ASSERT_NE(Write, nullptr);

    FFunction* Function = FindOptionalEcho();
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];

    FFunctionFrame Frame(*Function);
    Frame.At<TOptional<float>>(0).Reset();

    ASSERT_EQ(Write(Frame.GetMemory(), Slot, 1, 3.25f), 1);

    EXPECT_TRUE(Frame.At<TOptional<float>>(0).IsSet());
    EXPECT_FLOAT_EQ(Frame.At<TOptional<float>>(0).GetValue(), 3.25f);
}

TEST_F(FFrameMarshalTest, WritingANullOptionalResetsTheFrameSlot)
{
    auto* Write = (FWriteOptionalFn)DotNet::ResolveManagedExport("Test_FrameWriteOptional");
    ASSERT_NE(Write, nullptr);

    FFunction* Function = FindOptionalEcho();
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];

    FFunctionFrame Frame(*Function);
    Frame.At<TOptional<float>>(0) = 11.0f;

    ASSERT_EQ(Write(Frame.GetMemory(), Slot, 0, 0.0f), 1);

    EXPECT_FALSE(Frame.At<TOptional<float>>(0).IsSet());
}

TEST_F(FFrameMarshalTest, AnOptionalRoundTripsThroughTheDispatcher)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(Invoke, nullptr);

    FFunction* Function = FindOptionalEcho();
    ASSERT_NE(Function, nullptr);
    ASSERT_TRUE(Function->HasReturn());

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    {
        FFunctionFrame Frame(*Function);
        Frame.At<TOptional<float>>(0) = 4.0f;

        Invoke(Target, Function, Frame.GetMemory());

        ASSERT_TRUE(Frame.Return<TOptional<float>>().IsSet());
        EXPECT_FLOAT_EQ(Frame.Return<TOptional<float>>().GetValue(), 8.0f);
    }

    {
        FFunctionFrame Frame(*Function);
        Frame.At<TOptional<float>>(0).Reset();
        Frame.Return<TOptional<float>>() = 99.0f;

        Invoke(Target, Function, Frame.GetMemory());

        EXPECT_FALSE(Frame.Return<TOptional<float>>().IsSet()) << "a null return has to reset the slot";
    }

    FreeTarget(Target);
}

// A reflected TVector<float>, so the frame slot is a real vector the view can alias through its ops table.
namespace
{
    FFunction* FindVectorAppend()
    {
        static const bool bReflectionReady = [] { RegisterPendingTypes(); return true; }();
        (void)bReflectionReady;

        return CScriptableTest::StaticClass()->FindFunction(FName("OnAppendSum"));
    }
}

TEST_F(FFrameMarshalTest, AContainerSlotIsReadThroughAViewOverTheFramesStorage)
{
    auto* Read = (FReadVectorFn)DotNet::ResolveManagedExport("Test_FrameReadVectorCount");
    ASSERT_NE(Read, nullptr);

    FFunction* Function = FindVectorAppend();
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];
    ASSERT_EQ(Slot->GetType(), EPropertyTypeFlags::Vector);

    FFunctionFrame Frame(*Function);
    TVector<float>& Values = Frame.At<TVector<float>>(0);
    Values.Add(1.0f);
    Values.Add(2.0f);
    Values.Add(4.0f);

    float Sum = 0.0f;
    EXPECT_EQ(Read(Frame.GetMemory(), Slot, &Sum), 3) << "the view did not see the frame's elements";
    EXPECT_FLOAT_EQ(Sum, 7.0f);
}

TEST_F(FFrameMarshalTest, AppendingThroughTheViewGrowsTheFramesContainer)
{
    auto* Append = (FAppendVectorFn)DotNet::ResolveManagedExport("Test_FrameAppendToVector");
    ASSERT_NE(Append, nullptr);

    FFunction* Function = FindVectorAppend();
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];

    FFunctionFrame Frame(*Function);
    TVector<float>& Values = Frame.At<TVector<float>>(0);
    Values.Add(9.0f);

    ASSERT_EQ(Append(Frame.GetMemory(), Slot, 5.5f), 1);

    ASSERT_EQ(Values.Num(), 2) << "the append went somewhere other than the frame's own vector";
    EXPECT_FLOAT_EQ(Values[0], 9.0f);
    EXPECT_FLOAT_EQ(Values[1], 5.5f);
}

// The two ops tables are not interchangeable, so the kind check has to refuse rather than reinterpret.
TEST_F(FFrameMarshalTest, AMapViewIsRefusedOnAVectorSlot)
{
    auto* Bind = (FBindMapFn)DotNet::ResolveManagedExport("Test_FrameBindMapOverVector");
    ASSERT_NE(Bind, nullptr);

    FFunction* Function = FindVectorAppend();
    ASSERT_NE(Function, nullptr);

    EXPECT_EQ(Bind(Function->GetParams()[0]), 0);
}

TEST_F(FFrameMarshalTest, AContainerRoundTripsThroughTheDispatcher)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(Invoke, nullptr);

    FFunction* Function = FindVectorAppend();
    ASSERT_NE(Function, nullptr);

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    FFunctionFrame Frame(*Function);
    TVector<float>& Values = Frame.At<TVector<float>>(0);
    Values.Add(1.0f);
    Values.Add(2.0f);
    Values.Add(3.0f);

    Invoke(Target, Function, Frame.GetMemory());

    ASSERT_EQ(Values.Num(), 4) << "the callee's append did not reach the caller's vector";
    EXPECT_FLOAT_EQ(Values[3], 6.0f);

    FreeTarget(Target);
}

// A script-minted array keeps its elements in a byte vector, so the view reads its length from the ops table.
TEST_F(FFrameMarshalTest, AScriptMintedArrayIsReadThroughTheSameView)
{
    auto* Read = (FReadVectorFn)DotNet::ResolveManagedExport("Test_FrameReadVectorCount");
    auto* Append = (FAppendVectorFn)DotNet::ResolveManagedExport("Test_FrameAppendToVector");
    ASSERT_NE(Read, nullptr);
    ASSERT_NE(Append, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(VectorField("Values", EPropertyTypeFlags::Float));

    FFunction* Function = MintFrame("FrameMarshal_ScriptArray", Params);
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];
    ASSERT_EQ(Slot->GetType(), EPropertyTypeFlags::Vector);

    const FVectorOps* Ops = static_cast<FArrayProperty*>(Slot)->GetOps();
    ASSERT_NE(Ops, nullptr);

    FFunctionFrame Frame(*Function);
    void* Vector = Slot->GetValuePtr<void>(Frame.GetMemory());

    for (float Value : {2.0f, 3.0f, 5.0f})
    {
        Ops->Add(Vector, &Value);
    }
    ASSERT_EQ(Ops->Num(Vector), 3);

    float Sum = 0.0f;
    EXPECT_EQ(Read(Frame.GetMemory(), Slot, &Sum), 3) << "the view mis-read the script array's length";
    EXPECT_FLOAT_EQ(Sum, 10.0f);

    ASSERT_EQ(Append(Frame.GetMemory(), Slot, 7.0f), 1);
    EXPECT_EQ(Ops->Num(Vector), 4);
}

// A script-declared optional has no C++ TOptional<T> to take ops from, so the mint synthesizes them.
TEST_F(FFrameMarshalTest, AScriptMintedOptionalBindsAsANullable)
{
    auto* Read = (FReadOptionalFn)DotNet::ResolveManagedExport("Test_FrameReadOptional");
    auto* Write = (FWriteOptionalFn)DotNet::ResolveManagedExport("Test_FrameWriteOptional");
    ASSERT_NE(Read, nullptr);
    ASSERT_NE(Write, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(OptionalField("Maybe", EPropertyTypeFlags::Float));

    FFunction* Function = MintFrame("FrameMarshal_ScriptOptional", Params);
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];
    ASSERT_EQ(Slot->GetType(), EPropertyTypeFlags::Optional);

    FOptionalProperty* Optional = static_cast<FOptionalProperty*>(Slot);
    ASSERT_NE(Optional->GetInternalProperty(), nullptr);
    EXPECT_EQ(Optional->GetInternalProperty()->GetElementSize(), sizeof(float));

    FFunctionFrame Frame(*Function);
    void* Member = Slot->GetValuePtr<void>(Frame.GetMemory());

    float Payload = -1.0f;
    EXPECT_EQ(Read(Frame.GetMemory(), Slot, &Payload), 0) << "a fresh optional has to come up unset";

    const float Engaged = 7.5f;
    Optional->SetValue(Member, &Engaged);
    EXPECT_EQ(Read(Frame.GetMemory(), Slot, &Payload), 1);
    EXPECT_FLOAT_EQ(Payload, 7.5f);

    ASSERT_EQ(Write(Frame.GetMemory(), Slot, 1, 3.25f), 1);
    ASSERT_TRUE(Optional->IsSet(Member));
    EXPECT_FLOAT_EQ(*static_cast<const float*>(Optional->GetValue(Member)), 3.25f);

    ASSERT_EQ(Write(Frame.GetMemory(), Slot, 0, 0.0f), 1);
    EXPECT_FALSE(Optional->IsSet(Member)) << "a null nullable has to reset the script optional";
}

// FOptionalProperty's own serialize, copy and compare run on the synthesized ops, so they must hold up natively.
TEST_F(FFrameMarshalTest, AScriptMintedOptionalCopiesAndComparesThroughItsOps)
{
    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(OptionalField("A", EPropertyTypeFlags::Int32));
    Params.Fields.Add(OptionalField("B", EPropertyTypeFlags::Int32));

    FFunction* Function = MintFrame("FrameMarshal_ScriptOptionalOps", Params);
    ASSERT_NE(Function, nullptr);

    FOptionalProperty* First  = static_cast<FOptionalProperty*>(Function->GetParams()[0]);
    FOptionalProperty* Second = static_cast<FOptionalProperty*>(Function->GetParams()[1]);

    FFunctionFrame Frame(*Function);
    void* A = First->GetValuePtr<void>(Frame.GetMemory());
    void* B = Second->GetValuePtr<void>(Frame.GetMemory());

    EXPECT_TRUE(First->Identical(A, B)) << "two unset optionals are equal";

    const int32 Value = 41;
    First->SetValue(A, &Value);
    EXPECT_FALSE(First->Identical(A, B));

    First->CopyCompleteValue(B, A);
    ASSERT_TRUE(Second->IsSet(B));
    EXPECT_EQ(*static_cast<const int32*>(Second->GetValue(B)), 41);
    EXPECT_TRUE(First->Identical(A, B));

    First->Reset(A);
    EXPECT_FALSE(First->IsSet(A));
    EXPECT_TRUE(Second->IsSet(B)) << "the copy owns its own payload";
}

TEST_F(FFrameMarshalTest, ANullableResolvesToAnOptionalOverItsPayload)
{
    auto* Resolve = (FResolveKindFn)DotNet::ResolveManagedExport("Test_ResolveNullableKind");
    ASSERT_NE(Resolve, nullptr);

    int32 PayloadKind = -1;
    EXPECT_EQ(Resolve(&PayloadKind), (int32)EPropertyTypeFlags::Optional);
    EXPECT_EQ(PayloadKind, (int32)EPropertyTypeFlags::Float);
}

// A C# NetSerialize packs through the bit archive C++ uses, so what one peer writes the other reads back field for field.
TEST_F(FFrameMarshalTest, ACSharpNetArchiveReadsBackWhatItWrote)
{
    auto* Write = (int32(*)(void*))DotNet::ResolveManagedExport("Test_NetArchiveWrite");
    auto* Read  = (int32(*)(void*))DotNet::ResolveManagedExport("Test_NetArchiveRead");
    ASSERT_NE(Write, nullptr);
    ASSERT_NE(Read, nullptr);

    TVector<uint8> Bytes;
    FNetArchive Writer(Bytes);
    EXPECT_EQ(Write(&Writer), 0);
    EXPECT_LE(Bytes.Num(), 32) << "ranged and quantized fields should pack into a handful of bits each";

    FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
    const int32 Failures = Read(&Reader);
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;
}

// A script struct packs itself when it declares NetSerialize the way C++ does, and a near miss is not mistaken for one.
TEST_F(FFrameMarshalTest, AScriptStructsNetSerializeIsFoundByItsSignature)
{
    auto* Detect = (int32(*)())DotNet::ResolveManagedExport("Test_DetectNetSerialize");
    ASSERT_NE(Detect, nullptr);

    const int32 Failures = Detect();
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;
}

TEST_F(FFrameMarshalTest, EachScriptStructFormRegistersOnceWithOneHandle)
{
    auto* Compile = (int32(*)())DotNet::ResolveManagedExport("Test_CompileScriptStructForms");
    ASSERT_NE(Compile, nullptr);

    // Nibbles are root, extension, component; bits are native backed, registered once, handle shape, NativeName.
    int32 Failures = Compile();
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;
}

TEST_F(FFrameMarshalTest, APropertyMayTakeTheNameOfAHelperBesideIt)
{
    auto* Compile = (int32(*)())DotNet::ResolveManagedExport("Test_CompileScriptStructsNamedLikeHelpers");
    ASSERT_NE(Compile, nullptr);

    const int32 Failures = Compile();
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;
}

TEST_F(FFrameMarshalTest, SyncReplicatesAComponentFieldAndRefusesScriptOnlyOptions)
{
    auto* Compile = (int32(*)())DotNet::ResolveManagedExport("Test_CompileComponentSync");
    ASSERT_NE(Compile, nullptr);

    // Bits are Sync flag, unsynced flag, Change refused, plain struct refused, script kept, component Rate, unsynced Quantize and a wrong Change handler refused, and Quantize on a component's float kept and its int refused.
    const int32 Failures = Compile();
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;
}

TEST_F(FFrameMarshalTest, InstancedStructGetThrowsAndTryGetReportsAMismatch)
{
    auto* Run = (int32(*)(void*, float))DotNet::ResolveManagedExport("Test_InstancedStructGetTryGet");
    ASSERT_NE(Run, nullptr);

    RegisterPendingTypes();
    FInstancedStruct Instanced;
    CStruct* Opaque = FindObject<CStruct>(FName("SInteropOpaqueStruct"));
    ASSERT_NE(Opaque, nullptr);
    Instanced.InitializeAs(Opaque);

    // Bits are matching TryGet, mismatched TryGet, mismatched Get throwing, and an unbound slot.
    int32 Failures = Run(&Instanced, 4.5f);
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;
    EXPECT_FLOAT_EQ(static_cast<SInteropOpaqueStruct*>(Instanced.GetMutableMemory())->Value, 4.5f) << "a write through Get lands in place";
}

TEST_F(FFrameMarshalTest, ScriptsFindAndAddAssetExtensions)
{
    auto* Run = (int32(*)(void*, int32))DotNet::ResolveManagedExport("Test_AssetExtensionLookup");
    ASSERT_NE(Run, nullptr);

    RegisterPendingTypes();
    const TStrongObjectPtr<CDataTable> Asset(NewObject<CDataTable>(nullptr, NAME_None, FGuid::New(), OF_Transient));

    // Bits are an extension found too early, a base lookup missing the derived one, a duplicate add, and Get not throwing.
    const int32 Failures = Run(Asset.Get(), 12);
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;
    const SInteropTestDerivedExtension* Added = Asset->FindExtension<SInteropTestDerivedExtension>();
    ASSERT_NE(Added, nullptr);
    EXPECT_EQ(Added->Level, 12);
}

TEST_F(FFrameMarshalTest, AScriptMintedOptionalRoundTripsThroughTheDispatcher)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(Invoke, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(OptionalField("In", EPropertyTypeFlags::Float));
    Params.Fields.Add(OptionalField("ReturnValue", EPropertyTypeFlags::Float));

    FFunction* Function = MintFrame("FrameMarshal_ScriptOptionalCall", Params, "OnMaybeDouble", 1);
    ASSERT_NE(Function, nullptr);
    ASSERT_TRUE(Function->HasReturn());

    FOptionalProperty* In     = static_cast<FOptionalProperty*>(Function->GetParams()[0]);
    FOptionalProperty* Return = static_cast<FOptionalProperty*>(Function->GetReturnParam());

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    {
        FFunctionFrame Frame(*Function);
        const float Value = 2.0f;
        In->SetValue(In->GetValuePtr<void>(Frame.GetMemory()), &Value);

        Invoke(Target, Function, Frame.GetMemory());

        void* Slot = Return->GetValuePtr<void>(Frame.GetMemory());
        ASSERT_TRUE(Return->IsSet(Slot));
        EXPECT_FLOAT_EQ(*static_cast<const float*>(Return->GetValue(Slot)), 2.5f);
    }

    {
        FFunctionFrame Frame(*Function);
        const float Seed = 99.0f;
        Return->SetValue(Return->GetValuePtr<void>(Frame.GetMemory()), &Seed);

        Invoke(Target, Function, Frame.GetMemory());

        EXPECT_FALSE(Return->IsSet(Return->GetValuePtr<void>(Frame.GetMemory())))
            << "a null return has to reset the script optional";
    }

    FreeTarget(Target);
}

// The out container binding must hand back the whole vector, whatever its element.
TEST_F(FFrameMarshalTest, AReflectedOutContainerCrossesAsAnArray)
{
    auto* Ints = (FVecIntsFn)DotNet::ResolveManagedExport("Test_VectorBindingInts");
    ASSERT_NE(Ints, nullptr);

    int32 First = -1;
    int32 Last = -1;
    int32 Calls = 0;
    EXPECT_EQ(Ints(8, &First, &Last, &Calls), 8);
    EXPECT_EQ(First, 0);
    EXPECT_EQ(Last, 7);
    EXPECT_EQ(Calls, 1) << "a result that fits the scratch buffer should cost one crossing";

    EXPECT_EQ(Ints(0, &First, &Last, &Calls), 0) << "an empty container is an empty array, not a null one";
}

// Past the stack scratch the thunk stashes the whole result, so a query with side effects still runs once.
TEST_F(FFrameMarshalTest, AnOutContainerLargerThanTheScratchBufferStillArrivesWhole)
{
    auto* Ints = (FVecIntsFn)DotNet::ResolveManagedExport("Test_VectorBindingInts");
    ASSERT_NE(Ints, nullptr);

    // The scratch holds 1024 bytes, so this overflows it for a 4-byte element.
    const int32 Count = 900;
    int32 First = -1;
    int32 Last = -1;
    int32 Calls = 0;
    EXPECT_EQ(Ints(Count, &First, &Last, &Calls), Count);
    EXPECT_EQ(First, 0);
    EXPECT_EQ(Last, Count - 1);
    EXPECT_EQ(Calls, 1) << "an overflow copies the stashed result rather than running the query again";
}

// A string return sizes into stack scratch first, so an ordinary name costs one crossing rather than two.
TEST_F(FFrameMarshalTest, AStringReturnThatFitsTheScratchBufferCostsOneCrossing)
{
    auto* Bind = (FStringBindFn)DotNet::ResolveManagedExport("Test_StringBinding");
    ASSERT_NE(Bind, nullptr);

    int32 Calls = 0;
    int32 First = -1;
    int32 Last = -1;
    const int32 Length = 32;
    EXPECT_EQ(Bind(Length, &Calls, &First, &Last), Length);
    EXPECT_EQ(Calls, 1) << "a string that fits the scratch buffer should cost one crossing";
    EXPECT_EQ(First, 'a');
    EXPECT_EQ(Last, 'a' + ((Length - 1) % 26));
}

// Past the scratch the thunk stashes the whole string, so the call still costs one run of the function.
TEST_F(FFrameMarshalTest, AStringReturnLargerThanTheScratchBufferStillArrivesWhole)
{
    auto* Bind = (FStringBindFn)DotNet::ResolveManagedExport("Test_StringBinding");
    ASSERT_NE(Bind, nullptr);

    int32 Calls = 0;
    int32 First = -1;
    int32 Last = -1;
    const int32 Length = 900;
    EXPECT_EQ(Bind(Length, &Calls, &First, &Last), Length);
    EXPECT_EQ(Calls, 1) << "an overflow copies the stashed string rather than running the function again";
    EXPECT_EQ(First, 'a');
    EXPECT_EQ(Last, 'a' + ((Length - 1) % 26));
}

TEST_F(FFrameMarshalTest, AnOutContainerOfEntitiesKeepsItsPackedIds)
{
    auto* Entities = (FVecEntitiesFn)DotNet::ResolveManagedExport("Test_VectorBindingEntities");
    ASSERT_NE(Entities, nullptr);

    uint32 Last = 0;
    EXPECT_EQ(Entities(5, &Last), 5);
    EXPECT_EQ(Last, (uint32)ECS::FEntity::FromPacked(4));
}

// The element stride is the native struct's, not the managed handle's, so a wide element has to survive.
TEST_F(FFrameMarshalTest, AnOutContainerOfBlittableStructsKeepsItsStride)
{
    auto* Structs = (FVecStructsFn)DotNet::ResolveManagedExport("Test_VectorBindingStructs");
    ASSERT_NE(Structs, nullptr);

    float LastY = 0.0f;
    EXPECT_EQ(Structs(6, &LastY), 6);
    EXPECT_FLOAT_EQ(LastY, 10.0f);
}

// Every element of an out container of objects must arrive as the canonical managed instance, not a fresh wrapper.
TEST_F(FFrameMarshalTest, AnOutContainerOfObjectsRebuildsTheCanonicalWrapper)
{
    auto* Objects = (FObjectArrayFn)DotNet::ResolveManagedExport("Test_ObjectArrayBinding");
    ASSERT_NE(Objects, nullptr);

    int32 bIdentical = 0;
    EXPECT_EQ(Objects(5, &bIdentical), 5);
    EXPECT_EQ(bIdentical, 1) << "the same object must wrap to the same managed instance";

    EXPECT_EQ(Objects(0, &bIdentical), 0);
}

// The wrapper takes over the one reference a strong return carries, so the object neither dies early nor leaks.
TEST_F(FFrameMarshalTest, AStrongReturnLivesExactlyAsLongAsItsWrapper)
{
    auto* StrongReturn = (FStrongReturnFn)DotNet::ResolveManagedExport("Test_StrongReturnHandsItsReferenceOver");
    ASSERT_NE(StrongReturn, nullptr);

    int64 Packed = 0;
    ASSERT_EQ(StrongReturn(&Packed), 1) << "the object was gone before C# could hold it";

    Object::Internal::FlushPendingDestroys();
    EXPECT_EQ(FObjectHandle((int32)(uint32)Packed, (int32)(Packed >> 32)).Resolve(), nullptr) << "the handed reference was never released";
}

// Three fit the caller's stack buffer and three hundred overflow into the stash, and both have to hand every reference over.
TEST_F(FFrameMarshalTest, AStrongOutContainerHandsEachReferenceToItsWrapper)
{
    using FStrongRangeFn = int (*)(int, int64*, int64*);
    auto* StrongRange = (FStrongRangeFn)DotNet::ResolveManagedExport("Test_StrongRangeHandsItsReferencesOver");
    ASSERT_NE(StrongRange, nullptr);

    for (const int Count : { 3, 300 })
    {
        int64 First = 0;
        int64 Last = 0;
        ASSERT_EQ(StrongRange(Count, &First, &Last), Count) << "an object was gone before C# could hold it";

        Object::Internal::FlushPendingDestroys();
        EXPECT_EQ(FObjectHandle((int32)(uint32)First, (int32)(First >> 32)).Resolve(), nullptr) << "a handed reference was never released";
        EXPECT_EQ(FObjectHandle((int32)(uint32)Last, (int32)(Last >> 32)).Resolve(), nullptr) << "a handed reference was never released";
    }
}

TEST_F(FFrameMarshalTest, ListsOfObjectsEntitiesAndInstancedStructsEditInPlace)
{
    using FListElementsFn = int (*)(void*);
    auto* ListElements = (FListElementsFn)DotNet::ResolveManagedExport("Test_ListElements");
    ASSERT_NE(ListElements, nullptr);

    // The engine registers every type at startup, which this fixture leaves out.
    ASSERT_NE(SInteropTestRow::StaticStruct(), nullptr);
    ASSERT_NE(SInteropTestDerivedRow::StaticStruct(), nullptr);

    SInteropListStruct Lists;
    Lists.FixedNames = { FString("First"), FString("Second") };
    Lists.FixedStructs.EmplaceGetRef().Value = 1.0f;
    Lists.FixedStructs.EmplaceGetRef().Value = 2.0f;

    const int32 Failures = ListElements(&Lists);
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;

    ASSERT_EQ(Lists.Objects.Num(), 1);
    EXPECT_EQ(Lists.Objects[0].Get(), CInteropTestObject::StaticClass()->GetDefaultObject<CInteropTestObject>());
    ASSERT_EQ(Lists.Entities.Num(), 4);
    EXPECT_EQ((uint32)Lists.Entities[0], 3u);

    ASSERT_EQ(Lists.Rows.Num(), 3);
    EXPECT_EQ(Lists.Rows[0]->BaseValue, 7);
    EXPECT_EQ(Lists.Rows[1]->BaseValue, 5) << "adding a row copies it, so editing the first leaves the second alone";
    EXPECT_FALSE(Lists.Rows[2].IsValid());
}

// Three fit the caller's stack buffer and three hundred overflow it.
TEST_F(FFrameMarshalTest, ListsCrossAsArgumentsAndAsReturnValues)
{
    using FListCallsFn = int (*)(int);
    auto* ListCalls = (FListCallsFn)DotNet::ResolveManagedExport("Test_ListArgumentsAndReturns");
    ASSERT_NE(ListCalls, nullptr);

    for (const int Count : { 0, 3, 300 })
    {
        const int32 Failures = ListCalls(Count);
        EXPECT_EQ(Failures, 0) << Count << " elements, failure bits 0x" << std::hex << Failures;
    }
}

TEST_F(FFrameMarshalTest, PlainValuesCrossByReferenceBothWays)
{
    using FByReferenceFn = int (*)();
    auto* ByReference = (FByReferenceFn)DotNet::ResolveManagedExport("Test_ValuesCrossByReference");
    ASSERT_NE(ByReference, nullptr);

    const int32 Failures = ByReference();
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;
}

TEST_F(FFrameMarshalTest, CurvesGradientsSplinesCamerasAndTagsAnswerScripts)
{
    using FGameplayValuesFn = int (*)(void*, void*, void*, void*, uint32);
    auto* GameplayValues = (FGameplayValuesFn)DotNet::ResolveManagedExport("Test_GameplayValuesAnswerScripts");
    ASSERT_NE(GameplayValues, nullptr);

    SKeyedCurve Curve;
    SGradient Gradient;
    Gradient.Keys.Empty();
    SHierarchicalTagContainer Tags;

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ScriptValueWorld"), FGuid::New(), OF_Transient));
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<SSplineComponent>(Entity);
    Registry.Emplace<SCameraComponent>(Entity);

    const int32 Failures = GameplayValues(&Curve, &Gradient, &Tags, World.Get(), (uint32)Entity);
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;

    EXPECT_EQ(Curve.Keys.Num(), 2);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SSplineComponent>>(Entity).EvaluatePosition(1.0f).x, 10.0f);
    EXPECT_TRUE(Registry.Get<ECS::Read<SCameraComponent>>(Entity).IsOrthographic());
    ASSERT_EQ(Tags.Tags.Num(), 2);
    EXPECT_EQ(Tags.Tags[1].TagName, FName("InteropTest.Cold"));
}

TEST_F(FFrameMarshalTest, ScriptsFindChildrenAndDrawRandomNumbers)
{
    using FWorldHelpersFn = int (*)(void*);
    auto* WorldHelpers = (FWorldHelpersFn)DotNet::ResolveManagedExport("Test_WorldHelpersAnswerScripts");
    ASSERT_NE(WorldHelpers, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ScriptHelperWorld"), FGuid::New(), OF_Transient));
    const int32 Failures = WorldHelpers(World.Get());
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;

    const ECS::FEntity Root = World->GetEntityByName(FName("Root"));
    const ECS::FEntity Hand = World->FindChild(Root, FName("Hand"));
    ASSERT_NE(Hand, ECS::NullEntity);
    EXPECT_TRUE(World->FindChildWith<SCameraComponent>(Root) == Hand);
    EXPECT_TRUE(World->HasComponent<FTransientEntityTag>(Hand));
    World->SetEntityTransient(Hand, false);
    EXPECT_FALSE(World->HasComponent<FTransientEntityTag>(Hand));
}

// A class handle is a CClass pointer at offset zero, so a TSubclassOf argument crosses without a name.
TEST_F(FFrameMarshalTest, AClassHandleArgumentNamesTheSameClassNatively)
{
    auto* RoundTrip = (FClassHandleFn)DotNet::ResolveManagedExport("Test_ClassHandleRoundTrip");
    ASSERT_NE(RoundTrip, nullptr);

    EXPECT_EQ(RoundTrip(), 1);
}

// A handle wider than the managed int width must not be truncated on the way out or back.
TEST_F(FFrameMarshalTest, AHandleStructCrossesBothWaysWithoutLosingItsHighBits)
{
    auto* RoundTrip = (FHandleRoundTripFn)DotNet::ResolveManagedExport("Test_HandleStructRoundTrip");
    ASSERT_NE(RoundTrip, nullptr);

    EXPECT_EQ(RoundTrip(0x7FFE'1234'ABCD'EF01ULL), 0x7FFE'1234'ABCD'EF01ULL);
    EXPECT_EQ(RoundTrip(0ULL), 0ULL);
}

// Firing a script callback runs its closure once and leaves the handle freed rather than dangling.
TEST_F(FFrameMarshalTest, AScriptCallbackRunsOnceAndReleasesItsHandle)
{
    auto* Bind = (FBindCallbackFn)DotNet::ResolveManagedExport("Test_BindScriptCallback");
    auto* Result = (FCallbackResFn)DotNet::ResolveManagedExport("Test_ScriptCallbackResult");
    ASSERT_NE(Bind, nullptr);
    ASSERT_NE(Result, nullptr);

    SScriptCallback Callback;
    Callback.Token = Bind();
    ASSERT_TRUE(Callback.IsBound());

    int32 Runs = -1;
    EXPECT_EQ(Result(&Runs), 0xFFFFFFFFULL);
    EXPECT_EQ(Runs, 0) << "binding a callback must not run it";

    Scripting::InvokeScriptCallback(Callback, 4242);
    EXPECT_EQ(Result(&Runs), 4242ULL);
    EXPECT_EQ(Runs, 1);

    // The handle is freed by the first run, so a second call finds nothing and must not run the closure again.
    Scripting::InvokeScriptCallback(Callback, 99);
    EXPECT_EQ(Result(&Runs), 4242ULL);
    EXPECT_EQ(Runs, 1) << "a one-shot callback ran twice";
}

// Firing a repeating callback leaves the handle alive, and only the explicit release may free it.
TEST_F(FFrameMarshalTest, ARepeatingScriptCallbackSurvivesEveryFireUntilReleased)
{
    auto* Bind = (FBindCallbackFn)DotNet::ResolveManagedExport("Test_BindRepeatingScriptCallback");
    auto* Result = (FCallbackResFn)DotNet::ResolveManagedExport("Test_ScriptCallbackResult");
    ASSERT_NE(Bind, nullptr);
    ASSERT_NE(Result, nullptr);

    SScriptCallback Callback;
    Callback.Token = Bind();
    ASSERT_TRUE(Callback.IsBound());

    int32 Runs = -1;
    for (int32 i = 1; i <= 3; ++i)
    {
        Scripting::InvokeScriptCallbackRepeating(Callback, Scripting::PackFloatPayload(0.25f * (float)i));
        EXPECT_EQ(Result(&Runs), (uint64)(int64)(250 * i)) << "float payload did not survive the crossing";
        EXPECT_EQ(Runs, i) << "a repeating callback stopped firing";
    }

    // Releasing is the only thing that frees it, so a fire afterwards must find nothing to run.
    Scripting::ReleaseScriptCallback(Callback);
    Scripting::InvokeScriptCallbackRepeating(Callback, Scripting::PackFloatPayload(9.0f));
    EXPECT_EQ(Runs, 3) << "a released callback ran again";
}

// The owner is what a tween or timer captures, so dropping it has to be the release.
TEST_F(FFrameMarshalTest, AScriptCallbackOwnerReleasesWhenTheThingHoldingItDies)
{
    auto* Bind = (FBindCallbackFn)DotNet::ResolveManagedExport("Test_BindRepeatingScriptCallback");
    auto* Result = (FCallbackResFn)DotNet::ResolveManagedExport("Test_ScriptCallbackResult");
    ASSERT_NE(Bind, nullptr);
    ASSERT_NE(Result, nullptr);

    SScriptCallback Callback;
    Callback.Token = Bind();
    ASSERT_TRUE(Callback.IsBound());

    int32 Runs = -1;
    {
        const FScriptCallbackOwner Owner(Callback);
        Owner.Invoke(Scripting::PackFloatPayload(1.0f));
        EXPECT_EQ(Result(&Runs), 1000ULL);
        EXPECT_EQ(Runs, 1);
    }

    Scripting::InvokeScriptCallbackRepeating(Callback, Scripting::PackFloatPayload(2.0f));
    EXPECT_EQ(Runs, 1) << "the owner going out of scope did not release the handle";
}

TEST_F(FFrameMarshalTest, AnUnboundScriptCallbackIsSafeToInvoke)
{
    SScriptCallback Unbound;
    EXPECT_FALSE(Unbound.IsBound());
    Scripting::InvokeScriptCallback(Unbound, 7);
}

// A dead object must still fail loudly instead of handing back reclaimed memory.
TEST_F(FFrameMarshalTest, AWrapperToADestroyedObjectStillThrows)
{
    auto* Bind = (FBindWrapperFn)DotNet::ResolveManagedExport("Test_BindObjectWrapper");
    auto* Probe = (FProbeWrapperFn)DotNet::ResolveManagedExport("Test_ProbeObjectWrapper");
    auto* Free = (FFreeWrapperFn)DotNet::ResolveManagedExport("Test_FreeObjectWrapper");
    ASSERT_NE(Bind, nullptr);
    ASSERT_NE(Probe, nullptr);
    ASSERT_NE(Free, nullptr);

    // Declared before Owner, which drops its now stale reference on the way out.
    Object::Internal::FScopedStaleReferenceTolerance Tolerance;

    CObject* Doomed = NewObjectUnowned(CEntityScriptTest::StaticClass(), nullptr, NAME_None, FGuid::New(), OF_Transient);
    ASSERT_NE(Doomed, nullptr);

    // A strong reference, so the release below is the one that actually frees it.
    TStrongObjectPtr<CObject> Owner(Doomed);
    void* Wrapper = Bind(Doomed);
    ASSERT_NE(Wrapper, nullptr);

    int32 bValid = 0;
    EXPECT_EQ(Probe(Wrapper, &bValid), 1) << "a live object must read through the fast path";
    EXPECT_EQ(bValid, 1);

    Object::Internal::ReleaseStrongRef(Doomed);
    ASSERT_EQ(Owner.Get(), nullptr) << "the object under test was not actually freed";

    EXPECT_EQ(Probe(Wrapper, &bValid), -1) << "a destroyed object must throw, not hand back freed memory";
    EXPECT_EQ(bValid, 0) << "IsValid must agree with the handle read";

    Free(Wrapper);
}

// The invoker is only an optimization, so check one exists for a covered signature and none for an uncovered one.
TEST_F(FFrameMarshalTest, AGeneratedInvokerCoversABlittableSignatureAndDeclinesTheRest)
{
    auto* Has = (FHasInvokerFn)DotNet::ResolveManagedExport("Test_HasGeneratedInvoker");
    ASSERT_NE(Has, nullptr);

    EXPECT_EQ(Has(0), 1) << "an (int, out int) signature is exactly what the generator is for";
    EXPECT_EQ(Has(1), 1) << "a ref parameter writes back through the same generated path";
    EXPECT_EQ(Has(2), 1) << "a string slot crosses through the element marshaller rather than reflection";
    EXPECT_EQ(Has(3), 1) << "a struct view argument is read in place from its slot";
    EXPECT_EQ(Has(4), 0) << "a container view needs a token the invoker has no argument for";
}

// Alternating two functions misses the direct-mapped line every call, and would run the wrong method if its identity check broke.
TEST_F(FFrameMarshalTest, AlternatingTwoFunctionsKeepsEachBoundToItsOwnMethod)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(Invoke, nullptr);

    Scripting::FScriptExportSchema OutParams;
    OutParams.Fields.Add(ParamField("In", EPropertyTypeFlags::Int32, EPropertyFlags::None));
    OutParams.Fields.Add(ParamField("Out", EPropertyTypeFlags::Int32, EPropertyFlags::OutParam));
    FFunction* OutFunction = MintFrame("FrameMarshal_AltOut", OutParams, "MarshalOut");
    ASSERT_NE(OutFunction, nullptr);

    Scripting::FScriptExportSchema RefParams;
    RefParams.Fields.Add(ParamField("Value", EPropertyTypeFlags::Int32,
        EPropertyFlags::OutParam | EPropertyFlags::RefParam));
    FFunction* RefFunction = MintFrame("FrameMarshal_AltRef", RefParams, "MarshalRef");
    ASSERT_NE(RefFunction, nullptr);

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    for (int32 Round = 0; Round < 4; ++Round)
    {
        FFunctionFrame OutFrame(*OutFunction);
        OutFrame.At<int32>(0) = Round;
        OutFrame.At<int32>(1) = 0;
        Invoke(Target, OutFunction, OutFrame.GetMemory());
        EXPECT_EQ(OutFrame.At<int32>(1), Round * 2) << "MarshalOut was not the method that ran on round " << Round;

        FFunctionFrame RefFrame(*RefFunction);
        RefFrame.At<int32>(0) = Round;
        Invoke(Target, RefFunction, RefFrame.GetMemory());
        EXPECT_EQ(RefFrame.At<int32>(0), Round + 5) << "MarshalRef was not the method that ran on round " << Round;
    }

    FreeTarget(Target);
}

// Once the binder has published, native dispatch calls the generated entry point directly and the result must agree.
TEST_F(FFrameMarshalTest, ADispatchedFunctionPublishesAnInvokerNativeCanCallDirectly)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(Invoke, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ParamField("In", EPropertyTypeFlags::Int32, EPropertyFlags::None));
    Params.Fields.Add(ParamField("Out", EPropertyTypeFlags::Int32, EPropertyFlags::OutParam));

    FFunction* Function = MintFrame("FrameMarshal_Published", Params, "MarshalOut");
    ASSERT_NE(Function, nullptr);
    EXPECT_EQ(Function->GetManagedInvoker(), nullptr) << "nothing should be published before the first call";

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    {
        FFunctionFrame Frame(*Function);
        Frame.At<int32>(0) = 21;
        Invoke(Target, Function, Frame.GetMemory());
        EXPECT_EQ(Frame.At<int32>(1), 42);
    }

    void* Published = Function->GetManagedInvoker();
    ASSERT_NE(Published, nullptr) << "the first dispatch should have published the generated entry point";
    ASSERT_NE(Function->GetManagedOffsets(), nullptr);

    // The same call the native thunk now makes, which has to produce the same answer as going through managed.
    using FDirect = void (*)(void*, void*, const int32*);
    FFunctionFrame Direct(*Function);
    Direct.At<int32>(0) = 50;
    reinterpret_cast<FDirect>(Published)(Target, Direct.GetMemory(), Function->GetManagedOffsets());
    EXPECT_EQ(Direct.At<int32>(1), 100) << "the direct call disagreed with the dispatcher";

    FreeTarget(Target);
}

// A read that boxes the struct discards the mutation, so the path length is what tells the two apart.
TEST_F(FFrameMarshalTest, ASoftReferenceElementRoundTripsItsPath)
{
    auto* RoundTrip = (FSoftPathElementFn)DotNet::ResolveManagedExport("Test_SoftPathElementRoundTrip");
    ASSERT_NE(RoundTrip, nullptr);

    FSoftObjectPath Slot(FStringView("/Game/Read"));

    int32 WrittenLength = -1;
    const int32 ReadLength = RoundTrip(&Slot, &WrittenLength);

    EXPECT_EQ(ReadLength, 10) << "the managed read handed back an empty path instead of /Game/Read";
    EXPECT_EQ(WrittenLength, 13);
    EXPECT_EQ(Slot.GetPath(), FString("/Game/Written"));
}

// The kinds the frame lane needs beyond a blittable copy, driven through the one element marshaller.
TEST_F(FFrameMarshalTest, AStringAndABoolSlotCrossThroughTheElementMarshaller)
{
    auto* RoundTrip = (FSlotMarshalFn)DotNet::ResolveManagedExport("Test_SlotMarshalRoundTrip");
    ASSERT_NE(RoundTrip, nullptr);

    FString Text("hello");
    uint8 Flag = 2;

    int32 BoolRead = -1;
    int32 BoolIsMarshalled = -1;
    const int32 Length = RoundTrip(&Text, &Flag, &BoolRead, &BoolIsMarshalled);

    EXPECT_EQ(Length, 5);
    EXPECT_EQ(Text, FString("written"));
    EXPECT_EQ(BoolRead, 1) << "a nonzero byte that is not one has to normalize to true";
    EXPECT_EQ(Flag, 0);
    EXPECT_EQ(BoolIsMarshalled, 0) << "a bool is the native byte, so a span over storage stays sound";
}

// The marshaller reaches an optional by the slot address the generated invoker has, not by container plus offset.
TEST_F(FFrameMarshalTest, AnOptionalSlotCrossesByAddressAndToken)
{
    auto* RoundTrip = (FOptionalSlotFn)DotNet::ResolveManagedExport("Test_OptionalSlotRoundTrip");
    ASSERT_NE(RoundTrip, nullptr);

    FFunction* Function = FindOptionalEcho();
    ASSERT_NE(Function, nullptr);

    FProperty* Slot = Function->GetParams()[0];
    ASSERT_EQ(Slot->GetType(), EPropertyTypeFlags::Optional);

    FFunctionFrame Frame(*Function);
    Frame.At<TOptional<float>>(0) = 7.5f;

    void* Address = (uint8*)Frame.GetMemory() + Slot->Offset;

    float Back = 0.0f;
    const int32 Result = RoundTrip(Address, Slot, 3.25f, &Back);

    EXPECT_EQ(Result & 1, 1) << "the engaged payload did not come back";
    EXPECT_FLOAT_EQ(Back, 3.25f);
    EXPECT_EQ(Result & 2, 2) << "writing null did not reset the slot";
    EXPECT_FALSE(Frame.At<TOptional<float>>(0).IsSet());
}

// A string parameter is the common non-blittable gameplay shape, and it used to have no generated invoker.
TEST_F(FFrameMarshalTest, AStringParameterDispatchesThroughTheGeneratedInvoker)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(Invoke, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ParamField("In", EPropertyTypeFlags::String, EPropertyFlags::None));
    Params.Fields.Add(ParamField("Length", EPropertyTypeFlags::Int32, EPropertyFlags::OutParam));

    FFunction* Function = MintFrame("FrameMarshal_Text", Params, "MarshalText");
    ASSERT_NE(Function, nullptr);

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    {
        FFunctionFrame Frame(*Function);
        Frame.At<FString>(0) = "abcdefg";
        Invoke(Target, Function, Frame.GetMemory());
        EXPECT_EQ(Frame.At<int32>(1), 7) << "the string never reached the managed method";
    }

    EXPECT_NE(Function->GetManagedInvoker(), nullptr)
        << "a string signature should now publish a generated invoker rather than stay on reflection";

    FreeTarget(Target);
}

// The opaque struct slot had no coverage at all, and it is the one the compiled view factory replaced.
TEST_F(FFrameMarshalTest, AnOpaqueStructParameterIsReadThroughAViewOverItsSlot)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(Invoke, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(NativeStructField("View", "SInteropOpaqueStruct"));
    Params.Fields.Add(ParamField("Value", EPropertyTypeFlags::Float, EPropertyFlags::OutParam));

    FFunction* Function = MintFrame("FrameMarshal_StructView", Params, "MarshalStructView");
    ASSERT_NE(Function, nullptr);

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    FFunctionFrame Frame(*Function);
    Frame.At<SInteropOpaqueStruct>(0).Value = 0.75f;
    Invoke(Target, Function, Frame.GetMemory());

    EXPECT_FLOAT_EQ(Frame.At<float>(1), 0.75f) << "the struct view never reached the managed method";

    FreeTarget(Target);
}

// A compiled factory closes over a user type, so a cache Reset misses would pin the unloading generation.
TEST_F(FFrameMarshalTest, ResetClearsEveryCacheKeyedByAUserType)
{
    auto* Probe = (FCacheClearFn)DotNet::ResolveManagedExport("Test_FrameMarshalCachesClear");
    ASSERT_NE(Probe, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(NativeStructField("View", "SInteropOpaqueStruct"));
    Params.Fields.Add(VectorField("Values", EPropertyTypeFlags::Float));

    FFunction* Function = MintFrame("FrameMarshal_CacheProbe", Params, "MarshalStructView");
    ASSERT_NE(Function, nullptr);

    int32 Before = -1;
    const int32 After = Probe(Function->GetParams()[0], Function->GetParams()[1], &Before);

    EXPECT_GT(Before, 0) << "binding a struct view and a container view should have cached both factories";
    EXPECT_EQ(After, 0) << "Reset left a cache holding a user type";
}

// The element cache and the call-frame binder ask the same function, so a wrong answer breaks both at once.
TEST_F(FFrameMarshalTest, OneClassifierAnswersForEverySlotKind)
{
    auto* Agree = (FKindsAgreeFn)DotNet::ResolveManagedExport("Test_ElementKindsAgree");
    ASSERT_NE(Agree, nullptr);

    EXPECT_EQ(Agree(), -1) << "the classifier disagreed on the case at this index";
}

// An opaque struct was refused as a function argument outright, so this is the capability itself.
TEST_F(FFrameMarshalTest, AnOpaqueStructCrossesAsAFunctionArgument)
{
    auto* Read = (FOpaqueArgFn)DotNet::ResolveManagedExport("Test_OpaqueStructArgument");
    ASSERT_NE(Read, nullptr);

    SInteropOpaqueStruct Opaque;
    Opaque.Label = FName("abcd");
    Opaque.Value = 2.5f;

    EXPECT_FLOAT_EQ(Read(&Opaque), 6.5f) << "the callee did not see the struct the wrapper views";
    const float Default = InteropTest::ReadOpaqueValue(SInteropOpaqueStruct{});
    EXPECT_FLOAT_EQ(Read(nullptr), Default) << "a null wrapper has to stand in as a default, not crash";
}

// The whole point of the check, so it has to refuse a declared width the export does not actually have.
TEST_F(FFrameMarshalTest, ABindingThatDeclaresTheWrongWidthIsDropped)
{
    auto* Probe = (FSignatureCheckFn)DotNet::ResolveManagedExport("Test_SignatureCheckRefusesDrift");
    ASSERT_NE(Probe, nullptr);

    int32 NativeWidth = -1;
    const int32 Result = Probe(&NativeWidth);

    EXPECT_EQ(NativeWidth, DotNet::GetExportSignature("LuminaSharp_PropertyOffset", 26))
        << "the export did not register the width the managed side checks against";
    EXPECT_EQ(Result & 1, 1) << "an agreeing width has to resolve";
    EXPECT_EQ(Result & 2, 2) << "a drifted width has to be dropped rather than called";
    EXPECT_EQ(Result & 4, 4) << "a caller that declares nothing stays unchecked";
}

// A delegate and an instanced struct hold their slot address, so the frame views them in place.
TEST_F(FFrameMarshalTest, ASlotViewBindsInPlaceRatherThanByWidth)
{
    auto* Probe = (FSlotViewFn)DotNet::ResolveManagedExport("Test_SlotViewBinds");
    ASSERT_NE(Probe, nullptr);

    RegisterPendingTypes();

    struct FCase { const char* Struct; const char* Property; int32 bDelegate; };
    const FCase Cases[] =
    {
        { "SAnimationGraphComponent", "Parameters",        0 },
        { "SPerceptionComponent",     "OnTargetPerceived", 1 },
    };

    for (const FCase& Case : Cases)
    {
        CStruct* Owner = FindObject<CStruct>(FName(Case.Struct));
        ASSERT_NE(Owner, nullptr) << Case.Struct;
        FProperty* Slot = Owner->GetProperty(FName(Case.Property));
        ASSERT_NE(Slot, nullptr) << Case.Property;

        TVector<uint8> Storage(Owner->GetAlignedSize(), (uint8)0);
        EXPECT_EQ(Probe(Slot, Storage.GetData(), Case.bDelegate), 2)
            << Case.Struct << "." << Case.Property << " did not bind as a view over its slot";
    }
}

// A map key and a map value whose managed form is not their native bytes, which the view used to refuse.
TEST_F(FFrameMarshalTest, AMapCarriesAMarshalledKeyAndValue)
{
    auto* RoundTrip = (FMapRoundTripFn)DotNet::ResolveManagedExport("Test_MarshalledMapRoundTrip");
    ASSERT_NE(RoundTrip, nullptr);

    RegisterPendingTypes();

    SInteropOpaqueStruct Opaque;
    EXPECT_EQ(RoundTrip(&Opaque), 63) << "a map operation did not survive the round trip";

    EXPECT_EQ(Opaque.Weights.Num(), 1) << "native does not see what managed left behind";
    EXPECT_TRUE(Opaque.Weights.Contains(FString("beta")));
    EXPECT_EQ(Opaque.Labels.Num(), 1);
}

// A view borrows storage it cannot hand back, but a copy fills the return slot the frame already owns.
TEST_F(FFrameMarshalTest, AContainerIsReturnedByValueWhenTheCalleeHandsBackAList)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(Invoke, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ParamField("Count", EPropertyTypeFlags::Int32, EPropertyFlags::None));
    Params.Fields.Add(VectorField("ReturnValue", EPropertyTypeFlags::Int32));

    FFunction* Function = MintFrame("FrameMarshal_ListReturn", Params, "OnBuildRange", 1);
    ASSERT_NE(Function, nullptr);

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    FFunctionFrame Frame(*Function);
    Frame.At<int32>(0) = 4;
    Invoke(Target, Function, Frame.GetMemory());

    // A minted array keeps its elements in a byte vector, so the native size is the element count times stride.
    const TVector<uint8>& Returned = *Function->GetParams()[1]->GetValuePtr<TVector<uint8>>(Frame.GetMemory());
    ASSERT_EQ(Returned.Num(), 4 * sizeof(int32)) << "the callee's list never reached the frame's return slot";

    const int32* Values = reinterpret_cast<const int32*>(Returned.GetData());
    EXPECT_EQ(Values[0], 0);
    EXPECT_EQ(Values[3], 9);

    FreeTarget(Target);
}

// A Nullable cannot spell a string payload, so the optional is viewed through its slot and property instead.
TEST_F(FFrameMarshalTest, AnOptionalCarriesAMarshalledPayload)
{
    auto* RoundTrip = (FOptRoundTripFn)DotNet::ResolveManagedExport("Test_MarshalledOptionalRoundTrip");
    ASSERT_NE(RoundTrip, nullptr);

    RegisterPendingTypes();

    SInteropOpaqueStruct Opaque;
    EXPECT_EQ(RoundTrip(&Opaque), 15) << "an optional operation did not survive the round trip";
    EXPECT_FALSE(Opaque.Note.IsSet()) << "native still sees a payload managed reset";
}

// A worker posting a continuation must not run it there, because a job can resume on a different thread.
TEST_F(FFrameMarshalTest, AContinuationRunsOnTheGameThreadAtTheNextTick)
{
    auto* Probe = (FContinuationFn)DotNet::ResolveManagedExport("Test_ContinuationResumesOnTheGameThread");
    ASSERT_NE(Probe, nullptr);

    int32 RanBeforeTick = -1;
    int32 OnGameThread = -1;
    const int32 Ran = Probe(&RanBeforeTick, &OnGameThread);

    EXPECT_EQ(RanBeforeTick, 0) << "the continuation ran on the worker instead of waiting for the tick";
    EXPECT_EQ(Ran, 1) << "the tick never ran the queued continuation";
    EXPECT_EQ(OnGameThread, 1) << "the continuation resumed somewhere other than the game thread";
}

// The engine starts the host on a thread of its own to boot faster, and script code must still come back to the game thread.
TEST_F(FFrameMarshalTest, ScriptsReturnToTheThreadThatAdoptedThem)
{
    using FIsOnGameThreadFn = int32 (*)();
    auto* IsOnGameThread = (FIsOnGameThreadFn)DotNet::ResolveManagedExport("Test_IsOnGameThread");
    ASSERT_NE(IsOnGameThread, nullptr);

    FThread Other(FThreadOptions{ "Script Host Test" }, [] { DotNet::AdoptGameThread(); });
    Other.Join();
    EXPECT_EQ(IsOnGameThread(), 0);

    DotNet::AdoptGameThread();
    EXPECT_EQ(IsOnGameThread(), 1);
}

// An unload that leaves an await pending leaves its site never resuming and its finally blocks never running.
TEST_F(FFrameMarshalTest, APendingAwaitIsCanceledWhenTheGenerationUnloads)
{
    auto* Probe = (FPendingAwaitFn)DotNet::ResolveManagedExport("Test_PendingAwaitIsCanceledOnUnload");
    ASSERT_NE(Probe, nullptr);

    int32 TrackedBefore = -1;
    const int32 Result = Probe(&TrackedBefore);

    EXPECT_GT(TrackedBefore, 0) << "the pending await was never tracked";
    EXPECT_EQ(Result & 1, 1) << "the unload did not cancel the pending await";
    EXPECT_EQ(Result & 2, 2) << "the registry still holds it after the unload";
}

// A frame cannot wait for an async body, so native gets a token and polls it instead of a result.
TEST_F(FFrameMarshalTest, AnAsyncScriptFunctionHandsBackATokenNativeCanPoll)
{
    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    auto* State      = (FAsyncStateFn)DotNet::ResolveManagedExport("Test_AsyncScriptFunctionState");
    auto* Gate       = (FAsyncGateFn)DotNet::ResolveManagedExport("Test_ReleaseAsyncGate");
    ASSERT_NE(MakeTarget, nullptr);
    ASSERT_NE(State, nullptr);
    ASSERT_NE(Gate, nullptr);

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ParamField("Value", EPropertyTypeFlags::Int32, EPropertyFlags::None));
    Params.Fields.Add(ScriptTest::ScalarField("ReturnValue", EPropertyTypeFlags::UInt64));

    FFunction* Function = MintFrame("FrameMarshal_Async", Params, "MarshalAsync", 1);
    ASSERT_NE(Function, nullptr);

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    FFunctionFrame Frame(*Function);
    Frame.At<int32>(0) = 41;
    Invoke(Target, Function, Frame.GetMemory());

    const uint64 Token = Frame.At<uint64>(1);
    ASSERT_NE(Token, 0u) << "the async function handed back no token";
    EXPECT_EQ(State(Token, 0), 1) << "the body should still be running while it waits on its gate";

    EXPECT_EQ(Gate(), 41) << "the continuation never ran the rest of the body";
    EXPECT_EQ(State(Token, 0), 2) << "the token should read completed once the body finished";

    State(Token, 1);
    EXPECT_EQ(State(Token, 0), 0) << "a released token should no longer be known";

    FreeTarget(Target);
}

// A finished fire-and-forget body used to sit in the table until the next reload and never report its exception.
TEST_F(FFrameMarshalTest, AFinishedAsyncScriptFunctionIsReapedOnTheTick)
{
    using FCountFn = int32(*)();
    using FReapFn  = void(*)();

    auto* MakeTarget = (FMakeTargetFn)DotNet::ResolveManagedExport("Test_MakeMarshalTarget");
    auto* FreeTarget = (FFreeTargetFn)DotNet::ResolveManagedExport("Test_FreeMarshalTarget");
    auto* Invoke     = (FInvokeFn)DotNet::ResolveManagedExport("InvokeScriptFunction");
    auto* Gate       = (FAsyncGateFn)DotNet::ResolveManagedExport("Test_ReleaseAsyncGate");
    auto* Count      = (FCountFn)DotNet::ResolveManagedExport("Test_AsyncRunningCount");
    auto* Reap       = (FReapFn)DotNet::ResolveManagedExport("Test_ReapCompletedAsync");
    ASSERT_NE(Count, nullptr);
    ASSERT_NE(Reap, nullptr);

    Reap();
    const int32 Before = Count();

    Scripting::FScriptExportSchema Params;
    Params.Fields.Add(ParamField("Value", EPropertyTypeFlags::Int32, EPropertyFlags::None));
    Params.Fields.Add(ScriptTest::ScalarField("ReturnValue", EPropertyTypeFlags::UInt64));

    FFunction* Function = MintFrame("FrameMarshal_AsyncReap", Params, "MarshalAsync", 1);
    ASSERT_NE(Function, nullptr);

    void* Target = MakeTarget();
    ASSERT_NE(Target, nullptr);

    FFunctionFrame Frame(*Function);
    Frame.At<int32>(0) = 41;
    Invoke(Target, Function, Frame.GetMemory());
    ASSERT_NE(Frame.At<uint64>(1), 0u);

    EXPECT_EQ(Count(), Before + 1) << "a running body has to stay tracked";

    // Still running, so the reaper must leave it alone.
    Reap();
    EXPECT_EQ(Count(), Before + 1) << "the reaper retired a body that had not finished";

    EXPECT_EQ(Gate(), 41);
    Reap();
    EXPECT_EQ(Count(), Before) << "a finished body was left in the table";

    FreeTarget(Target);
}

// The managed half of a multi-argument delegate: real generated accessors over a real native host.
TEST_F(FFrameMarshalTest, AManagedHandlerReceivesEveryDelegateArgument)
{
    using FBindFn    = int32(*)(void*);
    using FFlagsFn   = int32(*)();
    using FReleaseFn = void(*)();

    auto* Bind    = (FBindFn)DotNet::ResolveManagedExport("Test_DelegateArgsBind");
    auto* Flags   = (FFlagsFn)DotNet::ResolveManagedExport("Test_DelegateArgsFlags");
    auto* Release = (FReleaseFn)DotNet::ResolveManagedExport("Test_DelegateArgsRelease");
    ASSERT_NE(Bind, nullptr);
    ASSERT_NE(Flags, nullptr);
    ASSERT_NE(Release, nullptr);

    RegisterPendingTypes();

    SDelegateTestHost Host;
    ASSERT_EQ(Bind(&Host), 1) << "one of the generated accessors refused to bind";

    Host.OnOneString.Broadcast(FString("solo"));
    Host.OnTwo.Broadcast(SDelegateTestPayload{ 2.0f, 5 }, 0.25f);
    Host.OnThree.Broadcast(SDelegateTestPayload{ 7.0f, 3 }, 1.5f, FString("hello"));

    const int32 Seen = Flags();
    Release();

    EXPECT_FALSE(Host.OnOneString.HasManagedBindings()) << "-= left the one-argument handler bound";
    EXPECT_FALSE(Host.OnTwo.HasManagedBindings()) << "-= left the two-argument handler bound";
    EXPECT_FALSE(Host.OnThree.HasManagedBindings()) << "-= left the three-argument handler bound";

    EXPECT_EQ(Seen & 1,  1)  << "the one-argument handler never ran";
    EXPECT_EQ(Seen & 2,  2)  << "the lone string argument did not arrive";
    EXPECT_EQ(Seen & 4,  4)  << "the two-argument handler never ran";
    EXPECT_EQ(Seen & 8,  8)  << "a two-argument value did not arrive";
    EXPECT_EQ(Seen & 16, 16) << "the three-argument handler never ran";
    EXPECT_EQ(Seen & 32, 32) << "a three-argument value did not arrive";
}

// Reading a blittable argument in place is the whole point; going through object would box one per argument.
TEST_F(FFrameMarshalTest, ABlittableBroadcastReachesManagedWithoutAllocating)
{
    using FBindFn      = int32(*)(void*);
    using FReleaseFn   = void(*)();
    using FAllocatedFn = int64(*)();

    auto* Bind      = (FBindFn)DotNet::ResolveManagedExport("Test_DelegateArgsBind");
    auto* Release   = (FReleaseFn)DotNet::ResolveManagedExport("Test_DelegateArgsRelease");
    auto* Allocated = (FAllocatedFn)DotNet::ResolveManagedExport("Test_DelegateArgsAllocated");
    ASSERT_NE(Bind, nullptr);
    ASSERT_NE(Release, nullptr);
    ASSERT_NE(Allocated, nullptr);

    RegisterPendingTypes();

    SDelegateTestHost Host;
    ASSERT_EQ(Bind(&Host), 1);

    // Warmed first, so the slot resolve and the JIT are not charged to the measured run.
    Host.OnTwo.Broadcast(SDelegateTestPayload{ 2.0f, 5 }, 0.25f);

    const int64 Before = Allocated();
    for (int32 Index = 0; Index < 256; ++Index)
    {
        Host.OnTwo.Broadcast(SDelegateTestPayload{ 2.0f, 5 }, 0.25f);
    }
    const int64 After = Allocated();

    Release();

    EXPECT_EQ(After - Before, 0) << "256 broadcasts allocated " << (After - Before) << " managed bytes";
}

// -= follows C# event rules, removing one matching handler per call and ignoring one that was never added.
TEST_F(FFrameMarshalTest, ScriptEventRemoveTakesOneMatchingHandler)
{
    using FAddRemoveFn = void(*)(void*);
    auto* AddRemove = (FAddRemoveFn)DotNet::ResolveManagedExport("Test_DelegateArgsAddTwiceRemoveOnce");
    ASSERT_NE(AddRemove, nullptr);

    RegisterPendingTypes();

    SDelegateTestHost Host;
    AddRemove(&Host);

    EXPECT_EQ(Host.OnTwo.GetManagedBindingCount(), 1u);
    EXPECT_EQ(Host.OnOneString.GetManagedBindingCount(), 0u);
}

TEST_F(FFrameMarshalTest, ScriptsReadAndSendThroughTheWorldEventQueues)
{
    using FReadEngineFn = int32(*)(void*, int32*, int32*, int32*);
    using FReadScriptFn = int32(*)(void*, double*);
    auto* ReadEngine = (FReadEngineFn)DotNet::ResolveManagedExport("Test_EventsReadEngineAndSend");
    auto* ReadScript = (FReadScriptFn)DotNet::ResolveManagedExport("Test_EventsReadScript");
    ASSERT_NE(ReadEngine, nullptr);
    ASSERT_NE(ReadScript, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("EventQueueScriptWorld"), FGuid::New(), OF_Transient));
    ECS::FEventQueues& Queues = World->GetEvents();

    SCharacterJumpedEvent Jump;
    Jump.JumpCount = 2;
    ECS::SendEvent(Queues, Jump);
    Jump.JumpCount = 5;
    ECS::SendEvent(Queues, Jump);

    SSaveGameCompletedEvent Completed;
    Completed.SlotName = "a slot name long enough to live on the heap";
    ECS::SendEvent(Queues, Completed);
    World->FlushCommands();

    int32 JumpSum = 0;
    int32 SlotLength = 0;
    int32 UnreadAfter = -1;
    EXPECT_EQ(ReadEngine(World.Get(), &JumpSum, &SlotLength, &UnreadAfter), 2);
    EXPECT_EQ(JumpSum, 7) << "the C# mirror must read the native layout in place";
    EXPECT_EQ(SlotLength, Completed.SlotName.Len()) << "a view must read the queued string, not a copy of its pointer";
    EXPECT_EQ(UnreadAfter, 0);

    double ScaleSum = 0.0;
    EXPECT_EQ(ReadScript(World.Get(), &ScaleSum), 0) << "a script send waits for the sync point like a native one";

    World->FlushCommands();
    EXPECT_EQ(ReadScript(World.Get(), &ScaleSum), 6);
    EXPECT_DOUBLE_EQ(ScaleSum, 0.5) << "the script event's stride and alignment must match its C# layout";
}

// A script that only reads a transform must not count it as moved, or every scripted entity propagates and resyncs each frame.
TEST_F(FFrameMarshalTest, ScriptReadsLeaveTheChangeTickAlone)
{
    using FBindFn    = void*(*)(void*, uint32);
    using FRunFn     = float(*)(void*, int32);
    using FReleaseFn = void(*)(void*);
    auto* Bind    = (FBindFn)DotNet::ResolveManagedExport("Test_ComponentReadsBind");
    auto* Run     = (FRunFn)DotNet::ResolveManagedExport("Test_ComponentReadsRun");
    auto* Release = (FReleaseFn)DotNet::ResolveManagedExport("Test_ComponentReadsRelease");
    ASSERT_NE(Bind, nullptr);
    ASSERT_NE(Run, nullptr);
    ASSERT_NE(Release, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ScriptReadWorld"), FGuid::New(), OF_Transient));
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<STransformComponent>(Entity).SetLocation(FVector3(0.0f, 2.0f, 0.0f));
    ECS::FSparseSet* Pool = Registry.FindStorage(ECS::GetComponentTypeID<STransformComponent>());
    ASSERT_NE(Pool, nullptr);
    ASSERT_TRUE(Pool->IsTrackingChanges());

    void* Kept = Bind(World.Get(), (uint32)Entity);
    const auto NextFrame = [&]
    {
        const uint32 LastRun = ECS::FSparseSet::GetChangeTick();
        Pool->ExpireEscapedPointers();
        ECS::FComponentTypeRegistry::Get().AdvanceChangeTick();
        return LastRun;
    };

    uint32 Since = NextFrame();
    EXPECT_FLOAT_EQ(Run(Kept, 0), 2.0f);
    EXPECT_FLOAT_EQ(Run(Kept, 1), 2.0f);
    EXPECT_FLOAT_EQ(Run(Kept, 3), 2.0f);
    EXPECT_FALSE(Pool->HasChangedSince(Entity, Since)) << "reading through the world or a kept reference left the row alone";

    Since = NextFrame();
    EXPECT_FLOAT_EQ(Run(Kept, 2), 3.0f);
    EXPECT_TRUE(Pool->HasChangedSince(Entity, Since)) << "a write through the kept reference still stamps after the pool's pointers expired";
    Release(Kept);
}

// A C# subclass or caller reaches the components a native script already bound, rather than looking them up again.
TEST_F(FFrameMarshalTest, ANativeScriptsComponentReferencesReadInPlace)
{
    using FReferencesFn = int32(*)(void*, uint32*);
    auto* References = (FReferencesFn)DotNet::ResolveManagedExport("Test_NativeComponentReferences");
    ASSERT_NE(References, nullptr);

    SEntityScriptComponent::StaticStruct();
    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ComponentReferenceWorld"), FGuid::New(), OF_Transient));
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    Registry.Ctx().Emplace<CWorld*>(World.Get());

    const ECS::FEntity Entity = Registry.Create();
    CEntityScript* Script = EntityScripts::Attach(Registry, Entity, CComponentRefScriptTest::StaticClass());
    ASSERT_NE(Script, nullptr);

    uint32 Reached = 0;
    EXPECT_EQ(References(Script, &Reached), 1) << "the transform is added and bound, and a missing name stays unbound";
    EXPECT_EQ(Reached, (uint32)Entity);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocation().y, 5.0f);
}

// Rows removed mid-loop are skipped, rows added mid-loop are not visited, and later rows still read live memory after the pool grows.
TEST_F(FFrameMarshalTest, ScriptViewSurvivesMidLoopStructuralChanges)
{
    using FMutateFn = int32(*)(void*, uint32*, int32, uint32*, int32, uint32*, double*);
    auto* Mutate = (FMutateFn)DotNet::ResolveManagedExport("Test_ViewMutatesMidLoop");
    ASSERT_NE(Mutate, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ScriptViewMutationWorld"), FGuid::New(), OF_Transient));
    ECS::FRegistry& Registry = World->GetEntityRegistry();

    constexpr int32 kMembers = 64;
    TVector<uint32> Members;
    for (int32 i = 0; i < kMembers; ++i)
    {
        const ECS::FEntity Entity = Registry.Create();
        Registry.Emplace<STransformComponent>(Entity);
        Registry.Emplace<SBuoyancyComponent>(Entity).Buoyancy = (float)(i + 1);
        Members.Add((uint32)Entity);
    }

    TVector<uint32> Joiners;
    for (int32 i = 0; i < 256; ++i)
    {
        const ECS::FEntity Entity = Registry.Create();
        Registry.Emplace<STransformComponent>(Entity);
        Joiners.Add((uint32)Entity);
    }

    TVector<uint32> Doomed;
    for (int32 i = 0; i < kMembers; i += 4)
    {
        Doomed.Add(Members[i]);
    }

    uint32 First = 0;
    double Sum = 0.0;
    const int32 Visited = Mutate(World.Get(), Doomed.GetData(), Doomed.Num(), Joiners.GetData(), Joiners.Num(), &First, &Sum);

    double Expected = 0.0;
    int32 ExpectedVisits = 0;
    for (int32 i = 0; i < kMembers; ++i)
    {
        const bool bDoomed = (i % 4) == 0 && Members[i] != First;
        if (!bDoomed)
        {
            Expected += (double)(i + 1);
            ++ExpectedVisits;
        }
    }

    EXPECT_EQ(Visited, ExpectedVisits);
    EXPECT_DOUBLE_EQ(Sum, Expected);
}

// C# reads a table of derived rows through the base row type and still refuses the reverse.
TEST_F(FFrameMarshalTest, ScriptReadsDerivedRowsThroughTheirBase)
{
    using FRowFn = int32(*)(void*, void*);
    auto* ReadAsBase = (FRowFn)DotNet::ResolveManagedExport("Test_ReadRowAsBase");
    auto* RefusesDerived = (FRowFn)DotNet::ResolveManagedExport("Test_RefusesRowAsDerived");
    ASSERT_NE(ReadAsBase, nullptr);
    ASSERT_NE(RefusesDerived, nullptr);

    TStrongObjectPtr<CDataTable> Derived(NewObject<CDataTable>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    Derived->SetRowStruct(SInteropTestDerivedRow::StaticStruct());
    Derived->AddRow(FName("Row"));
    const_cast<SInteropTestDerivedRow*>(FindDataTableRow<SInteropTestDerivedRow>(Derived.Get(), FName("Row")))->BaseValue = 42;
    SDataTableRowHandle DerivedHandle;
    DerivedHandle.DataTable = Derived;
    DerivedHandle.RowName = FName("Row");
    EXPECT_EQ(ReadAsBase(Derived.Get(), &DerivedHandle), 42);

    TStrongObjectPtr<CDataTable> Base(NewObject<CDataTable>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    Base->SetRowStruct(SInteropTestRow::StaticStruct());
    Base->AddRow(FName("Row"));
    SDataTableRowHandle BaseHandle;
    BaseHandle.DataTable = Base;
    BaseHandle.RowName = FName("Row");
    EXPECT_EQ(RefusesDerived(Base.Get(), &BaseHandle), 1);
}

// A script holding a loaded prefab spawns it placed and parented, with no path lookup.
TEST_F(FFrameMarshalTest, ScriptSpawnsALoadedPrefab)
{
    using FSpawnFn = uint32(*)(void*, void*, uint32);
    auto* Spawn = (FSpawnFn)DotNet::ResolveManagedExport("Test_SpawnLoadedPrefab");
    ASSERT_NE(Spawn, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ScriptPrefabWorld"), FGuid::New(), OF_Transient));
    TStrongObjectPtr<CPrefab> Prefab(NewObject<CPrefab>(nullptr, NAME_None, FGuid::New(), OF_Transient));

    const ECS::FEntity PrefabRoot = Prefab->Registry.Create();
    Prefab->Registry.Emplace<SPrefabComponent>(PrefabRoot).StableID = FName("root");
    Prefab->Registry.Emplace<STransformComponent>(PrefabRoot);

    ECS::FRegistry& Registry = World->GetEntityRegistry();
    const ECS::FEntity Holder = Registry.Create();
    Registry.Emplace<STransformComponent>(Holder);

    const ECS::FEntity Root(Spawn(World.Get(), Prefab.Get(), (uint32)Holder));
    ASSERT_TRUE(Registry.IsValid(Root));
    EXPECT_EQ(Registry.GetHierarchy().GetParent(Root), Holder);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<STransformComponent>>(Root).GetLocation().y, 4.0f);
}

TEST_F(FFrameMarshalTest, ScriptSetsUpAPrefabBeforeItStarts)
{
    using FSpawnFn = uint32(*)(void*, void*);
    auto* Spawn = (FSpawnFn)DotNet::ResolveManagedExport("Test_SpawnPrefabWithSetUp");
    ASSERT_NE(Spawn, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ScriptPrefabSetUpWorld"), FGuid::New(), OF_Transient));
    TStrongObjectPtr<CPrefab> Prefab(NewObject<CPrefab>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    const ECS::FEntity PrefabRoot = Prefab->Registry.Create();
    Prefab->Registry.Emplace<SPrefabComponent>(PrefabRoot).StableID = FName("root");
    Prefab->Registry.Emplace<STransformComponent>(PrefabRoot);

    const ECS::FEntity Root(Spawn(World.Get(), Prefab.Get()));
    ASSERT_TRUE(World->GetEntityRegistry().IsValid(Root));
    EXPECT_FLOAT_EQ(World->GetEntityRegistry().Get<ECS::Read<STransformComponent>>(Root).GetLocation().y, 4.0f);
}

// The generic lookup hands a C++ subsystem back as its own type, not as the base wrapper the binding returns.
TEST_F(FFrameMarshalTest, ScriptFindsANativeSubsystemTyped)
{
    using FFindFn = int32(*)(void*);
    auto* Find = (FFindFn)DotNet::ResolveManagedExport("Test_GetSubsystemTyped");
    ASSERT_NE(Find, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ScriptSubsystemWorld"), FGuid::New(), OF_Transient));
    ASSERT_NE(World->EnsureSubsystem<CSpawnSubsystem>(), nullptr);
    EXPECT_EQ(Find(World.Get()), 1);
}

// A script builds a tween with the fluent API, and native ticking it drives every kind of step and event.
TEST_F(FFrameMarshalTest, ScriptTweenBuilderDrivesEveryStepKind)
{
    using FBuildFn = int32(*)(void*, uint32, float*);
    using FReadFn = void(*)(float*, int32*, int32*);
    auto* Build = (FBuildFn)DotNet::ResolveManagedExport("Test_TweenBuild");
    auto* Read = (FReadFn)DotNet::ResolveManagedExport("Test_TweenRead");
    ASSERT_NE(Build, nullptr);
    ASSERT_NE(Read, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ScriptTweenWorld"), FGuid::New(), OF_Transient));
    ECS::FRegistry& Registry = World->GetEntityRegistry();

    FTweenManager& Manager = World->GetTweens()->GetTweenManager();

    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<STransformComponent>(Entity);
    Registry.Emplace<SBuoyancyComponent>(Entity).Buoyancy = 2.0f;

    float Duration = 0.0f;
    ASSERT_EQ(Build(World.Get(), (uint32)Entity, &Duration), 1);
    EXPECT_NEAR(Duration, 0.6f, 1e-4f);

    float Value[3] = {};
    int32 Finished = 0;
    int32 Loops = 0;

    for (int32 i = 0; i < 2; ++i)
    {
        Manager.Tick(0.1f);
    }
    Read(Value, &Finished, &Loops);
    EXPECT_NEAR(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocation().x, 3.0f, 1e-3f);
    EXPECT_NEAR(Value[1], 2.0f, 1e-3f);

    for (int32 i = 0; i < 2; ++i)
    {
        Manager.Tick(0.1f);
    }
    EXPECT_NEAR(Registry.Get<SBuoyancyComponent>(Entity).Buoyancy, 5.0f, 1e-3f);

    for (int32 i = 0; i < 10; ++i)
    {
        Manager.Tick(0.1f);
    }
    Read(Value, &Finished, &Loops);
    EXPECT_EQ(Loops, 1);
    EXPECT_EQ(Finished, 1);
    EXPECT_NEAR(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetLocation().x, 0.0f, 1e-3f) << "the yoyo pass brings it home";
    EXPECT_NEAR(Registry.Get<SBuoyancyComponent>(Entity).Buoyancy, 2.0f, 1e-3f);
    EXPECT_NEAR(Registry.Get<ECS::Read<STransformComponent>>(Entity).GetScale().x, 1.0f, 1e-3f) << "the punch settles";
    EXPECT_NEAR(Value[2], 0.0f, 1e-3f);
}

// A script passes a method or a lambda straight to SetTimer, and both fire on world time.
TEST_F(FFrameMarshalTest, ScriptTimersTakeMethodsAndLambdas)
{
    using FSetFn = uint32(*)(void*);
    using FReadFn = void(*)(int32*, int32*);
    auto* Set = (FSetFn)DotNet::ResolveManagedExport("Test_TimerFromMethods");
    auto* Read = (FReadFn)DotNet::ResolveManagedExport("Test_TimerRead");
    ASSERT_NE(Set, nullptr);
    ASSERT_NE(Read, nullptr);

    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, FName("ScriptTimerWorld"), FGuid::New(), OF_Transient));
    CTimerSubsystem* Timers = World->GetTimers();
    FTimerManager& Manager = Timers->GetTimerManager();
    STimerHandle Repeating;
    Repeating.Id = Set(World.Get());

    auto Advance = [&](int32 Steps)
    {
        for (int32 i = 0; i < Steps; ++i)
        {
            Manager.Tick(0.1f);
            Manager.FireDue();
        }
    };

    int32 OneShots = 0;
    int32 Repeats = 0;
    Advance(3);
    Read(&OneShots, &Repeats);
    EXPECT_EQ(OneShots, 1);
    EXPECT_EQ(Repeats, 0);

    Advance(13);
    Read(&OneShots, &Repeats);
    EXPECT_EQ(OneShots, 1) << "a one-shot fires once";
    EXPECT_EQ(Repeats, 2) << "the first fire waits FirstDelay, then every Rate";

    Timers->Clear(Repeating);
    Advance(10);
    Read(&OneShots, &Repeats);
    EXPECT_EQ(Repeats, 2) << "a cleared timer stops";
}

// A C# struct cannot inherit, so a strategy is picked by the interface it implements and called through it.
TEST_F(FFrameMarshalTest, ScriptStructStrategiesDispatchThroughTheirInterface)
{
    using FProbeFn = int32(*)();
    auto* Probe = (FProbeFn)DotNet::ResolveManagedExport("Test_ScriptStructStrategies");
    ASSERT_NE(Probe, nullptr);
    EXPECT_EQ(Probe(), 0);
}

// Every other handle views engine memory, so this is the one way a script fills in a reflected struct that holds strings and hands it to a call.
TEST_F(FFrameMarshalTest, AScriptOwnsAReflectedStructItBuilt)
{
    auto* Build = (int32(*)(void*))DotNet::ResolveManagedExport("Test_OwnedStruct");
    ASSERT_NE(Build, nullptr);

    // The engine registers every type at startup, which this fixture leaves out.
    ASSERT_NE(SNetSessionSettings::StaticStruct(), nullptr);

    SNetSessionSettings Copy;
    const int32 Failures = Build(&Copy);
    EXPECT_EQ(Failures, 0) << "failure bits 0x" << std::hex << Failures;
    EXPECT_EQ(Copy.Name, FString("Kokiri"));
    EXPECT_EQ(Copy.MaxPlayers, 3);
    EXPECT_EQ(Copy.Port, 7777);
}

TEST_F(FFrameMarshalTest, TheScriptLookRotationMatchesTheNativeOne)
{
    using FLookRotationFn = void(*)(const FVector3*, const FVector3*, FQuat*);
    auto* LookRotation = (FLookRotationFn)DotNet::ResolveManagedExport("Test_LookRotation");
    ASSERT_NE(LookRotation, nullptr);

    const FVector3 Axes[] = { FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f, 0.0f, 1.0f) };
    for (const FVector3& Up : Axes)
    {
        for (const FVector3& Toward : { Up, -Up, Up + Axes[0] * 1e-5f, Up + Axes[2] * 0.001f, Axes[0], Axes[1], Axes[2], FVector3(1.0f, -2.0f, 3.0f), FVector3(0.0f) })
        {
            const FVector3 Direction = Math::Normalize(Toward);
            FQuat Script;
            LookRotation(&Direction, &Up, &Script);
            EXPECT_NEAR(Math::Length(Script), 1.0f, 1e-5f) << Toward.x << " " << Toward.y << " " << Toward.z;
            EXPECT_TRUE(Math::IsSameRotation(Script, Math::QuatLookAt(Direction, Up), 1e-5f)) << Toward.x << " " << Toward.y << " " << Toward.z;
        }
    }
}
