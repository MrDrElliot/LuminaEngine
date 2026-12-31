#pragma once

#include "Containers/FunctionRef.h"
#include "World/ECS/Registry.h"
#include "Containers/Function.h"
#include "Containers/Name.h"
#include "Assets/Asset.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Math/Transform.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Prefab.generated.h"

namespace Lumina
{
    class CWorld;
    class CStruct;

    enum class EPrefabInstanceChange : uint8
    {
        Property,
        ComponentAdded,
        ComponentRemoved,
        EntityMoved,
        EntityAdded,
        EntityRemoved,
    };

    // One way a placed copy differs from its prefab.
    struct FPrefabInstanceChange
    {
        EPrefabInstanceChange Kind = EPrefabInstanceChange::Property;

        // Null for a removed entity, which only the prefab still has.
        ECS::FEntity          Entity = ECS::NullEntity;

        // The prefab node changed, and none for an entity the copy added.
        FName                 NodeID;
        FName                 ComponentType;
        FName                 PropertyPath;
    };

    REFLECT()
    class RUNTIME_API CPrefab : public CAsset
    {
        GENERATED_BODY()
    public:

        void Serialize(FArchive& Ar) override;

        // The entities live in an ECS registry, which reflection cannot describe, so the prefab names them.
        void VisitAdditionalObjectReferences(FObjectReferenceVisitor::FSlotFunc Func) override;
        void PostLoad() override;

        static uint32 GetDataGeneration();
        static void   BumpDataGeneration();

        // Never a revision a prefab reaches, so a copy stamped with it always reads as behind.
        static constexpr uint32 kStaleRevision = ~0u;

        // Moves on every change to Registry, so a placed copy can tell it is behind the asset.
        NODISCARD uint32 GetRevision() const { return Revision; }
        void MarkRegistryChanged();

        // Refreshes only the placed copies behind their prefab, which an undo past a prefab update leaves.
        static void RefreshStaleInstances(CWorld* World);

        // Returns root entity of new instance (ECS::NullEntity on failure). OffsetTransform applied to root, and SetUp runs before its scripts start.
        ECS::FEntity Instantiate(CWorld* TargetWorld, const FTransform& OffsetTransform = FTransform(), ECS::FEntity Parent = ECS::NullEntity,
            TFunctionRef<void(ECS::FEntity Root)> SetUp = nullptr);

        // The entity a placed copy grows from, or ECS::NullEntity for an empty prefab.
        NODISCARD ECS::FEntity FindRoot() const;

        // The root's own component as authored, for code that gives a placed copy its defaults back, or null when it has none.
        template<typename T>
        NODISCARD const T* FindRootComponent() const
        {
            const ECS::FEntity Root = FindRoot();
            return Root != ECS::NullEntity ? Registry.TryGet<T>(Root) : nullptr;
        }

        // Copies Nodes, or every node when null, into Target as parts of one placed copy, and adds each to OutCopies. Placing it and starting its scripts is up to the caller.
        void CopyNodes(ECS::FRegistry& Target, THashMap<ECS::FEntity, ECS::FEntity>& OutCopies, const TVector<ECS::FEntity>* Nodes = nullptr);

        // Adds and removes entities matched by StableID to fit the prefab, keeping the root's placed world transform.
        void RefreshInstance(CWorld* World, ECS::FEntity InstanceRoot);

        // Refreshes every prefab instance in World; called from CWorld::InitializeWorld after registry swap.
        static void RefreshAllInstancesInWorld(CWorld* World);

        // Run on the pending registry before it goes live, so a deleted prefab's placed copies never spawn.
        static void CullOrphanedInstances(ECS::FRegistry& Registry);

        // Names each component of Registry's placed copies, by type id, that loading them takes from the prefab again. Holds only until Registry or a prefab changes.
        NODISCARD static TFunction<bool(ECS::FEntity, uint32)> FindComponentsRestoredOnLoad(ECS::FRegistry& Registry);

        // Call after this prefab's data changes, so every open level shows the edit at once.
        void RefreshInstancesInLoadedWorlds();

        // Destroys every live instance of THIS prefab across all loaded worlds
        void DestroyAllInstancesInLoadedWorlds();

        // Strips SPrefabInstanceComponent from the subtree, and fails when InstanceRoot is not an instance root of a prefab.
        static bool DetachInstance(CWorld* World, ECS::FEntity InstanceRoot);

        // What the placed copy at InstanceRoot changed, a parent's before its children's. The root's own name and placement never count.
        NODISCARD static TVector<FPrefabInstanceChange> CollectInstanceChanges(ECS::FRegistry& Registry, ECS::FEntity InstanceRoot);
        NODISCARD static FString DescribeInstanceChange(ECS::FRegistry& Registry, ECS::FEntity InstanceRoot, const FPrefabInstanceChange& Change);

        // Puts the prefab's data back for each change. An entity the copy added is left alone, since the prefab has nothing to put there.
        static void RevertInstanceChanges(CWorld* World, ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes);

        // Writes each change into this prefab, which the placed copy then no longer counts as its own.
        void ApplyInstanceChanges(CWorld* World, ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes);

        // Records every difference found by comparing the whole copy with its prefab, for one edited without its edits being noted.
        static void RebuildInstanceOverrides(ECS::FRegistry& Registry, ECS::FEntity InstanceRoot);

        // Replaces this prefab with a deep copy of RootEntity and descendants, tagging each source entity so a pushed-back instance stays one instance.
        void CaptureFromWorld(CWorld* SourceWorld, ECS::FEntity RootEntity, bool bAdoptSourceAsInstance = false);

        // The prefab's own component the overrides diff against and reset to, or null when it is absent.
        void* ResolvePrefabComponentPtr(const FName& StableID, CStruct* Struct);

        // ECS::NullEntity when absent, from a lookup rebuilt only when the data generation moves.
        ECS::FEntity FindEntityByStableID(const FName& StableID);

        // Instance root (bIsRoot node) at or above Entity, or ECS::NullEntity if Entity is not a prefab instance.
        static ECS::FEntity FindInstanceRoot(ECS::FRegistry& Registry, ECS::FEntity Entity);

        // Rewrites the instance root's override entries for this component from a diff against the prefab.
        static void RecaptureComponentOverrides(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType);

        // The override paths one node holds for ComponentType, which an undo record keeps beside the value.
        static TVector<FName> GetComponentOverrides(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType);

        // Puts those paths back and takes every other leaf from the prefab's current data, since the restored value may predate it.
        static void RestoreComponentOverrides(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType, const TVector<FName>& Paths);

        // An undo brought back part of this placement from an older image, so the next stale pass refreshes it.
        static void MarkInstanceStale(ECS::FRegistry& Registry, ECS::FEntity Entity);

        // Keeps a refresh from pruning the added component, or clears its removed mark when the prefab ships it.
        static void NoteComponentAdded(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType);

        // Keeps a refresh from re-adding the removed component, or drops it from the added set when the instance added it.
        static void NoteComponentRemoved(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType);

        // Instance roots whose ledger NoteEntitiesRemoved would write for these doomed entities.
        static void CollectRemovedNodeRoots(ECS::FRegistry& Registry, const TVector<ECS::FEntity>& Doomed, TVector<ECS::FEntity>& OutRoots);

        // Records inherited instance nodes the user is deleting, so a refresh never respawns them.
        static void NoteEntitiesRemoved(ECS::FRegistry& Registry, const TVector<ECS::FEntity>& Doomed);

        // Called with true before and false after RefreshInstancesInLoadedWorlds rewrites a world, so an editor can record it.
        static void SetLoadedWorldRefreshHook(TFunction<void(CWorld*, bool)> Hook);

        // The link of a placed copy to its prefab and the record of what it changed. In a prefab's own registry it belongs to a nested copy.
        NODISCARD static bool IsInstanceTrackingComponent(uint32 ID);

        // Gives the nodes of every nested copy in Scope the ids a reload would, and unlinks a copy this prefab cannot nest. Scope holds this prefab's nodes.
        void SettleNestedCopies(ECS::FRegistry& Scope) const;

        // A variant owns no authored registry, so Registry is resolved from ParentPrefab plus the delta below.

        // Prefab this one is a variant of. Null for a root prefab, whose Registry is authored directly.
        PROPERTY(ReadOnly, Category = "Variant")
        TStrongObjectPtr<CPrefab> ParentPrefab;

        NODISCARD bool IsVariant() const { return ParentPrefab != nullptr; }

        // Still true when the parent asset went missing, so a save cannot write an empty Registry over the delta.
        NODISCARD bool HoldsVariantPayload() const { return IsVariant() || bVariantPayloadOnDisk; }

        // True if this prefab is Candidate or is built from it, as a variant or by nesting it at any depth. Guards cycles.
        NODISCARD bool DependsOn(const CPrefab* Candidate) const;

        // Brings Registry up to date with the parent and every nested prefab, after doing the same for those.
        void Resolve();

        // Called on save to store the diff against the resolved parent, while a root prefab keeps Registry verbatim.
        void CaptureVariantDelta();

        // Brings every placed copy in the loaded worlds up to this prefab, then every prefab built from it, and drops the pre-commit state.
        void PropagateEdit();

        // Serialize for an undo, where reading replaces all the prefab holds and passes the older data on.
        void SerializeSnapshot(FArchive& Ar);

        // Loaded prefabs that are variants of this one or nest it.
        NODISCARD TVector<CPrefab*> FindDirectDependents() const;

        // Bumped every time Registry changes from outside its own editor, so an open one knows its preview is stale.
        NODISCARD uint32 GetOutsideChangeCount() const { return OutsideChangeCount; }

        // A variant serializes only its delta, so an unresolved Registry is empty rather than authoritative.
        NODISCARD bool IsUnresolvedVariant() const { return bVariantResolveFailed; }

        ECS::FRegistry Registry;

        // Script classes each node had before the editor's last commit; a refresh drops only scripts the prefab itself dropped.
        THashMap<FName, TVector<const CClass*>> PreCommitScripts;

        void CapturePreCommitState();
        void ClearPreCommitState();

        // The only entities a variant serializes, each paired with a parent node by its SPrefabComponent StableID.
        ECS::FRegistry VariantDelta;

        // The ledger, public for the reflector's offsetof, and only the variant paths should write it.
        PROPERTY(Hidden)
        TVector<SPrefabPropertyOverride> VariantOverriddenProperties;

        PROPERTY(Hidden)
        TVector<SPrefabComponentRef> VariantAddedComponents;

        PROPERTY(Hidden)
        TVector<SPrefabComponentRef> VariantRemovedComponents;

        PROPERTY(Hidden)
        TVector<SPrefabVariantNode> VariantStructuralNodes;

        PROPERTY(Hidden)
        TVector<FName> VariantRemovedEntities;

    private:

        // The parent and the prefabs nested in this one, each once.
        TVector<CPrefab*> GatherSources() const;

        // Every loaded prefab built from this one, each after everything it is built from itself.
        TVector<CPrefab*> FindAllDependents() const;

        void ResolveOnce(THashSet<const CPrefab*>& Visited, bool bForce);
        void ResolveFromSources();
        void RefreshNestedCopies();

        // World is null when the copy is nested in another prefab's registry.
        void RefreshCopy(ECS::FRegistry& TargetRegistry, CWorld* World, ECS::FEntity InstanceRoot);

        void ApplyVariantDelta();
        void ClearVariantDelta();

        void RebuildStableIDLookup();

        static void RefreshInstancesInWorld(CWorld* World, bool bOnlyStale);

        THashMap<FName, ECS::FEntity> StableIDLookup;
        uint32                        StableIDLookupGeneration = 0;
        bool                          bStableIDLookupBuilt     = false;
        uint32                        OutsideChangeCount       = 0;
        uint32                        Revision                 = 0;

        // Transient, since it describes this session's parent chain rather than anything on disk.
        bool                          bVariantResolveFailed    = false;

        // Registry has caught up with its sources since it was loaded.
        bool                          bResolved                = false;

        // What the file said its payload was, which outlives a ParentPrefab that failed to resolve.
        bool                          bVariantPayloadOnDisk    = false;
    };
}
