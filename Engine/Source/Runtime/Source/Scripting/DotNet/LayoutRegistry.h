#pragma once

#include "Platform/GenericPlatform.h"
#include "Platform/Platform.h"

// What native code promises a hand-written C# mirror, registered at module load and checked by the managed LayoutValidator at boot.

namespace Lumina::DotNet
{
    RUNTIME_API void RegisterLayout(const char* Key, int32 Value);
    RUNTIME_API void RegisterLayoutFieldOffsets(const char* Key, const char* Names, const int32* Offsets, int32 Num);
    NODISCARD RUNTIME_API bool FindLayoutValue(const char* Key, int32 Len, int32& OutValue);

    template<typename T, typename... TFields>
    void RegisterLayoutFields(const char* Key, const char* Names, const T& Value, const TFields&... Fields)
    {
        const int32 Offsets[] = { static_cast<int32>(reinterpret_cast<const char*>(&Fields) - reinterpret_cast<const char*>(&Value))... };
        RegisterLayoutFieldOffsets(Key, Names, Offsets, static_cast<int32>(sizeof...(Fields)));
    }

    struct FLayoutRegistrar
    {
        FLayoutRegistrar(const char* Key, int32 Value) { RegisterLayout(Key, Value); }
    };
}

#define LE_LAYOUT_CONCAT2(a, b) a##b
#define LE_LAYOUT_CONCAT(a, b)  LE_LAYOUT_CONCAT2(a, b)

// Self-register a native type's sizeof under Key (the C# [NativeLayout] key) at module load.
#define LE_REGISTER_LAYOUT(Key, Type) \
    static const ::Lumina::DotNet::FLayoutRegistrar LE_LAYOUT_CONCAT(GLayoutReg_, __COUNTER__){ Key, (int32)sizeof(Type) }

// Also registers every member's offset under the C# field name listed for it, all of them in declaration order.
#define LE_REGISTER_LAYOUT_FIELDS(Key, Type, ...) \
    static const ::Lumina::DotNet::FLayoutRegistrar LE_LAYOUT_CONCAT(GLayoutReg_, __COUNTER__) = [] \
    { \
        Type Value{}; \
        auto& [__VA_ARGS__] = Value; \
        ::Lumina::DotNet::RegisterLayoutFields(Key, #__VA_ARGS__, Value, __VA_ARGS__); \
        return ::Lumina::DotNet::FLayoutRegistrar{ Key, (int32)sizeof(Type) }; \
    }()

// A native constant that a C# const marked [NativeConstant(Key)] repeats.
#define LE_REGISTER_CONSTANT(Key, Value) \
    static const ::Lumina::DotNet::FLayoutRegistrar LE_LAYOUT_CONCAT(GLayoutReg_, __COUNTER__){ Key, static_cast<int32>(Value) }
