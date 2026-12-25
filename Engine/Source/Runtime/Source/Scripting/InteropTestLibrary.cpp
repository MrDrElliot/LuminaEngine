#include "RuntimePCH.h"

#include "InteropTestLibrary.h"
#include "Scripting/DotNet/DotNetExport.h"

namespace Lumina
{
    namespace
    {
        int32 GMakeRangeCalls = 0;
        int32 GMakeNameCalls = 0;
    }

    void InteropTest::MakeRange(int32 Count, TVector<int32>& Out)
    {
        ++GMakeRangeCalls;
        for (int32 Index = 0; Index < Count; ++Index)
        {
            Out.Add(Index);
        }
    }

    void InteropTest::MakeEntityRange(int32 Count, TVector<ECS::FEntity>& Out)
    {
        for (int32 Index = 0; Index < Count; ++Index)
        {
            Out.Add(ECS::FEntity::FromPacked((uint32)Index));
        }
    }

    void InteropTest::MakeVectorRange(int32 Count, TVector<FVector3>& Out)
    {
        for (int32 Index = 0; Index < Count; ++Index)
        {
            Out.Emplace((float)Index, (float)Index * 2.0f, (float)Index * 3.0f);
        }
    }

    // The class default object, so the element is a real reflected CObject with no world to build.
    void InteropTest::MakeObjectRange(int32 Count, TVector<TStrongObjectPtr<CInteropTestObject>>& Out)
    {
        for (int32 Index = 0; Index < Count; ++Index)
        {
            Out.Emplace(CInteropTestObject::StaticClass()->GetDefaultObject<CInteropTestObject>());
        }
    }

    void InteropTest::MakeOwnedObjectRange(int32 Count, TVector<TStrongObjectPtr<CInteropTestObject>>& Out)
    {
        for (int32 Index = 0; Index < Count; ++Index)
        {
            Out.Add(NewObject<CInteropTestObject>());
        }
    }

    TStrongObjectPtr<CInteropTestObject> InteropTest::MakeOwnedObject()
    {
        return TStrongObjectPtr<CInteropTestObject>(NewObject<CInteropTestObject>());
    }

    TVector<ECS::FEntity> InteropTest::ReturnEntities(int32 Count)
    {
        TVector<ECS::FEntity> Out;
        MakeEntityRange(Count, Out);
        return Out;
    }

    TVector<TStrongObjectPtr<CInteropTestObject>> InteropTest::ReturnOwnedObjects(int32 Count)
    {
        TVector<TStrongObjectPtr<CInteropTestObject>> Out;
        MakeOwnedObjectRange(Count, Out);
        return Out;
    }

    uint32 InteropTest::HashEntities(const TVector<ECS::FEntity>& Entities)
    {
        uint32 Hash = 17;
        for (const ECS::FEntity Entity : Entities)
        {
            Hash = Hash * 31 + (uint32)Entity;
        }
        return Hash;
    }

    FString InteropTest::JoinNames(const TVector<FName>& Names)
    {
        FString Text;
        for (const FName& Name : Names)
        {
            Text += Name.ToString();
            Text += ";";
        }
        return Text;
    }

    FVector3 InteropTest::SumVectors(const TVector<FVector3>& Vectors)
    {
        FVector3 Sum(0.0f);
        for (const FVector3& Vector : Vectors)
        {
            Sum += Vector;
        }
        return Sum;
    }

    FName InteropTest::ReadClassName(TSubclassOf<CInteropTestObject> Class)
    {
        return Class.IsValid() ? Class.Get()->GetName() : FName();
    }

    int32 InteropTest::GetMakeRangeCallCount()
    {
        return GMakeRangeCalls;
    }

    void InteropTest::ResetMakeRangeCallCount()
    {
        GMakeRangeCalls = 0;
    }

    int32 InteropTest::BenchNoOp()
    {
        return 0;
    }

    FVector3 InteropTest::BenchAddVectors(FVector3 A, FVector3 B)
    {
        return A + B;
    }

    int32 InteropTest::BenchMeasureString(const FString& Text)
    {
        return Text.Len();
    }

    // Returned by reference, so the benchmark prices the crossing and not a native allocation per call.
    const FString& InteropTest::BenchGetString()
    {
        static const FString Name("InteropBenchmarkName");
        return Name;
    }

    SUIElement InteropTest::MakeHandle(uint64 Value)
    {
        SUIElement Handle;
        Handle.Handle = Value;
        return Handle;
    }

    uint64 InteropTest::ReadHandle(SUIElement Handle)
    {
        return Handle.Handle;
    }

    bool InteropTest::FillPlainValues(const FString& Text, int32& Count, bool& bOutLong, FName& OutName, FVector3& OutPoint, ECS::FEntity& OutEntity, EInteropTestSize& OutSize)
    {
        Count += Text.Len();
        bOutLong = Count > 8;
        OutName = FName(Text);
        OutPoint = FVector3(1.0f, 2.0f, (float)Count);
        OutEntity = static_cast<ECS::FEntity>(Count);
        OutSize = bOutLong ? EInteropTestSize::Large : EInteropTestSize::Small;
        return !Text.IsEmpty();
    }

    FString InteropTest::MakeName(int32 Length)
    {
        ++GMakeNameCalls;

        // Cycled rather than repeated, so a truncated or spliced result cannot read as correct.
        FString Text;
        Text.Reserve(Math::Max(Length, 0));
        for (int32 Index = 0; Index < Length; ++Index)
        {
            Text.AppendChar((char)('a' + (Index % 26)));
        }
        return Text;
    }

    int32 InteropTest::GetMakeNameCallCount()
    {
        return GMakeNameCalls;
    }

    void InteropTest::ResetMakeNameCallCount()
    {
        GMakeNameCalls = 0;
    }

    float InteropTest::ReadOpaqueValue(const SInteropOpaqueStruct& Opaque)
    {
        return Opaque.Value + (float)Opaque.Label.Len();
    }
}

// The same trivial calls for NativeCall and P/Invoke alike, so a benchmark row differs only in how managed code got here.
LUMINA_DOTNET_EXPORT(Lumina::int32, InteropBench_NoOp)()
{
    return 0;
}

LUMINA_DOTNET_EXPORT(Lumina::FVector3, InteropBench_AddVectors)(Lumina::FVector3 A, Lumina::FVector3 B)
{
    return A + B;
}

LUMINA_DOTNET_EXPORT(Lumina::int32, InteropBench_CountedUtf8)(const char* Text, Lumina::int32 Length)
{
    return Length > 0 ? Text[0] : 0;
}

LUMINA_DOTNET_EXPORT(Lumina::int32, InteropBench_TerminatedUtf8)(const char* Text)
{
    return Text != nullptr ? Text[0] : 0;
}

LUMINA_DOTNET_EXPORT(Lumina::int32, InteropBench_TerminatedUtf16)(const char16_t* Text)
{
    return Text != nullptr ? Text[0] : 0;
}

LUMINA_DOTNET_EXPORT(const char*, InteropBench_StaticUtf8)()
{
    return "InteropBenchmarkName";
}
