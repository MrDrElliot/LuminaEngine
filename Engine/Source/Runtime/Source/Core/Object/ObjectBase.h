#pragma once

#include <Containers/Name.h>
#include <Containers/String.h>
#include <Core/LuminaMacros.h>
#include <Core/Assertions/Assert.h>
#include <Platform/GenericPlatform.h>
#include "Core/Threading/Atomic.h"
#include "ObjectFlags.h"
#include "GUID/GUID.h"
#include "ConstructObjectParams.h"
#include "ObjectConcepts.h"

namespace Lumina
{
    namespace Object::Internal
    {
        class FCObjectArray;
    }

    // Publishes what is being constructed, so an object's own constructor can read its class, name and package.
    class RUNTIME_API FScopedObjectConstruction
    {
    public:

        explicit FScopedObjectConstruction(const FConstructCObjectParams& Params);
        ~FScopedObjectConstruction();

        LE_NO_COPYMOVE(FScopedObjectConstruction);

        static const FConstructCObjectParams* Current();

    private:

        const FConstructCObjectParams* Previous;
    };
    class CObjectBase;
    class CClass;
    class CEnum;
    class CStruct;
    
    class CObjectBase
    {
    public:
        friend class Object::Internal::FCObjectArray;
        friend class CPackage;
        friend class FManagedInstanceTable;

        RUNTIME_API CObjectBase();
        RUNTIME_API virtual ~CObjectBase();

        CObjectBase(const CObjectBase&) = delete;
        CObjectBase(CObjectBase&&) = delete;

        CObjectBase& operator=(const CObjectBase&) = delete;
        CObjectBase& operator=(CObjectBase&&) = delete;

        RUNTIME_API CObjectBase(CClass* InClass, EObjectFlags InFlags, CPackage* Package, FName InName, const FGuid& GUID);

        RUNTIME_API void BeginRegister();
        RUNTIME_API void FinishRegister(CClass* InClass);

        EObjectFlags GetFlags() const { return (EObjectFlags)ObjectFlags.load(std::memory_order_relaxed); }

        // The managed wrapper reads this flag in place rather than crossing back to ask whether an object died.
        static size_t GetFlagsOffsetForInterop() { return offsetof(CObjectBase, ObjectFlags); }

        void ClearFlags(EObjectFlags Flags) const { ObjectFlags.fetch_and(~(uint32)Flags, std::memory_order_relaxed); }
        void SetFlag(EObjectFlags Flags) const { ObjectFlags.fetch_or((uint32)Flags, std::memory_order_relaxed); }
        bool HasAnyFlag(EObjectFlags Flags) const { return (ObjectFlags.load(std::memory_order_relaxed) & (uint32)Flags) != 0; }
        bool HasAllFlags(EObjectFlags Flags) const { return (ObjectFlags.load(std::memory_order_relaxed) & (uint32)Flags) == (uint32)Flags; }

        // False for a shell a load has made but not finished reading or post-loading.
        NODISCARD bool IsFullyLoaded() const { return !HasAnyFlag(OF_NeedsLoad | OF_Loading | OF_NeedsPostLoad); }

        RUNTIME_API void ForceDestroyNow();

        // Frees right away when nothing holds a strong reference, where a last release frees at the next drain instead.
        RUNTIME_API void DestroyIfUnreferenced();
        RUNTIME_API int32 GetStrongRefCount() const;

        // Rewires hash buckets without any safety checks, which the caller must guarantee.
        RUNTIME_API void HandleNameChange(const FName& NewName, CPackage* NewPackage = nullptr) noexcept;

        // Takes this object out of its package, which a null package in HandleNameChange or Rename cannot do.
        RUNTIME_API void ClearPackage() noexcept;

        // Called just before the destructor and free.
        RUNTIME_API virtual void OnDestroy() { }

        RUNTIME_API int32 GetInternalIndex() const { return InternalIndex; }

        // Re-keys this object's GUID in the object hash, so another object can take the one it had.
        RUNTIME_API void HandleGUIDChange(const FGuid& NewGUID) noexcept;

        RUNTIME_API void AddToRoot();
        RUNTIME_API void RemoveFromRoot();

        // Strips common CObject prefixes.
        RUNTIME_API virtual FFixedString MakeDisplayName() const;

        // Claims an object array slot and enters the hash tables, once the constructor has run.
        RUNTIME_API void AddObject();

    private:

        // True for the one caller that changed the flag, so two threads setting it race to a single winner.
        bool TrySetFlag(EObjectFlags Flag) const { return (ObjectFlags.fetch_or((uint32)Flag, std::memory_order_acq_rel) & (uint32)Flag) == 0; }
        bool TryClearFlag(EObjectFlags Flag) const { return (ObjectFlags.fetch_and(~(uint32)Flag, std::memory_order_acq_rel) & (uint32)Flag) != 0; }

        // Marks the object and runs OnDestroy once, which the shutdown sweep does a phase before it frees.
        void RunOnDestroy();

        void DestroyInternal();

        void FinishDestroyForShutdown();

    public:

        // Forces base classes to register first.
        RUNTIME_API virtual void RegisterDependencies() { }

        CClass* GetClass() const
        {
            return ClassPrivate;
        }

        FName GetName() const
        {
            return NamePrivate;
        }

        const FGuid& GetGUID() const
        {
            return GUIDPrivate;
        }

        CPackage* GetPackage() const
        {
            return PackagePrivate;
        }

        RUNTIME_API void MarkPackageDirty() const;

        RUNTIME_API int64 GetLoaderIndex() const
        {
            return LoaderIndex;
        }
    
        // Takes anything that converts to a class pointer, and is templated so the check compiles where CClass is complete.
        template<typename TClassType>
        requires std::convertible_to<TClassType, const CClass*>
        bool IsA(TClassType Base) const
        {
            const CClass* Target = Base;
            return IsChildOf(GetClass(), Target);
        }
        
        template<Concept::IsACObject T>
        bool IsA() const
        {
            return IsA(T::StaticClass());
        }

    private:

        template<std::same_as<CClass> TClass>
        static bool IsChildOf(const TClass* Class, const TClass* Base)
        {
            return Class->IsChildOf(Base);
        }

        mutable TAtomic<uint32> ObjectFlags{ OF_None };
        int32                   ManagedInstanceSlot = -1;
        CClass*                 ClassPrivate = nullptr;
        CPackage*               PackagePrivate = nullptr;
        FName                   NamePrivate;
        FGuid                   GUIDPrivate;
        int32                   InternalIndex = -1;
        
        // Index into this object's package export map.
        int32                   LoaderIndex = 0;
    };


    struct FFunctionGroupDesc;

    using FEnumConstructor   = CEnum* (*)();
    using FStructConstructor = CStruct* (*)();
    using FClassConstructor  = CClass* (*)();
    using FFunctionGroupConstructor = const FFunctionGroupDesc* (*)();

    // Every reflected type one module compiled in, constructed together once the module is registered.
    struct FCompiledInTypes
    {
        const FEnumConstructor*   Enums = nullptr;
        uint32                    NumEnums = 0;
        const FStructConstructor* Structs = nullptr;
        uint32                    NumStructs = 0;
        const FClassConstructor*  Classes = nullptr;
        uint32                    NumClasses = 0;
        const FFunctionGroupConstructor* FunctionGroups = nullptr;
        uint32                    NumFunctionGroups = 0;
        const char*               Module = nullptr;
        // The reflector's hash of every size and offset it laid out, which the module's C# bindings carry too.
        uint64                    LayoutHash = 0;
    };

    // Queues a module's types from its static initializer, so they are built once the reflection system is up.
    struct FTypeRegistrar
    {
        RUNTIME_API explicit FTypeRegistrar(const FCompiledInTypes& Types);
    };

    // The layout hash the named module registered, or zero when no loaded module has that name.
    RUNTIME_API uint64 FindModuleLayoutHash(FStringView Module);

    RUNTIME_API void InitializeCObjectSystem();
    RUNTIME_API void ShutdownCObjectSystem();

    RUNTIME_API void FinishRegistration(CObjectBase* Object);

    // Builds every queued type and its default object, bases before the classes that derive from them.
    RUNTIME_API void RegisterPendingTypes();

    // Runs RegisterPendingTypes unless it is already running, for a caller that may be inside that pass.
    RUNTIME_API void SettlePendingTypes();

    RUNTIME_API int32 SnapshotPendingTypes();

    // Drops modules queued since the snapshot, whose constructors point into a DLL that is about to be freed.
    RUNTIME_API void RollbackPendingTypes(int32 Snapshot);
}
