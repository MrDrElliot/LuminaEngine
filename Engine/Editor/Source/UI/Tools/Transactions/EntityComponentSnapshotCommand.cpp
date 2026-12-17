#include "EntityComponentSnapshotCommand.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/ECS/Registry.h"

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Core/Object/Class.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Serialization/ObjectArchiver.h"
#include "Scripting/EntityScript.h"
#include "World/World.h"
#include "World/ExternalEntities/ExternalEntities.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Components/TransformComponent.h"

namespace Lumina
{
    namespace
    {
        // Marks an entity that did not carry the component when the image was taken.
        constexpr int32 AbsentComponent = -1;
    }

    bool FEntityComponentSnapshotCommand::CanSnapshotComponent(const CStruct* ComponentType)
    {
        return ComponentType != nullptr && FindComponentOps(*ComponentType->GetName()) != nullptr;
    }

    FEntityComponentSnapshotCommand::FEntityComponentSnapshotCommand(CWorld* InWorld, TVector<ECS::FEntity> InEntities, CStruct* InComponentType)
        : World(InWorld)
        , Entities(Move(InEntities))
        , ComponentType(InComponentType)
    {
        if (ComponentType != nullptr)
        {
            Ops = FindComponentOps(*ComponentType->GetName());
        }

        Capture(Before, OverridesBefore);

        PresentBefore.Init(0u, Entities.Num());
        if (CWorld* W = World.Get(); W != nullptr && Ops != nullptr)
        {
            ECS::FRegistry& Registry = W->GetEntityRegistry();
            for (int32 i = 0; i < Entities.Num(); ++i)
            {
                PresentBefore[i] = Registry.IsValid(Entities[i]) && Ops->Has(Registry, Entities[i]) != 0;
            }
        }
        KeepTerrainStores();
    }

    void FEntityComponentSnapshotCommand::KeepTerrainStores()
    {
        if (CWorld* W = World.Get())
        {
            STerrainComponent::CollectStores(W->GetEntityRegistry(), TSpan<const ECS::FEntity>(Entities.GetData(), Entities.Num()), TerrainStores);
        }
    }

    CStruct* FEntityComponentSnapshotCommand::ResolveType() const
    {
        if (Ops != nullptr && Ops->GetTypeID() != ECS::InvalidComponentTypeID)
        {
            if (CStruct* Current = ECS::FComponentTypeRegistry::Get().GetInfo(Ops->GetTypeID()).GetStruct())
            {
                return Current;
            }
        }
        return ComponentType;
    }

    void FEntityComponentSnapshotCommand::Finalize()
    {
        TVector<TVector<FName>> Unused;
        Capture(After, Unused);
        KeepTerrainStores();

        CWorld* W = World.Get();
        CStruct* Type = ResolveType();
        if (W == nullptr || Ops == nullptr || Type == nullptr)
        {
            return;
        }

        // Every component edit records its prefab override here, so no caller can forget and lose it on the next refresh.
        ECS::FRegistry& Registry = W->GetEntityRegistry();
        for (int32 i = 0; i < Entities.Num(); ++i)
        {
            const ECS::FEntity Entity = Entities[i];
            if (!Registry.IsValid(Entity))
            {
                continue;
            }

            const bool bPresentNow = Ops->Has(Registry, Entity) != 0;
            if (PresentBefore[i] && !bPresentNow)
            {
                CPrefab::NoteComponentRemoved(Registry, Entity, Type);
            }
            else if (!PresentBefore[i] && bPresentNow)
            {
                CPrefab::NoteComponentAdded(Registry, Entity, Type);
            }

            if (bPresentNow)
            {
                CPrefab::RecaptureComponentOverrides(Registry, Entity, Type);
            }
        }

        OverridesAfter.Reset();
        for (ECS::FEntity Entity : Entities)
        {
            OverridesAfter.Add(CPrefab::GetComponentOverrides(Registry, Entity, Type));
        }
    }

    void FEntityComponentSnapshotCommand::Capture(TVector<uint8>& Out, TVector<TVector<FName>>& OutOverrides) const
    {
        LUMINA_PROFILE_SCOPE();

        Out.Reset();
        OutOverrides.Reset();

        CWorld* W = World.Get();
        CStruct* Type = ResolveType();
        if (W == nullptr || Type == nullptr || Ops == nullptr)
        {
            return;
        }

        ECS::FRegistry& Registry = W->GetEntityRegistry();

        FMemoryWriter Writer(Out);
        FObjectProxyArchiver Ar(Writer, false);

        for (ECS::FEntity Entity : Entities)
        {
            OutOverrides.Add(Registry.IsValid(Entity) ? CPrefab::GetComponentOverrides(Registry, Entity, Type) : TVector<FName>());
            const bool bPresent = Registry.IsValid(Entity) && Ops->Has(Registry, Entity) != 0;

            int32 Size = AbsentComponent;
            const int64 SizePosition = Ar.Tell();
            Ar << Size;

            if (!bPresent)
            {
                continue;
            }

            // Null for a tag, whose presence still has to survive the round trip even with no data.
            void* Component = Ops->Get(Registry, Entity);

            const int64 DataStart = Ar.Tell();
            if (Component != nullptr)
            {
                Type->SerializeProperties(Ar, Component);
            }
            const int64 DataEnd = Ar.Tell();

            Size = (int32)(DataEnd - DataStart);
            Ar.Seek(SizePosition);
            Ar << Size;
            Ar.Seek(DataEnd);
        }
    }

    void FEntityComponentSnapshotCommand::Restore(const TVector<uint8>& In, const TVector<TVector<FName>>& Overrides) const
    {
        LUMINA_PROFILE_SCOPE();

        // Null once the map is closed or swapped, so a stale undo no-ops.
        CWorld* W = World.Get();
        CStruct* Type = ResolveType();
        if (W == nullptr || Type == nullptr || Ops == nullptr || In.IsEmpty())
        {
            return;
        }

        ECS::FRegistry& Registry = W->GetEntityRegistry();

        FMemoryReader Reader(In);
        FObjectProxyArchiver Ar(Reader, true);

        // Loading over the live list drops its scripts, so they detach first like a prefab refresh does.
        const bool bScriptsRestored = (Type == SEntityScriptComponent::StaticStruct());

        for (int32 Index = 0; Index < Entities.Num(); ++Index)
        {
            const ECS::FEntity Entity = Entities[Index];
            int32 Size = AbsentComponent;
            Ar << Size;

            const int64 DataStart = Ar.Tell();
            const bool bValid = Registry.IsValid(Entity);

            if (Size < 0)
            {
                // Absent when the image was taken, so a component added inside the transaction comes off.
                if (bValid && Ops->Has(Registry, Entity) != 0)
                {
                    Ops->Remove(Registry, Entity);
                }
                continue;
            }

            if (bValid)
            {
                if (bScriptsRestored)
                {
                    EntityScripts::DetachAll(Registry, Entity);
                }

                // Get-or-emplace, so one removed inside the transaction is back before it gets filled.
                void* Component = Registry.IsValid(Entity) ? Ops->Emplace(Registry, Entity) : nullptr;
                if (Component != nullptr)
                {
                    Type->SerializeProperties(Ar, Component);

                    // The write above is a raw store, so the registry signal has to be raised by hand.
                    Ops->Patch(Registry, Entity);

                    if (Index < Overrides.Num())
                    {
                        CPrefab::RestoreComponentOverrides(Registry, Entity, Type, Overrides[Index]);
                    }
                }
            }

            // Unconditional, so a component that went away since the capture skips its bytes cleanly.
            Ar.Seek(DataStart + Size);
        }
    }

    void FEntityComponentSnapshotCommand::MarkChanged() const
    {
        ExternalEntities::MarkChanged(World.Get(), Entities);
    }

    void FEntityComponentSnapshotCommand::Undo() { Restore(Before, OverridesBefore); }
    void FEntityComponentSnapshotCommand::Redo() { Restore(After, OverridesAfter); }
}
