#include "RuntimePCH.h"
#include "ObjectBase.h"
#include "Class.h"
#include "Cast.h"
#include "ScriptClass.h"
#include "Lumina.h"
#include "ManagedInstance.h"
#include "ObjectAllocator.h"
#include "ObjectArray.h"
#include "ObjectHash.h"
#include "Core/Reflection/ReflectionDesc.h"
#include "Core/Reflection/Type/FunctionNamespace.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Log/Log.h"
#include "Memory/Memory.h"
#include "Package/Package.h"

namespace Lumina
{

    struct FPendingTypes
    {
        // Classes allocated before the object system could finish them, completed in allocation order.
        TVector<CObjectBase*>            Registrants;

        TVector<const FCompiledInTypes*> Modules;
        int32                            NumRegistered = 0;

        // Copied out of the module, since its table lives in a DLL that can be freed.
        THashMap<FString, uint64>        LayoutHashes;

        TVector<TUniquePtr<FFunctionNamespace>> FunctionNamespaces;
        TVector<FFunctionNamespace*>     FunctionNamespaceList;

        // A default object can register types of its own, so the pass must not restart while it builds one.
        bool                             bRegistering = false;
    };

    static FPendingTypes& PendingTypes()
    {
        static FPendingTypes Pending;
        return Pending;
    }

    namespace Object::Internal
    {
        // The currently constructing context of a CObject.
        static thread_local const FConstructCObjectParams*  GConstructing{};
    }

    FScopedObjectConstruction::FScopedObjectConstruction(const FConstructCObjectParams& Params)
        : Previous(Object::Internal::GConstructing)
    {
        Object::Internal::GConstructing = &Params;
    }

    FScopedObjectConstruction::~FScopedObjectConstruction()
    {
        Object::Internal::GConstructing = Previous;
    }

    const FConstructCObjectParams* FScopedObjectConstruction::Current()
    {
        return Object::Internal::GConstructing;
    }

    CObjectBase::CObjectBase()
        : InternalIndex(Constants::kIndexNone)
    {
        if (const FConstructCObjectParams* Params = FScopedObjectConstruction::Current())
        {
            // Rooting and destruction each own state of their own, so a flag copied from another object must not claim either.
            ObjectFlags.store(Params->Flags & ~(OF_Rooted | OF_MarkedDestroy | OF_DestroyStarted), std::memory_order_relaxed);
            ClassPrivate   = const_cast<CClass*>(Params->Class);
            PackagePrivate = Params->Package;
            NamePrivate    = Params->Name;
            GUIDPrivate    = Params->Guid;
        }
    }

    CObjectBase::~CObjectBase()
    {
        // Gated on the flag so reaching through ClassPrivate is confined to objects with script storage.
        if (HasAnyFlag(OF_ScriptProperties) && ClassPrivate != nullptr)
        {
            if (const CScriptClass* ScriptClass = ToScriptClass(ClassPrivate))
            {
                ScriptClass->DestructScriptProperties(this);
            }
        }

        // Guarded on the slot, so an object that was never wrapped pays only a compare.
        if (ManagedInstanceSlot != Constants::kIndexNone)
        {
            ManagedInstances::Release(this);
        }

        FObjectHashTables::Get().RemoveObject(this);
        if (InternalIndex != Constants::kIndexNone)
        {
            Object::Internal::DeallocateObject(InternalIndex);
            InternalIndex = Constants::kIndexNone;
        }
    }

    CObjectBase::CObjectBase(CClass* InClass, EObjectFlags InFlags, CPackage* Package, FName InName, const FGuid& GUID)
        : ObjectFlags(InFlags)
        , ClassPrivate(InClass)
        , PackagePrivate(Package)
        , NamePrivate(Move(InName))
        , GUIDPrivate(GUID)
        , InternalIndex(Constants::kIndexNone)
    {
    }

    void CObjectBase::BeginRegister()
    {
        PendingTypes().Registrants.Add(this);
    }

    void CObjectBase::FinishRegister(CClass* InClass)
    {
        ASSERT(ClassPrivate == nullptr);
        ClassPrivate = InClass;

        AddObject();
        AddToRoot();
    }
    
    // The shutdown sweep runs OnDestroy a phase before the free, so the flag, not the claim, keeps it single.
    void CObjectBase::RunOnDestroy()
    {
        SetFlag(OF_MarkedDestroy);
        if (TrySetFlag(OF_DestroyStarted))
        {
            OnDestroy();
        }
    }

    void CObjectBase::DestroyInternal()
    {
        RunOnDestroy();
        Global::GCObjectAllocator.FreeCObject(this);
    }

    void CObjectBase::FinishDestroyForShutdown()
    {
        // The claim is what keeps this exactly once, and an object created during the OnDestroy pass gets its OnDestroy here.
        if (Object::Internal::TryClaimDestroyForShutdown(this))
        {
            DestroyInternal();
        }
    }

    void CObjectBase::ForceDestroyNow()
    {
        // Valid at shutdown but a bug at runtime, so long-lived non-owning references must be weak.
        DEBUG_ASSERT(Object::Internal::IsShuttingDown() || Object::Internal::GetStrongRefCountByIndex(InternalIndex) == 0,
            "ForceDestroyNow on an object with live strong references; holders will dangle. Use TWeakObjectPtr for non-owning references.");

        Object::Internal::ForceDestroy(this);
    }

    void CObjectBase::DestroyIfUnreferenced()
    {
        // Serialized against weak-to-strong upgrades, so this cannot race a resurrection into a free.
        Object::Internal::ConditionalDestroy(this);
    }

    int32 CObjectBase::GetStrongRefCount() const
    {
        return Object::Internal::GetStrongRefCountByIndex(InternalIndex);
    }

    void CObjectBase::HandleNameChange(const FName& NewName, CPackage* NewPackage) noexcept
    {
        FObjectHashTables::Get().RemoveObject(this);
        
        NamePrivate = NewName;
        
        if (NewPackage != PackagePrivate && NewPackage != nullptr)
        {
            PackagePrivate = NewPackage;
        }

        FObjectHashTables::Get().AddObject(this);
    }

    void CObjectBase::ClearPackage() noexcept
    {
        FObjectHashTables::Get().RemoveObject(this);
        PackagePrivate = nullptr;
        FObjectHashTables::Get().AddObject(this);
    }

    void CObjectBase::HandleGUIDChange(const FGuid& NewGUID) noexcept
    {
        if (NewGUID == GUIDPrivate)
        {
            return;
        }

        // The hash is keyed on the GUID, so it has to come out before the value moves under it.
        FObjectHashTables::Get().RemoveObject(this);
        GUIDPrivate = NewGUID;
        FObjectHashTables::Get().AddObject(this);
    }

    void CObjectBase::MarkPackageDirty() const
    {
        if (PackagePrivate != nullptr)
        {
            PackagePrivate->MarkDirty();
        }
    }

    // Rooting holds one strong reference for as long as the flag is set, which the flag's single winner takes and drops.
    void CObjectBase::AddToRoot()
    {
        if (!TrySetFlag(OF_Rooted))
        {
            return;
        }

        Object::Internal::FCObjectEntry* Entry = Object::Internal::GetEntry(this);
        if (Entry == nullptr || !Entry->AddStrongRefIfAlive())
        {
            ClearFlags(OF_Rooted);
        }
    }

    void CObjectBase::RemoveFromRoot()
    {
        if (TryClearFlag(OF_Rooted))
        {
            Object::Internal::ReleaseStrongRef(this);
        }
    }

    FFixedString CObjectBase::MakeDisplayName() const
    {
        return *NamePrivate;
    }

    void CObjectBase::AddObject()
    {
        if (InternalIndex != Constants::kIndexNone)
        {
            return;
        }
        InternalIndex = Object::Internal::AllocateObject(this).Index;
        FObjectHashTables::Get().AddObject(this);
    }

    void FinishRegistration(CObjectBase* Object)
    {
        TVector<CObjectBase*>& Pending = PendingTypes().Registrants;
        const int32 Index = Pending.Find(Object);
        if (Index != Constants::kIndexNone)
        {
            Pending.RemoveAt(Index);
            Object->FinishRegister(static_cast<CClass*>(Object)->GetMetaClass());
        }
    }

    FTypeRegistrar::FTypeRegistrar(const FCompiledInTypes& Types)
    {
        PendingTypes().Modules.Add(&Types);
        if (Types.Module != nullptr)
        {
            PendingTypes().LayoutHashes[FString(Types.Module)] = Types.LayoutHash;
        }
    }

    uint64 FindModuleLayoutHash(FStringView Module)
    {
        const THashMap<FString, uint64>& Hashes = PendingTypes().LayoutHashes;
        auto It = Hashes.Find(FString(Module.GetData(), Module.Len()));
        return It != nullptr ? (*It) : 0;
    }

    int32 SnapshotPendingTypes()
    {
        return PendingTypes().Modules.Num();
    }

    void RollbackPendingTypes(int32 Snapshot)
    {
        FPendingTypes& Pending = PendingTypes();

        // A registered module's types are live, so only the refused module's tail can be dropped.
        ASSERT(Snapshot >= Pending.NumRegistered);
        if (Snapshot < Pending.Modules.Num())
        {
            Pending.Modules.SetNum(Snapshot);
        }
    }

    static void RegisterFunctionGroup(FPendingTypes& Pending, const FFunctionGroupDesc& Group)
    {
        FFunctionNamespace* Namespace = Reflection::FindFunctionNamespace(FName(Group.Namespace));
        if (Namespace == nullptr)
        {
            TUniquePtr<FFunctionNamespace> Created = MakeUnique<FFunctionNamespace>(FName(Group.Namespace));
            Namespace = Created.Get();
            Pending.FunctionNamespaces.Add(Move(Created));
            Pending.FunctionNamespaceList.Add(Namespace);
        }
        Namespace->AddGroup(Group);
    }

    namespace Reflection
    {
        TSpan<FFunctionNamespace* const> GetFunctionNamespaces()
        {
            return PendingTypes().FunctionNamespaceList;
        }

        FFunctionNamespace* FindFunctionNamespace(const FName& Namespace)
        {
            for (FFunctionNamespace* Candidate : PendingTypes().FunctionNamespaceList)
            {
                if (Candidate->GetName() == Namespace)
                {
                    return Candidate;
                }
            }
            return nullptr;
        }

        FFunction* FindFunction(FStringView QualifiedName)
        {
            const int32 Split = QualifiedName.FindLast("::");
            if (Split == Constants::kIndexNone)
            {
                return nullptr;
            }
            FFunctionNamespace* Namespace = FindFunctionNamespace(FName(QualifiedName.Left(Split)));
            return Namespace != nullptr ? Namespace->FindFunction(FName(QualifiedName.RightChop(Split + 2))) : nullptr;
        }
    }

    void SettlePendingTypes()
    {
        if (!PendingTypes().bRegistering)
        {
            RegisterPendingTypes();
        }
    }

    void RegisterPendingTypes()
    {
        FPendingTypes& Pending = PendingTypes();
        const TGuardValue<bool> Guard(Pending.bRegistering, true);
        while (!Pending.Registrants.IsEmpty() || Pending.NumRegistered < Pending.Modules.Num())
        {
            // Finishing one can allocate another, which queues behind it.
            while (!Pending.Registrants.IsEmpty())
            {
                FinishRegistration(Pending.Registrants[0]);
            }

            const int32 First = Pending.NumRegistered;
            const int32 Last = Pending.Modules.Num();
            Pending.NumRegistered = Last;

            // Enums and structs first, since a class's properties can name either.
            for (int32 Index = First; Index < Last; ++Index)
            {
                const FCompiledInTypes& Types = *Pending.Modules[Index];
                for (uint32 Enum = 0; Enum < Types.NumEnums; ++Enum)
                {
                    Types.Enums[Enum]();
                }
                for (uint32 Struct = 0; Struct < Types.NumStructs; ++Struct)
                {
                    Types.Structs[Struct]();
                }
            }

            TVector<CClass*> NewClasses;
            for (int32 Index = First; Index < Last; ++Index)
            {
                const FCompiledInTypes& Types = *Pending.Modules[Index];
                for (uint32 Class = 0; Class < Types.NumClasses; ++Class)
                {
                    NewClasses.Add(Types.Classes[Class]());
                }
            }

            // Once the round's classes all hold their members, since a base can be constructed after its subclass.
            for (CClass* NewClass : NewClasses)
            {
                NewClass->Link();
            }

            // Before any default object, whose constructor may call one.
            for (int32 Index = First; Index < Last; ++Index)
            {
                const FCompiledInTypes& Types = *Pending.Modules[Index];
                for (uint32 Group = 0; Group < Types.NumFunctionGroups; ++Group)
                {
                    RegisterFunctionGroup(Pending, *Types.FunctionGroups[Group]());
                }
            }

            auto Depth = [](const CClass* Class)
            {
                int32 Result = 0;
                for (; Class != nullptr; Class = Class->GetSuperClass())
                {
                    ++Result;
                }
                return Result;
            };

            // Bases first, so a default object never sees an incomplete parent.
            Algo::Sort(NewClasses, [&Depth](const CClass* A, const CClass* B) { return Depth(A) < Depth(B); });

            for (CClass* NewClass : NewClasses)
            {
                (void)NewClass->GetDefaultObject();
            }
        }
    }

    void InitializeCObjectSystem()
    {
        Object::Internal::AllocateObjectPool();
        Memory::RegisterCountedCategory("CObject", [] { return Global::GCObjectAllocator.GetStats(); });
    }

    void ShutdownCObjectSystem()
    {
        Object::Internal::BeginShutdown();
        Object::Internal::Shutdown();

        FObjectHashTables::Get().Clear();
    }
}
