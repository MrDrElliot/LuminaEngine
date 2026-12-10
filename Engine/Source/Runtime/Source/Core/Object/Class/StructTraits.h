#pragma once

#include "StructConcepts.h"
#include "Memory/Construct.h"
#include "Containers/String.h"
#include "Memory/Memory.h"


namespace Lumina
{
    struct FPropertyChangedEvent;
    class FArchive;
    class FNetArchive;

    struct FStructOps
    {
        using SerializeFn    = bool(*)(FArchive&, void*);
        using NetSerializeFn = void(*)(FNetArchive&, void*);
        using CopyFn        = void(*)(void*, const void*);
        using EqualsFn      = bool(*)(const void*, const void*);
        using ToStringFn    = FString(*)(const void*);
        using LessThanFn    = bool(*)(const void*, const void*);
        using ConstructFn   = void(*)(void*);
        using DestructFn    = void(*)(void*);
        using RelocateFn    = void(*)(void*, void*);
        
        #if USING(WITH_EDITOR)
        using PreEditFn     = void(*)(void*, const FPropertyChangedEvent&);
        using PostEditFn    = void(*)(void*, const FPropertyChangedEvent&);
        #endif

        SerializeFn     Serialize    = nullptr;
        NetSerializeFn  NetSerialize = nullptr;
        CopyFn          Copy        = nullptr;
        EqualsFn        Equals      = nullptr;
        ToStringFn      ToString    = nullptr;
        LessThanFn      LessThan    = nullptr;
        ConstructFn     Construct   = nullptr;
        DestructFn      Destruct    = nullptr;
        RelocateFn      Relocate    = nullptr;
        #if USING(WITH_EDITOR)
        PreEditFn       PreEdit     = nullptr;
        PostEditFn      PostEdit    = nullptr;
        #endif

        bool HasSerializer()    const { return Serialize    != nullptr; }
        bool HasNetSerializer() const { return NetSerialize != nullptr; }
        bool HasCopy()          const { return Copy         != nullptr; }
        bool HasEquality()      const { return Equals       != nullptr; }
        bool HasToString()      const { return ToString     != nullptr; }
        bool HasLessThan()      const { return LessThan     != nullptr; }
        bool HasConstruct()     const { return Construct    != nullptr; }
        bool HasDestruct()      const { return Destruct     != nullptr; }
        bool HasRelocate()      const { return Relocate     != nullptr; }
        #if USING(WITH_EDITOR)
        bool HasPreEdit()       const { return PreEdit      != nullptr; }
        bool HasPostEdit()      const { return PostEdit     != nullptr; }
        #endif
    };
    
    template<Concept::StructPointee T>
    FStructOps* MakeStructOps()
    {
        FStructOps* Ops = Memory::New<FStructOps>();

        if constexpr (std::is_default_constructible_v<T>)
        {
            Ops->Construct = +[](void* Mem)
            {
                Memory::ConstructAt(static_cast<T*>(Mem));
            };
        }

        if constexpr (std::is_destructible_v<T>)
        {
            Ops->Destruct = +[](void* Mem)
            {
                static_cast<T*>(Mem)->~T();
            };
        }

        if constexpr (std::is_move_constructible_v<T> && std::is_destructible_v<T>)
        {
            Ops->Relocate = +[](void* Dest, void* Source)
            {
                Memory::ConstructAt(static_cast<T*>(Dest), Move(*static_cast<T*>(Source)));
                static_cast<T*>(Source)->~T();
            };
        }

        if constexpr (Concepts::THasSerialize<T>)
        {
            Ops->Serialize = +[](FArchive& Ar, void* Value)
            {
                return static_cast<T*>(Value)->Serialize(Ar);
            };
        }

        if constexpr (Concepts::THasNetSerialize<T>)
        {
            Ops->NetSerialize = +[](FNetArchive& Ar, void* Value)
            {
                static_cast<T*>(Value)->NetSerialize(Ar);
            };
        }
        
        if constexpr (Concepts::THasCopy<T>)
        {
            Ops->Copy = +[](void* Dst, const void* Src)
            {
                static_cast<T*>(Dst)->CopyFrom(*static_cast<const T*>(Src));
            };
        }
        else if constexpr (std::is_copy_assignable_v<T>)
        {
            Ops->Copy = +[](void* Dst, const void* Src)
            {
                *static_cast<T*>(Dst) = *static_cast<const T*>(Src);
            };
        }
        
        if constexpr (Concepts::THasEquality<T>)
        {
            Ops->Equals = +[](const void* LHS, const void* RHS)
            {
                return *static_cast<const T*>(LHS) == *static_cast<const T*>(RHS);
            };
        }
        
        if constexpr (Concepts::THasToString<T>)
        {
            Ops->ToString = +[](const void* Data)
            {
                return static_cast<const T*>(Data)->ToString();
            };
        }
        
        if constexpr (Concepts::THasLessThan<T>)
        {
            Ops->LessThan = +[](const void* LHS, const void* RHS)
            {
                return *static_cast<const T*>(LHS) < *static_cast<const T*>(RHS);
            };
        }
        
        #if USING(WITH_EDITOR)
        if constexpr (Concepts::THasPreEdit<T>)
        {
            Ops->PreEdit = +[](void* Data, const FPropertyChangedEvent& Event)
            {
                static_cast<T*>(Data)->PreEditChange(Event);
            };
        }
        
        if constexpr (Concepts::THasPostEdit<T>)
        {
            Ops->PostEdit = +[](void* Data, const FPropertyChangedEvent& Event)
            {
                static_cast<T*>(Data)->PostEditChange(Event);
            };
        }
        #endif
        return Ops;
    }
}
