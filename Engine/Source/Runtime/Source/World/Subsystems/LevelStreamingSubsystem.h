#pragma once

#include "Containers/Span.h"
#include "Containers/HashTable.h"
#include "Containers/Pair.h"
#include "Containers/Vector.h"
#include "Core/Math/Transform.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Object/SoftObjectPtr.h"
#include "World/ECS/Entity.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "LevelStreamingSubsystem.generated.h"

namespace Lumina
{
    namespace ECS { class FRegistry; }
    struct SLevelInstanceComponent;

    REFLECT()
    enum class ELevelState : uint8
    {
        Unloaded,
        Loading,
        Loaded,
    };

    // A level instance finished streaming in, with its entities placed and their scripts readied.
    REFLECT(Event)
    struct RUNTIME_API SLevelLoadedEvent
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        ECS::FEntity Instance = ECS::NullEntity;
    };

    // A level instance dropped the entities it brought in.
    REFLECT(Event)
    struct RUNTIME_API SLevelUnloadedEvent
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        ECS::FEntity Instance = ECS::NullEntity;
    };

    // Streams other worlds into this one under their SLevelInstanceComponent entities, as plain entities of this world's registry.
    REFLECT()
    class RUNTIME_API CLevelStreamingSubsystem : public CWorldSubsystem
    {
        GENERATED_BODY()

    public:

        // Starts streaming the instance's level in, true when it is loading or already loaded. A client leaves this to the host.
        FUNCTION()
        bool LoadLevel(ECS::FEntity Instance);

        // Drops the entities the instance brought in, or cancels its pending load. A client leaves this to the host.
        FUNCTION()
        void UnloadLevel(ECS::FEntity Instance);

        FUNCTION()
        ELevelState GetLevelState(ECS::FEntity Instance) const;

        // Creates a level instance entity at Transform and starts its load. A client leaves this to the host.
        FUNCTION()
        ECS::FEntity SpawnLevelInstance(const TSoftObjectPtr<CWorld>& Level, const FTransform& Transform);

        // What a client's network runtime calls when the host streams a level in, queued to the next update, or out, at once.
        void ApplyHostLoad(ECS::FEntity Instance);
        void ApplyHostUnload(ECS::FEntity Instance);

        // True on a client, whose levels stream only as the host's do.
        FUNCTION()
        bool IsHostDriven() const;

        // Outer levels come before the ones nested in them.
        FUNCTION()
        void GetLoadedLevels(TVector<ECS::FEntity>& Out) const;

        // True while a level's entities are being copied in, for what reacts to a component appearing and should leave a level's alone.
        bool IsPlacingLevel() const { return bPlacingLevel; }

        // What the instance brought in, in level order, so an entry's position is its SStreamedEntityComponent::LevelIndex. An entity left out or destroyed since keeps its place, no longer valid.
        FUNCTION()
        TSpan<const ECS::FEntity> GetLevelEntities(ECS::FEntity Instance) const;

        // Takes nodes a prefab refresh spawned under a streamed placement into that placement's level.
        void AdoptPrefabNodes(ECS::FEntity PrefabRoot, TSpan<const ECS::FEntity> Nodes);

        // Streams Level in again wherever an editor world shows it, so a saved edit appears in every world that places it.
        static void RestreamInstancesOf(const CWorld* Level);

        // Where a save finds the instance again, empty for one placed at runtime without a SaveKey.
        FString GetSaveKey(ECS::FEntity Instance);

        // Each level's saved state by save key, the loaded ones taken fresh and the unloaded ones as they last left.
        void CaptureSaveState(TVector<TPair<FString, TVector<uint8>>>& Out);

        // Replaces every level's saved state, applying it at once to the levels already loaded.
        void RestoreSaveState(THashMap<FString, TVector<uint8>>&& Levels);

        void OnInitialize() override;
        void OnUpdate(float DeltaTime) override;
        bool UpdatesWhilePaused() const override { return true; }
        void OnTeardown() override;

    private:

        struct FLevelRecord
        {
            ELevelState State = ELevelState::Unloaded;

            // Moves on every load and unload, so a load that lands after its request was dropped is ignored.
            uint32 Serial = 0;

            // The level the instance named when it last streamed, so naming another one restreams it.
            FGuid Level;

            TStrongObjectPtr<CWorld> Template;
            TVector<ECS::FEntity> Entities;

            // Each entity's id in the level file, beside it in Entities, which is what a save finds it by.
            TVector<FName> Ids;

            // Saved, announced and reported unloaded while its entities were still alive, with only their removal left.
            bool bRetired = false;

            // The instance entity or its component went away, so the record goes with the unload.
            bool bInstanceGone = false;
        };

        void OnInstanceRemoved(ECS::FRegistry& Registry, ECS::FEntity Entity);

        // Retires each level a destroy is about to take along, since the registry destroys an instance only after its contents.
        void OnEntityDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void Retire(ECS::FEntity Instance, FLevelRecord& Record);
        void RetireNestedIn(ECS::FEntity Instance);
        void Restream(const FGuid& Level);

        // Runs Edit now on the main thread, or at the next flush from a parallel system or worker, which others may be reading beside.
        template<typename TEdit>
        void AtSyncPoint(TEdit&& Edit);

        const SLevelInstanceComponent* FindInstance(ECS::FEntity Instance) const;
        uint32 GetNestingDepth(ECS::FEntity Instance) const;

        void StreamIn(ECS::FEntity Instance);
        void StreamOut(ECS::FEntity Instance);

        void OnTemplateLoaded(ECS::FEntity Instance, uint32 Serial, CWorld* Template);
        void Instantiate(ECS::FEntity Instance, uint32 Serial);
        void CopyLevel(ECS::FEntity Instance, FLevelRecord& Record, ECS::FRegistry& Source, THashMap<ECS::FEntity, ECS::FEntity>& OutMap);
        void DropEntities(ECS::FEntity Instance);
        void FlushPending();

        // Queues instances placed or given another level since the last look, which a property edit or a script reports to nothing.
        void Reconcile();

        // True when Template is the host world or a level streaming Instance in, directly or through a nested instance.
        bool IsInLevelChain(ECS::FEntity Instance, const CWorld* Template) const;

        THashMap<ECS::FEntity, FLevelRecord> Records;

        // Kept from unload to load in a game world, so a level streamed out and back in is as the player left it.
        THashMap<FString, TVector<uint8>> SavedLevels;

        // Queued by registry signals, which may not change the registry they fire from.
        TVector<ECS::FEntity> PendingLoads;
        TVector<ECS::FEntity> PendingUnloads;

        // Instances whose entities are being destroyed, which hold only levels already retired.
        TVector<ECS::FEntity> Dropping;

        bool bPlacingLevel = false;

        // While a save is read back, so a level it takes away does not write this session's state over what was read.
        bool bRestoring = false;
    };
}
