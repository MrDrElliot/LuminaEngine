#pragma once

#include "Containers/Invoke.h"
#include "Lumina.h"
#include "Object.h"
#include "Class/StructTraits.h"
#include "Containers/Function.h"
#include "Containers/Span.h"
#include "Core/Math/TransformFwd.h"
#include "Core/Reflection/Type/Metadata/PropertyMetadata.h"
#include "Core/Templates/Align.h"
#include "PropertyArena.h"
#include "Memory/SmartPtr.h"


namespace Lumina
{
    class FProperty;
    class FFunction;
    class FNetArchive;
    struct FComponentOps;
}

namespace Lumina
{
    
    class LUMINA_VISIBLE_TYPE CField : public CObject
    {
    public:

        DECLARE_CLASS(Lumina, CField, CObject, "/Types/Engine", RUNTIME_API)
        DEFINE_CLASS_FACTORY(CField)
        
        CField() = default;
        
        
        CField(CPackage* Package, const FName& InName, uint32 InSize, uint32 InAlignment, EObjectFlags InFlags)
            : CObject(nullptr, InFlags, Package, InName, FGuid::New())
            , Size(InSize)
            , Alignment(InAlignment)
        {}

        RUNTIME_API uint32 GetAlignedSize() const { return Align(Size, Alignment); }
        RUNTIME_API uint32 GetSize() const { return Size; }
        RUNTIME_API uint32 GetAlignment() const { return Alignment; }
        
        RUNTIME_API bool HasMeta(const FName& Key) const;
        RUNTIME_API const FString& GetMeta(const FName& Key) const;

        
        uint32 Size = 0;
        uint32 Alignment = 0;
        
        FMetaDataPair Metadata;
    };


    class LUMINA_VISIBLE_TYPE CEnum : public CField
    {
    public:
        
        DECLARE_CLASS(Lumina, CEnum, CField, "/Types/Engine", RUNTIME_API)
        DEFINE_CLASS_FACTORY(CEnum)

        CEnum() = default;

        RUNTIME_API FName GetNameAtValue(uint64 Value);
        RUNTIME_API uint64 GetEnumValueByName(const FName& Name);
        RUNTIME_API FFixedString GetValueOrBitFieldAsString(int64 Value);
        
        RUNTIME_API FName GetNameAtIndex(int64 Index) const  { return Names[static_cast<int32>(Index)].Key; }
        RUNTIME_API uint64 GetValueAtIndex(int64 Index) const { return Names[static_cast<int32>(Index)].Value; }
        
        void AddEnum(FName Name, uint64 Value);
        void Clear();

        // Every bit some value of it has, which is all a peer that knows the enum needs to be sent.
        NODISCARD uint64 GetUsedBits() const { return UsedBits; }

        void ForEachEnum(const TFunction<void(const TPair<FName, uint64>&)>& Functor);
        FFixedString MakeDisplayName() const override;
        
        NODISCARD bool IsBitmaskEnum() const { return HasMeta("BitMask"); }

        TVector<TPair<FName, uint64>> Names;

    private:

        uint64 UsedBits = 0;
    };
    

    // Which clients a change of a replicated field goes to.
    enum class ENetAudience : uint8
    {
        Everyone,
        OwnerOnly,
        SkipOwner,
    };

    // Who a state is written for, where Anyone gets only the fields every client may have.
    enum class ENetRecipient : uint8
    {
        Anyone,
        Owner,
        Other,
    };

    // A type's followed fields as they cross. Each begins on a byte of its own so that two can be compared, and knows how many of its bits are real.
    struct FNetFieldValues
    {
        TVector<uint8>  Bytes;
        TVector<uint32> Ends; // in bits

        NODISCARD uint32 Num() const                  { return static_cast<uint32>(Ends.Num()); }
        NODISCARD uint32 StartOf(uint32 Field) const  { return Field == 0 ? 0u : (Ends[Field - 1] + 7u) / 8u; }
        NODISCARD uint32 BitsOf(uint32 Field) const   { return Ends[Field] - StartOf(Field) * 8u; }
        NODISCARD TSpan<const uint8> Of(uint32 Field) const { return { Bytes.GetData() + StartOf(Field), static_cast<int32>((BitsOf(Field) + 7u) / 8u) }; }

        void Reset()
        {
            Bytes.Reset();
            Ends.Reset();
        }

        RUNTIME_API NODISCARD bool IsSame(uint32 Field, const FNetFieldValues& Other) const;
        RUNTIME_API void AddFrom(const FNetFieldValues& Other, uint32 Field);
        RUNTIME_API void Write(FNetArchive& Ar, uint32 Field) const;
    };

    struct FNetField
    {
        FProperty*   Property = nullptr;
        ENetAudience Audience = ENetAudience::Everyone;

        NODISCARD bool Reaches(ENetRecipient To) const
        {
            return Audience == ENetAudience::Everyone || To == (Audience == ENetAudience::OwnerOnly ? ENetRecipient::Owner : ENetRecipient::Other);
        }
    };

    /** Reflected type with properties; supports single inheritance via SuperStruct. */
    class LUMINA_VISIBLE_TYPE CStruct : public CField
    {
        friend RUNTIME_API void ConstructCStruct(CStruct** OutStruct, const FStructDesc& Desc);

        DECLARE_CLASS(Lumina, CStruct, CField, "/Types/Engine", RUNTIME_API)
        DEFINE_CLASS_FACTORY(CStruct)

    public:

        CStruct() = default;

        CStruct(CPackage* Package, const FName& InName, uint32 InSize, uint32 InAlignment, EObjectFlags InFlags)
            : CField(Package, InName, InSize, InAlignment, InFlags)
        {}

        RUNTIME_API virtual void SetSuperStruct(CStruct* InSuper);

        RUNTIME_API void RegisterDependencies() override;

        RUNTIME_API CStruct* GetSuperStruct() const { return SuperStruct; }

        // The types naming this one as their super, kept by SetSuperStruct so finding subtypes never scans every object.
        NODISCARD TSpan<CStruct* const> GetDerivedStructs() const { return DerivedStructs; }

        RUNTIME_API void OnDestroy() override;

        /** Searches full inheritance chain. */
        RUNTIME_API FProperty* GetProperty(const FName& Name) const;

        /** Every property on this type: its own in declaration order, then each super's. Valid after Link. */
        NODISCARD TSpan<FProperty* const> GetProperties() const { return AllProperties; }

        /** Only the properties declared on this type, without the inherited ones. */
        NODISCARD TSpan<FProperty* const> GetOwnProperties() const { return OwnProperties; }

        /** Every reflected function on this type: its own in declaration order, then each super's. */
        NODISCARD TSpan<FFunction* const> GetFunctions() const { return AllFunctions; }


        /** Nearest declaration of Name walking up the chain, or null. */
        NODISCARD RUNTIME_API FFunction* FindFunction(const FName& Name) const;

        // AddFunction, RemoveFunction and AddProperty change only this type's own list, which Link then flattens.
        RUNTIME_API void AddFunction(FFunction* Function);
        RUNTIME_API void RemoveFunction(FFunction* Function);

        /** Storage for this type's own properties. Compile-time types place theirs here; a script-minted
         *  layout keeps owning its own, since it frees and rebuilds them on reload. */
        NODISCARD FPropertyArena& GetPropertyArena() { return PropertyArena; }

        RUNTIME_API virtual void AddProperty(FProperty* Property);

        RUNTIME_API FStructOps* GetStructOps() const { return StructOps.get(); }

        /** The type-erased ECS operations for this struct, or null when it is not a reflected component. */
        RUNTIME_API const FComponentOps* GetComponentOps() const { return ComponentOps; }
        RUNTIME_API void SetComponentOps(const FComponentOps* InOps) { ComponentOps = InOps; }

        /** Lazy default-constructed instance for property-editor diff/reset. Null if not default-constructible. Never destructed. */
        RUNTIME_API virtual void* GetDefaultInstance();

        /** Whether a zeroed buffer is NOT already a valid instance of this struct, i.e. an instance has to be
         *  constructed and destructed rather than just memzeroed. Asked instead of testing for particular
         *  struct kinds, so FStructProperty can answer OwnsStorage without knowing what it points at. */
        RUNTIME_API virtual bool RequiresValueLifecycle() const;

        //~ Value lifetime for one instance in caller-owned raw memory, which CScriptStruct overrides.
        RUNTIME_API virtual void InitializeStruct(void* Dest) const;
        RUNTIME_API virtual void DestroyStruct(void* Dest) const;
        RUNTIME_API virtual void CopyStruct(void* Dest, const void* Src) const;

        // Moves a live value into raw memory and ends the source, keeping what a copy would not, such as delegate bindings.
        RUNTIME_API virtual void RelocateStruct(void* Dest, void* Source) const;
        RUNTIME_API virtual bool CompareStruct(const void* A, const void* B) const;

        // Copies every reflected property, the trivial ones a contiguous run at a time.
        RUNTIME_API void CopyProperties(void* Dest, const void* Src) const;

        /** Reflected-property serialization with tags for versioning/skip support. */
        RUNTIME_API void SerializeProperties(FArchive& Ar, void* Data) const;
        RUNTIME_API static void SkipSerializedProperties(FArchive& Ar);

        // Every field that crosses the network, in a fixed order with no tags, so both peers must share the layout. A struct with its own serializer uses that.
        RUNTIME_API void NetSerializeAll(FNetArchive& Ar, void* Data) const;

        // A struct that packs itself, through its own NetSerialize or a script's, is written or read here and returns true.
        RUNTIME_API virtual bool NetSerializeCustom(FNetArchive& Ar, void* Data) const;

        //~ Per-field net delta helpers. The replicated property set and order match on both peers, so a changed-field bitmask needs no tags.

        // Marked Replicated or holding a Sync field, so it goes with its entity to every client. Any other component stays on the peer that added it.
        NODISCARD bool IsReplicated() const { return bNetReplicated; }

        // The fields whose later changes follow, in the order their changed-field mask bits run. A Replicated component without Sync fields follows whole.
        NODISCARD TSpan<const FNetField> GetNetFields() const { return NetFields; }

        // Every field that crosses with the whole struct, whether or not its later changes follow.
        NODISCARD TSpan<const FNetField> GetNetWholeFields() const { return NetWholeFields; }

        // True when every field that crosses with the whole also follows, so sending it whole is one way to send a change.
        NODISCARD bool FollowsWhole() const { return NetFields.Num() == NetWholeFields.Num(); }

        // True when some field reaches only the owner or everyone else, so what a client is sent depends on who it is.
        NODISCARD bool HasNetAudiences() const { return bNetAudiences; }

        // Writes every followed field into Out, to compare with what a client was told and to send from. References cross the way they do on HookSource.
        RUNTIME_API void NetSerializeSyncFlat(const FNetArchive& HookSource, void* Data, FNetFieldValues& Out) const;

        // Reads the followed fields whose Mask bit is set, and leaves the others as they are.
        RUNTIME_API void NetReadSyncMasked(FNetArchive& Ar, void* Data, const uint8* Mask) const;

        // Every field To may have that differs from Defaults, behind a mask, so a spawn skips what the receiver constructs anyway.
        RUNTIME_API void NetWriteAllDelta(FNetArchive& Ar, void* Data, void* Defaults, ENetRecipient To = ENetRecipient::Anyone) const;

        // Reads what NetWriteAllDelta wrote into a default-constructed instance.
        RUNTIME_API void NetReadAllDelta(FNetArchive& Ar, void* Data) const;

        // Every field with no defaults to compare against, where one To may not have keeps the value its reader holds.
        RUNTIME_API void NetSerializeWhole(FNetArchive& Ar, void* Data, ENetRecipient To = ENetRecipient::Anyone) const;

        /** Structured (named-field) variant; drives each property's SerializeItem. Used by the
         *  JSON backend so reflected data round-trips through human-readable named fields. */
        RUNTIME_API void SerializeProperties(IStructuredArchive::FRecord& Record, void* Data, void const* Defaults = nullptr) const;

        void Serialize(FArchive& Ar) override { }
        void SerializeStructured(IStructuredArchive::FRecord& Slot) override { }
    
        /** Caller must ensure the cast is valid; no type check. */
        template<Concept::IsAProperty PropertyType>
        PropertyType* GetProperty(const FName& Name)
        {
            return static_cast<PropertyType*>(GetProperty(Name));
        }

        template<Concept::IsAProperty PropertyType, std::invocable<PropertyType*> TFunc>
        void ForEachProperty(TFunc&& Func)
        {
            for (FProperty* Property : AllProperties)
            {
                Invoke(Func, static_cast<PropertyType*>(Property));
            }
        }

        template<Concept::IsACObject T>
        bool IsChildOf() const
        {
            return IsChildOf(T::StaticClass());
        }

        // O(1) via the flattened ancestor chain, falling back to the super walk when the chain was never built.
        bool IsChildOf(const CStruct* Base) const
        {
            if (Base == nullptr)
            {
                return false;
            }
            if (Base == this)
            {
                return true;
            }

            if (!BaseChain.IsEmpty() && !Base->BaseChain.IsEmpty())
            {
                const int32 ParentIndex = Base->BaseChain.Num() - 1;
                const bool bResult = ParentIndex < BaseChain.Num() && BaseChain[ParentIndex] == Base;

                // A chain left stale by a re-mint answers wrongly in silence, so prove it in Debug.
                DEBUG_ASSERT(bResult == IsChildOfByWalk(Base));
                return bResult;
            }

            return IsChildOfByWalk(Base);
        }

        // Where a value sits in an instance of this type, or -1 when it lives in a separate heap block.
        int64 OffsetWithin(const void* Instance, const void* ValuePtr) const
        {
            const int64 Offset = static_cast<const uint8*>(ValuePtr) - static_cast<const uint8*>(Instance);
            return Instance != nullptr && Offset >= 0 && Offset < (int64)GetSize() ? Offset : -1;
        }

        // Rebuilds the flattened members from this type's own and each super's, so it is safe to run again after any change.
        RUNTIME_API void Link();

        RUNTIME_API FFixedString MakeDisplayName() const override;

    protected:

        // Forgets every member this type declared without freeing them, for a script type rebuilding its layout.
        RUNTIME_API void ResetMembers();

    private:

        void LinkNetFields();

        // Walks SuperStruct. Kept as the fallback and as the Debug cross-check for the chain.
        RUNTIME_API bool IsChildOfByWalk(const CStruct* Base) const;

        // Ancestors root-first with this last, rebuilt by SetSuperStruct, the only writer of SuperStruct.
        RUNTIME_API void RebuildBaseChain();

        TVector<CStruct*> BaseChain;
        TVector<CStruct*> DerivedStructs;
        TUniquePtr<FStructOps> StructOps;

        // Declaration order, and contiguous, so every walker reads them the way they were laid out.
        TVector<FProperty*> OwnProperties;

        // OwnProperties then each super's, flattened by Link so a walk never chases into another type.
        TVector<FProperty*> AllProperties;

        // The same pair for functions. An override shadows its base because the derived copy comes first.
        TVector<FFunction*> OwnFunctions;
        TVector<FFunction*> AllFunctions;

        struct FCopyRun
        {
            uint32 Offset;
            uint32 Size;
        };

        // AllProperties split for CopyProperties, trivial ones merged only where they touch so no unreflected member is overwritten.
        TVector<FCopyRun>   TrivialCopyRuns;
        TVector<FProperty*> NonTrivialProperties;

        // What crosses the network, worked out by Link.
        TVector<FNetField>  NetFields;
        TVector<FNetField>  NetWholeFields;
        bool                bNetReplicated = false;
        bool                bNetAudiences  = false;

        FPropertyArena PropertyArena;

        // Points at a function-local static owned by Meta::GetComponentOps, so this never owns it.
        const FComponentOps* ComponentOps = nullptr;

        CStruct* SuperStruct = nullptr;

        /** Lazy default-constructed instance for property-editor diff/reset. Allocated once, never freed. */
        void* DefaultInstance = nullptr;
    };


    /** Reflected class. Subclassed by CScriptClass for a type whose layout is built at runtime. */
    class LUMINA_VISIBLE_TYPE CClass : public CStruct
    {
    public:

        DECLARE_CLASS(Lumina, CClass, CStruct, "/Types/Engine", RUNTIME_API)
        DEFINE_CLASS_FACTORY(CClass)

        using FactoryFunctionType = CObject*(*)(void*);

        /** The reflected class OF this class object, for the registrar that finalizes a type object before
         *  anything can look one up. A subclass returns its own so the object casts to it afterwards. */
        RUNTIME_API virtual CClass* GetMetaClass() const;

        // A base other classes derive from, which nothing may instantiate.
        RUNTIME_API virtual bool IsAbstract() const;

        // Replaced or removed by a script reload, so it lives on only for the instances it already has.
        RUNTIME_API virtual bool IsSuperseded() const { return false; }

        NODISCARD bool CanInstantiate() const { return !IsAbstract() && !IsSuperseded(); }

        CClass() = default;

        CClass(CPackage* Package, const FName& InName, uint32 InSize, uint32 InAlignment, EObjectFlags InFlags, FactoryFunctionType InFactory)
            : CStruct(Package, InName, InSize, InAlignment, InFlags)
            , FactoryFunction(InFactory)
        {}


        RUNTIME_API CObject* EmplaceInstance(void* Memory) const;

        RUNTIME_API CClass* GetSuperClass() const;

        // Every instantiable class deriving from this one, not counting itself, read from the derived lists alone.
        RUNTIME_API void ForEachSubclass(TFunctionRef<void(CClass*)> Visitor) const;

        RUNTIME_API CObject* GetDefaultObject() const;

        /** The CDO if one has been created; never creates it (unlike GetDefaultObject). */
        RUNTIME_API CObject* GetDefaultObjectIfCreated() const { return ClassDefaultObject.load(std::memory_order_acquire); }

        // Destroys the default object, so the next GetDefaultObject builds one at the current size.
        RUNTIME_API void DiscardDefaultObject();

        /** Routes to the CDO so object and struct details panels share one path. */
        RUNTIME_API void* GetDefaultInstance() override;

        template<Concept::IsACObject T>
        T* GetDefaultObject() const
        {
            return static_cast<T*>(GetDefaultObject());
        }


        mutable int32   ClassUnique = 0;

        FactoryFunctionType FactoryFunction = nullptr;

    protected:

        RUNTIME_API CObject* CreateDefaultObject();

    private:

        // Atomic, since GetDefaultObject reads it unlocked before deciding whether to take the build lock.
        std::atomic<CObject*> ClassDefaultObject { nullptr };

        // Set while this class's own CDO is being built, so a re-entrant request fails loudly.
        bool                  bCreatingDefaultObject = false;

    };

    // The default object of every instantiable class deriving from T, which is how a base whose subclasses are registrations finds them.
    template<Concept::IsACObject T, typename TVisitor>
    void ForEachSubclassDefault(TVisitor&& Visitor)
    {
        T::StaticClass()->ForEachSubclass([&Visitor](CClass* Class)
        {
            if (T* Defaults = Class->template GetDefaultObject<T>())
            {
                Visitor(*Defaults);
            }
        });
    }

    RUNTIME_API void AllocateStaticClass(const TCHAR* Package, const TCHAR* Name, CClass** OutClass, uint32 Size, uint32 Alignment, CClass* (*SuperClassFn)(), CClass::FactoryFunctionType FactoryFunc);

    /** As above, but the class object itself is a CScriptClass, so a minted type casts to one. */
    RUNTIME_API void AllocateStaticScriptClass(const TCHAR* Package, const TCHAR* Name, class CScriptClass** OutClass, uint32 Size, uint32 Alignment, CClass* (*SuperClassFn)(), CClass::FactoryFunctionType FactoryFunc);
    RUNTIME_API void AllocateStaticScriptClass(const TCHAR* Package, const TCHAR* Name, class CScriptClass** OutClass, uint32 Size, uint32 Alignment, CClass* SuperClass, CClass::FactoryFunctionType FactoryFunc);
    
}
