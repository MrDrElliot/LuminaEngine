#pragma once

#include <concepts>
#include <type_traits>

namespace Lumina
{
    class CObjectBase;
    class CObject;
    class CStruct;
    class CClass;
    class FProperty;
}

namespace Lumina::Concept
{
    template<typename T>
    concept IsComplete = requires { sizeof(T); };

    template<typename T>
    concept IsAnObjectBase = std::is_base_of_v<CObjectBase, T>;

    template<typename T>
    concept IsACObject = std::is_base_of_v<CObject, T>;

    template<typename T>
    concept IsAConcreteCObject = IsACObject<T> && !std::is_abstract_v<T>;

    template<typename T>
    concept HasStaticStruct = requires { { T::StaticStruct() } -> std::convertible_to<CStruct*>; };

#if defined(REFLECTION_PARSER)
    // GENERATED_BODY is stubbed while parsing, so no struct has a StaticStruct to find.
    template<typename T>
    concept IsAReflectedStruct = std::is_class_v<T> && !IsACObject<T>;
#else
    // A reflected value type, never a CObject, whose identity rules out being copied as a value.
    template<typename T>
    concept IsAReflectedStruct = !IsACObject<T> && HasStaticStruct<T>;
#endif

    template<typename T>
    concept IsAnEnum = std::is_enum_v<T>;

    template<typename T>
    concept IsAProperty = std::is_base_of_v<FProperty, T>;

    // A handle may name a class that is only declared, so the CObject check waits until the class is defined.
    template<typename T>
    concept ObjectPointee = std::is_class_v<T> && (!IsComplete<T> || IsACObject<T>);

    // Engine types such as FVector3 reflect through a free StaticStruct<T>, so a struct handle can only rule out a CObject.
    template<typename T>
    concept StructPointee = std::is_class_v<T> && (!IsComplete<T> || !IsACObject<T>);

    // Whether a handle to From may become a handle to To, the same rule a raw pointer conversion follows.
    template<typename From, typename To>
    concept ConvertibleObject = ObjectPointee<From> && ObjectPointee<To> && std::convertible_to<From*, To*>;
}
