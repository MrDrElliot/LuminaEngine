#pragma once
#include "ObjectConcepts.h"
#include "ObjectReferenceInternal.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Core/LuminaMacros.h"


namespace Lumina
{
    
    // Owning reference packed into one word, the object's array entry and a generation tag, so it outlives a freed object safely.
    template<Concept::ObjectPointee T>
    class TStrongObjectPtr
    {
    private:
        uint64 Bits = 0;

        using FCObjectEntry = Object::Internal::FCObjectEntry;

        static FCObjectEntry* EntryOf(uint64 InBits)
        {
            return (InBits & Object::Internal::kStrongRefUnregisteredBit) != 0
                ? nullptr
                : Object::Internal::UnpackStrongRefEntry(InBits);
        }

        FCObjectEntry* GetEntry() const { return EntryOf(Bits); }

        // No CObject class has a second base, so the object base sits at offset zero and this cast holds even where T is only declared.
        static T* AsT(CObjectBase* Object) { return (T*)Object; }
        static CObjectBase* AsBase(T* Object) { return (CObjectBase*)Object; }

        uint32 GetGenerationTag() const { return Object::Internal::UnpackStrongRefGeneration(Bits); }

        // Adopts a strong ref the object array already incremented, as the weak to strong upgrade does.
        struct FAdoptRef {};
        TStrongObjectPtr(FCObjectEntry* InEntry, int32 Generation, FAdoptRef) : Bits(Object::Internal::PackStrongRef(InEntry, Generation)) {}

        // Resolved once, so every later add and release goes through the entry instead of the object.
        void AcquireInternal(CObjectBase* InObject)
        {
            Bits = 0;
            if (InObject == nullptr)
            {
                return;
            }

            // An entry-less object is pre-registration, so there is nothing to refcount and nothing to refuse.
            FCObjectEntry* Entry = Object::Internal::GetEntry(InObject);
            if (Entry == nullptr)
            {
                Bits = (uint64)(uintptr_t)InObject | Object::Internal::kStrongRefUnregisteredBit;
            }
            else if (Entry->AddStrongRefIfAlive())
            {
                Bits = Object::Internal::PackStrongRef(Entry, Entry->GetGeneration());
            }
        }

        // Copying a source that outlived its object yields null, never a claim on the slot's new occupant.
        void AdoptInternal(uint64 OtherBits)
        {
            Bits = OtherBits;
            if (FCObjectEntry* Entry = GetEntry())
            {
                if (IsLiveEntry(Entry))
                {
                    Entry->AddStrongRefFromHolder();
                }
                else
                {
                    Bits = 0;
                }
            }
        }

        // A claimed destroy reads as gone at once, though the object is only freed at the next drain.
        bool IsLiveEntry(const FCObjectEntry* Entry) const
        {
            return Object::Internal::MakeGenerationTag(Entry->Generation.load(std::memory_order_relaxed)) == GetGenerationTag() && !Entry->IsDestroyClaimed();
        }

        // Takes the bits by value so an assignment can drop its old reference after adopting the new one.
        static void ReleaseRef(uint64 OldBits)
        {
            if (FCObjectEntry* Entry = EntryOf(OldBits))
            {
                Object::Internal::ReleaseStrongRefEntry(Entry, Object::Internal::UnpackStrongRefGeneration(OldBits));
            }
        }

        // Cleared before releasing, since the release can destroy this pointer's owner and run this destructor again.
        void ReleaseInternal()
        {
            const uint64 OldBits = Bits;
            Bits = 0;
            ReleaseRef(OldBits);
        }

    public:
        TStrongObjectPtr() = default;

        TStrongObjectPtr(T* InObject)
        {
            AcquireInternal(AsBase(InObject));
        }

        TStrongObjectPtr(const TStrongObjectPtr& Other)
        {
            AdoptInternal(Other.Bits);
        }

        TStrongObjectPtr(TStrongObjectPtr&& Other) noexcept : Bits(Other.Bits)
        {
            Other.Bits = 0;
        }

        template<typename U>
        requires Concept::ConvertibleObject<U, T>
        TStrongObjectPtr(const TStrongObjectPtr<U>& Other)
        {
            AdoptInternal(Other.Bits);
        }

        template<typename U>
        requires Concept::ConvertibleObject<U, T>
        TStrongObjectPtr(TStrongObjectPtr<U>&& Other) noexcept : Bits(Other.Bits)
        {
            Other.Bits = 0;
        }

        ~TStrongObjectPtr()
        {
            ReleaseInternal();
        }

        // Releasing first would destroy the owner the source lives inside, so the new reference is taken first.
        TStrongObjectPtr& operator=(const TStrongObjectPtr& Other)
        {
            // Reassigning what is already held is common in per-frame code and would otherwise cost two atomics.
            if (Bits != Other.Bits)
            {
                const uint64 OldBits = Bits;
                AdoptInternal(Other.Bits);
                ReleaseRef(OldBits);
            }
            return *this;
        }

        TStrongObjectPtr& operator=(TStrongObjectPtr&& Other) noexcept
        {
            if (this != &Other)
            {
                const uint64 OldBits = Bits;
                Bits = Other.Bits;
                Other.Bits = 0;
                ReleaseRef(OldBits);
            }
            return *this;
        }

        TStrongObjectPtr& operator=(T* InObject)
        {
            if (Get() != InObject)
            {
                const uint64 OldBits = Bits;
                AcquireInternal(AsBase(InObject));
                ReleaseRef(OldBits);
            }
            return *this;
        }

        TStrongObjectPtr& operator=(std::nullptr_t)
        {
            ReleaseInternal();
            return *this;
        }

        // Null once the slot has moved on, which means this reference outlived what it pointed at.
        T* Get() const noexcept
        {
            if ((Bits & Object::Internal::kStrongRefUnregisteredBit) != 0)
            {
                return AsT((CObjectBase*)(uintptr_t)(Bits & ~Object::Internal::kStrongRefUnregisteredBit));
            }
            const FCObjectEntry* Entry = GetEntry();
            return Entry != nullptr && IsLiveEntry(Entry) ? AsT(Entry->GetObj()) : nullptr;
        }

        T* operator->() const noexcept { return Get(); }
        T& operator*() const noexcept { return *Get(); }

        explicit operator bool() const noexcept { return Get() != nullptr; }

        bool IsValid() const noexcept { return Get() != nullptr; }

        FObjectHandle GetHandle() const
        {
            T* Live = Get();
            return Live ? Object::Internal::GetHandleByObject(Live) : FObjectHandle();
        }

        void Reset()
        {
            ReleaseInternal();
        }

        // Gives the reference up without releasing it, so the caller owes one ReleaseStrongRef.
        [[nodiscard]] T* Detach() noexcept
        {
            T* const Object = Get();
            Bits = 0;
            return Object;
        }

        // All routed through Get, so equality agrees with what a dereference gives, stale slot or not.
        bool operator==(const TStrongObjectPtr& Other) const noexcept { return Get() == Other.Get(); }
        bool operator==(T* Other) const noexcept { return Get() == Other; }
        bool operator==(std::nullptr_t) const noexcept { return Get() == nullptr; }

        template<Concept::ObjectPointee U> friend class TStrongObjectPtr;
        template<Concept::ObjectPointee U> friend class TWeakObjectPtr;
    };

    static_assert(sizeof(TStrongObjectPtr<CObject>) == sizeof(uint64));

    template<Concept::ObjectPointee T>
    class TWeakObjectPtr
    {
    private:
        // Entries never die and the generation is what invalidates a handle, so a weak ref needs no count.
        FObjectHandle Handle;

        void ClearHandle()
        {
            Handle = FObjectHandle();
        }

    public:
        TWeakObjectPtr() = default;

        TWeakObjectPtr(T* InObject)
        {
            if (InObject)
            {
                Handle = Object::Internal::GetHandleByObject(InObject);
            }
        }

        TWeakObjectPtr(const FObjectHandle& InHandle) : Handle(InHandle)
        {
        }

        TWeakObjectPtr(const TStrongObjectPtr<T>& Strong) : Handle(Strong.GetHandle())
        {
        }

        TWeakObjectPtr(const TWeakObjectPtr& Other) = default;

        TWeakObjectPtr(TWeakObjectPtr&& Other) noexcept : Handle(Other.Handle)
        {
            Other.ClearHandle();
        }

        template<typename U>
        requires Concept::ConvertibleObject<U, T>
        TWeakObjectPtr(const TWeakObjectPtr<U>& Other) : Handle(Other.Handle)
        {
        }

        ~TWeakObjectPtr() = default;

        TWeakObjectPtr& operator=(const TWeakObjectPtr& Other) = default;

        TWeakObjectPtr& operator=(TWeakObjectPtr&& Other) noexcept
        {
            if (this != &Other)
            {
                Handle = Other.Handle;
                Other.ClearHandle();
            }
            return *this;
        }

        TWeakObjectPtr& operator=(T* InObject)
        {
            Handle = (InObject != nullptr) ? Object::Internal::GetHandleByObject(InObject) : FObjectHandle();
            return *this;
        }

        TWeakObjectPtr& operator=(const TStrongObjectPtr<T>& Strong)
        {
            Handle = Strong.GetHandle();
            return *this;
        }

        TWeakObjectPtr& operator=(std::nullptr_t)
        {
            ClearHandle();
            return *this;
        }

        // Atomic validate and acquire inside the object array, so unlike Get() then wrap it never races a destroy.
        TStrongObjectPtr<T> Lock() const
        {
            CObjectBase* Obj = Object::Internal::TryAddStrongRef(Handle);
            if (Obj == nullptr)
            {
                return TStrongObjectPtr<T>();
            }
            // TryAddStrongRef already incremented the strong count, so this adopts it without a second one.
            return TStrongObjectPtr<T>(Object::Internal::GetEntry(Obj), Handle.Generation, typename TStrongObjectPtr<T>::FAdoptRef{});
        }

        T* Get() const
        {
            return (T*)Object::Internal::ResolveHandle(Handle);
        }

        bool IsValid() const
        {
            return Handle.IsValid() && Get() != nullptr;
        }

        bool IsStale() const
        {
            return Handle.IsValid() && Get() == nullptr;
        }

        FObjectHandle GetHandle() const { return Handle; }

        void Reset()
        {
            ClearHandle();
        }

        bool operator==(const TWeakObjectPtr& Other) const { return Handle == Other.Handle; }
        bool operator!=(const TWeakObjectPtr& Other) const { return Handle != Other.Handle; }
        bool operator==(std::nullptr_t) const { return !IsValid(); }
        bool operator!=(std::nullptr_t) const { return IsValid(); }

        template<Concept::ObjectPointee U> friend class TWeakObjectPtr;
    };
}

namespace Lumina
{
    template<Concept::ObjectPointee T>
    NODISCARD FORCEINLINE uint64 GetTypeHash(const TStrongObjectPtr<T>& Object) noexcept
    {
        return GetTypeHash(Object.Get());
    }

    template<Concept::ObjectPointee T>
    NODISCARD FORCEINLINE uint64 GetTypeHash(const TWeakObjectPtr<T>& Object) noexcept
    {
        return GetTypeHash(Object.GetHandle());
    }
}
