#pragma once
#include "Class.h"
#include "Core/Object/ObjectHandleTyped.h"

namespace Lumina
{
    // False for a CClass, which describes a CObject and derives from CStruct but is never value storage.
    RUNTIME_API bool IsInstancableStructType(const CStruct* Type);

    // Instancable structs deriving from Base, or every instancable struct when Base is null; Base itself only when bIncludeBase.
    RUNTIME_API TVector<CStruct*> GatherInstancableStructSubtypes(const CStruct* Base, bool bIncludeBase = false);

    // Owns a heap instance of a reflected CStruct chosen at runtime.
    struct FInstancedStruct
    {
        // An instance this small lives inline, so a small block costs no allocation and no extra chase.
        static constexpr SIZE_T kInlineSize  = 32;
        static constexpr SIZE_T kInlineAlign = 16;

        FInstancedStruct() = default;
        explicit FInstancedStruct(CStruct* InStruct) { InitializeAs(InStruct); }

        RUNTIME_API ~FInstancedStruct();
        RUNTIME_API FInstancedStruct(const FInstancedStruct& Other);
        RUNTIME_API FInstancedStruct(FInstancedStruct&& Other) noexcept;
        RUNTIME_API FInstancedStruct& operator=(const FInstancedStruct& Other);
        RUNTIME_API FInstancedStruct& operator=(FInstancedStruct&& Other) noexcept;

        // Allocates and default-constructs an instance of InStruct; passing null clears.
        RUNTIME_API void InitializeAs(CStruct* InStruct);

        // Destroys the instance and frees its memory.
        RUNTIME_API void Reset();

        CStruct* GetScriptStruct() const { EnsureCurrentType(); return ScriptStruct; }
        void* GetMutableMemory() { EnsureCurrentType(); return InstanceMemory; }
        const void* GetMemory() const { EnsureCurrentType(); return InstanceMemory; }
        bool IsValid() const { EnsureCurrentType(); return ScriptStruct != nullptr && InstanceMemory != nullptr; }

        // Re-mints and migrates by field name when a script reload replaced the stored type.
        RUNTIME_API void EnsureCurrentType() const;

        RUNTIME_API bool Identical(const FInstancedStruct& Other) const;

        // Typed access; returns null when the stored type isn't T or derived from T.
        template<Concept::IsAReflectedStruct T>
        NODISCARD T* GetMutablePtr()
        {
            EnsureCurrentType();
            return (ScriptStruct && ScriptStruct->IsChildOf(T::StaticStruct())) ? static_cast<T*>(reinterpret_cast<void*>(InstanceMemory)) : nullptr;
        }

        template<Concept::IsAReflectedStruct T>
        NODISCARD const T* GetPtr() const
        {
            EnsureCurrentType();
            return (ScriptStruct && ScriptStruct->IsChildOf(T::StaticStruct())) ? static_cast<const T*>(reinterpret_cast<const void*>(InstanceMemory)) : nullptr;
        }

        // Replaces the value with a fresh default-constructed T and returns it.
        template<Concept::IsAReflectedStruct T>
        NODISCARD T& InitializeAs()
        {
            InitializeAs(T::StaticStruct());
            return *static_cast<T*>(reinterpret_cast<void*>(InstanceMemory));
        }

    private:

        void CopyFrom(const FInstancedStruct& Other);

        // Takes Other's value, moving an inline one into this storage since inline bytes cannot be handed over.
        void TakeFrom(FInstancedStruct& Other);

        // Brings up storage for Type without constructing it; sets bInline and InstanceMemory.
        void AllocateFor(const CStruct* Type) const;

        // Destroys through Type when non-null, then releases the bytes iff they were heap.
        static void ReleaseStorage(CStruct* Type, uint8* Memory, bool bWasInline);

        // Mutable so a const read can re-mint a type a script reload replaced underneath it.
        mutable CStruct* ScriptStruct = nullptr;
        mutable uint8* InstanceMemory = nullptr;

        // A reload drops the registry's ref to a script type, so the value keeps its own until it migrates or dies.
        mutable TStrongObjectPtr<CStruct> ScriptTypePin;

        // Stable identity of the stored type, so it survives the re-mint its pointer does not.
        FName TypeIdentity;
        mutable uint64 SeededGeneration = 0;

        mutable bool bInline = false;
        alignas(kInlineAlign) mutable uint8 InlineStorage[kInlineSize] = {};
    };

    // An FInstancedStruct constrained to T or a struct derived from T.
    template<Concept::IsAReflectedStruct T>
    struct TInstancedStruct : public FInstancedStruct
    {
        TInstancedStruct() = default;
        TInstancedStruct(const FInstancedStruct& Other) : FInstancedStruct(Other) {}

        T* GetMutable() { return FInstancedStruct::GetMutablePtr<T>(); }
        const T* Get() const { return FInstancedStruct::GetPtr<T>(); }

        T* operator->() { return GetMutable(); }
        const T* operator->() const { return Get(); }

        // The compile-time base struct every assignable value must derive from.
        static CStruct* StaticBaseStruct() { return T::StaticStruct(); }
    };

    // Copies fields shared by name, addressing each side through its own property so a reorder is safe.
    RUNTIME_API void MigrateStructByFieldName(const CStruct* From, const void* FromMemory,
        const CStruct* To, void* ToMemory);

    // The struct a serialized key names, or null when it is not one MetaBase's slot can hold.
    RUNTIME_API CStruct* ResolveInstancedStructType(CStruct* MetaBase, const FName& Key);

    // Type key followed by the instance's tagged properties, so a hand-written operator<< can hold one.
    RUNTIME_API void SerializeInstancedStruct(FArchive& Ar, FInstancedStruct& Value, CStruct* MetaBase);

    template<Concept::IsAReflectedStruct T>
    FArchive& operator<<(FArchive& Ar, TInstancedStruct<T>& Value)
    {
        SerializeInstancedStruct(Ar, Value, T::StaticStruct());
        return Ar;
    }
}
