#include "RuntimePCH.h"
#include "Scripting/DotNet/DotNetExport.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Scripting/DotNet/ExportSignature.h"
#include "Core/Delegates/ScriptDelegate.h"
#include "Scripting/EntityScript.h"
#include "World/World.h"
#include "World/WorldManager.h"
#include "World/ECS/Registry.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/Component.h"

namespace
{
    Lumina::ECS::FRegistry* LmRegistryFromWorld(uint64 World)
    {
        Lumina::CWorld* W = reinterpret_cast<Lumina::CWorld*>(World);
        return W ? &W->GetEntityRegistry() : nullptr;
    }
}

// Resolves a reflected component type name to its op-table token (the C# side caches it per type).
LUMINA_DOTNET_EXPORT(const void*, FindComponentOps)(const char* Name, int Len)
{
    if (Name == nullptr || Len <= 0)
    {
        return nullptr;
    }
    return Lumina::FindComponentOps(Lumina::FStringView(Name, static_cast<size_t>(Len)));
}

// The token of the component a C# system query skips unless it names it, as ECS::TQuery does; null while none is registered.
LUMINA_DOTNET_EXPORT(const void*, FindDisablingComponentOps)()
{
    const Lumina::ECS::FComponentTypeID TypeID = Lumina::ECS::FComponentTypeRegistry::Get().GetDisablingComponent();
    const Lumina::CStruct* Struct = TypeID != Lumina::ECS::InvalidComponentTypeID ? Lumina::FindComponentStructByTypeId(TypeID) : nullptr;
    return Struct != nullptr ? Struct->GetComponentOps() : nullptr;
}

namespace
{
    // Inline down to the sparse probe, since this is the path every C# get takes.
    FORCEINLINE Lumina::ECS::FSparseSet* LmFindPool(uint64 World, const void* Ops)
    {
        Lumina::CWorld* W = reinterpret_cast<Lumina::CWorld*>(World);
        const auto* O = static_cast<const Lumina::FComponentOps*>(Ops);
        return (W && O) ? W->GetEntityRegistry().FindStorage(O->GetTypeID()) : nullptr;
    }

    // A parallel script shares each pool with scripts on other workers, so its change runs at the sync point.
    template<typename TFunc>
    void LmApplyOrDefer(uint64 World, TFunc&& Func)
    {
        Lumina::CWorld* W = reinterpret_cast<Lumina::CWorld*>(World);
        if (Lumina::ECS::FCommandBus::ShouldDefer())
        {
            W->GetCommandBus().Enqueue(Lumina::Forward<TFunc>(Func));
            return;
        }
        Func(W->GetEntityRegistry());
    }
}

// Managed code writes through what it gets without crossing again, so a tracked pool stamps here and counts the pointer as cached.
LUMINA_DOTNET_EXPORT(void*, GetComponent)(uint64 World, uint32 Entity, const void* Ops)
{
    Lumina::EntityScripts::CheckParallelAccess(static_cast<Lumina::ECS::FEntity>(Entity), "GetComponent");
    Lumina::ECS::FSparseSet* Pool = LmFindPool(World, Ops);
    if (Pool == nullptr)
    {
        return nullptr;
    }
    Pool->MarkPointersEscaped();
    return Pool->GetRawForWrite(static_cast<Lumina::ECS::FEntity>(Entity));
}

// For read access, which neither stamps the row nor counts the pointer as escaped, since nothing is written through it. OutEpoch may be null.
LUMINA_DOTNET_EXPORT(const void*, GetComponentRead)(uint64 World, uint32 Entity, const void* Ops, const uint32** OutEpoch)
{
    Lumina::EntityScripts::CheckParallelAccess(static_cast<Lumina::ECS::FEntity>(Entity), "GetComponentRead");
    const Lumina::ECS::FSparseSet* Pool = LmFindPool(World, Ops);
    const void* Component = Pool != nullptr ? Pool->GetRaw(static_cast<Lumina::ECS::FEntity>(Entity)) : nullptr;
    if (OutEpoch != nullptr)
    {
        *OutEpoch = Component != nullptr ? Pool->GetLayoutEpoch() : nullptr;
    }
    return Component;
}

// Also hands back the pool's layout epoch, so the view can revalidate itself without crossing again.
LUMINA_DOTNET_EXPORT(void*, GetComponentTracked)(uint64 World, uint32 Entity, const void* Ops, const uint32** OutEpoch)
{
    Lumina::EntityScripts::CheckParallelAccess(static_cast<Lumina::ECS::FEntity>(Entity), "GetComponentTracked");
    *OutEpoch = nullptr;
    Lumina::ECS::FSparseSet* Pool = LmFindPool(World, Ops);
    if (Pool == nullptr)
    {
        return nullptr;
    }
    Pool->MarkPointersEscaped();
    void* Component = Pool->GetRawForWrite(static_cast<Lumina::ECS::FEntity>(Entity));
    if (Component != nullptr)
    {
        *OutEpoch = Pool->GetLayoutEpoch();
    }
    return Component;
}

// The pool's lookup block, which managed code reads in place while its layout epoch holds, or null before any entity held the component.
LUMINA_DOTNET_EXPORT(const void*, FindPoolLookup)(uint64 World, const void* Ops)
{
    const Lumina::ECS::FSparseSet* Pool = LmFindPool(World, Ops);
    return Pool != nullptr ? Pool->GetLookup() : nullptr;
}

// The index a world keys its pools by, or -1 for a null token.
LUMINA_DOTNET_EXPORT(int, ComponentTypeId)(const void* Ops)
{
    const auto* O = static_cast<const Lumina::FComponentOps*>(Ops);
    return O != nullptr ? static_cast<int>(O->GetTypeID()) : -1;
}

// Nonzero while the world runs ParallelUpdate scripts, when a managed lookup crosses for the access check. Null in a shipping build, which has no check.
LUMINA_DOTNET_EXPORT(const void*, ParallelScriptPassFlag)(uint64 World)
{
#if defined(LE_SHIPPING)
    return nullptr;
#else
    Lumina::CWorld* W = reinterpret_cast<Lumina::CWorld*>(World);
    return W != nullptr ? &W->GetParallelScriptPasses() : nullptr;
#endif
}

// A reflected function hands back a bare component pointer, so this finds its owner for the view to track.
LUMINA_DOTNET_EXPORT(uint8, TrackComponentPointer)(const void* Payload, const void* Ops, uint64* OutWorld, uint32* OutEntity, const uint32** OutEpoch)
{
    *OutWorld = 0;
    *OutEntity = 0;
    *OutEpoch = nullptr;
    const auto* O = static_cast<const Lumina::FComponentOps*>(Ops);
    if (Payload == nullptr || O == nullptr || Lumina::Global::GWorldManager == nullptr)
    {
        return 0;
    }

    uint8 Found = 0;
    Lumina::Global::GWorldManager->ForEachWorld([&](Lumina::CWorld& World)
    {
        if (Found != 0)
        {
            return;
        }

        Lumina::ECS::FSparseSet* Pool = World.GetEntityRegistry().FindStorage(static_cast<uint32>(O->TypeId));
        const Lumina::ECS::FEntity Owner = Pool != nullptr ? Pool->FindPayloadOwner(Payload) : Lumina::ECS::NullEntity;
        if (!Owner.IsNull())
        {
            Pool->MarkPointersEscaped();
            Pool->StampEntity(Owner);
            *OutWorld = reinterpret_cast<uint64>(&World);
            *OutEntity = Owner.GetPacked();
            *OutEpoch = Pool->GetLayoutEpoch();
            Found = 1;
        }
    });
    return Found;
}

LUMINA_DOTNET_EXPORT(int, HasComponent)(uint64 World, uint32 Entity, const void* Ops)
{
    Lumina::EntityScripts::CheckParallelAccess(static_cast<Lumina::ECS::FEntity>(Entity), "HasComponent");
    const Lumina::ECS::FSparseSet* Pool = LmFindPool(World, Ops);
    return Pool && Pool->Contains(static_cast<Lumina::ECS::FEntity>(Entity)) ? 1 : 0;
}

// Get-or-emplace a default component, returning the pointer to configure in place.
LUMINA_DOTNET_EXPORT(void*, EmplaceComponent)(uint64 World, uint32 Entity, const void* Ops)
{
    Lumina::EntityScripts::CheckParallelAccess(static_cast<Lumina::ECS::FEntity>(Entity), "EmplaceComponent");
    Lumina::ECS::FRegistry* R = LmRegistryFromWorld(World);
    const auto* O = static_cast<const Lumina::FComponentOps*>(Ops);
    if (R == nullptr || O == nullptr)
    {
        return nullptr;
    }

    // A parallel script gets a component it already has in place, and otherwise fills a staged one the sync point adds.
    const Lumina::ECS::FEntity Target = static_cast<Lumina::ECS::FEntity>(Entity);
    if (Lumina::ECS::FCommandBus::ShouldDefer())
    {
        return O->Has(*R, Target) ? O->Get(*R, Target) : O->StageEmplace(reinterpret_cast<Lumina::CWorld*>(World)->GetCommandBus(), Target);
    }
    return O->Emplace(*R, Target);
}

LUMINA_DOTNET_EXPORT(int, RemoveComponent)(uint64 World, uint32 Entity, const void* Ops)
{
    Lumina::EntityScripts::CheckParallelAccess(static_cast<Lumina::ECS::FEntity>(Entity), "RemoveComponent");
    Lumina::ECS::FRegistry* R = LmRegistryFromWorld(World);
    const auto* O = static_cast<const Lumina::FComponentOps*>(Ops);
    if (R == nullptr || O == nullptr)
    {
        return 0;
    }

    // A parallel script removes at the sync point, and reports success since the removal is now owed.
    if (Lumina::ECS::FCommandBus::ShouldDefer())
    {
        reinterpret_cast<Lumina::CWorld*>(World)->GetCommandBus().Enqueue([O, Target = static_cast<Lumina::ECS::FEntity>(Entity)](Lumina::ECS::FRegistry& Registry)
        {
            O->Remove(Registry, Target);
        });
        return 1;
    }
    return O->Remove(*R, static_cast<Lumina::ECS::FEntity>(Entity));
}

// Allocates the listener, whose address is the disconnect key, and returns it as an opaque handle.
LUMINA_DOTNET_EXPORT(void*, RegistryConnect)(uint64 World, const void* Ops, int32 Kind)
{
    Lumina::ECS::FRegistry* R = LmRegistryFromWorld(World);
    const auto* O = static_cast<const Lumina::FComponentOps*>(Ops);
    if (R == nullptr || O == nullptr)
    {
        return nullptr;
    }

    // Teardown has already released this world's listeners, so one made now would outlive the world untracked.
    if (reinterpret_cast<Lumina::CWorld*>(World)->IsTearingDown())
    {
        return nullptr;
    }

    // Tracked per world, since a torn down world takes its registry and nothing else would free the listener.
    auto* Listener = new Lumina::FManagedSignalListener();
    Lumina::DotNet::TrackSignalListener(reinterpret_cast<Lumina::CWorld*>(World), Listener);

    // The handle is usable at once, and only the pool's shared listener list waits for a parallel script's sync point.
    LmApplyOrDefer(World, [O, Kind, Listener](Lumina::ECS::FRegistry& Registry)
    {
        O->ConnectSignal(Registry, static_cast<Lumina::EComponentSignal>(Kind), Listener);
    });
    return Listener;
}

LUMINA_DOTNET_EXPORT(void*, RegistryGetSignalDelegate)(void* Handle)
{
    auto* Listener = static_cast<Lumina::FManagedSignalListener*>(Handle);
    return Listener != nullptr ? static_cast<Lumina::FScriptDelegateBase*>(&Listener->Signal) : nullptr;
}

// Disconnect a listener returned by Connect and free it. Safe with a null handle / torn-down world.
LUMINA_DOTNET_EXPORT(void, RegistryDisconnect)(uint64 World, const void* Ops, int32 Kind, void* Handle)
{
    if (Handle == nullptr || World == 0)
    {
        return;
    }

    LmApplyOrDefer(World, [World, O = static_cast<const Lumina::FComponentOps*>(Ops), Kind, Handle](Lumina::ECS::FRegistry& Registry)
    {
        // World teardown frees every listener it tracked before scripts detach, so a dispose from OnDetach lands here after it.
        if (!Lumina::DotNet::ForgetSignalListener(reinterpret_cast<Lumina::CWorld*>(World), Handle))
        {
            return;
        }

        auto* Listener = static_cast<Lumina::FManagedSignalListener*>(Handle);
        if (O != nullptr)
        {
            O->DisconnectSignal(Registry, static_cast<Lumina::EComponentSignal>(Kind), Listener);
        }
        delete Listener;
    });
}

// Fire on_update<T> for an entity's component (the manual "signal" pulse). No-op for tags or if absent.
LUMINA_DOTNET_EXPORT(void, RegistryPatch)(uint64 World, uint32 Entity, const void* Ops)
{
    Lumina::ECS::FRegistry* R = LmRegistryFromWorld(World);
    const auto* O = static_cast<const Lumina::FComponentOps*>(Ops);
    if (R == nullptr || O == nullptr)
    {
        return;
    }

    // Update listeners run managed code against the registry, so a parallel script's pulse fires at the sync point.
    LmApplyOrDefer(World, [O, Target = static_cast<Lumina::ECS::FEntity>(Entity)](Lumina::ECS::FRegistry& Registry)
    {
        O->Patch(Registry, Target);
    });
}

LUMINA_DOTNET_SIGNATURES(
    LUMINA_DOTNET_SIG(FindComponentOps),
    LUMINA_DOTNET_SIG(FindDisablingComponentOps),
    LUMINA_DOTNET_SIG(GetComponent),
    LUMINA_DOTNET_SIG(GetComponentRead),
    LUMINA_DOTNET_SIG(GetComponentTracked),
    LUMINA_DOTNET_SIG(FindPoolLookup),
    LUMINA_DOTNET_SIG(ComponentTypeId),
    LUMINA_DOTNET_SIG(ParallelScriptPassFlag),
    LUMINA_DOTNET_SIG(TrackComponentPointer),
    LUMINA_DOTNET_SIG(HasComponent),
    LUMINA_DOTNET_SIG(EmplaceComponent),
    LUMINA_DOTNET_SIG(RemoveComponent),
    LUMINA_DOTNET_SIG(RegistryConnect),
    LUMINA_DOTNET_SIG(RegistryGetSignalDelegate),
    LUMINA_DOTNET_SIG(RegistryDisconnect),
    LUMINA_DOTNET_SIG(RegistryPatch)
);
