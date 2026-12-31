#include "RuntimePCH.h"

#include "Core/Math/Quat/Quat.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "Core/Math/Matrix/Matrix.h"
#include "Core/Math/Transform.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Containers/ContainerOps.h"
#include "Core/Assertions/Assert.h"
#include "Core/Reflection/Type/Function.h"
#include "Input/InputAction.h"
#include "Scripting/DotNet/LayoutRegistry.h"
#include "UI/UITypes.h"

namespace Lumina
{
    // CSharpValueMirror suppresses the auto-emitted size assert, so these guard Math.cs and Matrix.cs.
    static_assert(sizeof(FVector2) == 8,  "LuminaSharp FVector2 mirror size mismatch (update Math.cs).");
    static_assert(sizeof(FVector3) == 12, "LuminaSharp FVector3 mirror size mismatch (update Math.cs).");
    static_assert(sizeof(FVector4) == 16, "LuminaSharp FVector4 mirror size mismatch (update Math.cs).");
    static_assert(sizeof(FQuat)    == 16, "LuminaSharp FQuat mirror size mismatch (update Math.cs).");
    static_assert(sizeof(FMatrix4) == 64, "LuminaSharp FMatrix4 mirror size mismatch (update Matrix.cs).");

    // A field added on either side without the other silently misreads every action's state.
    static_assert(sizeof(SInputActionState)              == 16, "LuminaSharp SInputActionState mirror size mismatch (update InputActionState.cs).");
    static_assert(offsetof(SInputActionState, X)         == 0,  "InputActionState.X offset mismatch.");
    static_assert(offsetof(SInputActionState, Y)         == 4,  "InputActionState.Y offset mismatch.");
    static_assert(offsetof(SInputActionState, HeldTime)  == 8,  "InputActionState.HeldTime offset mismatch.");
    static_assert(offsetof(SInputActionState, Flags)     == 12, "InputActionState.Flags offset mismatch.");

    // The hand-written C# mirror reproduces this padded layout for the by-value blit.
    static_assert(sizeof(FTransform)              == 48, "LuminaSharp FTransform mirror size mismatch (update Transform.cs).");
    static_assert(offsetof(FTransform, Location)  == 0,  "FTransform.Location offset mismatch.");
    static_assert(offsetof(FTransform, Rotation)  == 16, "FTransform.Rotation offset mismatch.");
    static_assert(offsetof(FTransform, Scale)     == 32, "FTransform.Scale offset mismatch.");

    // Reports each mirror's native size so the managed validator can compare it at bootstrap.
    LE_REGISTER_LAYOUT("FVector2",     FVector2);
    LE_REGISTER_LAYOUT("FVector3",     FVector3);
    LE_REGISTER_LAYOUT("FVector4",     FVector4);
    LE_REGISTER_LAYOUT("FQuat",        FQuat);
    LE_REGISTER_LAYOUT("FMatrix4",     FMatrix4);
    LE_REGISTER_LAYOUT("FTransform",   FTransform);
    // Stops a field added on either side from silently shifting every element of an FName container.
    LE_REGISTER_LAYOUT("FName",        FName);
    LE_REGISTER_LAYOUT("SInputActionState", SInputActionState);
    LE_REGISTER_LAYOUT("FUIntVector2", FUIntVector2);
    LE_REGISTER_LAYOUT("FUIntVector3", FUIntVector3);
    LE_REGISTER_LAYOUT("FUIArg",       FUIArg);
    LE_REGISTER_LAYOUT("FUIDataSet",   FUIDataSet);
    LE_REGISTER_LAYOUT("FUIDataEvent", FUIDataEvent);
    LE_REGISTER_LAYOUT("FUIFunctionCall", FUIFunctionCall);
    LE_REGISTER_LAYOUT_FIELDS("FUIEventData", FUIEventData, Id, Phase, CurrentElement, TargetElement, MouseX, MouseY, MouseButton, KeyIdentifier, Modifiers, TextLen, Text, DraggedElement, WheelX, WheelY);
    LE_REGISTER_LAYOUT("FIntVector2",  FIntVector2);
    LE_REGISTER_LAYOUT("FIntVector3",  FIntVector3);

    // NativeMarshal.cs reads a string and a vector in place, from consts the validator compares with these.
    static_assert(sizeof(size_t) == 8, "NativeMarshal assumes a 64-bit pointer.");
    LE_REGISTER_CONSTANT("FString.ModeByte",       FString::InteropModeByte);
    LE_REGISTER_CONSTANT("FString.HeapFlag",       FString::InteropHeapFlag);
    LE_REGISTER_CONSTANT("FString.InlineCapacity", FString::InlineCapacityChars);
    LE_REGISTER_CONSTANT("FString.HeapData",       FString::GetHeapDataOffsetForInterop());
    LE_REGISTER_CONSTANT("FString.HeapSize",       FString::GetHeapSizeOffsetForInterop());
    LE_REGISTER_CONSTANT("TVector.Data",           TVector<int32>::GetDataOffsetForInterop());
    LE_REGISTER_CONSTANT("TVector.Count",          TVector<int32>::GetCountOffsetForInterop());

    // TypeLibrary.cs marks a script's RPCs and UI commands with these.
    LE_REGISTER_CONSTANT("EFunctionFlags.RpcBroadcast",  EFunctionFlags::RpcBroadcast);
    LE_REGISTER_CONSTANT("EFunctionFlags.RpcHost",       EFunctionFlags::RpcHost);
    LE_REGISTER_CONSTANT("EFunctionFlags.RpcOwner",      EFunctionFlags::RpcOwner);
    LE_REGISTER_CONSTANT("EFunctionFlags.NetUnreliable", EFunctionFlags::NetUnreliable);
    LE_REGISTER_CONSTANT("EFunctionFlags.NetAnyCaller",  EFunctionFlags::NetAnyCaller);
    LE_REGISTER_CONSTANT("EFunctionFlags.UIBind",        EFunctionFlags::UIBind);

    // VectorOps and MapOps in ContainerOps.cs overlay these tables and call through them by field.
    LE_REGISTER_LAYOUT_FIELDS("FVectorOps", FVectorOps, Num, GetData, Add, RemoveAt, Reset, SetNum, Reserve, Swap, ElementSize, ConstructContainer, DestructContainer,
                              ContainerContext, ContainerSize, DataOffset, CountOffset, CountDivisor);
    LE_REGISTER_LAYOUT_FIELDS("FMapOps", FMapOps, Num, Add, Find, Remove, Reset, Reserve, ForEach, ConstructKey, DestructKey, At, KeySize, ValueSize, ConstructContainer,
                              DestructContainer, ContainerContext, ContainerSize, Next);

#if defined(LE_DEBUG) || defined(LE_DEVELOPMENT)
    namespace
    {
        // A layout drift is caught at host init rather than silently corrupting a managed string field.
        bool FStringDecodeMatches(const FString& S)
        {
            const uint8* Base = reinterpret_cast<const uint8*>(&S);
            const uint8 Flag = Base[15];
            const char* Data;
            int32 Length;
            if (Flag & 0x80)
            {
                Data = *reinterpret_cast<const char* const*>(Base);
                Length = *reinterpret_cast<const int32*>(Base + 8);
            }
            else
            {
                Data = reinterpret_cast<const char*>(Base);
                Length = 15 - Flag;
            }
            return Data == S.GetData() && Length == S.Len();
        }
    }

    // Called once from the host bootstrap before any managed code reads a container property.
    void VerifyContainerInteropLayout()
    {
        const FString Empty;
        const FString SSO = "short";
        const FString Heap = "this string is comfortably longer than the fifteen character inline buffer";
        LUMINA_DEBUG_ASSERT(FStringDecodeMatches(Empty), "NativeMarshal FString (empty) layout drift.");
        LUMINA_DEBUG_ASSERT(FStringDecodeMatches(SSO),   "NativeMarshal FString (SSO) layout drift.");
        LUMINA_DEBUG_ASSERT(FStringDecodeMatches(Heap),  "NativeMarshal FString (heap) layout drift.");

        TVector<int32> V;
        V.Add(10);
        V.Add(20);
        V.Add(30);
        const uint8* H = reinterpret_cast<const uint8*>(&V);
        const int32* Begin = *reinterpret_cast<const int32* const*>(H);
        const int32 Length = *reinterpret_cast<const int32*>(H + sizeof(void*));
        LUMINA_DEBUG_ASSERT(Begin == V.GetData(), "NativeMarshal TVector data offset drift.");
        LUMINA_DEBUG_ASSERT(Length == V.Num(), "NativeMarshal TVector count offset drift.");
    }
#else
    void VerifyContainerInteropLayout() {}
#endif
}
