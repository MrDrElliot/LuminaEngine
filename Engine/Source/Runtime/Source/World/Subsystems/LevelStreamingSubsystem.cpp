#include "RuntimePCH.h"
#include "World/Subsystems/LevelStreamingSubsystem.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Containers/Algorithm.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Log/Log.h"
#include "Networking/INetworkRuntime.h"
#include "Networking/NetworkTypes.h"
#include "SaveGame/SaveGameComponent.h"
#include "SaveGame/WorldSaveState.h"
#include "Scripting/EntityScript.h"
#include "World/ECS/EventQueue.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/EntityGuidComponent.h"
#include "World/Entity/Components/LevelInstanceComponent.h"
#include "World/Entity/Components/NavMeshComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Systems/NavMeshSystem.h"
#include "World/Entity/TransformUtils.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "World/WorldManager.h"

namespace Lumina
{
    namespace
    {
        bool IsLeftOut(const ECS::FRegistry& Source, ECS::FEntity Entity, const TVector<uint32>& HostSingletons)
        {
            // A deleted prefab's placed copies never spawn, as when a world loads.
            if (const SPrefabInstanceComponent* Instance = Source.TryGet<SPrefabInstanceComponent>(Entity))
            {
                const CPrefab* Prefab = Instance->SourcePrefab.Get();
                if (Prefab == nullptr || Prefab->HasAnyFlag(OF_MarkedDestroy))
                {
                    return true;
                }
            }

            for (uint32 TypeID : HostSingletons)
            {
                const ECS::FSparseSet* Set = Source.FindStorage(TypeID);
                if (Set != nullptr && Set->Contains(Entity))
                {
                    return true;
                }
            }
            return false;
        }

        // The world singleton types the host already holds, which a streamed level then leaves out.
        TVector<uint32> GatherHostSingletons(const ECS::FRegistry& Host)
        {
            TVector<uint32> Types;
            for (const ECS::FSparseSet* Set : Host.GetActiveStorages())
            {
                if (Set->GetTypeInfo().bWorldSingleton && !Set->IsEmpty())
                {
                    Types.Add(Set->GetTypeInfo().TypeID);
                }
            }
            return Types;
        }

        // In the order the level file was read, null where this host goes without one, so every peer and every load of one file numbers them alike.
        TVector<ECS::FEntity> GatherLevelEntities(const ECS::FRegistry& Source, const ECS::FRegistry& Host)
        {
            const TVector<uint32> HostSingletons = GatherHostSingletons(Host);
            const ECS::FHierarchy& Hierarchy = Source.GetHierarchy();

            TVector<ECS::FEntity> Entities;
            Entities.Reserve(Source.NumEntities());
            Source.ForEachEntity([&](ECS::FEntity Entity)
            {
                bool bLeftOut = false;
                for (ECS::FEntity Up = Entity; !Up.IsNull(); Up = Hierarchy.GetParent(Up))
                {
                    if (Source.HasAny<SDefaultWorldSettings, FEditorComponent, FTransientEntityTag>(Up))
                    {
                        return;
                    }
                    bLeftOut |= IsLeftOut(Source, Up, HostSingletons);
                }
                Entities.Add(bLeftOut ? ECS::NullEntity : Entity);
            });
            return Entities;
        }
    }

    template<typename TEdit>
    void CLevelStreamingSubsystem::AtSyncPoint(TEdit&& Edit)
    {
        TWeakObjectPtr<CLevelStreamingSubsystem> WeakThis = this;
        GetWorld()->EditStructure([WeakThis, Edit = Forward<TEdit>(Edit)](ECS::FRegistry&)
        {
            if (CLevelStreamingSubsystem* Self = WeakThis.Get())
            {
                Edit(*Self);
            }
        });
    }

    const SLevelInstanceComponent* CLevelStreamingSubsystem::FindInstance(ECS::FEntity Instance) const
    {
        const ECS::FRegistry& Host = GetWorld()->GetEntityRegistry();
        return Host.IsValid(Instance) ? Host.TryGet<SLevelInstanceComponent>(Instance) : nullptr;
    }

    bool CLevelStreamingSubsystem::LoadLevel(ECS::FEntity Instance)
    {
        if (IsHostDriven())
        {
            LOG_WARN("LoadLevel: a client streams levels only as the host does, so entity {} is left as it is.", Instance.GetIndex());
            return false;
        }

        const SLevelInstanceComponent* Component = FindInstance(Instance);
        if (Component == nullptr)
        {
            LOG_WARN("LoadLevel: entity {} is not a level instance.", Instance.GetIndex());
            return false;
        }
        if (Component->Level.IsNull())
        {
            return false;
        }
        AtSyncPoint([Instance](CLevelStreamingSubsystem& Self) { Self.StreamIn(Instance); });
        return true;
    }

    void CLevelStreamingSubsystem::UnloadLevel(ECS::FEntity Instance)
    {
        if (IsHostDriven())
        {
            LOG_WARN("UnloadLevel: a client streams levels only as the host does, so entity {} is left as it is.", Instance.GetIndex());
            return;
        }
        AtSyncPoint([Instance](CLevelStreamingSubsystem& Self) { Self.StreamOut(Instance); });
    }

    void CLevelStreamingSubsystem::ApplyHostLoad(ECS::FEntity Instance)
    {
        PendingUnloads.Remove(Instance);
        PendingLoads.AddUnique(Instance);
    }

    void CLevelStreamingSubsystem::ApplyHostUnload(ECS::FEntity Instance)
    {
        PendingLoads.Remove(Instance);
        StreamOut(Instance);
    }

    bool CLevelStreamingSubsystem::IsHostDriven() const
    {
        // A project's own netcode tells its clients which levels to load, so nothing else drives them there.
        return HasNetworkRuntime() && GetWorld()->GetNetMode() == ENetMode::Client;
    }

    void CLevelStreamingSubsystem::GetLoadedLevels(TVector<ECS::FEntity>& Out) const
    {
        for (const auto& [Instance, Record] : Records)
        {
            if (Record.State == ELevelState::Loaded && !Record.bRetired)
            {
                Out.Add(Instance);
            }
        }
        Algo::Sort(Out, [this](ECS::FEntity A, ECS::FEntity B) { return GetNestingDepth(A) < GetNestingDepth(B); });
    }

    uint32 CLevelStreamingSubsystem::GetNestingDepth(ECS::FEntity Instance) const
    {
        const ECS::FRegistry& Host = GetWorld()->GetEntityRegistry();
        uint32 Depth = 0;
        for (const SStreamedEntityComponent* Streamed = Host.TryGet<SStreamedEntityComponent>(Instance); Streamed != nullptr;
            Streamed = Host.TryGet<SStreamedEntityComponent>(Streamed->Instance))
        {
            ++Depth;
        }
        return Depth;
    }

    void CLevelStreamingSubsystem::StreamIn(ECS::FEntity Instance)
    {
        const SLevelInstanceComponent* Component = FindInstance(Instance);
        if (Component == nullptr || Component->Level.IsNull())
        {
            return;
        }

        FLevelRecord& Record = Records[Instance];
        if (Record.State != ELevelState::Unloaded)
        {
            return;
        }

        Record.State = ELevelState::Loading;
        Record.Level = Component->Level.GetGUID();
        const uint32 Serial = ++Record.Serial;

        TWeakObjectPtr<CLevelStreamingSubsystem> WeakThis = this;
        Component->Level.LoadAsync([WeakThis, Instance, Serial](CWorld* Template)
        {
            if (CLevelStreamingSubsystem* Self = WeakThis.Get())
            {
                Self->OnTemplateLoaded(Instance, Serial, Template);
            }
        });
    }

    void CLevelStreamingSubsystem::StreamOut(ECS::FEntity Instance)
    {
        // A script leaving with the level may ask for this again.
        if (Dropping.Contains(Instance))
        {
            return;
        }
        if (GetLevelState(Instance) == ELevelState::Loaded)
        {
            DropEntities(Instance);
        }

        // Found only now, since such a script may also stream other levels, which moves the records.
        FLevelRecord* Record = Records.Find(Instance);
        if (Record == nullptr)
        {
            return;
        }

        // Kept, so an instance gameplay unloaded is not loaded again on its own, and a load that lands late is ignored.
        Record->State = ELevelState::Unloaded;
        Record->Template.Reset();
        ++Record->Serial;
    }

    ELevelState CLevelStreamingSubsystem::GetLevelState(ECS::FEntity Instance) const
    {
        const FLevelRecord* Record = Records.Find(Instance);
        return Record != nullptr ? Record->State : ELevelState::Unloaded;
    }

    ECS::FEntity CLevelStreamingSubsystem::SpawnLevelInstance(const TSoftObjectPtr<CWorld>& Level, const FTransform& Transform)
    {
        if (IsHostDriven())
        {
            LOG_WARN("SpawnLevelInstance: a client streams levels only as the host does, so nothing is placed.");
            return ECS::NullEntity;
        }

        CWorld* World = GetWorld();
        const ECS::FEntity Instance = World->ConstructEntity("LevelInstance", Transform);

        World->GetEntityRegistry().Emplace<SLevelInstanceComponent>(Instance).Level = Level;

        // Now rather than at the next update's reconcile.
        StreamIn(Instance);
        return Instance;
    }

    TSpan<const ECS::FEntity> CLevelStreamingSubsystem::GetLevelEntities(ECS::FEntity Instance) const
    {
        const FLevelRecord* Record = Records.Find(Instance);
        return Record != nullptr ? TSpan<const ECS::FEntity>(Record->Entities) : TSpan<const ECS::FEntity>();
    }

    void CLevelStreamingSubsystem::OnInitialize()
    {
        ECS::FRegistry& Host = GetWorld()->GetEntityRegistry();
        Host.GetSignals<SLevelInstanceComponent>().OnDestroy.Connect<&ThisClass::OnInstanceRemoved>(this);
        Host.OnEntityDestroyed().Connect<&ThisClass::OnEntityDestroyed>(this);
    }

    void CLevelStreamingSubsystem::OnUpdate(float DeltaTime)
    {
        FlushPending();
    }

    void CLevelStreamingSubsystem::OnTeardown()
    {
        ECS::FRegistry& Host = GetWorld()->GetEntityRegistry();
        Host.GetSignals<SLevelInstanceComponent>().OnDestroy.Disconnect<&ThisClass::OnInstanceRemoved>(this);
        Host.OnEntityDestroyed().Disconnect<&ThisClass::OnEntityDestroyed>(this);

        // The registry goes with the world, so nothing is destroyed one by one.
        Records.Reset();
        SavedLevels.Reset();
        PendingLoads.Reset();
        PendingUnloads.Reset();
    }

    void CLevelStreamingSubsystem::OnInstanceRemoved(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        FLevelRecord* Record = Records.Find(Entity);
        if (Record == nullptr)
        {
            return;
        }

        // Removing only the component leaves the level alive to retire here, where a destroy already retired it before taking it.
        Record->bInstanceGone = true;
        if (Record->State == ELevelState::Loaded && !Record->bRetired && !Registry.IsDestroying(Entity))
        {
            Retire(Entity, *Record);
        }
        PendingUnloads.AddUnique(Entity);
    }

    void CLevelStreamingSubsystem::OnEntityDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        if (Records.IsEmpty())
        {
            return;
        }

        const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
        if (!Records.Contains(Entity))
        {
            if (Hierarchy.GetFirstChild(Entity).IsNull())
            {
                return;
            }
            if (const SStreamedEntityComponent* Streamed = Registry.TryGet<ECS::Read<SStreamedEntityComponent>>(Entity); Streamed != nullptr && Dropping.Contains(Streamed->Instance))
            {
                return;
            }
        }

        for (auto& [Instance, Record] : Records)
        {
            if (Record.State == ELevelState::Loaded && !Record.bRetired && (Instance == Entity || Hierarchy.IsDescendantOf(Instance, Entity)))
            {
                Retire(Instance, Record);
            }
        }
    }

    void CLevelStreamingSubsystem::Retire(ECS::FEntity Instance, FLevelRecord& Record)
    {
        Record.bRetired = true;
        CWorld* World = GetWorld();
        if (World->IsGameWorld() && !bRestoring)
        {
            if (const FString Key = GetSaveKey(Instance); !Key.IsEmpty())
            {
                SaveGame::WriteStreamedLevel(SavedLevels[Key], World->GetEntityRegistry(), Record.Entities, Record.Ids);
            }
        }

        if (World->GetNetMode() != ENetMode::Standalone)
        {
            GetNetworkRuntime().OnLevelUnloading(World, Instance, Record.Entities);
        }

        SLevelUnloadedEvent Unloaded;
        Unloaded.Instance = Instance;
        ECS::SendEvent(World->GetEvents(), Unloaded);
    }

    void CLevelStreamingSubsystem::RetireNestedIn(ECS::FEntity Instance)
    {
        const ECS::FRegistry& Host = GetWorld()->GetEntityRegistry();
        auto OuterOf = [&Host](ECS::FEntity Entity) -> const SStreamedEntityComponent*
        {
            return Host.IsValid(Entity) ? Host.TryGet<SStreamedEntityComponent>(Entity) : nullptr;
        };

        for (auto& [Other, Record] : Records)
        {
            if (Other == Instance || Record.State != ELevelState::Loaded || Record.bRetired)
            {
                continue;
            }
            for (const SStreamedEntityComponent* Streamed = OuterOf(Other); Streamed != nullptr; Streamed = OuterOf(Streamed->Instance))
            {
                if (Streamed->Instance == Instance)
                {
                    Retire(Other, Record);
                    break;
                }
            }
        }
    }

    void CLevelStreamingSubsystem::RestreamInstancesOf(const CWorld* Level)
    {
        if (Global::GWorldManager == nullptr || Level == nullptr)
        {
            return;
        }

        for (const TUniquePtr<FWorldContext>& Context : Global::GWorldManager->GetContexts())
        {
            // A game keeps the copy it streamed, as a packaged game would.
            CWorld* World = Context ? Context->World.Get() : nullptr;
            if (World == nullptr || World == Level || World->IsGameWorld())
            {
                continue;
            }
            if (CLevelStreamingSubsystem* Streaming = World->GetLevelStreaming())
            {
                Streaming->Restream(Level->GetGUID());
            }
        }
    }

    void CLevelStreamingSubsystem::Restream(const FGuid& Level)
    {
        TVector<ECS::FEntity> Stale;
        for (const auto& [Instance, Record] : Records)
        {
            if (Record.Level == Level && Record.State != ELevelState::Unloaded && !Record.bInstanceGone)
            {
                Stale.Add(Instance);
            }
        }

        // Rechecked each time, since restreaming an outer level replaces the instances nested in it.
        for (ECS::FEntity Instance : Stale)
        {
            const FLevelRecord* Record = Records.Find(Instance);
            if (Record != nullptr && Record->State != ELevelState::Unloaded && !Record->bInstanceGone)
            {
                StreamOut(Instance);
                StreamIn(Instance);
            }
        }
    }

    void CLevelStreamingSubsystem::AdoptPrefabNodes(ECS::FEntity PrefabRoot, TSpan<const ECS::FEntity> Nodes)
    {
        ECS::FRegistry& Host = GetWorld()->GetEntityRegistry();
        const SStreamedEntityComponent* RootStreamed = Host.TryGet<SStreamedEntityComponent>(PrefabRoot);
        FLevelRecord* Record = RootStreamed != nullptr ? Records.Find(RootStreamed->Instance) : nullptr;
        if (Record == nullptr)
        {
            return;
        }

        // Read out first, since adding the component below can move its storage.
        const ECS::FEntity Instance = RootStreamed->Instance;
        const uint32 RootIndex = RootStreamed->LevelIndex;
        const FName RootId = RootIndex < (uint32)Record->Ids.Num() ? Record->Ids[RootIndex] : FName();

        // In node id order, so every peer numbers them alike.
        TVector<TPair<FName, ECS::FEntity>> Ordered;
        Ordered.Reserve(Nodes.Num());
        for (ECS::FEntity Node : Nodes)
        {
            if (const SPrefabInstanceComponent* Inst = Host.IsValid(Node) ? Host.TryGet<SPrefabInstanceComponent>(Node) : nullptr)
            {
                Ordered.Emplace(Inst->StableID, Node);
            }
        }
        Algo::Sort(Ordered, [](const TPair<FName, ECS::FEntity>& A, const TPair<FName, ECS::FEntity>& B) { return FStringView(*A.Key) < FStringView(*B.Key); });

        const bool bHideFromOutliner = !GetWorld()->IsGameWorld();
        for (const auto& [StableID, Node] : Ordered)
        {
            Host.EmplaceOrReplace<FTransientEntityTag>(Node);
            if (bHideFromOutliner)
            {
                Host.EmplaceOrReplace<FHideInSceneOutliner>(Node);
            }
            SStreamedEntityComponent& Streamed = Host.EmplaceOrReplace<SStreamedEntityComponent>(Node);
            Streamed.Instance = Instance;
            Streamed.LevelIndex = (uint32)Record->Entities.Num();
            Record->Entities.Add(Node);
            Record->Ids.Add(RootId.IsNone() ? FName() : FName(Format("{}/{}", RootId, StableID)));
        }
    }

    void CLevelStreamingSubsystem::OnTemplateLoaded(ECS::FEntity Instance, uint32 Serial, CWorld* Template)
    {
        FLevelRecord* Record = Records.Find(Instance);
        if (Record == nullptr || Record->Serial != Serial || Record->State != ELevelState::Loading)
        {
            return;
        }

        if (Template == nullptr)
        {
            LOG_WARN("Level instance {} names a level that could not be loaded.", Instance.GetIndex());
            Record->State = ELevelState::Unloaded;
            return;
        }

        Record->Template = Template;

        AtSyncPoint([Instance, Serial](CLevelStreamingSubsystem& Self) { Self.Instantiate(Instance, Serial); });
    }

    void CLevelStreamingSubsystem::CopyLevel(ECS::FEntity Instance, FLevelRecord& Record, ECS::FRegistry& Source, THashMap<ECS::FEntity, ECS::FEntity>& OutMap)
    {
        const TGuardValue<bool> Placing(bPlacingLevel, true);
        CWorld* World = GetWorld();
        ECS::FRegistry& Host = World->GetEntityRegistry();
        const TVector<ECS::FEntity> SourceEntities = GatherLevelEntities(Source, Host);
        Record.Ids.Reset();
        Record.Ids.Reserve(SourceEntities.Num());
        for (ECS::FEntity SrcE : SourceEntities)
        {
            const SEntityGuidComponent* Guid = Source.IsValid(SrcE) ? Source.TryGet<SEntityGuidComponent>(SrcE) : nullptr;
            Record.Ids.Add(Guid != nullptr ? Guid->Guid : FName());
        }

        ECS::Utils::CopyEntities(Source, Host, OutMap, &SourceEntities);

        // An editor world lists what it will save, and a streamed entity never is.
        const bool bHideFromOutliner = !World->IsGameWorld();
        const ECS::FHierarchy& SourceHierarchy = Source.GetHierarchy();
        TVector<ECS::FEntity>& Spawned = Record.Entities;
        Spawned.Reset();
        Spawned.Reserve(SourceEntities.Num());

        for (uint32 LevelIndex = 0; LevelIndex < (uint32)SourceEntities.Num(); ++LevelIndex)
        {
            const ECS::FEntity SrcE = SourceEntities[LevelIndex];
            const ECS::FEntity* Copied = OutMap.Find(SrcE);
            const ECS::FEntity DestE = Copied != nullptr ? *Copied : ECS::NullEntity;
            Spawned.Add(DestE);
            if (DestE.IsNull())
            {
                continue;
            }

            Host.Emplace<FTransientEntityTag>(DestE);
            if (bHideFromOutliner)
            {
                Host.Emplace<FHideInSceneOutliner>(DestE);
            }
            SStreamedEntityComponent& Streamed = Host.Emplace<SStreamedEntityComponent>(DestE);
            Streamed.Instance = Instance;
            Streamed.LevelIndex = LevelIndex;

            if (OutMap.Find(SourceHierarchy.GetParent(SrcE)) == nullptr)
            {
                ECS::Utils::ReparentEntity(Host, DestE, Instance, /*bPreserveWorld*/ false);
            }
        }

        // As when a world loads, since a placed copy saved before its prefab last changed is behind it. By index, since a refresh adopts the nodes it adds.
        const int32 NumCopied = Spawned.Num();
        for (int32 Index = 0; Index < NumCopied; ++Index)
        {
            const ECS::FEntity Entity = Record.Entities[Index];
            const SPrefabInstanceComponent* PrefabInstance = Host.IsValid(Entity) ? Host.TryGet<SPrefabInstanceComponent>(Entity) : nullptr;
            if (PrefabInstance != nullptr && PrefabInstance->bIsRoot && PrefabInstance->SourcePrefab != nullptr)
            {
                PrefabInstance->SourcePrefab->RefreshInstance(World, Entity);
            }
        }
    }

    void CLevelStreamingSubsystem::Instantiate(ECS::FEntity Instance, uint32 Serial)
    {
        LUMINA_PROFILE_SCOPE();

        FLevelRecord* Record = Records.Find(Instance);
        if (Record == nullptr || Record->Serial != Serial || Record->State != ELevelState::Loading)
        {
            return;
        }

        CWorld* World = GetWorld();
        ECS::FRegistry& Host = World->GetEntityRegistry();
        CWorld* Template = Record->Template.Get();
        if (!Host.IsValid(Instance) || !Host.HasAll<SLevelInstanceComponent>(Instance) || Template == nullptr)
        {
            Records.Remove(Instance);
            return;
        }

        if (IsInLevelChain(Instance, Template))
        {
            LOG_ERROR("Level instance {} would stream '{}' inside itself; leaving it unloaded.", Instance.GetIndex(), *Template->GetName());
            Record->State = ELevelState::Unloaded;
            Record->Template.Reset();
            return;
        }

        Record->bRetired = false;
        ECS::FRegistry& Source = Template->GetAuthoredRegistry();
        THashMap<ECS::FEntity, ECS::FEntity> Map;
        CopyLevel(Instance, *Record, Source, Map);

        const FTransform Placement = ECS::Utils::ComputeWorldTransform(Host, Instance);
        for (ECS::FEntity Entity : Record->Entities)
        {
            if (SNavMeshComponent* Volume = Host.IsValid(Entity) ? Host.TryGet<SNavMeshComponent>(Entity) : nullptr)
            {
                Nav::PlaceVolume(*Volume, Placement);
            }
            if (STerrainComponent* Terrain = Host.IsValid(Entity) ? Host.TryGet<STerrainComponent>(Entity) : nullptr)
            {
                Terrain->EnsureStore();
            }
        }

        // The network runtime numbers the level's networked entities, and a client drops the host's own, before anything else sees them.
        if (World->GetNetMode() != ENetMode::Standalone)
        {
            GetNetworkRuntime().OnLevelInstantiated(World, Instance, Record->Entities);
            Record = Records.Find(Instance);
            if (Record == nullptr)
            {
                return;
            }
        }

        // Before the scripts ready, so they start from the state the player left the level in.
        if (const FString Key = GetSaveKey(Instance); !Key.IsEmpty())
        {
            if (const TVector<uint8>* Saved = SavedLevels.Find(Key))
            {
                SaveGame::ReadStreamedLevel(*Saved, Host, Record->Entities, Record->Ids);
            }
        }

        // The network runtime and the save may have destroyed some, whose slots stay so each entity keeps its level index.
        TVector<ECS::FEntity> Live;
        Live.Reserve(Record->Entities.Num());
        for (ECS::FEntity Entity : Record->Entities)
        {
            if (Host.IsValid(Entity))
            {
                Live.Add(Entity);
            }
        }

        Record->State = ELevelState::Loaded;
        EntityScripts::AdoptSpawned(Host, Live);

        // A script readying may already have streamed the level out again.
        Record = Records.Find(Instance);
        if (Record != nullptr && Record->Serial == Serial && !Record->bRetired)
        {
            SLevelLoadedEvent Loaded;
            Loaded.Instance = Instance;
            ECS::SendEvent(World->GetEvents(), Loaded);
        }

        // Instances the level itself places stream in now, rather than a frame behind their parent level.
        FlushPending();
    }

    void CLevelStreamingSubsystem::DropEntities(ECS::FEntity Instance)
    {
        // Inner levels first, saved and announced while the outer level still holds them.
        RetireNestedIn(Instance);
        FLevelRecord& Record = Records[Instance];
        if (!Record.bRetired)
        {
            Retire(Instance, Record);
        }

        // Taken out of the record, which a script leaving with its entity can move by streaming another level.
        const TVector<ECS::FEntity> Entities = Move(Record.Entities);
        Record.Entities.Reset();
        Record.Ids.Reset();

        CWorld* World = GetWorld();
        ECS::FRegistry& Host = World->GetEntityRegistry();
        Dropping.Add(Instance);
        for (ECS::FEntity Entity : Entities)
        {
            // Destroying a parent already took its children, and a recycled id now names something else.
            const SStreamedEntityComponent* Streamed = Host.IsValid(Entity) ? Host.TryGet<SStreamedEntityComponent>(Entity) : nullptr;
            if (Streamed != nullptr && Streamed->Instance == Instance)
            {
                World->DestroyEntity(Entity);
            }
        }
        Dropping.Pop();
    }

    FString CLevelStreamingSubsystem::GetSaveKey(ECS::FEntity Instance)
    {
        ECS::FRegistry& Host = GetWorld()->GetEntityRegistry();
        if (!Host.IsValid(Instance))
        {
            return FString();
        }
        if (const SSaveGameComponent* Marker = Host.TryGet<SSaveGameComponent>(Instance); Marker != nullptr && !Marker->SaveKey.IsNone())
        {
            return Format("Key:{}", Marker->SaveKey);
        }

        // A nested instance is found through its outer level and its own id in that level's file.
        if (const SStreamedEntityComponent* Streamed = Host.TryGet<SStreamedEntityComponent>(Instance))
        {
            const FLevelRecord* Outer = Records.Find(Streamed->Instance);
            const FString OuterKey = GetSaveKey(Streamed->Instance);
            if (Outer == nullptr || OuterKey.IsEmpty() || Streamed->LevelIndex >= (uint32)Outer->Ids.Num() || Outer->Ids[Streamed->LevelIndex].IsNone())
            {
                return FString();
            }
            return Format("{}/{}", OuterKey, Outer->Ids[Streamed->LevelIndex]);
        }

        if (SaveGame::IsLevelEntity(Host, Instance))
        {
            return Format("Level:{}", Instance.Value);
        }
        return FString();
    }

    void CLevelStreamingSubsystem::CaptureSaveState(TVector<TPair<FString, TVector<uint8>>>& Out)
    {
        ECS::FRegistry& Host = GetWorld()->GetEntityRegistry();
        for (auto& [Instance, Record] : Records)
        {
            if (Record.State != ELevelState::Loaded || Record.bRetired)
            {
                continue;
            }
            if (const FString Key = GetSaveKey(Instance); !Key.IsEmpty())
            {
                SaveGame::WriteStreamedLevel(SavedLevels[Key], Host, Record.Entities, Record.Ids);
            }
        }

        Out.Reset();
        Out.Reserve(SavedLevels.Num());
        for (const auto& [Key, Bytes] : SavedLevels)
        {
            Out.Emplace(Key, Bytes);
        }
    }

    void CLevelStreamingSubsystem::RestoreSaveState(THashMap<FString, TVector<uint8>>&& Levels)
    {
        SavedLevels = Move(Levels);
        {
            const TGuardValue<bool> Restoring(bRestoring, true);
            TVector<ECS::FEntity> Loaded;
            GetLoadedLevels(Loaded);
            for (ECS::FEntity Instance : Loaded)
            {
                // Restoring an outer level can take a nested one with it.
                const FLevelRecord* Record = Records.Find(Instance);
                const FString Key = Record != nullptr && Record->State == ELevelState::Loaded && !Record->bRetired ? GetSaveKey(Instance) : FString();
                if (Key.IsEmpty())
                {
                    continue;
                }

                // Copied, since a script leaving with a destroyed entity can move the record.
                const TVector<ECS::FEntity> Entities = Record->Entities;
                const TVector<FName> Ids = Record->Ids;
                const TVector<uint8>* Saved = SavedLevels.Find(Key);
                if (Saved == nullptr || !SaveGame::ReadStreamedLevel(*Saved, GetWorld()->GetEntityRegistry(), Entities, Ids))
                {
                    // Not visited when the save was made, or missing what was there then, so it comes in again from its file.
                    StreamOut(Instance);
                    PendingLoads.AddUnique(Instance);
                }
            }
        }
        FlushPending();
    }

    void CLevelStreamingSubsystem::FlushPending()
    {
        ECS::FRegistry& Host = GetWorld()->GetEntityRegistry();
        for (Reconcile(); !PendingUnloads.IsEmpty() || !PendingLoads.IsEmpty(); Reconcile())
        {
            TVector<ECS::FEntity> Unloads = Move(PendingUnloads);
            PendingUnloads.Reset();
            for (ECS::FEntity Instance : Unloads)
            {
                StreamOut(Instance);
                const FLevelRecord* Record = Records.Find(Instance);
                if (Record != nullptr && (Record->bInstanceGone || !Host.IsValid(Instance) || !Host.HasAll<SLevelInstanceComponent>(Instance)))
                {
                    Records.Remove(Instance);
                }
            }

            TVector<ECS::FEntity> Loads = Move(PendingLoads);
            PendingLoads.Reset();
            for (ECS::FEntity Instance : Loads)
            {
                StreamIn(Instance);
            }
        }
    }

    void CLevelStreamingSubsystem::Reconcile()
    {
        if (IsHostDriven())
        {
            return;
        }

        TVector<ECS::FEntity> Renamed;
        GetWorld()->GetEntityRegistry().View<ECS::Read<SLevelInstanceComponent>>().ForEach([&](ECS::FEntity Entity, const SLevelInstanceComponent& Component)
        {
            const FGuid Wanted = Component.Level.GetGUID();
            const FLevelRecord* Record = Records.Find(Entity);
            if (Record == nullptr)
            {
                if (Component.bLoadOnStart && Wanted.IsValid())
                {
                    PendingLoads.AddUnique(Entity);
                }
            }
            else if (Record->Level != Wanted)
            {
                Renamed.Add(Entity);
            }
        });

        // After the walk, since unloading destroys entities.
        for (ECS::FEntity Entity : Renamed)
        {
            const bool bWasStreaming = Records[Entity].State != ELevelState::Unloaded;
            StreamOut(Entity);
            Records.Remove(Entity);
            if (bWasStreaming)
            {
                PendingLoads.AddUnique(Entity);
            }
        }
    }

    bool CLevelStreamingSubsystem::IsInLevelChain(ECS::FEntity Instance, const CWorld* Template) const
    {
        const CWorld* World = GetWorld();
        if (Template == World || Template->GetGUID() == World->GetGUID())
        {
            return true;
        }

        const ECS::FRegistry& Host = World->GetEntityRegistry();
        for (const SStreamedEntityComponent* Streamed = Host.TryGet<SStreamedEntityComponent>(Instance); Streamed != nullptr;
            Streamed = Host.TryGet<SStreamedEntityComponent>(Streamed->Instance))
        {
            const FLevelRecord* Outer = Records.Find(Streamed->Instance);
            if (Outer != nullptr && Outer->Template.Get() == Template)
            {
                return true;
            }
        }
        return false;
    }
}
