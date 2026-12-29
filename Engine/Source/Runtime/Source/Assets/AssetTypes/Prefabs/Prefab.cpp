#include "RuntimePCH.h"

#include "World/ECS/ECSReferenceProvider.h"
#include "Memory/MemoryTracking.h"
#include "World/ECS/Registry.h"
#include "Prefab.h"
#include "PrefabComponents.h"
#include "PrefabOverride.h"

#include "Core/Math/Hash/Hash.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Object/Package/Package.h"
#include "Scripting/EntityScript.h"
#include "World/Entity/Components/DirtyComponent.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/EntityGuidComponent.h"
#include "World/Entity/Components/LevelInstanceComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/TagComponent.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/EntityUtils.h"
#include "World/Subsystems/LevelStreamingSubsystem.h"
#include "World/World.h"
#include "World/WorldManager.h"
#include "Log/Log.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina
{
    namespace
    {
        // Runtime-only / spawn-tagging components a refresh diff must never remove; they'd re-spawn next frame.
        bool IsRuntimeOnlyComponent(uint32 ID)
        {
            if (ID == ECS::GetComponentTypeID<SPrefabInstanceComponent>()) return true;
            // The ledger lives on the instance root and is absent from the prefab, so it must survive every refresh.
            if (ID == ECS::GetComponentTypeID<SPrefabOverrideComponent>()) return true;
            // On a nested copy this is the outer prefab's id for the node, which the nested prefab knows nothing of.
            if (ID == ECS::GetComponentTypeID<SPrefabComponent>())         return true;
            if (ID == ECS::GetComponentTypeID<SRigidBodyComponent>())      return true;
            if (ID == ECS::GetComponentTypeID<FNeedsPhysicsBodyUpdate>())  return true;
            return false;
        }

        // Game thread only, since every writer runs from world init, the prefab editor or asset capture.
        uint32 GDataGeneration = 0;

        TFunction<void(CWorld*, bool)> GLoadedWorldRefreshHook;

        // A placed copy is tagged with the prefab it came from, never with the ones nested in that prefab.
        bool ShouldSkipInstanceComponent(uint32 ID)
        {
            return CPrefab::IsInstanceTrackingComponent(ID);
        }
        
        CClass* AsScriptClass(CStruct* Type)
        {
            if (Type == nullptr || !Type->IsA<CClass>())
            {
                return nullptr;
            }
            CClass* Class = static_cast<CClass*>(Type);
            return Class->IsChildOf(CEntityScript::StaticClass()) ? Class : nullptr;
        }

        // The ledger and instance tag describe the placement itself, so editing them is never an override.
        bool IsInstanceTrackingStruct(const CStruct* Type)
        {
            return Type == SPrefabInstanceComponent::StaticStruct() || Type == SPrefabOverrideComponent::StaticStruct();
        }

        CEntityScript* FindScriptOfClass(const SEntityScriptComponent& Component, const CClass* Class)
        {
            for (const TStrongObjectPtr<CEntityScript>& Held : Component.Scripts)
            {
                if (CEntityScript* Script = Held.Get(); Script != nullptr && Script->GetClass() == Class)
                {
                    return Script;
                }
            }
            return nullptr;
        }

        // A script field's override path is its class name then the field, so scripts on one entity never collide.
        FString ScriptPathPrefix(const CClass* Class)
        {
            return FString(*Class->GetName().ToString()) + ".";
        }

        CClass* ScriptClassOfPath(const FName& Path)
        {
            const FStringView Full(*Path);
            return FindObject<CClass>(FName(Full.Left(Full.Find("."))));
        }

        // Whether a recorded path goes through a list item that Component does not have.
        bool NamesMissingItem(CStruct* Type, const void* Component, const FName& Path)
        {
            if (!FStringView(*Path).Contains("[") || Component == nullptr)
            {
                return false;
            }
            if (Type != SEntityScriptComponent::StaticStruct())
            {
                return PrefabOverride::NamesMissingItem(Type, Component, Path);
            }
            CClass* Class = ScriptClassOfPath(Path);
            const CEntityScript* Script = Class != nullptr ? FindScriptOfClass(*static_cast<const SEntityScriptComponent*>(Component), Class) : nullptr;
            return Script != nullptr && PrefabOverride::NamesMissingItem(Class, Script, FName(FStringView(*Path).Mid(ScriptPathPrefix(Class).Len())));
        }

        // Which scripts an instance carries is an override too, marked per class beside its field paths.
        constexpr const char* ScriptRemovedMarker = "$Removed";
        constexpr const char* ScriptAddedMarker   = "$Added";

        void CollectScriptOverrides(const SEntityScriptComponent& Instance, const SEntityScriptComponent& Prefab, TVector<FName>& OutPaths)
        {
            for (const TStrongObjectPtr<CEntityScript>& Held : Prefab.Scripts)
            {
                if (CEntityScript* PrefabScript = Held.Get(); PrefabScript != nullptr && FindScriptOfClass(Instance, PrefabScript->GetClass()) == nullptr)
                {
                    OutPaths.Emplace(*(ScriptPathPrefix(PrefabScript->GetClass()) + ScriptRemovedMarker));
                }
            }

            for (const TStrongObjectPtr<CEntityScript>& Held : Instance.Scripts)
            {
                CEntityScript* InstanceScript = Held.Get();
                CEntityScript* PrefabScript = InstanceScript != nullptr ? FindScriptOfClass(Prefab, InstanceScript->GetClass()) : nullptr;
                if (PrefabScript == nullptr)
                {
                    if (InstanceScript != nullptr)
                    {
                        OutPaths.Emplace(*(ScriptPathPrefix(InstanceScript->GetClass()) + ScriptAddedMarker));
                    }
                    continue;
                }

                TVector<FName> Leaves;
                PrefabOverride::CollectOverriddenLeaves(InstanceScript->GetClass(), InstanceScript, PrefabScript, Leaves);
                const FString Prefix = ScriptPathPrefix(InstanceScript->GetClass());
                for (const FName& Leaf : Leaves)
                {
                    OutPaths.Emplace(*(Prefix + *Leaf));
                }
            }
        }

        bool IsScriptMarked(const THashSet<FName>& OverriddenPaths, const CClass* Class, const char* Marker)
        {
            return OverriddenPaths.Contains(FName(*(ScriptPathPrefix(Class) + Marker)));
        }

        // The overridden field paths of one script class, with the class prefix stripped.
        THashSet<FName> ScriptClassPaths(const THashSet<FName>& OverriddenPaths, const CClass* Class)
        {
            const FString Prefix = ScriptPathPrefix(Class);
            THashSet<FName> ClassPaths;
            for (const FName& Path : OverriddenPaths)
            {
                const FStringView Full(*Path);
                if (Full.StartsWith(FStringView(Prefix)))
                {
                    ClassPaths.Emplace(*FString(Full.Mid(Prefix.Len())));
                }
            }
            return ClassPaths;
        }

        // The variant side of ApplyInheritedScriptLeaves, writing only what the variant authored onto inherited script data.
        void ApplyOverriddenScriptLeaves(SEntityScriptComponent& Dest, const SEntityScriptComponent& Authored, const THashSet<FName>& OverriddenPaths)
        {
            Dest.Scripts.RemoveAll([&](const TStrongObjectPtr<CEntityScript>& Held)
            {
                return Held.Get() != nullptr && IsScriptMarked(OverriddenPaths, Held->GetClass(), ScriptRemovedMarker);
            });

            for (const TStrongObjectPtr<CEntityScript>& Held : Authored.Scripts)
            {
                CEntityScript* AuthoredScript = Held.Get();
                if (AuthoredScript == nullptr)
                {
                    continue;
                }

                CClass* Class = AuthoredScript->GetClass();
                const bool bAdded = IsScriptMarked(OverriddenPaths, Class, ScriptAddedMarker);
                CEntityScript* DestScript = FindScriptOfClass(Dest, Class);
                if (DestScript == nullptr)
                {
                    if (bAdded)
                    {
                        if (TStrongObjectPtr<CEntityScript> Clone = EntityScripts::Clone(AuthoredScript))
                        {
                            Dest.Scripts.Add(Clone);
                        }
                    }
                    continue;
                }

                // An added script authors every field, even once the parent ships that class too.
                if (bAdded)
                {
                    PrefabOverride::ApplyInheritedLeaves(Class, DestScript, AuthoredScript, {});
                }
                else
                {
                    PrefabOverride::ApplyOverriddenLeaves(Class, DestScript, AuthoredScript, ScriptClassPaths(OverriddenPaths, Class));
                }
            }
        }

        // In place, so a live script keeps running and only the fields nobody overrode follow the prefab.
        void ApplyInheritedScriptLeaves(ECS::FRegistry& Registry, ECS::FEntity Entity, const SEntityScriptComponent& Prefab, const THashSet<FName>& OverriddenPaths,
            const TVector<const CClass*>* PreviouslyInherited)
        {
            for (const TStrongObjectPtr<CEntityScript>& Held : Prefab.Scripts)
            {
                CEntityScript* PrefabScript = Held.Get();
                if (PrefabScript == nullptr)
                {
                    continue;
                }

                CClass* Class = PrefabScript->GetClass();
                const SEntityScriptComponent* Current = Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Entity);
                CEntityScript* InstanceScript = Current != nullptr ? FindScriptOfClass(*Current, Class) : nullptr;
                if (InstanceScript == nullptr)
                {
                    if (OverriddenPaths.Contains(FName(*(ScriptPathPrefix(Class) + ScriptRemovedMarker))))
                    {
                        continue;
                    }
                    // A prefab's own registry runs nothing, so a script joining it is only data.
                    if (Registry.Ctx().Find<CWorld*>() == nullptr)
                    {
                        if (const TStrongObjectPtr<CEntityScript> Clone = EntityScripts::Clone(PrefabScript))
                        {
                            Registry.GetOrEmplace<SEntityScriptComponent>(Entity).Scripts.Add(Clone);
                        }
                        continue;
                    }
                    InstanceScript = EntityScripts::Attach(Registry, Entity, Class);
                    if (InstanceScript == nullptr)
                    {
                        continue;
                    }
                }

                PrefabOverride::ApplyInheritedLeaves(Class, InstanceScript, PrefabScript, ScriptClassPaths(OverriddenPaths, Class));
            }

            // A script the prefab dropped goes too, unless the instance added that class itself.
            TVector<CEntityScript*> Dropped;
            const SEntityScriptComponent* Current = PreviouslyInherited != nullptr ? Registry.TryGet<SEntityScriptComponent>(Entity) : nullptr;
            if (Current != nullptr)
            {
                for (const TStrongObjectPtr<CEntityScript>& Held : Current->Scripts)
                {
                    CEntityScript* InstanceScript = Held.Get();
                    if (InstanceScript == nullptr || FindScriptOfClass(Prefab, InstanceScript->GetClass()) != nullptr
                        || !Algo::Contains(*PreviouslyInherited, InstanceScript->GetClass()))
                    {
                        continue;
                    }
                    const FName AddedPath(*(ScriptPathPrefix(InstanceScript->GetClass()) + ScriptAddedMarker));
                    if (!OverriddenPaths.Contains(AddedPath))
                    {
                        Dropped.Add(InstanceScript);
                    }
                }
            }
            for (CEntityScript* Script : Dropped)
            {
                EntityScripts::Remove(Registry, Entity, Script);
            }
        }

        void* FindReflectedComponentPtr(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* Struct)
        {
            if (Struct == nullptr || !Registry.IsValid(Entity))
            {
                return nullptr;
            }
            const FComponentOps* Ops = Struct->GetComponentOps();
            if (Ops == nullptr)
            {
                return nullptr;
            }
            if (auto* Storage = Registry.FindStorage(static_cast<uint32>(Ops->TypeId)))
            {
                if (Storage->Contains(Entity))
                {
                    return Storage->GetRaw(Entity);
                }
            }
            return nullptr;
        }

        // The level instance that streamed Entity in, or null for one the world holds itself.
        ECS::FEntity StreamedLevelOf(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            const SStreamedEntityComponent* Streamed = Registry.TryGet<ECS::Read<SStreamedEntityComponent>>(Entity);
            return Streamed != nullptr ? Streamed->Instance : ECS::NullEntity;
        }

        // Never zero, which a copy placed before transforms were hashed carries.
        uint32 HashLocalTransform(const FTransform& Transform)
        {
            const FVector3 L = Transform.GetLocation();
            const FQuat    R = Transform.GetRotation();
            const FVector3 S = Transform.GetScale();
            const float Values[] = { L.x, L.y, L.z, R.x, R.y, R.z, R.w, S.x, S.y, S.z };
            return Math::Max(static_cast<uint32>(Hash::XXHash::GetHash64(Values, sizeof(Values))), 1u);
        }

        // Links one placed entity to its prefab node, a child remembering where the prefab had put it.
        void TagInstanceNode(ECS::FRegistry& Target, ECS::FEntity Entity, CPrefab& Source, const FName& NodeID, bool bIsRoot, const STransformComponent* Authored)
        {
            SPrefabInstanceComponent& Instance = Target.GetOrEmplace<SPrefabInstanceComponent>(Entity);
            Instance.SourcePrefab = &Source;
            Instance.StableID = NodeID;
            Instance.bIsRoot = bIsRoot;
            Instance.AppliedRevision = Source.GetRevision();
            Instance.AppliedTransform = !bIsRoot && Authored != nullptr ? HashLocalTransform(Authored->Transform) : 0;
        }

        // A nested instance root begins a placement of its own, so neither it nor anything below it is this instance's node.
        template<typename TFunc>
        void ForEachOwnInstanceNode(ECS::FRegistry& Registry, ECS::FEntity InstanceRoot, TFunc&& Func)
        {
            const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
            const ECS::FEntity RootLevel = StreamedLevelOf(Registry, InstanceRoot);
            TVector<ECS::FEntity> Pending;
            auto PushChildren = [&](ECS::FEntity Parent)
            {
                for (ECS::FEntity Child = Hierarchy.GetLastChild(Parent); !Child.IsNull(); Child = Hierarchy.GetPrevSibling(Child))
                {
                    // A level instance node's streamed contents are that level's, never nodes of this placement.
                    if (const ECS::FEntity Level = StreamedLevelOf(Registry, Child); Level != ECS::NullEntity && Level != RootLevel)
                    {
                        continue;
                    }
                    const SPrefabInstanceComponent* Inst = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Child);
                    if (Inst == nullptr || !Inst->bIsRoot)
                    {
                        Pending.Add(Child);
                    }
                }
            };
            PushChildren(InstanceRoot);
            while (!Pending.IsEmpty())
            {
                const ECS::FEntity Current = Pending.Last();
                Pending.Pop();
                Func(Current);
                PushChildren(Current);
            }
        }

        // The outer prefab's id for one node of a copy nested in it. The same on every load, so placed copies of the outer prefab keep matching it.
        FName NestedNodeID(const FName& CopyID, const FName& NodeID)
        {
            return ECS::Utils::NewStableID(Format("{}/{}", *CopyID, *NodeID).View());
        }

        template<typename TFunc>
        void ForEachNestedCopy(const ECS::FRegistry& Registry, TFunc&& Func)
        {
            Registry.FindView<ECS::Read<SPrefabInstanceComponent>>().ForEach([&](ECS::FEntity Entity, const SPrefabInstanceComponent& Instance)
            {
                if (Instance.bIsRoot)
                {
                    Func(Entity, Instance);
                }
            });
        }

        // How each node of a prefab is linked to one nested in it, by the prefab's own id for the node.
        THashMap<FName, SPrefabInstanceComponent> GatherNestedLinks(CPrefab& Prefab)
        {
            THashMap<FName, SPrefabInstanceComponent> Links;
            Prefab.Registry.View<SPrefabComponent, SPrefabInstanceComponent>().ForEach([&](ECS::FEntity, const SPrefabComponent& Node, const SPrefabInstanceComponent& Link)
            {
                Links[Node.StableID] = Link;
            });
            return Links;
        }

        // Hands the nodes of one copy on to the prefabs nested in its source, returning the root of each nested copy that now stands alone.
        TVector<ECS::FEntity> LinkToNestedPrefabs(ECS::FRegistry& Registry, const THashMap<ECS::FEntity, FName>& Nodes, const THashMap<FName, SPrefabInstanceComponent>& Links)
        {
            TVector<ECS::FEntity> Roots;
            for (const auto& [Entity, NodeID] : Nodes)
            {
                Registry.Remove<SPrefabOverrideComponent>(Entity);
                Registry.Remove<SPrefabInstanceComponent>(Entity);
                if (const SPrefabInstanceComponent* Link = Links.Find(NodeID))
                {
                    Registry.Emplace<SPrefabInstanceComponent>(Entity, *Link);
                    if (Link->bIsRoot)
                    {
                        Roots.Add(Entity);
                    }
                }
            }

            // The copy may have lost a nested root whose children it kept, and those link to nothing now.
            for (const auto& [Entity, NodeID] : Nodes)
            {
                if (Registry.HasAll<SPrefabInstanceComponent>(Entity) && CPrefab::FindInstanceRoot(Registry, Entity) == ECS::NullEntity)
                {
                    Registry.Remove<SPrefabInstanceComponent>(Entity);
                }
            }
            return Roots;
        }

        // Captures before nested placements were told apart saved repeated ids, and a derived id is the same on every load.
        void RemintRepeatedStableIDs(ECS::FRegistry& Registry, const CPrefab& Prefab)
        {
            THashMap<FName, int32> Seen;
            int32 Reminted = 0;
            Registry.View<SPrefabComponent>().ForEach([&](ECS::FEntity, SPrefabComponent& Node)
            {
                if (Node.StableID.IsNone())
                {
                    return;
                }
                const int32 Repeat = Seen[Node.StableID]++;
                if (Repeat > 0)
                {
                    Node.StableID = FName(Format("{}_{}", *Node.StableID, Repeat));
                    ++Reminted;
                }
            });
            if (Reminted > 0)
            {
                LOG_WARN("Prefab '{}' repeated {} node id(s); they were given their own, so resave it to keep them.", *Prefab.GetName(), Reminted);
            }
        }

        // A prefab value moved into one instance's ids, so leaves taken from it land remapped and overridden leaves keep their own handles.
        class FRemappedPrefabValue
        {
        public:

            FRemappedPrefabValue(CStruct* InStruct, const void* Source, const THashMap<ECS::FEntity, ECS::FEntity>& Map)
                : Struct(InStruct)
                , Value(Memory::Malloc(InStruct->GetSize(), InStruct->GetAlignment()))
            {
                Struct->InitializeStruct(Value);
                Struct->CopyStruct(Value, Source);
                ECS::Utils::RemapEntityReferences(Struct, Value, Map, /*bClearUnmapped*/ true);
            }

            ~FRemappedPrefabValue()
            {
                Struct->DestroyStruct(Value);
                Memory::Free(Value);
            }

            LE_NO_COPYMOVE(FRemappedPrefabValue);

            void* Get() const { return Value; }

        private:

            CStruct* Struct;
            void* Value;
        };

        // The prefab's entities keyed to one placement's own nodes, so a prefab value can be read in that placement's ids.
        THashMap<ECS::FEntity, ECS::FEntity> MapPrefabOntoInstance(CPrefab& Prefab, ECS::FRegistry& Registry, ECS::FEntity Root)
        {
            THashMap<ECS::FEntity, ECS::FEntity> Map;
            auto Add = [&](ECS::FEntity Entity)
            {
                const SPrefabInstanceComponent* Inst = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
                if (Inst == nullptr || Inst->SourcePrefab.Get() != &Prefab)
                {
                    return;
                }
                if (const ECS::FEntity PrefabEntity = Prefab.FindEntityByStableID(Inst->StableID); PrefabEntity != ECS::NullEntity)
                {
                    Map[PrefabEntity] = Entity;
                }
            };
            Add(Root);
            ForEachOwnInstanceNode(Registry, Root, Add);
            return Map;
        }
    }

    bool CPrefab::IsInstanceTrackingComponent(uint32 ID)
    {
        return ID == ECS::GetComponentTypeID<SPrefabInstanceComponent>()
            || ID == ECS::GetComponentTypeID<SPrefabOverrideComponent>();
    }

    uint32 CPrefab::GetDataGeneration()
    {
        return GDataGeneration;
    }

    void CPrefab::MarkRegistryChanged()
    {
        // Drawn from the process-wide generation, so a prefab freed and loaded again never repeats a revision a copy was stamped with.
        BumpDataGeneration();
        Revision = GetDataGeneration();
    }

    void CPrefab::BumpDataGeneration()
    {
        ++GDataGeneration;
    }

    void CPrefab::VisitAdditionalObjectReferences(FObjectReferenceVisitor::FSlotFunc Func)
    {
        VisitRegistryObjectReferences(Registry, Func);
        VisitRegistryObjectReferences(VariantDelta, Func);
    }

    void CPrefab::Serialize(FArchive& Ar)
    {
        LUMINA_MEMORY_SCOPE("Prefabs");
        CObject::Serialize(Ar);

        // Resolved data would go stale the moment the parent changed, which a variant must never do.
        bool bVariantPayload = HoldsVariantPayload();
        if (Ar.GetFileVersion() >= (int32)ELuminaEngineVersion::PREFAB_VARIANTS)
        {
            Ar << bVariantPayload;
        }
        else
        {
            bVariantPayload = false;
        }

        if (Ar.IsReading())
        {
            bVariantPayloadOnDisk = bVariantPayload;
        }

        ECS::Utils::SerializeRegistry(Ar, bVariantPayload ? VariantDelta : Registry);

        if (Ar.IsReading())
        {
            RemintRepeatedStableIDs(bVariantPayload ? VariantDelta : Registry, *this);
            MarkRegistryChanged();
        }
    }

    void CPrefab::PostLoad()
    {
        LUMINA_MEMORY_SCOPE("Prefabs");
        CObject::PostLoad();

        // A dependency's DATA is not loaded at serialize time, and by PostLoad the whole set is in.
        if (!IsVariant() && bVariantPayloadOnDisk)
        {
            // Registry holds nothing to resolve onto, and unflagged that reads as a prefab shipping no entities.
            LOG_ERROR("Prefab '{}' is a variant whose parent could not be loaded; leaving it unresolved.",
                *GetName());
            bVariantResolveFailed = true;
            return;
        }

        bResolved = false;
        THashSet<const CPrefab*> Visited;
        ResolveOnce(Visited, /*bForce*/ false);
    }

    ECS::FEntity CPrefab::Instantiate(CWorld* TargetWorld, const FTransform& OffsetTransform, ECS::FEntity Parent, TFunctionRef<void(ECS::FEntity Root)> SetUp)
    {
        if (TargetWorld == nullptr)
        {
            return ECS::NullEntity;
        }

        if (bVariantResolveFailed)
        {
            LOG_WARN("Prefab '{}' did not resolve against its parent; refusing to instantiate it.", *GetName());
            return ECS::NullEntity;
        }

        LUMINA_PROFILE_SCOPE();

        ECS::FRegistry& WorldRegistry = TargetWorld->GetEntityRegistry();
        
        TVector<ECS::FEntity> PrefabRoots;
        PrefabRoots.Reserve(2);
        Registry.ForEachEntity([&](ECS::FEntity E)
        {
            if (Registry.GetHierarchy().GetParent(E) == ECS::NullEntity)
            {
                PrefabRoots.Add(E);
            }
        });

        if (PrefabRoots.IsEmpty())
        {
            LOG_WARN("Prefab '{}' has no entities; nothing to instantiate.", *GetName());
            return ECS::NullEntity;
        }

        const ECS::FEntity PrefabRoot = PrefabRoots[0];
        if (PrefabRoots.Num() > 1)
        {
            LOG_WARN("Prefab '{}' has {} parentless entities; reparenting extras under the first.",
                     *GetName(), (uint32)PrefabRoots.Num());
        }
        
        THashMap<ECS::FEntity, ECS::FEntity> Map;
        ECS::FEntity WorldRoot = ECS::NullEntity;

        {
            ECS::Utils::CopyEntities(Registry, WorldRegistry, Map, nullptr, &ShouldSkipInstanceComponent);

            WorldRoot = Map[PrefabRoot];

            for (auto& [SrcE, DestE] : Map)
            {
                FName StableID;
                if (const SPrefabComponent* PrefabComp = WorldRegistry.TryGet<ECS::Read<SPrefabComponent>>(DestE))
                {
                    StableID = PrefabComp->StableID;
                }
                else
                {
                    StableID = ECS::Utils::NewStableID();
                }

                WorldRegistry.Remove<SPrefabComponent>(DestE);
                TagInstanceNode(WorldRegistry, DestE, *this, StableID, DestE == WorldRoot, Registry.TryGet<ECS::Read<STransformComponent>>(SrcE));
                TargetWorld->AssignNewEntityGuid(DestE);
            }

            // Rescue any extra parentless entities so the spawn has a single hierarchical root.
            for (int32 i = 1; i < PrefabRoots.Num(); ++i)
            {
                const ECS::FEntity Extra = Map[PrefabRoots[i]];
                if (Extra != ECS::NullEntity && WorldRegistry.IsValid(Extra))
                {
                    ECS::Utils::ReparentEntity(WorldRegistry, Extra, WorldRoot);
                }
            }

            if (STransformComponent* RootTransform = WorldRegistry.TryGet<STransformComponent>(WorldRoot))
            {
                RootTransform->SetTransform(OffsetTransform);
            }
            else
            {
                WorldRegistry.Emplace<STransformComponent>(WorldRoot, OffsetTransform);
            }

            if (Parent != ECS::NullEntity && WorldRegistry.IsValid(Parent))
            {
                ECS::Utils::ReparentEntity(WorldRegistry, WorldRoot, Parent);
            }
        }

        // Placed and parented first, so OnReady sees where the instance landed.
        TVector<ECS::FEntity> Spawned;
        Spawned.Reserve(Map.Num());
        for (const auto& [SrcE, DestE] : Map)
        {
            Spawned.Add(DestE);
        }
        if (SetUp)
        {
            SetUp(WorldRoot);
        }
        EntityScripts::AdoptSpawned(WorldRegistry, Spawned);

        return WorldRegistry.IsValid(WorldRoot) ? WorldRoot : ECS::NullEntity;
    }

    void CPrefab::CapturePreCommitState()
    {
        ClearPreCommitState();
        Registry.View<SPrefabComponent, SEntityScriptComponent>().ForEach(
            [&](ECS::FEntity, const SPrefabComponent& Node, const SEntityScriptComponent& Scripts)
        {
            TVector<const CClass*>& Classes = PreCommitScripts[Node.StableID];
            for (const TStrongObjectPtr<CEntityScript>& Held : Scripts.Scripts)
            {
                if (const CEntityScript* Script = Held.Get())
                {
                    Classes.Add(Script->GetClass());
                }
            }
        });
    }

    void CPrefab::ClearPreCommitState()
    {
        PreCommitScripts.Reset();
    }

    void CPrefab::RefreshInstance(CWorld* World, ECS::FEntity InstanceRoot)
    {
        if (World != nullptr)
        {
            RefreshCopy(World->GetEntityRegistry(), World, InstanceRoot);
        }
    }

    void CPrefab::RefreshCopy(ECS::FRegistry& WorldRegistry, CWorld* World, ECS::FEntity InstanceRoot)
    {
        // An empty Registry here would read as the prefab having deleted every entity it ships.
        if (bVariantResolveFailed)
        {
            LOG_WARN("Prefab '{}' did not resolve against its parent; leaving its instances untouched.",
                *GetName());
            return;
        }

        // Same hazard from any other cause, and a refusal costs a stale instance where a diff costs the placement.
        if (Registry.NumEntities() == 0)
        {
            LOG_WARN("Prefab '{}' has no entities; leaving its instances untouched rather than emptying them.",
                *GetName());
            return;
        }

        if (!WorldRegistry.IsValid(InstanceRoot))
        {
            return;
        }

        SPrefabInstanceComponent* RootInstance = WorldRegistry.TryGet<SPrefabInstanceComponent>(InstanceRoot);
        if (RootInstance == nullptr || RootInstance->SourcePrefab != this)
        {
            return;
        }

        // Everything past here rewrites this instance's components, invalidating any cached pointer into them.
        BumpDataGeneration();

        // Index instance entities by StableID.
        THashMap<FName, ECS::FEntity> InstanceByStableID;
        InstanceByStableID[RootInstance->StableID] = InstanceRoot;
        ForEachOwnInstanceNode(WorldRegistry, InstanceRoot, [&](ECS::FEntity Descendant)
        {
            if (const SPrefabInstanceComponent* Inst = WorldRegistry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Descendant))
            {
                if (Inst->SourcePrefab == this && !Inst->StableID.IsNone())
                {
                    InstanceByStableID[Inst->StableID] = Descendant;
                }
            }
        });

        // Index prefab entities by StableID.
        THashMap<FName, ECS::FEntity> PrefabByStableID;
        Registry.View<SPrefabComponent>().ForEach([&](ECS::FEntity PrefabE, const SPrefabComponent& PrefabComp)
        {
            if (!PrefabComp.StableID.IsNone())
            {
                PrefabByStableID[PrefabComp.StableID] = PrefabE;
            }
        });

        // Decided before anything moves, since every reparent below can rewrite the locals this compares.
        THashSet<ECS::FEntity> Followers;
        for (auto& [StableID, WorldE] : InstanceByStableID)
        {
            auto PrefabIt = PrefabByStableID.Find(StableID);
            if (WorldE == InstanceRoot || PrefabIt == nullptr)
            {
                continue;
            }
            const STransformComponent* Authored = Registry.TryGet<ECS::Read<STransformComponent>>(*PrefabIt);
            const STransformComponent* Placed = WorldRegistry.TryGet<ECS::Read<STransformComponent>>(WorldE);
            if (Authored == nullptr || Placed == nullptr)
            {
                continue;
            }
            const uint32 Applied = WorldRegistry.Get<SPrefabInstanceComponent>(WorldE).AppliedTransform;
            const bool bUntouched = Applied != 0 && Applied == HashLocalTransform(Placed->Transform);
            if (bUntouched || Placed->Transform == Authored->Transform)
            {
                Followers.Add(WorldE);
            }
        }

        // Destroy instance entities whose prefab counterpart is gone (never the user-placed root).
        TVector<ECS::FEntity> ToDestroy;
        for (auto& [StableID, WorldE] : InstanceByStableID)
        {
            if (WorldE == InstanceRoot)
            {
                continue;
            }
            if (!PrefabByStableID.Contains(StableID))
            {
                ToDestroy.Add(WorldE);
            }
        }
        // A survivor whose own parent dies lifts to the root with all it holds, and the hierarchy-mirror pass re-nests it per the prefab.
        THashSet<ECS::FEntity> DeadSet;
        DeadSet.Reserve(ToDestroy.Num());
        for (ECS::FEntity E : ToDestroy)
        {
            DeadSet.Add(E);
        }
        for (ECS::FEntity Dead : ToDestroy)
        {
            if (!WorldRegistry.IsValid(Dead))
            {
                continue;
            }
            TVector<ECS::FEntity> Survivors;
            ECS::Utils::ForEachOwnedDescendant(WorldRegistry, Dead, [&](ECS::FEntity Desc)
            {
                if (!DeadSet.Contains(Desc) && WorldRegistry.GetHierarchy().GetParent(Desc) == Dead)
                {
                    Survivors.Add(Desc);
                }
            });
            for (ECS::FEntity S : Survivors)
            {
                if (WorldRegistry.IsValid(S) && WorldRegistry.HasAll<STransformComponent>(S))
                {
                    ECS::Utils::ReparentEntity(WorldRegistry, S, InstanceRoot, !Followers.Contains(S));
                }
            }
        }

        for (ECS::FEntity E : ToDestroy)
        {
            if (WorldRegistry.IsValid(E))
            {
                ECS::Utils::DestroyEntityHierarchy(WorldRegistry, E);
            }
        }

        // A node taken down with its parent leaves an entry that would remap a handle onto a dead entity.
        TVector<FName> StaleIDs;
        for (auto& [StableID, WorldE] : InstanceByStableID)
        {
            if (!WorldRegistry.IsValid(WorldE))
            {
                StaleIDs.Add(StableID);
            }
        }
        for (const FName& StaleID : StaleIDs)
        {
            InstanceByStableID.Remove(StaleID);
        }

        THashSet<FName> RemovedNodes;
        if (SPrefabOverrideComponent* Ledger = WorldRegistry.TryGet<SPrefabOverrideComponent>(InstanceRoot))
        {
            // A node the prefab dropped, or one an undo brought back, no longer needs suppressing.
            auto& Removed = Ledger->RemovedEntities;
            Removed.RemoveAll([&](const FName& NodeID)
            {
                return !PrefabByStableID.Contains(NodeID) || InstanceByStableID.Contains(NodeID);
            });
            RemovedNodes.Append(Removed);
        }

        // A node the prefab adds beneath a deleted one goes with it, rather than surfacing under the root.
        auto IsUnderRemovedNode = [&](ECS::FEntity PrefabE)
        {
            for (ECS::FEntity Cur = PrefabE; Registry.IsValid(Cur);)
            {
                if (const SPrefabComponent* Tag = Registry.TryGet<ECS::Read<SPrefabComponent>>(Cur); Tag && RemovedNodes.Contains(Tag->StableID))
                {
                    return true;
                }
                Cur = Registry.GetHierarchy().GetParent(Cur);
            }
            return false;
        };

        // Spawn instance entities for new prefab entries.
        const SPrefabComponent* OuterNode = WorldRegistry.TryGet<ECS::Read<SPrefabComponent>>(InstanceRoot);
        const FName NestedCopyID = OuterNode != nullptr ? OuterNode->StableID : FName();
        THashSet<ECS::FEntity> Spawned;
        for (auto& [StableID, PrefabE] : PrefabByStableID)
        {
            if (InstanceByStableID.Contains(StableID))
            {
                continue;
            }
            if (!RemovedNodes.IsEmpty() && IsUnderRemovedNode(PrefabE))
            {
                continue;
            }
            // A recycled slot could be one the world editor's undo history means to restore.
            const ECS::FEntity NewE = WorldRegistry.CreateInFreshSlot();
            InstanceByStableID[StableID] = NewE;
            Spawned.Add(NewE);
            if (World != nullptr)
            {
                World->AssignNewEntityGuid(NewE);
            }
            if (!NestedCopyID.IsNone())
            {
                WorldRegistry.Emplace<SPrefabComponent>(NewE).StableID = NestedNodeID(NestedCopyID, StableID);
            }

            SPrefabInstanceComponent& Inst = WorldRegistry.Emplace<SPrefabInstanceComponent>(NewE);
            Inst.SourcePrefab = this;
            Inst.StableID     = StableID;
            Inst.bIsRoot      = false;
        }

        // Prefab-entity -> instance-entity remap table (for entity-handle fields).
        THashMap<ECS::FEntity, ECS::FEntity> PrefabToInstance;
        for (auto& [StableID, PrefabE] : PrefabByStableID)
        {
            auto It = InstanceByStableID.Find(StableID);
            if (It != nullptr)
            {
                PrefabToInstance[PrefabE] = (*It);
            }
        }

        // Absent means nothing overridden, so every inherited component refreshes wholesale.
        THashMap<FName, THashMap<FName, THashSet<FName>>> OverriddenLeaves; // node StableID -> comp name -> leaf paths
        THashMap<FName, THashSet<FName>> AddedComponents;                   // node StableID -> comp names
        THashMap<FName, THashSet<FName>> RemovedComponents;                 // node StableID -> comp names
        if (const SPrefabOverrideComponent* Ledger = WorldRegistry.TryGet<ECS::Read<SPrefabOverrideComponent>>(InstanceRoot))
        {
            for (const SPrefabPropertyOverride& O : Ledger->PropertyOverrides)
            {
                OverriddenLeaves[O.EntityStableID][O.ComponentType].Add(PrefabOverride::CanonicalPath(O.ComponentType, O.PropertyPath));
            }
            for (const SPrefabComponentRef& C : Ledger->AddedComponents)
            {
                AddedComponents[C.EntityStableID].Add(C.ComponentType);
            }
            for (const SPrefabComponentRef& C : Ledger->RemovedComponents)
            {
                RemovedComponents[C.EntityStableID].Add(C.ComponentType);
            }
        }

        // This subsumes the old root-only case and keeps gizmo edits, which bypass the property hook.
        const uint32 TransformID = ECS::GetComponentTypeID<STransformComponent>();
        const uint32 NameID = ECS::GetComponentTypeID<SNameComponent>();
        const uint32 TagID = ECS::GetComponentTypeID<STagComponent>();
        const uint32 ScriptComponentID = ECS::GetComponentTypeID<SEntityScriptComponent>();

        // EmplaceOrReplace raises OnUpdate rather than OnDestroy, so a script's OnDetach is skipped.
        auto EmplaceFromPrefab = [&](uint32 ID, CStruct* Struct, const FComponentOps* Ops, ECS::FEntity WorldE, void* SrcCompPtr)
        {
            if (ID == ScriptComponentID)
            {
                EntityScripts::DetachAll(WorldRegistry, WorldE);
                if (!WorldRegistry.IsValid(WorldE))
                {
                    return;
                }
            }
            Ops->EmplaceCopy(WorldRegistry, WorldE, SrcCompPtr);

            // Every handle in it came from the prefab, which never points outside itself.
            ECS::Utils::RemapEntityReferences(Struct, Ops->Get(WorldRegistry, WorldE), PrefabToInstance, /*bClearUnmapped*/ true);
        };

        // Copy/replace components prefab -> instance honoring overrides, then prune ones the prefab dropped.
        Registry.View<SPrefabComponent>().ForEach([&](ECS::FEntity PrefabE, const SPrefabComponent& PrefabComp)
        {
            auto It = InstanceByStableID.Find(PrefabComp.StableID);
            if (It == nullptr)
            {
                return;
            }

            const ECS::FEntity WorldE = (*It);
            if (!WorldRegistry.IsValid(WorldE))
            {
                return; // stale mapping (e.g. collaterally destroyed); skip this node.
            }
            const FName NodeID = PrefabComp.StableID;

            const THashMap<FName, THashSet<FName>>* NodeOverrides = nullptr;
            if (auto NIt = OverriddenLeaves.Find(NodeID); NIt != nullptr)
            {
                NodeOverrides = &(*NIt);
            }
            const THashSet<FName>* NodeRemoved = nullptr;
            if (auto RIt = RemovedComponents.Find(NodeID); RIt != nullptr)
            {
                NodeRemoved = &(*RIt);
            }
            const THashSet<FName>* NodeAdded = nullptr;
            if (auto AIt = AddedComponents.Find(NodeID); AIt != nullptr)
            {
                NodeAdded = &(*AIt);
            }
            const bool bNodeHasLedger = (NodeOverrides != nullptr) || (NodeRemoved != nullptr);

            // Track the prefab's storages for this entity so we can drop ones the prefab no longer has.
            THashSet<uint32> PrefabComponentIDs;
            PrefabComponentIDs.Reserve(8);

            for (Lumina::ECS::FSparseSet* PrefabStoragePtr : Registry.GetActiveStorages())
            {
                const Lumina::ECS::FComponentTypeID ID = PrefabStoragePtr->GetTypeInfo().TypeID;
                Lumina::ECS::FSparseSet& PrefabStorage = *PrefabStoragePtr;
                if (ECS::Utils::IsEntityLocalComponent(ID)) continue;
                if (ID == ECS::GetComponentTypeID<SPrefabComponent>() || IsInstanceTrackingComponent(ID)) continue;
                if (!PrefabStorage.Contains(PrefabE)) continue;

                CStruct* CompStruct = FindComponentStructByTypeId(ID);
                if (CompStruct == nullptr) continue;

                const FComponentOps* Ops = CompStruct->GetComponentOps();
                void* SrcCompPtr = PrefabStorage.GetRaw(PrefabE);

                // Tags carry no ledger, so the prefab's are added and one the instance gave itself is kept.
                if (ID == TagID)
                {
                    const STagComponent& Tag = *static_cast<const STagComponent*>(SrcCompPtr);
                    WorldRegistry.NamedStorage<STagComponent>(Tag.Tag).EmplaceOrReplace(WorldE, Tag);
                    continue;
                }

                // A spawned entity left with no transform would crash the hierarchy-mirror reparent.
                if (ID == TransformID)
                {
                    auto* WorldXform = WorldRegistry.FindStorage(ID);
                    // A component requiring a transform may have given a new node a default one already.
                    if (WorldXform == nullptr || !WorldXform->Contains(WorldE) || Spawned.Contains(WorldE))
                    {
                        Ops->EmplaceCopy(WorldRegistry, WorldE, SrcCompPtr);
                    }
                    else if (Followers.Contains(WorldE))
                    {
                        // Gizmo moves record no override, so only a child still where the prefab last put it follows the edit.
                        const FTransform& Authored = static_cast<const STransformComponent*>(SrcCompPtr)->Transform;
                        if (WorldRegistry.Get<ECS::Read<STransformComponent>>(WorldE).Transform != Authored)
                        {
                            WorldRegistry.Get<STransformComponent>(WorldE).SetTransform(Authored);
                        }
                    }
                    continue;
                }

                // A placed root carries the name its level gave it, so like its transform it is only ever seeded.
                if (ID == NameID && WorldE == InstanceRoot)
                {
                    PrefabComponentIDs.Add(ID);
                    if (!WorldRegistry.HasAll<SNameComponent>(WorldE))
                    {
                        Ops->EmplaceCopy(WorldRegistry, WorldE, SrcCompPtr);
                    }
                    continue;
                }

                // A node with no ledger refreshes exactly as before.
                if (!bNodeHasLedger)
                {
                    PrefabComponentIDs.Add(ID);
                    EmplaceFromPrefab(ID, CompStruct, Ops, WorldE, SrcCompPtr);
                    continue;
                }

                const FName CompName = CompStruct->GetName();

                // The instance deleted this inherited component, so leave it absent rather than re-adding.
                if (NodeRemoved && !CompName.IsNone() && NodeRemoved->Contains(CompName))
                {
                    continue;
                }

                PrefabComponentIDs.Add(ID);

                const THashSet<FName>* CompOverrides = nullptr;
                if (NodeOverrides && CompStruct)
                {
                    if (auto OIt = NodeOverrides->Find(CompName); OIt != nullptr && !OIt->IsEmpty())
                    {
                        CompOverrides = &(*OIt);
                    }
                }

                void* DstCompPtr = nullptr;
                if (auto* WorldStorage = WorldRegistry.FindStorage(ID))
                {
                    if (WorldStorage->Contains(WorldE))
                    {
                        DstCompPtr = WorldStorage->GetRaw(WorldE);
                    }
                }

                if (ID == ScriptComponentID && CompOverrides != nullptr && DstCompPtr != nullptr)
                {
                    const FRemappedPrefabValue Inherited(CompStruct, SrcCompPtr, PrefabToInstance);
                    const auto PreviousScripts = PreCommitScripts.Find(NodeID);
                    ApplyInheritedScriptLeaves(WorldRegistry, WorldE, *static_cast<const SEntityScriptComponent*>(Inherited.Get()), *CompOverrides,
                        PreviousScripts != nullptr ? &(*PreviousScripts) : nullptr);
                    continue;
                }

                // Otherwise replace wholesale, which also adds a missing inherited component.
                if (CompOverrides != nullptr && DstCompPtr != nullptr)
                {
                    const FRemappedPrefabValue Inherited(CompStruct, SrcCompPtr, PrefabToInstance);
                    PrefabOverride::ApplyInheritedLeaves(CompStruct, DstCompPtr, Inherited.Get(), *CompOverrides);
                    Ops->Patch(WorldRegistry, WorldE);
                }
                else
                {
                    EmplaceFromPrefab(ID, CompStruct, Ops, WorldE, SrcCompPtr);
                }
            }

            // Skips non-replicated, transform and instance-added components.
            TVector<uint32> ToRemoveStorages;
            for (Lumina::ECS::FSparseSet* WorldStoragePtr : WorldRegistry.GetActiveStorages())
            {
                const Lumina::ECS::FComponentTypeID ID = WorldStoragePtr->GetTypeInfo().TypeID;
                Lumina::ECS::FSparseSet& WorldStorage = *WorldStoragePtr;
                if (ECS::Utils::IsEntityLocalComponent(ID))    continue;
                if (IsRuntimeOnlyComponent(ID))    continue;
                if (ID == TransformID)             continue;
                if (ID == TagID)                   continue;
                if (PrefabComponentIDs.Contains(ID)) continue;
                if (!WorldStorage.Contains(WorldE)) continue;

                // Keep instance-added components the prefab never shipped.
                if (NodeAdded != nullptr)
                {
                    if (CStruct* WS = FindComponentStructByTypeId(ID);
                        WS != nullptr && NodeAdded->Contains(WS->GetName()))
                    {
                        continue;
                    }
                }

                ToRemoveStorages.Add(ID);
            }
            for (uint32 ID : ToRemoveStorages)
            {
                if (auto* Storage = WorldRegistry.FindStorage(ID))
                {
                    // Signaled as FRegistry::Remove does, or the render scene and physics keep the dropped component's state.
                    Storage->Signals.OnDestroy.Broadcast(WorldRegistry, WorldE);
                    Storage->RemoveEntity(WorldE);
                }
            }
        });

        // Replacing releases the SourcePrefab strong ref, and that transient zero can free the prefab mid-refresh.
        for (auto& [StableID, WorldE] : InstanceByStableID)
        {
            if (!WorldRegistry.IsValid(WorldE)) continue;
            SPrefabInstanceComponent& Inst = WorldRegistry.GetOrEmplace<SPrefabInstanceComponent>(WorldE);
            Inst.SourcePrefab = this;
            Inst.StableID = StableID;
            Inst.bIsRoot = (WorldE == InstanceRoot);

            const STransformComponent* Authored = Registry.TryGet<ECS::Read<STransformComponent>>(PrefabByStableID[StableID]);
            if (Authored != nullptr && (Spawned.Contains(WorldE) || Followers.Contains(WorldE)))
            {
                Inst.AppliedTransform = HashLocalTransform(Authored->Transform);
            }
        }

        // An item the list no longer has is nothing to keep, and its record would pin whatever later takes that place.
        if (SPrefabOverrideComponent* Ledger = WorldRegistry.TryGet<SPrefabOverrideComponent>(InstanceRoot))
        {
            Ledger->PropertyOverrides.RemoveAll([&](const SPrefabPropertyOverride& Record)
            {
                const auto NodeIt = InstanceByStableID.Find(Record.EntityStableID);
                CStruct* Type = FStringView(*Record.PropertyPath).Contains("[") ? FindObject<CStruct>(Record.ComponentType) : nullptr;
                return NodeIt != nullptr && Type != nullptr && NamesMissingItem(Type, FindReflectedComponentPtr(WorldRegistry, *NodeIt, Type), Record.PropertyPath);
            });
        }

        // Mirror the prefab's parent chain onto the instance; never reparent the placed root.
        struct FInstanceMove
        {
            ECS::FEntity Entity;
            ECS::FEntity Parent;
            bool bPreserveWorld;
        };
        TVector<FInstanceMove> Moves;
        for (auto& [StableID, WorldE] : InstanceByStableID)
        {
            if (WorldE == InstanceRoot) continue;
            if (!WorldRegistry.IsValid(WorldE)) continue;

            const auto PrefabIt = PrefabByStableID.Find(StableID);
            if (PrefabIt == nullptr) continue;

            const ECS::FEntity PrefabParent = Registry.GetHierarchy().GetParent(*PrefabIt);

            ECS::FEntity DesiredWorldParent = InstanceRoot;
            if (PrefabParent != ECS::NullEntity)
            {
                if (const SPrefabComponent* ParentTag = Registry.TryGet<ECS::Read<SPrefabComponent>>(PrefabParent))
                {
                    auto ParentIt = InstanceByStableID.Find(ParentTag->StableID);
                    if (ParentIt != nullptr)
                    {
                        DesiredWorldParent = (*ParentIt);
                    }
                }
            }

            const ECS::FEntity CurrentParent = WorldRegistry.GetHierarchy().GetParent(WorldE);
            // ReparentEntity requires a transform on both sides, so a transform-less node would crash the refresh.
            if (CurrentParent != DesiredWorldParent
                && WorldRegistry.IsValid(DesiredWorldParent)
                && WorldRegistry.HasAll<STransformComponent>(WorldE)
                && WorldRegistry.HasAll<STransformComponent>(DesiredWorldParent))
            {
                // A node following the prefab keeps its authored local, and only one the instance moved keeps its placement.
                const bool bFollowsPrefab = Spawned.Contains(WorldE) || Followers.Contains(WorldE);
                Moves.Emplace(WorldE, DesiredWorldParent, !bFollowsPrefab);
            }
        }

        // Every mover lifts to the placed root before any lands, since a swap applied one move at a time passes through a cycle.
        for (const FInstanceMove& Move : Moves)
        {
            if (WorldRegistry.GetHierarchy().GetParent(Move.Entity) != InstanceRoot)
            {
                ECS::Utils::ReparentEntity(WorldRegistry, Move.Entity, InstanceRoot, Move.bPreserveWorld);
            }
        }
        for (const FInstanceMove& Move : Moves)
        {
            if (Move.Parent != InstanceRoot)
            {
                ECS::Utils::ReparentEntity(WorldRegistry, Move.Entity, Move.Parent, Move.bPreserveWorld);
            }
        }

        WorldRegistry.Get<SPrefabInstanceComponent>(InstanceRoot).AppliedRevision = Revision;

        // A node the prefab gained belongs to the streamed level its placement came in with, to unload and save with it.
        if (World != nullptr && !Spawned.IsEmpty() && WorldRegistry.HasAll<SStreamedEntityComponent>(InstanceRoot))
        {
            if (CLevelStreamingSubsystem* Streaming = World->GetLevelStreaming())
            {
                TVector<ECS::FEntity> NewNodes;
                NewNodes.Reserve(Spawned.Num());
                for (ECS::FEntity Node : Spawned)
                {
                    NewNodes.Add(Node);
                }
                Streaming->AdoptPrefabNodes(InstanceRoot, NewNodes);
            }
        }
    }

    void CPrefab::RefreshStaleInstances(CWorld* World)
    {
        RefreshInstancesInWorld(World, /*bOnlyStale*/ true);
    }

    void CPrefab::RefreshAllInstancesInWorld(CWorld* World)
    {
        if (World != nullptr)
        {
            // InitializeWorld culls the pending set pre-swap, but other paths reach this without that step.
            CullOrphanedInstances(World->GetEntityRegistry());
        }
        RefreshInstancesInWorld(World, /*bOnlyStale*/ false);
    }

    void CPrefab::RefreshInstancesInWorld(CWorld* World, bool bOnlyStale)
    {
        if (World == nullptr)
        {
            return;
        }

        // Gathered first, since a refresh adds and destroys instance entities.
        ECS::FRegistry& WorldRegistry = World->GetEntityRegistry();
        TVector<ECS::FEntity> Roots;
        WorldRegistry.View<SPrefabInstanceComponent>().ForEach([&](ECS::FEntity E, const SPrefabInstanceComponent& Inst)
        {
            const CPrefab* Source = Inst.SourcePrefab.Get();
            if (Inst.bIsRoot && Source != nullptr && (!bOnlyStale || Inst.AppliedRevision != Source->GetRevision()))
            {
                Roots.Add(E);
            }
        });

        for (ECS::FEntity Root : Roots)
        {
            if (const SPrefabInstanceComponent* Inst = WorldRegistry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Root); Inst != nullptr && Inst->SourcePrefab != nullptr)
            {
                Inst->SourcePrefab->RefreshInstance(World, Root);
            }
        }
    }

    void CPrefab::RefreshInstancesInLoadedWorlds()
    {
        if (Global::GWorldManager == nullptr)
        {
            return;
        }

        // A world with no copy of it does no work, and an open prefab nesting this one counts as a world holding a copy.
        for (const TUniquePtr<FWorldContext>& Context : Global::GWorldManager->GetContexts())
        {
            CWorld* World = Context ? Context->World.Get() : nullptr;
            if (World == nullptr)
            {
                continue;
            }

            ECS::FRegistry& WorldRegistry = World->GetEntityRegistry();

            TVector<ECS::FEntity> Roots;
            WorldRegistry.View<SPrefabInstanceComponent>().ForEach([&](ECS::FEntity E, const SPrefabInstanceComponent& Inst)
            {
                if (Inst.bIsRoot && Inst.SourcePrefab.Get() == this)
                {
                    Roots.Add(E);
                }
            });

            if (Roots.IsEmpty())
            {
                continue;
            }

            if (GLoadedWorldRefreshHook)
            {
                GLoadedWorldRefreshHook(World, true);
            }
            for (ECS::FEntity Root : Roots)
            {
                RefreshInstance(World, Root);
            }
            if (GLoadedWorldRefreshHook)
            {
                GLoadedWorldRefreshHook(World, false);
            }
        }
    }

    void CPrefab::SetLoadedWorldRefreshHook(TFunction<void(CWorld*, bool)> Hook)
    {
        GLoadedWorldRefreshHook = Move(Hook);
    }

    void CPrefab::CullOrphanedInstances(ECS::FRegistry& Registry)
    {
        // SourcePrefab resolves to null or to a marked-destroy zombie, and either way the entity is garbage.
        TVector<ECS::FEntity> Orphans;
        Registry.View<SPrefabInstanceComponent>().ForEach([&](ECS::FEntity E, const SPrefabInstanceComponent& Inst)
        {
            CPrefab* Src = Inst.SourcePrefab.Get();
            if (Src == nullptr || Src->HasAnyFlag(OF_MarkedDestroy))
            {
                Orphans.Add(E);
            }
        });
        for (ECS::FEntity E : Orphans)
        {
            if (Registry.IsValid(E))
            {
                ECS::Utils::DestroyEntityHierarchy(Registry, E);
            }
        }
    }

    void CPrefab::DestroyAllInstancesInLoadedWorlds()
    {
        if (Global::GWorldManager == nullptr)
        {
            return;
        }

        for (const TUniquePtr<FWorldContext>& Context : Global::GWorldManager->GetContexts())
        {
            CWorld* World = Context ? Context->World.Get() : nullptr;
            if (World == nullptr)
            {
                continue;
            }

            ECS::FRegistry& WorldRegistry = World->GetEntityRegistry();

            // A detached subtree has no instance component, so it is not matched and survives.
            TVector<ECS::FEntity> Matching;
            WorldRegistry.View<SPrefabInstanceComponent>().ForEach([&](ECS::FEntity E, const SPrefabInstanceComponent& Inst)
            {
                if (Inst.SourcePrefab.Get() == this)
                {
                    Matching.Add(E);
                }
            });

            // Entries destroyed by an earlier iteration are skipped by the validity check, so no link dangles.
            for (ECS::FEntity E : Matching)
            {
                if (WorldRegistry.IsValid(E))
                {
                    ECS::Utils::DestroyEntityHierarchy(WorldRegistry, E);
                }
            }
        }
    }

    bool CPrefab::DetachInstance(CWorld* World, ECS::FEntity InstanceRoot)
    {
        if (World == nullptr)
        {
            return false;
        }

        ECS::FRegistry& WorldRegistry = World->GetEntityRegistry();
        if (!WorldRegistry.IsValid(InstanceRoot))
        {
            return false;
        }

        const SPrefabInstanceComponent* RootInstance = WorldRegistry.TryGet<ECS::Read<SPrefabInstanceComponent>>(InstanceRoot);
        if (RootInstance == nullptr || !RootInstance->bIsRoot)
        {
            return false;
        }

        // Matched on the source, so another prefab's instance parented under this one stays linked to its own.
        CPrefab* const Source = RootInstance->SourcePrefab.Get();

        THashMap<ECS::FEntity, FName> Nodes;
        Nodes[InstanceRoot] = RootInstance->StableID;
        ForEachOwnInstanceNode(WorldRegistry, InstanceRoot, [&](ECS::FEntity Desc)
        {
            const SPrefabInstanceComponent* Inst = WorldRegistry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Desc);
            if (Inst != nullptr && Inst->SourcePrefab.Get() == Source)
            {
                Nodes[Desc] = Inst->StableID;
            }
        });

        // Only the outermost link goes, so a prefab nested in it becomes a placed copy of its own.
        const auto Links = Source != nullptr ? GatherNestedLinks(*Source) : THashMap<FName, SPrefabInstanceComponent>();
        for (ECS::FEntity Root : LinkToNestedPrefabs(WorldRegistry, Nodes, Links))
        {
            RebuildInstanceOverrides(WorldRegistry, Root);
        }
        return true;
    }

    void CPrefab::CaptureFromWorld(CWorld* SourceWorld, ECS::FEntity RootEntity, bool bAdoptSourceAsInstance)
    {
        if (SourceWorld == nullptr)
        {
            return;
        }

        ECS::FRegistry& WorldRegistry = SourceWorld->GetEntityRegistry();
        if (!WorldRegistry.IsValid(RootEntity))
        {
            return;
        }

        TVector<ECS::FEntity> EntitiesToCapture;
        EntitiesToCapture.Reserve(16);
        EntitiesToCapture.Add(RootEntity);
        ECS::Utils::ForEachOwnedDescendant(WorldRegistry, RootEntity, [&](ECS::FEntity E)
        {
            if (!ECS::Utils::IsMarkedTransient(WorldRegistry, E))
            {
                EntitiesToCapture.Add(E);
            }
        });

        // Placed instances key their root by this, so an untagged source must not mint a new one for it.
        FName PreviousRootID;
        FName PreviousRootName;
        Registry.View<SPrefabComponent>().ForEach([&](ECS::FEntity PrefabE, const SPrefabComponent& PrefabComp)
        {
            if (Registry.GetHierarchy().GetParent(PrefabE) == ECS::NullEntity && PreviousRootID.IsNone())
            {
                PreviousRootID = PrefabComp.StableID;
                const SNameComponent* Name = Registry.TryGet<ECS::Read<SNameComponent>>(PrefabE);
                PreviousRootName = Name != nullptr ? Name->Name : FName();
            }
        });

        const SPrefabInstanceComponent* RootInst = WorldRegistry.TryGet<ECS::Read<SPrefabInstanceComponent>>(RootEntity);
        const TStrongObjectPtr<CPrefab> PlacedFrom = RootInst != nullptr && RootInst->bIsRoot ? RootInst->SourcePrefab : nullptr;

        // Its nodes all name the prefab they were placed from, which alone knows what those are linked to in turn.
        THashMap<ECS::FEntity, FName> PlacedIDs;
        THashMap<FName, SPrefabInstanceComponent> NestedLinks;
        if (PlacedFrom)
        {
            NestedLinks = GatherNestedLinks(*PlacedFrom);
            PlacedIDs[RootEntity] = RootInst->StableID;
            ForEachOwnInstanceNode(WorldRegistry, RootEntity, [&](ECS::FEntity E)
            {
                if (const SPrefabInstanceComponent* Inst = WorldRegistry.TryGet<ECS::Read<SPrefabInstanceComponent>>(E); Inst != nullptr && Inst->SourcePrefab == PlacedFrom)
                {
                    PlacedIDs[E] = Inst->StableID;
                }
            });
        }

        MarkRegistryChanged();
        ++OutsideChangeCount;
        Registry = ECS::FRegistry{};
        THashMap<ECS::FEntity, ECS::FEntity> Map;
        ECS::Utils::CopyEntities(WorldRegistry, Registry, Map, &EntitiesToCapture);
        const ECS::FEntity CapturedRoot = Map[RootEntity];

        THashMap<ECS::FEntity, FName> CapturedNodes;
        for (const auto& [SrcE, NodeID] : PlacedIDs)
        {
            if (auto It = Map.Find(SrcE); It != nullptr)
            {
                CapturedNodes[*It] = NodeID;
            }
        }
        const TVector<ECS::FEntity> RelinkedCopies = LinkToNestedPrefabs(Registry, CapturedNodes, NestedLinks);

        // Only this prefab's own placed nodes keep their ids, or a new variant's parent's.
        if (PlacedFrom.Get() != this && PlacedFrom != ParentPrefab)
        {
            PlacedIDs.Reset();
        }

        // A placed copy is named and put where its level wants it, neither of which is the prefab's.
        if (PlacedFrom.Get() == this && !PreviousRootName.IsNone())
        {
            Registry.GetOrEmplace<SNameComponent>(CapturedRoot).Name = PreviousRootName;
        }
        if (STransformComponent* RootTransform = Registry.TryGet<STransformComponent>(CapturedRoot))
        {
            RootTransform->SetTransform(FTransform());
        }

        // Reuses an existing instance tag when present, so RefreshInstance can match placed counterparts.
        THashSet<FName> UsedIDs;
        for (ECS::FEntity SrcE : EntitiesToCapture)
        {
            auto It = Map.Find(SrcE);
            if (It == nullptr)
            {
                continue;
            }

            FName StableID;
            if (auto Placed = PlacedIDs.Find(SrcE); Placed != nullptr)
            {
                StableID = (*Placed);
            }
            if (StableID.IsNone() && SrcE == RootEntity)
            {
                StableID = PreviousRootID;
            }
            if (StableID.IsNone() || !UsedIDs.TryAdd(StableID))
            {
                StableID = ECS::Utils::NewStableID();
                UsedIDs.Add(StableID);
            }
            Registry.EmplaceOrReplace<SPrefabComponent>(*It).StableID = StableID;
        }

        SettleNestedCopies(Registry);
        for (ECS::FEntity Copy : RelinkedCopies)
        {
            RebuildInstanceOverrides(Registry, Copy);
        }

        // An untagged source node would read as missing to the next refresh, which spawns a duplicate beside it.
        if (bAdoptSourceAsInstance)
        {
            for (const auto& [SrcE, CapturedE] : Map)
            {
                TagInstanceNode(WorldRegistry, SrcE, *this, Registry.Get<SPrefabComponent>(CapturedE).StableID, SrcE == RootEntity,
                    WorldRegistry.TryGet<ECS::Read<STransformComponent>>(SrcE));

                // The source now is the prefab, so leaves it had overridden are no longer divergent, nested placements included.
                WorldRegistry.Remove<SPrefabOverrideComponent>(SrcE);
            }
        }

        MarkPackageDirty();
    }

    namespace
    {
        THashMap<FName, ECS::FEntity> IndexByStableID(ECS::FRegistry& Registry)
        {
            THashMap<FName, ECS::FEntity> Out;
            Registry.View<SPrefabComponent>().ForEach([&](ECS::FEntity E, const SPrefabComponent& Comp)
            {
                if (!Comp.StableID.IsNone())
                {
                    Out.FindOrAdd(Comp.StableID, E);
                }
            });
            return Out;
        }

        FName StableIDOf(ECS::FRegistry& Registry, ECS::FEntity E)
        {
            const SPrefabComponent* Comp = Registry.IsValid(E) ? Registry.TryGet<ECS::Read<SPrefabComponent>>(E) : nullptr;
            return Comp != nullptr ? Comp->StableID : FName();
        }

        FName ParentStableIDOf(ECS::FRegistry& Registry, ECS::FEntity E)
        {
            const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(E);
            return Parent != ECS::NullEntity ? StableIDOf(Registry, Parent) : FName();
        }

        CStruct* StructOfStorage(const ECS::FSparseSet& Storage)
        {
            return FindComponentStructByTypeId(Storage.GetTypeInfo().TypeID);
        }

        // The delta records ids by node and a nested copy's link comes from whoever nested it, so neither is diffed as component data.
        // A derived component follows the components it is computed from, so a delta never strips or carries it on its own.
        bool IsStructuralStorage(uint32 ID)
        {
            return ID == ECS::GetComponentTypeID<SPrefabComponent>() || CPrefab::IsInstanceTrackingComponent(ID)
                || ECS::FComponentTypeRegistry::Get().GetInfo((ECS::FComponentTypeID)ID).bDerived;
        }

        void RemapAllHandles(ECS::FRegistry& Registry, const THashMap<ECS::FEntity, ECS::FEntity>& Map)
        {
            Registry.ForEachEntity([&](ECS::FEntity E)
            {
                ECS::Utils::RemapEntityReferences(Registry, E, Map, /*bClearUnmapped*/ false);
            });
        }

        // A key mapped to null has no counterpart, and inverting it would turn every null handle into that key.
        THashMap<ECS::FEntity, ECS::FEntity> InvertEntityMap(const THashMap<ECS::FEntity, ECS::FEntity>& Map)
        {
            THashMap<ECS::FEntity, ECS::FEntity> Out;
            for (const auto& [Key, Value] : Map)
            {
                if (Value != ECS::NullEntity)
                {
                    Out[Value] = Key;
                }
            }
            return Out;
        }

        // CopyEntities nulls a handle whose target sits outside the copied set, so the targets join it.
        void AppendReferencedEntities(ECS::FRegistry& Registry, TVector<ECS::FEntity>& Entities)
        {
            THashSet<ECS::FEntity> Present;
            Present.Reserve(Entities.Num());
            for (ECS::FEntity E : Entities)
            {
                Present.Add(E);
            }

            // Only the entities the caller supplied are walked, so an anchor cannot drag in a further one.
            TVector<ECS::FEntity> Referenced;
            const int32 OriginalCount = Entities.Num();
            for (int32 i = 0; i < OriginalCount; ++i)
            {
                Referenced.Reset();
                ECS::Utils::CollectEntityReferences(Registry, Entities[i], Referenced);
                for (ECS::FEntity Target : Referenced)
                {
                    if (Registry.IsValid(Target) && Present.TryAdd(Target))
                    {
                        Entities.Add(Target);
                    }
                }
            }
        }
    }

    TFunction<bool(ECS::FEntity, uint32)> CPrefab::FindComponentsRestoredOnLoad(ECS::FRegistry& Registry)
    {
        struct FPlacedNode
        {
            const ECS::FRegistry* Prefab = nullptr;
            ECS::FEntity          PrefabEntity;
            bool                  bIsRoot = false;

            // What this copy changed or added on the node, which only the level knows.
            TVector<FName>        Own;
        };

        THashMap<const CPrefab*, THashMap<FName, ECS::FEntity>> NodesOf;
        THashMap<ECS::FEntity, FPlacedNode> Placed;
        ForEachNestedCopy(Registry, [&](ECS::FEntity Root, const SPrefabInstanceComponent& RootInstance)
        {
            // A refresh leaves the copies of a prefab that failed to resolve as they are, so those keep everything.
            const CPrefab* Source = RootInstance.SourcePrefab.Get();
            if (Source == nullptr || Source->bVariantResolveFailed || Source->Registry.NumEntities() == 0)
            {
                return;
            }

            THashMap<FName, ECS::FEntity>& Nodes = NodesOf[Source];
            if (Nodes.IsEmpty())
            {
                Source->Registry.FindView<ECS::Read<SPrefabComponent>>().ForEach([&](ECS::FEntity Node, const SPrefabComponent& Identity)
                {
                    Nodes[Identity.StableID] = Node;
                });
            }

            const SPrefabOverrideComponent* Ledger = Registry.TryGet<ECS::Read<SPrefabOverrideComponent>>(Root);
            auto Add = [&](ECS::FEntity Entity)
            {
                const SPrefabInstanceComponent* Instance = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
                const ECS::FEntity* Node = Instance != nullptr && Instance->SourcePrefab.Get() == Source ? Nodes.Find(Instance->StableID) : nullptr;
                if (Node == nullptr)
                {
                    return;
                }
                FPlacedNode& Copy = Placed[Entity];
                Copy.Prefab = &Source->Registry;
                Copy.PrefabEntity = *Node;
                Copy.bIsRoot = Entity == Root;
                auto Keep = [&](const auto& Records)
                {
                    for (const auto& Record : Records)
                    {
                        if (Record.EntityStableID == Instance->StableID)
                        {
                            Copy.Own.Add(Record.ComponentType);
                        }
                    }
                };
                if (Ledger != nullptr)
                {
                    Keep(Ledger->PropertyOverrides);
                    Keep(Ledger->AddedComponents);
                }
            };
            Add(Root);
            ForEachOwnInstanceNode(Registry, Root, Add);
        });
        if (Placed.IsEmpty())
        {
            return {};
        }

        return [Placed = Move(Placed)](ECS::FEntity Entity, uint32 TypeID)
        {
            const FPlacedNode* Node = Placed.Find(Entity);
            if (Node == nullptr || ECS::Utils::IsEntityLocalComponent(TypeID) || IsRuntimeOnlyComponent(TypeID)
                || TypeID == ECS::GetComponentTypeID<STransformComponent>() || TypeID == ECS::GetComponentTypeID<STagComponent>()
                || (Node->bIsRoot && TypeID == ECS::GetComponentTypeID<SNameComponent>()))
            {
                return false;
            }
            const ECS::FSparseSet* Authored = Node->Prefab->FindStorage(TypeID);
            const CStruct* Type = Authored != nullptr && Authored->Contains(Node->PrefabEntity) ? StructOfStorage(*Authored) : nullptr;
            return Type != nullptr && !Algo::Contains(Node->Own, Type->GetName());
        };
    }

    TVector<CPrefab*> CPrefab::GatherSources() const
    {
        TVector<CPrefab*> Sources;
        auto Add = [&](CPrefab* Source)
        {
            if (Source != nullptr && !Algo::Contains(Sources, Source))
            {
                Sources.Add(Source);
            }
        };
        Add(ParentPrefab.Get());

        // Before it resolves, what a variant nests is only in its delta.
        for (const ECS::FRegistry* Held : { &Registry, &VariantDelta })
        {
            ForEachNestedCopy(*Held, [&](ECS::FEntity, const SPrefabInstanceComponent& Copy) { Add(Copy.SourcePrefab.Get()); });
        }
        return Sources;
    }

    bool CPrefab::DependsOn(const CPrefab* Candidate) const
    {
        THashSet<const CPrefab*> Seen;
        TVector<const CPrefab*> Pending;
        Seen.Add(this);
        Pending.Add(this);
        while (!Pending.IsEmpty())
        {
            const CPrefab* Current = Pending.Last();
            Pending.Pop();
            if (Current == Candidate)
            {
                return true;
            }
            for (const CPrefab* Source : Current->GatherSources())
            {
                if (Seen.TryAdd(Source))
                {
                    Pending.Add(Source);
                }
            }
        }
        return false;
    }

    TVector<CPrefab*> CPrefab::FindDirectDependents() const
    {
        TVector<CPrefab*> Out;
        for (TObjectIterator<CPrefab> It; It; ++It)
        {
            CPrefab* Candidate = *It;
            if (Candidate != this && Algo::Contains(Candidate->GatherSources(), this))
            {
                Out.Add(Candidate);
            }
        }
        return Out;
    }

    TVector<CPrefab*> CPrefab::FindAllDependents() const
    {
        // A walk leaves each prefab after everything built from it, so the order it finishes in is read backwards.
        TVector<CPrefab*> Finished;
        THashSet<const CPrefab*> Seen;
        Seen.Add(this);
        auto Visit = [&](this auto const& Self, const CPrefab* Prefab) -> void
        {
            for (CPrefab* Dependent : Prefab->FindDirectDependents())
            {
                if (Seen.TryAdd(Dependent))
                {
                    Self(Dependent);
                    Finished.Add(Dependent);
                }
            }
        };
        Visit(this);
        Algo::Reverse(Finished);
        return Finished;
    }

    void CPrefab::SettleNestedCopies(ECS::FRegistry& Scope) const
    {
        TVector<ECS::FEntity> Tagged;
        TVector<ECS::FEntity> Roots;
        Scope.View<SPrefabInstanceComponent>().ForEach([&](ECS::FEntity Entity, const SPrefabInstanceComponent& Instance)
        {
            Tagged.Add(Entity);
            if (Instance.bIsRoot)
            {
                Roots.Add(Entity);
            }
        });

        THashSet<ECS::FEntity> Linked;
        for (ECS::FEntity Root : Roots)
        {
            const SPrefabInstanceComponent& Copy = Scope.Get<SPrefabInstanceComponent>(Root);
            const CPrefab* Source = Copy.SourcePrefab.Get();
            const SPrefabComponent* Outer = Scope.TryGet<SPrefabComponent>(Root);

            // The prefab's own root cannot be a copy of another, which is what a variant is for.
            if (Source == nullptr || Outer == nullptr || Scope.GetHierarchy().GetParent(Root) == ECS::NullEntity || Source->DependsOn(this))
            {
                continue;
            }

            const FName CopyID = Outer->StableID;
            THashSet<FName> Taken;
            Taken.Add(Copy.StableID);
            Linked.Add(Root);
            ForEachOwnInstanceNode(Scope, Root, [&](ECS::FEntity Entity)
            {
                const SPrefabInstanceComponent* Node = Scope.TryGet<SPrefabInstanceComponent>(Entity);
                if (Node != nullptr && Node->SourcePrefab.Get() == Source && Taken.TryAdd(Node->StableID))
                {
                    Scope.GetOrEmplace<SPrefabComponent>(Entity).StableID = NestedNodeID(CopyID, Node->StableID);
                    Linked.Add(Entity);
                }
            });
        }

        for (ECS::FEntity Entity : Tagged)
        {
            if (!Linked.Contains(Entity))
            {
                Scope.Remove<SPrefabInstanceComponent>(Entity);
                Scope.Remove<SPrefabOverrideComponent>(Entity);
            }
        }
    }

    void CPrefab::ClearVariantDelta()
    {
        VariantDelta = ECS::FRegistry{};
        VariantOverriddenProperties.Reset();
        VariantAddedComponents.Reset();
        VariantRemovedComponents.Reset();
        VariantStructuralNodes.Reset();
        VariantRemovedEntities.Reset();
    }

    void CPrefab::Resolve()
    {
        THashSet<const CPrefab*> Visited;
        ResolveOnce(Visited, /*bForce*/ true);
    }

    void CPrefab::ResolveOnce(THashSet<const CPrefab*>& Visited, bool bForce)
    {
        if ((bResolved && !bForce) || !Visited.TryAdd(this))
        {
            return;
        }
        for (CPrefab* Source : GatherSources())
        {
            Source->ResolveOnce(Visited, bForce);
        }
        ResolveFromSources();
    }

    void CPrefab::ResolveFromSources()
    {
        bResolved = true;
        if (CPrefab* Parent = ParentPrefab.Get())
        {
            if (Parent->DependsOn(this))
            {
                LOG_ERROR("Prefab '{}' would parent onto its own descendant; leaving it unresolved.", *GetName());
                bVariantResolveFailed = true;
                return;
            }

            // Resolving onto a parent that is itself empty would read as the variant having deleted everything.
            if (Parent->IsUnresolvedVariant())
            {
                LOG_ERROR("Prefab '{}' cannot resolve because its parent '{}' did not; leaving it unresolved.",
                    *GetName(), *Parent->GetName());
                bVariantResolveFailed = true;
                return;
            }

            bVariantResolveFailed = false;

            MarkRegistryChanged();
            ++OutsideChangeCount;

            Registry = ECS::FRegistry{};
            THashMap<ECS::FEntity, ECS::FEntity> Map;
            ECS::Utils::CopyEntities(Parent->Registry, Registry, Map);

            ApplyVariantDelta();
        }
        RefreshNestedCopies();
    }

    void CPrefab::RefreshNestedCopies()
    {
        TVector<ECS::FEntity> Copies;
        int32 Missing = 0;
        ForEachNestedCopy(Registry, [&](ECS::FEntity Entity, const SPrefabInstanceComponent& Copy)
        {
            Copies.Add(Entity);
            Missing += Copy.SourcePrefab.Get() == nullptr || Copy.SourcePrefab->DependsOn(this) ? 1 : 0;
        });
        if (Copies.IsEmpty())
        {
            return;
        }
        if (Missing > 0)
        {
            LOG_WARN("Prefab '{}' nests {} copies of a prefab that is missing or built from it, so their entities are its own now.", *GetName(), Missing);
            SettleNestedCopies(Registry);
        }

        MarkRegistryChanged();
        for (ECS::FEntity Copy : Copies)
        {
            const SPrefabInstanceComponent* Link = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Copy);
            const TStrongObjectPtr<CPrefab> Source = Link != nullptr ? Link->SourcePrefab : nullptr;
            if (!Source)
            {
                continue;
            }

            // An inherited copy came through the parent up to date, and what this variant changed on it is known only to the delta.
            const FName NodeID = StableIDOf(Registry, Copy);
            const bool bInherited = IsVariant() && !Algo::AnyOf(VariantStructuralNodes, [&](const SPrefabVariantNode& Node) { return Node.bAdded && Node.StableID == NodeID; });
            if (bInherited)
            {
                RebuildInstanceOverrides(Registry, Copy);
            }
            else
            {
                Source->RefreshCopy(Registry, nullptr, Copy);
            }
        }
    }

    void CPrefab::ApplyVariantDelta()
    {
        ECS::FEntity Root = ECS::NullEntity;
        Registry.View<SPrefabComponent>().ForEach([&](ECS::FEntity Entity, const SPrefabComponent&)
        {
            const bool bTopLevel = Registry.GetHierarchy().GetParent(Entity) == ECS::NullEntity && Registry.HasAll<STransformComponent>(Entity);
            Root = Root == ECS::NullEntity && bTopLevel ? Entity : Root;
        });

        THashMap<FName, ECS::FEntity> Resolved = IndexByStableID(Registry);

        // What the parent holds beneath a removed node goes with it, except a node this variant keeps somewhere else.
        THashSet<FName> KeptNodes;
        for (const SPrefabVariantNode& Node : VariantStructuralNodes)
        {
            if (!Node.bAdded)
            {
                KeptNodes.Add(Node.StableID);
            }
        }
        for (const FName& DeadID : VariantRemovedEntities)
        {
            auto It = Resolved.Find(DeadID);
            if (It == nullptr || !Registry.IsValid(*It))
            {
                continue;
            }

            const ECS::FEntity Dead = *It;
            TVector<ECS::FEntity> Survivors;
            Registry.GetHierarchy().ForEachDescendant(Dead, [&](ECS::FEntity Desc)
            {
                if (KeptNodes.Contains(StableIDOf(Registry, Desc)))
                {
                    Survivors.Add(Desc);
                }
            });
            // A prefab registry is never propagated, so its world matrices are stale and only locals can be trusted.
            for (ECS::FEntity S : Survivors)
            {
                if (Registry.HasAll<STransformComponent>(S))
                {
                    ECS::Utils::ReparentEntity(Registry, S, ECS::NullEntity, false);
                }
            }

            ECS::Utils::DestroyEntityHierarchy(Registry, Dead);
            Resolved.Remove(DeadID);
        }

        // An entity with no counterpart is one the variant adds, and the rest carry only its divergences.
        THashMap<FName, THashSet<FName>> RemovedByNode;
        for (const SPrefabComponentRef& Ref : VariantRemovedComponents)
        {
            RemovedByNode[Ref.EntityStableID].Add(Ref.ComponentType);
        }

        THashMap<FName, THashMap<FName, THashSet<FName>>> OverridesByNode;
        for (const SPrefabPropertyOverride& Override : VariantOverriddenProperties)
        {
            OverridesByNode[Override.EntityStableID][Override.ComponentType].Add(Override.PropertyPath);
        }

        THashSet<FName> AddedNodes;
        for (const SPrefabVariantNode& Node : VariantStructuralNodes)
        {
            if (Node.bAdded)
            {
                AddedNodes.Add(Node.StableID);
            }
        }

        // Added entities first, so a later reparent can address them.
        THashMap<ECS::FEntity, ECS::FEntity> DeltaToResolved;
        VariantDelta.View<SPrefabComponent>().ForEach([&](ECS::FEntity DeltaE, const SPrefabComponent& Comp)
        {
            if (Comp.StableID.IsNone())
            {
                return;
            }

            auto It = Resolved.Find(Comp.StableID);
            if (It != nullptr)
            {
                DeltaToResolved[DeltaE] = (*It);
                return;
            }

            // The parent deleted a node this variant only overrode, so its overrides have nothing left to land on.
            if (!AddedNodes.Contains(Comp.StableID))
            {
                DeltaToResolved[DeltaE] = ECS::NullEntity;
                return;
            }

            const ECS::FEntity NewE = Registry.Create();
            Registry.Emplace<SPrefabComponent>(NewE).StableID = Comp.StableID;
            Resolved[Comp.StableID] = NewE;
            DeltaToResolved[DeltaE] = NewE;
        });

        // A delta id means nothing in the resolved registry, which recycles the same small integers.
        RemapAllHandles(VariantDelta, DeltaToResolved);

        // A component absent from the resolved data is emplaced wholesale, otherwise only its leaves land.
        VariantDelta.View<SPrefabComponent>().ForEach([&](ECS::FEntity DeltaE, const SPrefabComponent& Comp)
        {
            auto DestIt = DeltaToResolved.Find(DeltaE);
            if (DestIt == nullptr || !Registry.IsValid(*DestIt))
            {
                return;
            }

            const ECS::FEntity DestE = (*DestIt);
            const THashMap<FName, THashSet<FName>>* NodeOverrides = nullptr;
            if (auto OIt = OverridesByNode.Find(Comp.StableID); OIt != nullptr)
            {
                NodeOverrides = &(*OIt);
            }

            for (Lumina::ECS::FSparseSet* DeltaStoragePtr : VariantDelta.GetActiveStorages())
            {
                const Lumina::ECS::FComponentTypeID ID = DeltaStoragePtr->GetTypeInfo().TypeID;
                Lumina::ECS::FSparseSet& DeltaStorage = *DeltaStoragePtr;
                const bool bOwnNestedLink = IsInstanceTrackingComponent(ID) && AddedNodes.Contains(Comp.StableID);
                if (!bOwnNestedLink && (IsStructuralStorage(ID) || ECS::Utils::IsEntityLocalComponent(ID))) continue;
                if (!DeltaStorage.Contains(DeltaE)) continue;

                CStruct* CompStruct = StructOfStorage(DeltaStorage);
                if (CompStruct == nullptr) continue;

                const FComponentOps* Ops = CompStruct->GetComponentOps();
                void* SrcPtr = DeltaStorage.GetRaw(DeltaE);

                void* DstPtr = nullptr;
                if (auto* DestStorage = Registry.FindStorage(ID); DestStorage != nullptr && DestStorage->Contains(DestE))
                {
                    DstPtr = DestStorage->GetRaw(DestE);
                }

                const THashSet<FName>* Leaves = nullptr;
                if (NodeOverrides != nullptr && CompStruct != nullptr)
                {
                    if (auto LIt = NodeOverrides->Find(CompStruct->GetName()); LIt != nullptr)
                    {
                        Leaves = &(*LIt);
                    }
                }

                // Otherwise write just the leaves the variant authors.
                if (DstPtr == nullptr || Leaves == nullptr || CompStruct == nullptr)
                {
                    Ops->EmplaceCopy(Registry, DestE, SrcPtr);
                }
                // A variant captured before scripts were diffed per field recorded the whole component, and resolves as it always did.
                else if (CompStruct == SEntityScriptComponent::StaticStruct() && !Leaves->Contains(PrefabOverride::WholeValuePath()))
                {
                    ApplyOverriddenScriptLeaves(*static_cast<SEntityScriptComponent*>(DstPtr), *static_cast<const SEntityScriptComponent*>(SrcPtr), *Leaves);
                }
                else
                {
                    PrefabOverride::ApplyOverriddenLeaves(CompStruct, DstPtr, SrcPtr, *Leaves);
                }
            }
        });

        // The delta is the persisted authority, and the next resolve builds a registry with different ids.
        RemapAllHandles(VariantDelta, InvertEntityMap(DeltaToResolved));

        // Components the variant deletes from an inherited node.
        for (auto& [NodeID, CompNames] : RemovedByNode)
        {
            auto It = Resolved.Find(NodeID);
            if (It == nullptr || !Registry.IsValid(*It))
            {
                continue;
            }

            TVector<uint32> ToRemove;
            for (Lumina::ECS::FSparseSet* StoragePtr : Registry.GetActiveStorages())
            {
                const Lumina::ECS::FComponentTypeID ID = StoragePtr->GetTypeInfo().TypeID;
                Lumina::ECS::FSparseSet& Storage = *StoragePtr;
                if (IsStructuralStorage(ID) || !Storage.Contains(*It)) continue;

                CStruct* CompStruct = StructOfStorage(Storage);
                if (CompStruct != nullptr && CompNames.Contains(CompStruct->GetName()))
                {
                    ToRemove.Add(ID);
                }
            }

            for (uint32 ID : ToRemove)
            {
                if (auto* Storage = Registry.FindStorage(ID))
                {
                    Storage->RemoveEntity(*It);
                }
            }
        }

        // Parentage last, since every node the delta addresses now exists.
        TVector<TPair<ECS::FEntity, ECS::FEntity>> Moves;
        for (const SPrefabVariantNode& Node : VariantStructuralNodes)
        {
            auto ChildIt = Resolved.Find(Node.StableID);
            if (ChildIt == nullptr || !Registry.IsValid(*ChildIt))
            {
                continue;
            }

            // ReparentEntity reads the child's transform, and an added node may not have carried one.
            if (!Registry.HasAll<STransformComponent>(*ChildIt))
            {
                Registry.Emplace<STransformComponent>(*ChildIt);
            }

            ECS::FEntity NewParent = ECS::NullEntity;
            if (!Node.ParentStableID.IsNone())
            {
                // A node whose own place is gone goes under the root, where placing the prefab would put it as well.
                auto ParentIt = Resolved.Find(Node.ParentStableID);
                NewParent = ParentIt != nullptr && Registry.IsValid(*ParentIt) ? *ParentIt : Root;
                if (!Registry.IsValid(NewParent) || NewParent == *ChildIt)
                {
                    continue;
                }
            }
            Moves.Add({ (*ChildIt), NewParent });
        }

        // Every mover lifts out before any lands, since a swap applied one move at a time passes through a cycle.
        for (const auto& [Child, NewParent] : Moves)
        {
            ECS::Utils::ReparentEntity(Registry, Child, ECS::NullEntity, false);
        }
        for (const auto& [Child, NewParent] : Moves)
        {
            if (NewParent == ECS::NullEntity)
            {
                continue;
            }
            // The parent prefab can since have nested the new parent beneath this node, which no order resolves.
            if (Registry.GetHierarchy().IsDescendantOf(NewParent, Child))
            {
                LOG_WARN("Prefab '{}' moves '{}' under '{}', which its parent prefab now nests beneath it; leaving it at the root.",
                    *GetName(), *StableIDOf(Registry, Child), *StableIDOf(Registry, NewParent));
                continue;
            }
            ECS::Utils::ReparentEntity(Registry, Child, NewParent, false);
        }
    }

    void CPrefab::CaptureVariantDelta()
    {
        if (!IsVariant())
        {
            return;
        }

        CPrefab* Parent = ParentPrefab.Get();
        Parent->Resolve();

        // Diffing an unresolved side would persist a delta that deletes or re-adds the whole prefab.
        if (bVariantResolveFailed || Parent->IsUnresolvedVariant())
        {
            LOG_ERROR("Prefab '{}' is unresolved against its parent; keeping its stored delta rather than "
                      "overwriting it with a diff of empty data.", *GetName());
            return;
        }

        ClearVariantDelta();
        BumpDataGeneration();

        THashMap<FName, ECS::FEntity> MineByID = IndexByStableID(Registry);

        // The two registries number entities independently, so the parent is diffed through a copy whose handles name this registry's ids.
        ECS::FRegistry ParentView;
        {
            THashMap<ECS::FEntity, ECS::FEntity> ParentToView;
            ECS::Utils::CopyEntities(Parent->Registry, ParentView, ParentToView);

            THashMap<ECS::FEntity, ECS::FEntity> ViewToMine;
            ParentView.View<SPrefabComponent>().ForEach([&](ECS::FEntity ViewE, const SPrefabComponent& Comp)
            {
                auto It = MineByID.Find(Comp.StableID);
                ViewToMine[ViewE] = It != nullptr ? (*It) : ECS::NullEntity;
            });
            ParentView.ForEachEntity([&](ECS::FEntity ViewE)
            {
                ECS::Utils::RemapEntityReferences(ParentView, ViewE, ViewToMine, /*bClearUnmapped*/ true);
            });
        }

        THashMap<FName, ECS::FEntity> ParentByID = IndexByStableID(ParentView);

        // Entities the parent still has and this variant dropped.
        for (auto& [StableID, ParentE] : ParentByID)
        {
            if (!MineByID.Contains(StableID))
            {
                VariantRemovedEntities.Add(StableID);
            }
        }

        // Collected first so the delta registry is built in one copy.
        TVector<ECS::FEntity> DivergedEntities;
        THashMap<FName, THashSet<FName>> KeepComponentsByNode;

        for (auto& [StableID, MineE] : MineByID)
        {
            auto ParentIt = ParentByID.Find(StableID);
            const bool bAdded = ParentIt == nullptr;

            if (bAdded)
            {
                DivergedEntities.Add(MineE);
                VariantStructuralNodes.Emplace(StableID, ParentStableIDOf(Registry, MineE), true);
                continue;
            }

            const ECS::FEntity ParentE = (*ParentIt);

            if (ParentStableIDOf(Registry, MineE) != ParentStableIDOf(ParentView, ParentE))
            {
                VariantStructuralNodes.Emplace(StableID, ParentStableIDOf(Registry, MineE), false);
            }

            bool bNodeDiverged = false;

            // Components this variant carries, added outright or diverged on some leaf.
            for (Lumina::ECS::FSparseSet* MyStoragePtr : Registry.GetActiveStorages())
            {
                const Lumina::ECS::FComponentTypeID ID = MyStoragePtr->GetTypeInfo().TypeID;
                Lumina::ECS::FSparseSet& MyStorage = *MyStoragePtr;
                if (IsStructuralStorage(ID) || ECS::Utils::IsEntityLocalComponent(ID)) continue;
                if (!MyStorage.Contains(MineE)) continue;

                CStruct* CompStruct = StructOfStorage(MyStorage);
                if (CompStruct == nullptr) continue;

                auto* ParentStorage = ParentView.FindStorage(ID);
                const bool bParentHas = ParentStorage != nullptr && ParentStorage->Contains(ParentE);

                if (!bParentHas)
                {
                    VariantAddedComponents.Emplace(StableID, CompStruct->GetName());
                    KeepComponentsByNode[StableID].Add(CompStruct->GetName());
                    bNodeDiverged = true;
                    continue;
                }

                TVector<FName> Leaves;
                if (CompStruct == SEntityScriptComponent::StaticStruct())
                {
                    CollectScriptOverrides(*static_cast<const SEntityScriptComponent*>(MyStorage.GetRaw(MineE)),
                        *static_cast<const SEntityScriptComponent*>(ParentStorage->GetRaw(ParentE)), Leaves);
                }
                else
                {
                    PrefabOverride::CollectOverriddenLeaves(CompStruct, MyStorage.GetRaw(MineE),
                        ParentStorage->GetRaw(ParentE), Leaves);
                }

                for (const FName& Path : Leaves)
                {
                    VariantOverriddenProperties.Emplace(StableID, CompStruct->GetName(), Path);
                }

                if (!Leaves.IsEmpty())
                {
                    KeepComponentsByNode[StableID].Add(CompStruct->GetName());
                    bNodeDiverged = true;
                }
            }

            // Components the parent ships and this variant deleted.
            for (Lumina::ECS::FSparseSet* ParentStoragePtr : ParentView.GetActiveStorages())
            {
                const Lumina::ECS::FComponentTypeID ID = ParentStoragePtr->GetTypeInfo().TypeID;
                Lumina::ECS::FSparseSet& ParentStorage = *ParentStoragePtr;
                if (IsStructuralStorage(ID) || ECS::Utils::IsEntityLocalComponent(ID)) continue;
                if (!ParentStorage.Contains(ParentE)) continue;

                auto* MyStorage = Registry.FindStorage(ID);
                if (MyStorage != nullptr && MyStorage->Contains(MineE)) continue;

                if (CStruct* CompStruct = StructOfStorage(ParentStorage))
                {
                    VariantRemovedComponents.Emplace(StableID, CompStruct->GetName());
                }
            }

            if (bNodeDiverged)
            {
                DivergedEntities.Add(MineE);
            }
        }

        if (DivergedEntities.IsEmpty())
        {
            return;
        }

        // The strip pass below leaves an anchor bare, so it costs an id and nothing else.
        AppendReferencedEntities(Registry, DivergedEntities);

        THashMap<ECS::FEntity, ECS::FEntity> Map;
        ECS::Utils::CopyEntities(Registry, VariantDelta, Map, &DivergedEntities);

        // The delta stores authored values only, and carrying the rest would freeze them against parent edits.
        VariantDelta.View<SPrefabComponent>().ForEach([&](ECS::FEntity DeltaE, const SPrefabComponent& Comp)
        {
            auto KeepIt = KeepComponentsByNode.Find(Comp.StableID);
            const bool bAddedNode = Algo::AnyOf(VariantStructuralNodes,
                [&](const SPrefabVariantNode& N) { return N.bAdded && N.StableID == Comp.StableID; });

            if (bAddedNode)
            {
                return; // an added node authors everything it carries
            }

            TVector<uint32> ToStrip;
            for (Lumina::ECS::FSparseSet* StoragePtr : VariantDelta.GetActiveStorages())
            {
                const Lumina::ECS::FComponentTypeID ID = StoragePtr->GetTypeInfo().TypeID;
                Lumina::ECS::FSparseSet& Storage = *StoragePtr;
                if ((IsStructuralStorage(ID) && !IsInstanceTrackingComponent(ID)) || !Storage.Contains(DeltaE)) continue;

                CStruct* CompStruct = StructOfStorage(Storage);
                const bool bKeep = CompStruct != nullptr
                    && KeepIt != nullptr
                    && KeepIt->Contains(CompStruct->GetName());

                if (!bKeep)
                {
                    ToStrip.Add(ID);
                }
            }

            for (uint32 ID : ToStrip)
            {
                if (auto* Storage = VariantDelta.FindStorage(ID))
                {
                    Storage->RemoveEntity(DeltaE);
                }
            }
        });
    }

    void CPrefab::PropagateEdit()
    {
        RefreshInstancesInLoadedWorlds();

        const TVector<CPrefab*> Dependents = FindAllDependents();
        for (CPrefab* Dependent : Dependents)
        {
            Dependent->CapturePreCommitState();
            Dependent->ResolveFromSources();
            Dependent->RefreshInstancesInLoadedWorlds();
        }

        // Held until every prefab is done, since each refresh asks its source which scripts it used to have.
        for (CPrefab* Dependent : Dependents)
        {
            Dependent->ClearPreCommitState();
        }
        ClearPreCommitState();
    }

    void CPrefab::SerializeSnapshot(FArchive& Ar)
    {
        if (Ar.IsReading())
        {
            CapturePreCommitState();
            Registry.Clear();
            VariantDelta.Clear();
        }

        Serialize(Ar);

        if (Ar.IsReading())
        {
            ++OutsideChangeCount;
            Resolve();
            PropagateEdit();
        }
    }

    void CPrefab::RebuildStableIDLookup()
    {
        StableIDLookup.Reset();
        Registry.View<SPrefabComponent>().ForEach([&](ECS::FEntity E, const SPrefabComponent& Comp)
        {
            if (!Comp.StableID.IsNone())
            {
                // A duplicate id is a bug elsewhere, and picking the same entity keeps the baseline stable.
                StableIDLookup.FindOrAdd(Comp.StableID, E);
            }
        });
    }

    ECS::FEntity CPrefab::FindEntityByStableID(const FName& StableID)
    {
        if (StableID.IsNone())
        {
            return ECS::NullEntity;
        }

        // A global counter, so an unrelated edit costs one rebuild, cheap next to rescanning per property.
        const uint32 Generation = GetDataGeneration();
        if (!bStableIDLookupBuilt || StableIDLookupGeneration != Generation)
        {
            RebuildStableIDLookup();
            StableIDLookupGeneration = Generation;
            bStableIDLookupBuilt     = true;
        }

        auto It = StableIDLookup.Find(StableID);
        if (It == nullptr)
        {
            return ECS::NullEntity;
        }

        // A missed generation bump would hand back a recycled entity, and a wrong component is worse than none.
        const ECS::FEntity Cached = (*It);
        if (!Registry.IsValid(Cached))
        {
            return ECS::NullEntity;
        }

        const SPrefabComponent* Comp = Registry.TryGet<ECS::Read<SPrefabComponent>>(Cached);
        return (Comp != nullptr && Comp->StableID == StableID) ? Cached : ECS::NullEntity;
    }

    void* CPrefab::ResolvePrefabComponentPtr(const FName& StableID, CStruct* Struct)
    {
        if (Struct == nullptr || StableID.IsNone())
        {
            return nullptr;
        }

        const ECS::FEntity PrefabE = FindEntityByStableID(StableID);
        if (PrefabE == ECS::NullEntity)
        {
            return nullptr;
        }

        return FindReflectedComponentPtr(Registry, PrefabE, Struct);
    }

    ECS::FEntity CPrefab::FindInstanceRoot(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        ECS::FEntity Cur = Entity;
        while (Registry.IsValid(Cur))
        {
            const SPrefabInstanceComponent* Inst = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Cur);
            if (Inst == nullptr)
            {
                return ECS::NullEntity;
            }
            if (Inst->bIsRoot)
            {
                return Cur;
            }
            Cur = Registry.GetHierarchy().GetParent(Cur);
        }
        return ECS::NullEntity;
    }

    namespace
    {
        // One instance node's component, its prefab baseline and the root whose ledger records it.
        struct FOverrideTarget
        {
            ECS::FEntity Root = ECS::NullEntity;
            CPrefab*     Source = nullptr;
            CStruct*     ComponentType = nullptr;
            FName        NodeID;
            void*        InstancePtr = nullptr;
            void*        PrefabPtr = nullptr;
        };

        bool ResolveOverrideTarget(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType, FOverrideTarget& Out)
        {
            if (ComponentType == nullptr || IsInstanceTrackingStruct(ComponentType) || !Registry.IsValid(Entity))
            {
                return false;
            }

            // A script field edit names the script's class, but the override belongs to the component holding the script.
            Out.ComponentType = AsScriptClass(ComponentType) != nullptr ? SEntityScriptComponent::StaticStruct() : ComponentType;

            const SPrefabInstanceComponent* Inst = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
            Out.Source = Inst != nullptr ? Inst->SourcePrefab.Get() : nullptr;
            Out.Root = Out.Source != nullptr ? CPrefab::FindInstanceRoot(Registry, Entity) : ECS::NullEntity;
            if (Out.Root == ECS::NullEntity)
            {
                return false;
            }

            Out.NodeID = Inst->StableID;
            Out.InstancePtr = FindReflectedComponentPtr(Registry, Entity, Out.ComponentType);

            // Null when the component is instance-added, which has no per-leaf tracking.
            Out.PrefabPtr = Out.Source->ResolvePrefabComponentPtr(Out.NodeID, Out.ComponentType);
            return true;
        }

        void SetLedgerPaths(ECS::FRegistry& Registry, const FOverrideTarget& Target, const TVector<FName>& Paths)
        {
            SPrefabOverrideComponent& Ledger = Registry.GetOrEmplace<SPrefabOverrideComponent>(Target.Root);
            const FName CompName = Target.ComponentType->GetName();
            auto& Recs = Ledger.PropertyOverrides;
            Recs.RemoveAll([&](const SPrefabPropertyOverride& O)
            {
                return O.EntityStableID == Target.NodeID && O.ComponentType == CompName;
            });

            for (const FName& Path : Paths)
            {
                Recs.Emplace(Target.NodeID, CompName, Path);
            }
        }
    }

    void CPrefab::RecaptureComponentOverrides(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType)
    {
        FOverrideTarget Target;
        if (!ResolveOverrideTarget(Registry, Entity, ComponentType, Target))
        {
            return;
        }

        TVector<FName> NewPaths;
        if (Target.InstancePtr != nullptr && Target.PrefabPtr != nullptr)
        {
            // Handles are compared in the instance's ids, or an inherited one reads as edited and a world one can pass for inherited.
            const FRemappedPrefabValue Baseline(Target.ComponentType, Target.PrefabPtr, MapPrefabOntoInstance(*Target.Source, Registry, Target.Root));
            if (Target.ComponentType == SEntityScriptComponent::StaticStruct())
            {
                CollectScriptOverrides(*static_cast<const SEntityScriptComponent*>(Target.InstancePtr), *static_cast<const SEntityScriptComponent*>(Baseline.Get()), NewPaths);
            }
            else
            {
                PrefabOverride::CollectOverriddenLeaves(Target.ComponentType, Target.InstancePtr, Baseline.Get(), NewPaths);
            }
        }

        SetLedgerPaths(Registry, Target, NewPaths);
    }

    TVector<FName> CPrefab::GetComponentOverrides(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType)
    {
        TVector<FName> Paths;
        FOverrideTarget Target;
        if (ResolveOverrideTarget(Registry, Entity, ComponentType, Target))
        {
            if (const SPrefabOverrideComponent* Ledger = Registry.TryGet<ECS::Read<SPrefabOverrideComponent>>(Target.Root))
            {
                for (const SPrefabPropertyOverride& Override : Ledger->PropertyOverrides)
                {
                    if (Override.EntityStableID == Target.NodeID && Override.ComponentType == Target.ComponentType->GetName())
                    {
                        Paths.Add(PrefabOverride::CanonicalPath(Override.ComponentType, Override.PropertyPath));
                    }
                }
            }
        }
        return Paths;
    }

    void CPrefab::RestoreComponentOverrides(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType, const TVector<FName>& Paths)
    {
        FOverrideTarget Target;
        if (!ResolveOverrideTarget(Registry, Entity, ComponentType, Target))
        {
            return;
        }

        SetLedgerPaths(Registry, Target, Paths);
        if (Target.InstancePtr == nullptr || Target.PrefabPtr == nullptr)
        {
            return;
        }

        // The restored value may predate a prefab edit, so every leaf it did not override takes the prefab's current one.
        THashSet<FName> Overridden;
        Overridden.Append(Paths);
        const FRemappedPrefabValue Inherited(Target.ComponentType, Target.PrefabPtr, MapPrefabOntoInstance(*Target.Source, Registry, Target.Root));
        if (Target.ComponentType == SEntityScriptComponent::StaticStruct())
        {
            ApplyInheritedScriptLeaves(Registry, Entity, *static_cast<const SEntityScriptComponent*>(Inherited.Get()), Overridden, nullptr);
        }
        else
        {
            PrefabOverride::ApplyInheritedLeaves(Target.ComponentType, Target.InstancePtr, Inherited.Get(), Overridden);
        }
    }

    void CPrefab::MarkInstanceStale(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const ECS::FEntity Root = FindInstanceRoot(Registry, Entity);
        if (Root != ECS::NullEntity)
        {
            Registry.Get<SPrefabInstanceComponent>(Root).AppliedRevision = kStaleRevision;
        }
    }

    void CPrefab::NoteComponentAdded(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType)
    {
        if (ComponentType == nullptr || IsInstanceTrackingStruct(ComponentType) || !Registry.IsValid(Entity))
        {
            return;
        }

        const SPrefabInstanceComponent* Inst = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
        if (Inst == nullptr)
        {
            return;
        }
        const ECS::FEntity Root = FindInstanceRoot(Registry, Entity);
        if (Root == ECS::NullEntity)
        {
            return;
        }

        const FName NodeID = Inst->StableID;
        const FName CompName = ComponentType->GetName();
        const bool bPrefabHas = Inst->SourcePrefab != nullptr
            && Inst->SourcePrefab->ResolvePrefabComponentPtr(NodeID, ComponentType) != nullptr;

        SPrefabOverrideComponent& Ledger = Registry.GetOrEmplace<SPrefabOverrideComponent>(Root);

        auto MatchesPair = [&](const SPrefabComponentRef& C)
        {
            return C.EntityStableID == NodeID && C.ComponentType == CompName;
        };

        // A genuinely new component is recorded as instance-added, so refresh never prunes it.
        auto& Removed = Ledger.RemovedComponents;
        Removed.RemoveAll(MatchesPair);

        if (!bPrefabHas)
        {
            auto& Added = Ledger.AddedComponents;
            if (!Algo::AnyOf(Added, MatchesPair))
            {
                SPrefabComponentRef Rec;
                Rec.EntityStableID = NodeID;
                Rec.ComponentType  = CompName;
                Added.Add(Rec);
            }
        }
    }

    void CPrefab::NoteComponentRemoved(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* ComponentType)
    {
        if (ComponentType == nullptr || IsInstanceTrackingStruct(ComponentType) || !Registry.IsValid(Entity))
        {
            return;
        }

        const SPrefabInstanceComponent* Inst = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
        if (Inst == nullptr)
        {
            return;
        }
        const ECS::FEntity Root = FindInstanceRoot(Registry, Entity);
        if (Root == ECS::NullEntity)
        {
            return;
        }

        const FName NodeID = Inst->StableID;
        const FName CompName = ComponentType->GetName();
        const bool bPrefabHas = Inst->SourcePrefab != nullptr
            && Inst->SourcePrefab->ResolvePrefabComponentPtr(NodeID, ComponentType) != nullptr;

        SPrefabOverrideComponent& Ledger = Registry.GetOrEmplace<SPrefabOverrideComponent>(Root);

        auto MatchesPair = [&](const auto& C)
        {
            return C.EntityStableID == NodeID && C.ComponentType == CompName;
        };

        // Any property overrides for the gone component are meaningless now.
        auto& Props = Ledger.PropertyOverrides;
        Props.RemoveAll(MatchesPair);

        auto& Added = Ledger.AddedComponents;
        Added.RemoveAll(MatchesPair);

        auto& Removed = Ledger.RemovedComponents;
        Removed.RemoveAll(MatchesPair);

        // An inherited component the user deleted must be recorded so refresh won't re-add it.
        if (bPrefabHas)
        {
            SPrefabComponentRef Rec;
            Rec.EntityStableID = NodeID;
            Rec.ComponentType  = CompName;
            Removed.Add(Rec);
        }
    }

    namespace
    {
        template<typename FuncType>
        void ForEachRemovedInheritedNode(ECS::FRegistry& Registry, const TVector<ECS::FEntity>& Doomed, FuncType&& Func)
        {
            for (ECS::FEntity Entity : Doomed)
            {
                if (!Registry.IsValid(Entity))
                {
                    continue;
                }
                const SPrefabInstanceComponent* Inst = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
                if (Inst == nullptr || Inst->bIsRoot || Inst->StableID.IsNone())
                {
                    continue;
                }

                // A root going down with its nodes leaves no instance to keep a record on.
                const ECS::FEntity Root = CPrefab::FindInstanceRoot(Registry, Entity);
                if (Root == ECS::NullEntity || Algo::Contains(Doomed, Root))
                {
                    continue;
                }
                const FName NodeID = Inst->StableID;
                Func(Root, NodeID);
            }
        }
    }

    void CPrefab::CollectRemovedNodeRoots(ECS::FRegistry& Registry, const TVector<ECS::FEntity>& Doomed, TVector<ECS::FEntity>& OutRoots)
    {
        ForEachRemovedInheritedNode(Registry, Doomed, [&](ECS::FEntity Root, const FName&)
        {
            if (!Algo::Contains(OutRoots, Root))
            {
                OutRoots.Add(Root);
            }
        });
    }

    void CPrefab::NoteEntitiesRemoved(ECS::FRegistry& Registry, const TVector<ECS::FEntity>& Doomed)
    {
        ForEachRemovedInheritedNode(Registry, Doomed, [&](ECS::FEntity Root, const FName& NodeID)
        {
            TVector<FName>& Removed = Registry.GetOrEmplace<SPrefabOverrideComponent>(Root).RemovedEntities;
            if (!Algo::Contains(Removed, NodeID))
            {
                Removed.Add(NodeID);
            }
        });
    }

    namespace
    {
        bool IsScriptMarker(FStringView Path, FStringView Marker)
        {
            return Path.EndsWith(Marker);
        }

        // SomeProperty.bInner as Some Property / Inner, and a component without its suffix.
        FString SpacedName(FStringView Path)
        {
            constexpr FStringView Suffix("Component");
            if (Path.Len() > Suffix.Len() && Path.EndsWith(Suffix))
            {
                Path = Path.Left(Path.Len() - Suffix.Len());
            }

            FString Out;
            while (!Path.IsEmpty())
            {
                const int32 Dot = Path.Find('.');
                const FStringView Segment = Dot == Constants::kIndexNone ? Path : Path.Left(Dot);
                Path = Dot == Constants::kIndexNone ? FStringView() : Path.Mid(Dot + 1);
                const int32 Item = Segment.Find('[');
                const FStringView Field = Item == Constants::kIndexNone ? Segment : Segment.Left(Item);
                Out += Out.IsEmpty() ? "" : " / ";
                Out += Field.StartsWith('$') ? FString("Item Count") : FProperty::MakeDisplayNameFromName(EPropertyTypeFlags::Bool, FName(Field));
                Out += Item == Constants::kIndexNone ? FString() : " " + FString(Segment.Mid(Item));
            }
            return Out;
        }

        // A placed root's name and placement are the level's, so no difference in them is the prefab's business.
        bool IsPerInstanceOnRoot(const CStruct* Type)
        {
            return Type == SNameComponent::StaticStruct() || Type == STransformComponent::StaticStruct();
        }

        // Drops the record of a change, once it is either undone or part of the prefab.
        void ForgetInstanceChange(ECS::FRegistry& Registry, ECS::FEntity Root, CPrefab& Source, const FPrefabInstanceChange& Change)
        {
            SPrefabOverrideComponent* Ledger = Registry.TryGet<SPrefabOverrideComponent>(Root);
            if (Ledger == nullptr)
            {
                return;
            }

            auto IsThisComponent = [&](const auto& Record)
            {
                return Record.EntityStableID == Change.NodeID && Record.ComponentType == Change.ComponentType;
            };

            switch (Change.Kind)
            {
            case EPrefabInstanceChange::Property:
            {
                // The items a longer list gained belong to the change of its length.
                CStruct* Type = FindObject<CStruct>(Change.ComponentType);
                const FName List = PrefabOverride::ListOfItemCount(Change.PropertyPath);
                const FString Items = FString(*List) + "[";
                const void* Authored = !List.IsNone() ? FindReflectedComponentPtr(Source.Registry, Source.FindEntityByStableID(Change.NodeID), Type) : nullptr;
                Ledger->PropertyOverrides.RemoveAll([&](const SPrefabPropertyOverride& Record)
                {
                    const FName Path = IsThisComponent(Record) ? PrefabOverride::CanonicalPath(Record.ComponentType, Record.PropertyPath) : FName();
                    return IsThisComponent(Record) && (Path == Change.PropertyPath
                        || (Authored != nullptr && FStringView(*Path).StartsWith(FStringView(Items)) && NamesMissingItem(Type, Authored, Path)));
                });
                break;
            }

            case EPrefabInstanceChange::EntityMoved:
                Ledger->PropertyOverrides.RemoveAll(IsThisComponent);
                break;

            case EPrefabInstanceChange::ComponentAdded:
                Ledger->AddedComponents.RemoveAll(IsThisComponent);
                break;

            case EPrefabInstanceChange::ComponentRemoved:
                Ledger->RemovedComponents.RemoveAll(IsThisComponent);
                break;

            case EPrefabInstanceChange::EntityRemoved:
                Ledger->RemovedEntities.RemoveAll([&](const FName& NodeID)
                {
                    const ECS::FEntity Node = Source.FindEntityByStableID(NodeID);
                    const ECS::FEntity Removed = Source.FindEntityByStableID(Change.NodeID);
                    return NodeID == Change.NodeID || (Node != ECS::NullEntity && Source.Registry.GetHierarchy().IsDescendantOf(Node, Removed));
                });
                break;

            case EPrefabInstanceChange::EntityAdded:
                break;
            }
        }
    }

    TVector<FPrefabInstanceChange> CPrefab::CollectInstanceChanges(ECS::FRegistry& Registry, ECS::FEntity InstanceRoot)
    {
        TVector<FPrefabInstanceChange> Changes;
        const SPrefabInstanceComponent* RootInst = Registry.IsValid(InstanceRoot) ? Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(InstanceRoot) : nullptr;
        CPrefab* Source = RootInst != nullptr && RootInst->bIsRoot ? RootInst->SourcePrefab.Get() : nullptr;
        if (Source == nullptr)
        {
            return Changes;
        }

        const ECS::FEntity RootLevel = StreamedLevelOf(Registry, InstanceRoot);
        const SPrefabOverrideComponent* Ledger = Registry.TryGet<ECS::Read<SPrefabOverrideComponent>>(InstanceRoot);
        auto IsOwnNode = [&](ECS::FEntity Entity)
        {
            const SPrefabInstanceComponent* Inst = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
            return Inst != nullptr && Inst->SourcePrefab.Get() == Source && (Entity == InstanceRoot || !Inst->bIsRoot);
        };

        auto CollectNode = [&](ECS::FEntity Entity)
        {
            if (!IsOwnNode(Entity))
            {
                return;
            }

            const FName NodeID = Registry.Get<SPrefabInstanceComponent>(Entity).StableID;
            const ECS::FEntity PrefabE = Source->FindEntityByStableID(NodeID);
            if (PrefabE == ECS::NullEntity)
            {
                return;
            }

            auto IsRootOnly = [&](const CStruct* Type) { return Entity == InstanceRoot && IsPerInstanceOnRoot(Type); };

            const STransformComponent* Placed = Registry.TryGet<ECS::Read<STransformComponent>>(Entity);
            const STransformComponent* Authored = Source->Registry.TryGet<ECS::Read<STransformComponent>>(PrefabE);
            if (Entity != InstanceRoot && Placed != nullptr && Authored != nullptr && Placed->Transform != Authored->Transform)
            {
                Changes.Emplace(EPrefabInstanceChange::EntityMoved, Entity, NodeID, STransformComponent::StaticStruct()->GetName());
            }

            if (Ledger != nullptr)
            {
                for (const SPrefabComponentRef& Added : Ledger->AddedComponents)
                {
                    CStruct* Type = Added.EntityStableID == NodeID ? FindObject<CStruct>(Added.ComponentType) : nullptr;
                    if (Type != nullptr && FindReflectedComponentPtr(Registry, Entity, Type) != nullptr)
                    {
                        Changes.Emplace(EPrefabInstanceChange::ComponentAdded, Entity, NodeID, Added.ComponentType);
                    }
                }
                for (const SPrefabComponentRef& Removed : Ledger->RemovedComponents)
                {
                    CStruct* Type = Removed.EntityStableID == NodeID ? FindObject<CStruct>(Removed.ComponentType) : nullptr;
                    if (Type != nullptr && FindReflectedComponentPtr(Source->Registry, PrefabE, Type) != nullptr)
                    {
                        Changes.Emplace(EPrefabInstanceChange::ComponentRemoved, Entity, NodeID, Removed.ComponentType);
                    }
                }
                for (const SPrefabPropertyOverride& Override : Ledger->PropertyOverrides)
                {
                    CStruct* Type = Override.EntityStableID == NodeID ? FindObject<CStruct>(Override.ComponentType) : nullptr;
                    if (Type == nullptr || Type == STransformComponent::StaticStruct() || IsRootOnly(Type)
                        || FindReflectedComponentPtr(Registry, Entity, Type) == nullptr || FindReflectedComponentPtr(Source->Registry, PrefabE, Type) == nullptr)
                    {
                        continue;
                    }
                    const FName Path = PrefabOverride::CanonicalPath(Override.ComponentType, Override.PropertyPath);
                    if (!NamesMissingItem(Type, FindReflectedComponentPtr(Source->Registry, PrefabE, Type), Path))
                    {
                        Changes.Emplace(EPrefabInstanceChange::Property, Entity, NodeID, Override.ComponentType, Path);
                    }
                }
            }

            Registry.GetHierarchy().ForEachChild(Entity, [&](ECS::FEntity Child)
            {
                const SPrefabInstanceComponent* ChildInst = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Child);
                const CPrefab* Linked = ChildInst != nullptr && ChildInst->bIsRoot ? ChildInst->SourcePrefab.Get() : nullptr;
                const bool bCannotNest = Linked != nullptr && Linked->DependsOn(Source);
                if (!IsOwnNode(Child) && !bCannotNest && !ECS::Utils::IsMarkedTransient(Registry, Child) && StreamedLevelOf(Registry, Child) == RootLevel)
                {
                    Changes.Emplace(EPrefabInstanceChange::EntityAdded, Child);
                }
            });
        };

        CollectNode(InstanceRoot);
        ForEachOwnInstanceNode(Registry, InstanceRoot, CollectNode);

        // Only the topmost of a removed subtree, since the rest went down with it.
        for (const FName& NodeID : Ledger != nullptr ? Ledger->RemovedEntities : TVector<FName>())
        {
            const ECS::FEntity PrefabE = Source->FindEntityByStableID(NodeID);
            const ECS::FEntity PrefabParent = PrefabE != ECS::NullEntity ? Source->Registry.GetHierarchy().GetParent(PrefabE) : ECS::NullEntity;
            if (PrefabE != ECS::NullEntity && !Algo::Contains(Ledger->RemovedEntities, StableIDOf(Source->Registry, PrefabParent)))
            {
                Changes.Emplace(EPrefabInstanceChange::EntityRemoved, ECS::NullEntity, NodeID);
            }
        }
        return Changes;
    }

    FString CPrefab::DescribeInstanceChange(ECS::FRegistry& Registry, ECS::FEntity InstanceRoot, const FPrefabInstanceChange& Change)
    {
        CPrefab* Source = Registry.Get<SPrefabInstanceComponent>(InstanceRoot).SourcePrefab.Get();
        const bool bInPrefab = Change.Kind == EPrefabInstanceChange::EntityRemoved && Source != nullptr;
        ECS::FRegistry& Owner = bInPrefab ? Source->Registry : Registry;
        const ECS::FEntity Entity = bInPrefab ? Source->FindEntityByStableID(Change.NodeID) : Change.Entity;
        const SNameComponent* Named = Owner.IsValid(Entity) ? Owner.TryGet<SNameComponent>(Entity) : nullptr;
        const FString Name = Named != nullptr ? FString(*Named->Name) : FString("Entity");

        const FStringView Path(*Change.PropertyPath);
        const CStruct* Component = FindObject<CStruct>(Change.ComponentType);
        const CClass* Script = Component == SEntityScriptComponent::StaticStruct() ? ScriptClassOfPath(Change.PropertyPath) : nullptr;
        const CStruct* Shown = Script != nullptr ? Script : Component;
        const FString Type = SpacedName(Shown != nullptr ? FStringView(*Shown->MakeDisplayName()) : FStringView(*Change.ComponentType));

        switch (Change.Kind)
        {
        case EPrefabInstanceChange::EntityMoved:      return Format("{} moved", Name);
        case EPrefabInstanceChange::EntityAdded:      return Format("{} added", Name);
        case EPrefabInstanceChange::EntityRemoved:    return Format("{} removed", Name);
        case EPrefabInstanceChange::ComponentAdded:   return Format("{}: {} added", Name, Type);
        case EPrefabInstanceChange::ComponentRemoved: return Format("{}: {} removed", Name, Type);
        case EPrefabInstanceChange::Property:         break;
        }

        if (Script != nullptr && IsScriptMarker(Path, ScriptAddedMarker))   return Format("{}: {} added", Name, Type);
        if (Script != nullptr && IsScriptMarker(Path, ScriptRemovedMarker)) return Format("{}: {} removed", Name, Type);
        if (Change.PropertyPath == PrefabOverride::WholeValuePath())        return Format("{}: {}", Name, Type);
        return Format("{}: {}, {}", Name, Type, SpacedName(Script != nullptr ? Path.Mid(Path.Find('.') + 1) : Path));
    }

    void CPrefab::RevertInstanceChanges(CWorld* World, ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes)
    {
        ECS::FRegistry* WorldRegistry = World != nullptr ? &World->GetEntityRegistry() : nullptr;
        const SPrefabInstanceComponent* RootInst = WorldRegistry != nullptr && WorldRegistry->IsValid(InstanceRoot)
            ? WorldRegistry->TryGet<SPrefabInstanceComponent>(InstanceRoot) : nullptr;
        const TStrongObjectPtr<CPrefab> Source = RootInst != nullptr ? RootInst->SourcePrefab : nullptr;
        if (!Source || Source->IsUnresolvedVariant())
        {
            return;
        }

        for (const FPrefabInstanceChange& Change : Changes)
        {
            ForgetInstanceChange(*WorldRegistry, InstanceRoot, *Source, Change);
            if (!WorldRegistry->IsValid(Change.Entity))
            {
                continue;
            }

            if (Change.Kind == EPrefabInstanceChange::EntityMoved)
            {
                const STransformComponent* Authored = Source->Registry.TryGet<ECS::Read<STransformComponent>>(Source->FindEntityByStableID(Change.NodeID));
                if (Authored != nullptr)
                {
                    WorldRegistry->Get<STransformComponent>(Change.Entity).SetTransform(Authored->Transform);
                }
            }
            else if (Change.Kind == EPrefabInstanceChange::Property && IsScriptMarker(FStringView(*Change.PropertyPath), ScriptAddedMarker))
            {
                // A refresh keeps any script it cannot tell the prefab once shipped, so an added one goes here.
                const SEntityScriptComponent* Scripts = WorldRegistry->TryGet<ECS::Read<SEntityScriptComponent>>(Change.Entity);
                CEntityScript* Added = Scripts != nullptr ? FindScriptOfClass(*Scripts, ScriptClassOfPath(Change.PropertyPath)) : nullptr;
                EntityScripts::Remove(*WorldRegistry, Change.Entity, Added);
            }
        }

        Source->RefreshInstance(World, InstanceRoot);
    }

    void CPrefab::ApplyInstanceChanges(CWorld* World, ECS::FEntity InstanceRoot, const TVector<FPrefabInstanceChange>& Changes)
    {
        ECS::FRegistry* WorldRegistry = World != nullptr ? &World->GetEntityRegistry() : nullptr;
        const SPrefabInstanceComponent* RootInst = WorldRegistry != nullptr && WorldRegistry->IsValid(InstanceRoot)
            ? WorldRegistry->TryGet<SPrefabInstanceComponent>(InstanceRoot) : nullptr;
        if (RootInst == nullptr || !RootInst->bIsRoot || RootInst->SourcePrefab.Get() != this || bVariantResolveFailed)
        {
            return;
        }

        THashMap<ECS::FEntity, ECS::FEntity> ToPrefab = InvertEntityMap(MapPrefabOntoInstance(*this, *WorldRegistry, InstanceRoot));

        // Added entities come first and all together, so a handle to one of them has a counterpart to name.
        TVector<ECS::FEntity> AddedEntities;
        for (const FPrefabInstanceChange& Change : Changes)
        {
            if (Change.Kind == EPrefabInstanceChange::EntityAdded && WorldRegistry->IsValid(Change.Entity))
            {
                AddedEntities.Add(Change.Entity);
                ECS::Utils::ForEachOwnedDescendant(*WorldRegistry, Change.Entity, [&](ECS::FEntity Descendant)
                {
                    if (!ECS::Utils::IsMarkedTransient(*WorldRegistry, Descendant))
                    {
                        AddedEntities.Add(Descendant);
                    }
                });
            }
        }

        THashMap<ECS::FEntity, ECS::FEntity> Copied;
        if (!AddedEntities.IsEmpty())
        {
            ECS::Utils::CopyEntities(*WorldRegistry, Registry, Copied, &AddedEntities, nullptr, &ToPrefab);
            for (const auto& [WorldE, PrefabE] : Copied)
            {
                Registry.GetOrEmplace<SPrefabComponent>(PrefabE).StableID = ECS::Utils::NewStableID();
                if (auto ParentIt = ToPrefab.Find(WorldRegistry->GetHierarchy().GetParent(WorldE)); ParentIt != nullptr)
                {
                    ECS::Utils::ReparentEntity(Registry, PrefabE, *ParentIt, false);
                }
            }

            // A linked copy added to this one stays linked inside the prefab, and here becomes part of this copy.
            SettleNestedCopies(Registry);
            for (const auto& [WorldE, PrefabE] : Copied)
            {
                ToPrefab[WorldE] = PrefabE;
                WorldRegistry->Remove<SPrefabOverrideComponent>(WorldE);
                TagInstanceNode(*WorldRegistry, WorldE, *this, StableIDOf(Registry, PrefabE), false, Registry.TryGet<ECS::Read<STransformComponent>>(PrefabE));
            }
        }

        // A change landing inside a nested copy is one that copy now makes to its own prefab.
        THashSet<ECS::FEntity> ChangedCopies;

        for (const FPrefabInstanceChange& Change : Changes)
        {
            const ECS::FEntity PrefabE = FindEntityByStableID(Change.NodeID);
            if (PrefabE == ECS::NullEntity)
            {
                continue;
            }
            ForgetInstanceChange(*WorldRegistry, InstanceRoot, *this, Change);
            if (const ECS::FEntity Copy = FindInstanceRoot(Registry, PrefabE); Copy != ECS::NullEntity)
            {
                ChangedCopies.Add(Copy);
            }

            CStruct* Type = FindObject<CStruct>(Change.ComponentType);
            const FComponentOps* Ops = Type != nullptr ? Type->GetComponentOps() : nullptr;
            const void* Changed = FindReflectedComponentPtr(*WorldRegistry, Change.Entity, Type);

            switch (Change.Kind)
            {
            case EPrefabInstanceChange::EntityMoved:
                Registry.Get<STransformComponent>(PrefabE).SetTransform(static_cast<const STransformComponent*>(Changed)->Transform);
                break;

            case EPrefabInstanceChange::ComponentAdded:
                if (Changed != nullptr)
                {
                    const FRemappedPrefabValue Value(Type, Changed, ToPrefab);
                    Ops->EmplaceCopy(Registry, PrefabE, Value.Get());
                }
                break;

            case EPrefabInstanceChange::ComponentRemoved:
                if (ECS::FSparseSet* Storage = Ops != nullptr ? Registry.FindStorage(static_cast<uint32>(Ops->TypeId)) : nullptr; Storage != nullptr && Storage->Contains(PrefabE))
                {
                    Storage->RemoveEntity(PrefabE);
                }
                break;

            case EPrefabInstanceChange::Property:
                if (void* Authored = FindReflectedComponentPtr(Registry, PrefabE, Type); Authored != nullptr && Changed != nullptr)
                {
                    const FRemappedPrefabValue Value(Type, Changed, ToPrefab);
                    THashSet<FName> Paths;
                    Paths.Add(Change.PropertyPath);
                    if (Type == SEntityScriptComponent::StaticStruct())
                    {
                        ApplyOverriddenScriptLeaves(*static_cast<SEntityScriptComponent*>(Authored), *static_cast<const SEntityScriptComponent*>(Value.Get()), Paths);
                    }
                    else
                    {
                        PrefabOverride::ApplyOverriddenLeaves(Type, Authored, Value.Get(), Paths);
                    }
                }
                break;

            case EPrefabInstanceChange::EntityRemoved:
                ECS::Utils::DestroyEntityHierarchy(Registry, PrefabE);
                break;

            case EPrefabInstanceChange::EntityAdded:
                break;
            }
        }

        MarkRegistryChanged();
        for (ECS::FEntity Copy : ChangedCopies)
        {
            RebuildInstanceOverrides(Registry, Copy);
        }
        ++OutsideChangeCount;
        MarkPackageDirty();
    }

    void CPrefab::RebuildInstanceOverrides(ECS::FRegistry& Registry, ECS::FEntity InstanceRoot)
    {
        const SPrefabInstanceComponent* RootInst = Registry.IsValid(InstanceRoot) ? Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(InstanceRoot) : nullptr;
        CPrefab* Source = RootInst != nullptr && RootInst->bIsRoot ? RootInst->SourcePrefab.Get() : nullptr;
        if (Source == nullptr)
        {
            return;
        }

        Registry.Remove<SPrefabOverrideComponent>(InstanceRoot);
        const THashMap<ECS::FEntity, ECS::FEntity> PrefabToInstance = MapPrefabOntoInstance(*Source, Registry, InstanceRoot);
        auto IsCompared = [](uint32 ID)
        {
            return !ECS::Utils::IsEntityLocalComponent(ID) && !IsRuntimeOnlyComponent(ID)
                && ID != ECS::GetComponentTypeID<STagComponent>() && ID != ECS::GetComponentTypeID<STransformComponent>();
        };
        auto GatherTypes = [&](ECS::FRegistry& From, ECS::FEntity Entity, TVector<CStruct*>& Out)
        {
            for (ECS::FSparseSet* Storage : From.GetActiveStorages())
            {
                CStruct* Type = IsCompared(Storage->GetTypeInfo().TypeID) && Storage->Contains(Entity) ? StructOfStorage(*Storage) : nullptr;
                if (Type != nullptr)
                {
                    Out.Add(Type);
                }
            }
        };

        for (const auto& [PrefabE, Entity] : PrefabToInstance)
        {
            // Gathered first, since the first change recorded adds the ledger's own storage.
            TVector<CStruct*> Placed;
            TVector<CStruct*> Authored;
            GatherTypes(Registry, Entity, Placed);
            GatherTypes(Source->Registry, PrefabE, Authored);
            for (CStruct* Type : Placed)
            {
                if (Entity == InstanceRoot && IsPerInstanceOnRoot(Type))
                {
                    continue;
                }
                Algo::Contains(Authored, Type) ? RecaptureComponentOverrides(Registry, Entity, Type) : NoteComponentAdded(Registry, Entity, Type);
            }
            for (CStruct* Type : Authored)
            {
                if (!Algo::Contains(Placed, Type))
                {
                    NoteComponentRemoved(Registry, Entity, Type);
                }
            }
        }

        TVector<FName> RemovedNodes;
        Source->Registry.View<SPrefabComponent>().ForEach([&](ECS::FEntity PrefabE, const SPrefabComponent& Node)
        {
            if (!PrefabToInstance.Contains(PrefabE))
            {
                RemovedNodes.Add(Node.StableID);
            }
        });
        if (!RemovedNodes.IsEmpty())
        {
            Registry.GetOrEmplace<SPrefabOverrideComponent>(InstanceRoot).RemovedEntities = Move(RemovedNodes);
        }
    }
}
