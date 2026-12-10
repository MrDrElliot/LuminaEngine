#pragma once

#include "Containers/Function.h"
#include "Containers/String.h"
#include "GUID/GUID.h"
#include "ObjectHandleTyped.h"


namespace Lumina
{
    class CClass;
    class CObject;
    class FArchive;
    class FAssetHandle;

    // A reference to any object by GUID that never keeps its target alive, with the authored path kept only as a fallback.
    struct RUNTIME_API FSoftObjectPath
    {
        FSoftObjectPath() = default;
        explicit FSoftObjectPath(FStringView InPath) { SetPath(InPath); }
        explicit FSoftObjectPath(const FGuid& InGUID) : GUID(InGUID) {}
        explicit FSoftObjectPath(const CObject* Object) { Set(Object); }
        FSoftObjectPath(FStringView InPath, const FGuid& InGUID)
            : Path(InPath.GetData(), InPath.Len())
            , GUID(InGUID)
        {}

        bool IsNull() const { return Path.IsEmpty() && !GUID.IsValid(); }

        // Where the registry has the GUID now, so a rename never leaves this stale.
        FString GetPath() const;

        // Invalid when nothing in memory or the registry answers to it.
        FGuid GetGUID() const;

        // Keeps the GUID the registry has for InPath, so the reference survives a later rename.
        void SetPath(FStringView InPath);

        // Points at Object by GUID, and by path too when Object is a registered asset.
        void Set(const CObject* Object);

        void Reset()
        {
            Path.Reset();
            GUID = FGuid();
        }

        // Memory only, so null while the target is unloaded, mid-load or of another class than Class.
        CObject* Get(const CClass* Class = nullptr) const;

        // Starts the load through FAssetManager, handing back an invalid handle when the path resolves to nothing.
        FAssetHandle Load() const;

        // The target in memory, else loaded from its file, and null when it is neither or of another class than Class.
        CObject* LoadSynchronous(const CClass* Class = nullptr) const;

        // Runs Callback on the game thread once loaded, or right away with null when the path does not resolve.
        void LoadAsync(const TFunction<void(CObject*)>& Callback, const CClass* Class = nullptr) const;

        // The GUIDs decide when both sides have one, and otherwise the paths do, spelled with or without the extension.
        bool operator==(const FSoftObjectPath& Other) const;

        // The registry's current path without its extension, which every pair operator== calls equal shares.
        uint64 Hash() const;
        bool operator!=(const FSoftObjectPath& Other) const { return !(*this == Other); }

        friend RUNTIME_API FArchive& operator<<(FArchive& Ar, FSoftObjectPath& Self);

    private:
        FString Path;
        FGuid   GUID;
    };


    // The reflector relies on this being layout-identical to FSoftObjectPath, with one member and no vtable.
    template<Concept::ObjectPointee T>
    struct TSoftObjectPtr
    {
        TSoftObjectPtr() = default;
        TSoftObjectPtr(std::nullptr_t) {}
        TSoftObjectPtr(const T* Object) : Inner(Object) {}
        explicit TSoftObjectPtr(FStringView InPath) : Inner(InPath) {}
        explicit TSoftObjectPtr(const FSoftObjectPath& InPath) : Inner(InPath) {}
        explicit TSoftObjectPtr(const FGuid& InGUID) : Inner(InGUID) {}

        TSoftObjectPtr& operator=(const T* Object) { Inner.Set(Object); return *this; }
        TSoftObjectPtr& operator=(std::nullptr_t)  { Inner.Reset(); return *this; }

        bool IsNull() const { return Inner.IsNull(); }

        FString               GetPath() const        { return Inner.GetPath(); }
        FGuid                 GetGUID() const        { return Inner.GetGUID(); }
        const FSoftObjectPath& GetSoftPath() const   { return Inner; }
        FSoftObjectPath&      GetSoftPath()          { return Inner; }

        void SetPath(FStringView InPath) { Inner.SetPath(InPath); }
        void Reset()                     { Inner.Reset(); }

        T* Get() const { return static_cast<T*>(Inner.Get(T::StaticClass())); }

        TStrongObjectPtr<T> LoadSynchronous() const
        {
            return TStrongObjectPtr<T>(static_cast<T*>(Inner.LoadSynchronous(T::StaticClass())));
        }

        void LoadAsync(const TFunction<void(T*)>& Callback) const
        {
            Inner.LoadAsync([Callback](CObject* Obj)
            {
                if (Callback)
                {
                    Callback(static_cast<T*>(Obj));
                }
            }, T::StaticClass());
        }

        bool operator==(const TSoftObjectPtr& Other) const { return Inner == Other.Inner; }
        bool operator!=(const TSoftObjectPtr& Other) const { return Inner != Other.Inner; }

        friend FArchive& operator<<(FArchive& Ar, TSoftObjectPtr& Self) { return Ar << Self.Inner; }

    private:
        FSoftObjectPath Inner;
    };

    // The reflector and FSoftObjectProperty rely on TSoftObjectPtr<CObject> being exactly one FSoftObjectPath.
    static_assert(sizeof(TSoftObjectPtr<CObject>) == sizeof(FSoftObjectPath),
        "TSoftObjectPtr<T> must be layout-identical to FSoftObjectPath");
}

namespace Lumina
{
    // Follows the registry, so renaming an asset while a reference to it sits in a set moves its bucket.
    NODISCARD FORCEINLINE uint64 GetTypeHash(const FSoftObjectPath& Path) noexcept
    {
        return Path.Hash();
    }

    template<Concept::ObjectPointee T>
    NODISCARD FORCEINLINE uint64 GetTypeHash(const TSoftObjectPtr<T>& Ptr) noexcept
    {
        return GetTypeHash(Ptr.GetSoftPath());
    }
}
