#pragma once

#include "Containers/Name.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Containers/HashTable.h"
#include "Core/Templates/Optional.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/SubclassOf.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "UI/UITypes.h"
#include "Assets/Asset.h"
#include "Assets/AssetTypes/DataTable/DataTable.h"
#include "World/ECS/Entity.h"
#include "InteropTestLibrary.generated.h"

namespace Lumina
{
    // A row type with a derived one below it, so tests can read a table through a base row struct.
    REFLECT()
    struct RUNTIME_API SInteropTestRow : SDataTableRowBase
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        int32 BaseValue = 0;
    };

    REFLECT()
    struct RUNTIME_API SInteropTestDerivedRow : SInteropTestRow
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        int32 DerivedValue = 0;
    };

    // An asset extension with a derived one below it, so tests can find an extension through its base type.
    REFLECT()
    struct RUNTIME_API SInteropTestExtension : SAssetExtension
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        int32 Level = 0;
    };

    REFLECT()
    struct RUNTIME_API SInteropTestDerivedExtension : SInteropTestExtension
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        float Scale = 1.0f;
    };

    // Holds an FName so it cannot blit, which is what makes it bind as an opaque wrapper.
    REFLECT()
    struct SInteropOpaqueStruct
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FName Label;

        PROPERTY(Hidden)
        float Value = 0.0f;

        // A key whose managed form is not its native bytes, which the map binder used to refuse.
        PROPERTY(Hidden)
        THashMap<FString, float> Weights;

        // The same on the value side.
        PROPERTY(Hidden)
        THashMap<int32, FString> Labels;

        // Both sides plain values, so a benchmark can show the marshalled branch folding away.
        PROPERTY(Hidden)
        THashMap<int32, float> Scores;

        // A payload a Nullable cannot spell, which the optional binder used to refuse.
        PROPERTY(Hidden)
        TOptional<FString> Note;
    };

    // One of each property shape a script edits on a native component, for the interop benchmarks.
    REFLECT(Component)
    struct RUNTIME_API SInteropBenchComponent
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        TVector<float> Floats;

        PROPERTY(Hidden)
        TVector<FVector3> Points;

        PROPERTY(Hidden)
        TVector<FString> Names;

        PROPERTY(Hidden)
        FString Label;

        PROPERTY(Hidden)
        FName Tag;

        PROPERTY(Hidden)
        THashMap<int32, float> Scores;

        PROPERTY(Hidden)
        SInteropOpaqueStruct Inner;
    };

    // A plain object the interop tests pass across in containers, returns and class handles.
    REFLECT()
    class RUNTIME_API CInteropTestObject : public CObject
    {
        GENERATED_BODY()
    };

    // Gives the interop tests reflected functions whose shapes the Reflector had to bind, nothing more.
    namespace InteropTest
    {
        // Out gets 0..Count-1, so a test can tell a short read from a wrong one.
        FUNCTION()
        RUNTIME_API void MakeRange(int32 Count, TVector<int32>& Out);

        // The entity element, which is the shape every converted buffer export actually uses.
        FUNCTION()
        RUNTIME_API void MakeEntityRange(int32 Count, TVector<ECS::FEntity>& Out);

        // A blittable struct element, wider than its managed handle would be.
        FUNCTION()
        RUNTIME_API void MakeVectorRange(int32 Count, TVector<FVector3>& Out);

        // An object element, which crosses as a raw pointer and is rebuilt through the wrapper cache.
        FUNCTION()
        RUNTIME_API void MakeObjectRange(int32 Count, TVector<TStrongObjectPtr<CInteropTestObject>>& Out);

        // New objects only the container holds, so a test can pin that each reference reaches its wrapper.
        FUNCTION()
        RUNTIME_API void MakeOwnedObjectRange(int32 Count, TVector<TStrongObjectPtr<CInteropTestObject>>& Out);

        // A new object only the return holds, so a test can pin that the reference reaches the wrapper.
        FUNCTION()
        RUNTIME_API TStrongObjectPtr<CInteropTestObject> MakeOwnedObject();

        // Reads a class handle back, so a test can pin that a TSubclassOf argument arrives intact.
        FUNCTION()
        RUNTIME_API FName ReadClassName(TSubclassOf<CInteropTestObject> Class);

        // Counts calls into MakeRange, so a test can pin how many crossings one binding costs.
        FUNCTION()
        RUNTIME_API int32 GetMakeRangeCallCount();

        FUNCTION()
        RUNTIME_API void ResetMakeRangeCallCount();

        // Deliberately trivial, so a benchmark measures the crossing rather than the work behind it.
        FUNCTION()
        RUNTIME_API int32 BenchNoOp();

        FUNCTION()
        RUNTIME_API FVector3 BenchAddVectors(FVector3 A, FVector3 B);

        // A string argument, which costs a UTF-8 encode into stack scratch on the managed side.
        FUNCTION()
        RUNTIME_API int32 BenchMeasureString(const FString& Text);

        // A string return, which is the two-pass caller-buffer protocol.
        FUNCTION()
        RUNTIME_API const FString& BenchGetString();

        // The one-uint64 handle shape a non-reflectable native pointer crosses in.
        FUNCTION()
        RUNTIME_API SUIElement MakeHandle(uint64 Value);

        FUNCTION()
        RUNTIME_API uint64 ReadHandle(SUIElement Handle);

        // Returns a name of exactly Length characters, so a test can straddle the managed scratch buffer.
        FUNCTION()
        RUNTIME_API FString MakeName(int32 Length);

        // Counts calls into MakeName, so a test can pin how many crossings one string return costs.
        FUNCTION()
        RUNTIME_API int32 GetMakeNameCallCount();

        FUNCTION()
        RUNTIME_API void ResetMakeNameCallCount();

        // An opaque struct argument, which crosses as the address its managed wrapper views.
        FUNCTION()
        RUNTIME_API float ReadOpaqueValue(const SInteropOpaqueStruct& Opaque);
    }
}
