#include "RuntimePCH.h"
#include "World/ECS/Registry.h"
#include "Memory/Memcpy.h"
#include "EntityUtils.h"
#include "TransformUtils.h"
#include "Components/CharacterComponent.h"
#include "Components/EditorComponent.h"
#include "Components/EntityGuidComponent.h"
#include "Components/EntityTags.h"
#include "Components/LevelInstanceComponent.h"
#include "Components/MissingComponents.h"
#include "Components/PhysicsComponent.h"
#include "Components/NameComponent.h"
#include "Components/RelationshipComponent.h"
#include "Networking/INetworkRuntime.h"
#include "Components/TagComponent.h"
#include "Components/TransformComponent.h"
#include "Systems/SystemAccess.h"
#include "Systems/SystemResources.h"
#include "Core/Assertions/Assert.h"
#include "Containers/ConcurrentQueue.h"
#include "Core/Threading/Sync.h"
#include "GUID/GUID.h"
#include "TaskSystem/Fork/ForkRuntime.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectArray.h"
#include "Core/Object/Package/Package.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Components/Component.h"
#include "Memory/SmartPtr.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptTypeRegistry.h"
#include "World/Entity/Systems/ResourceRegistry.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include <atomic>
#include "Log/Log.h"

namespace Lumina
{
    // A reflected component reports its reflected name; anything else reports the spelling it registered under.
    FName GetAccessTypeName(uint32 Id)
    {
        const ECS::FComponentTypeRegistry& Types = ECS::FComponentTypeRegistry::Get();
        if (Id >= ECS::FirstNamedAccessToken)
        {
            return ECS::FResourceTypeRegistry::Get().GetNamedAccessTokenName(Id);
        }
        if (Id >= static_cast<uint32>(Types.Num()))
        {
            return NAME_None;
        }

        const ECS::FComponentTypeInfo& Info = Types.GetInfo(static_cast<ECS::FComponentTypeID>(Id));
        if (CStruct* Struct = Info.GetBoundStruct())
        {
            return Struct->GetName();
        }
        return Info.Name;
    }

    void RegisterComponentOps(CStruct* Struct, const FComponentOps* Ops)
    {
        if (Struct == nullptr || Ops == nullptr)
        {
            return;
        }

        Struct->SetComponentOps(Ops);
        ECS::FComponentTypeRegistry::Get().BindStruct(static_cast<ECS::FComponentTypeID>(Ops->TypeId), Struct);
    }

    CStruct* FindComponentStruct(FStringView Name)
    {
        CStruct* Struct = FindObject<CStruct>(FName(Name));
        return (Struct != nullptr && Struct->GetComponentOps() != nullptr) ? Struct : nullptr;
    }

    CStruct* FindComponentStructByTypeId(uint64 TypeId)
    {
        const ECS::FComponentTypeRegistry& Types = ECS::FComponentTypeRegistry::Get();
        if (TypeId >= static_cast<uint64>(Types.Num()))
        {
            return nullptr;
        }
        return Types.GetInfo(static_cast<ECS::FComponentTypeID>(TypeId)).GetBoundStruct();
    }

    const FComponentOps* FindComponentOps(FStringView Name)
    {
        CStruct* Struct = FindComponentStruct(Name);
        return Struct != nullptr ? Struct->GetComponentOps() : nullptr;
    }

    void ForEachComponentStruct(const TFunction<void(CStruct*)>& Function)
    {
        const ECS::FComponentTypeRegistry& Types = ECS::FComponentTypeRegistry::Get();
        for (int32 TypeId = 0; TypeId < Types.Num(); ++TypeId)
        {
            // Only a type that went through RegisterComponentOps is a component.
            if (CStruct* Struct = Types.GetInfo(static_cast<ECS::FComponentTypeID>(TypeId)).GetBoundStruct())
            {
                Function(Struct);
            }
        }
    }

    //~ Honest-access validation, one thread_local per Runtime thread; see SystemAccess.h.
#if !defined(LE_SHIPPING)
    namespace
    {
        thread_local const FSystemAccess* GExecutingSystemAccess = nullptr;
    }

    const FSystemAccess* SetExecutingSystemAccess(const FSystemAccess* Access)
    {
        const FSystemAccess* Previous = GExecutingSystemAccess;
        GExecutingSystemAccess = Access;
        return Previous;
    }

    void ValidateSystemAccess(uint32 ComponentId, bool bWrite, const char* What)
    {
        const FSystemAccess* Access = GExecutingSystemAccess;
        if (Access == nullptr)
        {
            return; // not inside a scheduled system Update (gameplay/editor/tool call) -> nothing to check
        }

        const bool bDeclared = bWrite ? Access->DeclaresWrite(ComponentId) : Access->DeclaresRead(ComponentId);
        if (bDeclared)
        {
            return;
        }

        // Log each unique missing access once so a per-entity loop cannot spam, then assert in debug.
        static FMutex SeenMutex;
        static THashSet<uint64> Seen;
        const uint64 Key = (reinterpret_cast<uint64>(Access) ^ (uint64(ComponentId) << 1)) ^ (bWrite ? 1ull : 0ull);
        bool bFirst = false;
        {
            FScopeLock Lock(SeenMutex);
            bFirst = Seen.TryAdd(Key);
        }
        if (bFirst)
        {
            const FName TypeName = GetAccessTypeName(ComponentId);
            LOG_ERROR("System ran in parallel but under-declared its ECS access: it touched '{}' ({}), which it did "
                      "not declare. Add it to the system's FSystemAccess (or drop the Access member to run "
                      "exclusive). This is a silent data race under concurrent scheduling.",
                      TypeName.IsNone() ? FName("<unregistered type>") : TypeName, What);
            DEBUG_ASSERT(false, "System under-declared ECS access (see log).");
        }
    }

    void ValidateSystemQueuesCommands()
    {
        const FSystemAccess* Access = GExecutingSystemAccess;
        if (Access == nullptr || Access->bExclusive || Access->bQueuesCommands)
        {
            return;
        }

        static FMutex SeenMutex;
        static THashSet<const FSystemAccess*> Seen;
        bool bFirst = false;
        {
            FScopeLock Lock(SeenMutex);
            bFirst = Seen.TryAdd(Access);
        }
        if (bFirst)
        {
            LOG_ERROR("A system that declared QueuesNoCommands queued a deferred command; remove the declaration, since systems ordered after it no longer wait for a flush.");
            DEBUG_ASSERT(false, "System queued a command after declaring QueuesNoCommands (see log).");
        }
    }

    void ValidateNotInParallelSystem(const char* What)
    {
        const FSystemAccess* Access = GExecutingSystemAccess;
        if (Access == nullptr || Access->bExclusive)
        {
            return;
        }

        static FMutex SeenMutex;
        static THashSet<const char*> Seen;
        bool bFirst = false;
        {
            FScopeLock Lock(SeenMutex);
            bFirst = Seen.TryAdd(What);
        }
        if (bFirst)
        {
            LOG_ERROR("{} from a system running alongside others edits shared state under their reads; defer it to the flush "
                      "through the system context or its command bus, or make the system exclusive.", What);
            DEBUG_ASSERT(false, "Parallel system edited shared engine state in place (see log).");
        }
    }

    namespace
    {
        // Set on a registry once its hooks are installed, so a re-init cannot stack duplicate listeners.
        struct FAccessValidatorsConnected {};

        TVector<void (*)(ECS::FRegistry&)>& ComponentAccessValidators()
        {
            static TVector<void (*)(ECS::FRegistry&)> Connectors;
            return Connectors;
        }

        void ValidateEntityStructuralWrite(ECS::FRegistry&, ECS::FEntity)
        {
            ValidateNotInParallelSystem("Creating or destroying an entity on the registry (use the system context's Create or Destroy)");
            EntityScripts::CheckParallelStructureChange("creating or destroying an entity");
        }
    }

    void RegisterComponentAccessValidator(void (*Connect)(ECS::FRegistry&))
    {
        ComponentAccessValidators().Add(Connect);
    }

    void ConnectComponentAccessValidators(ECS::FRegistry& Registry)
    {
        if (Registry.Ctx().Contains<FAccessValidatorsConnected>())
        {
            return;
        }
        Registry.Ctx().Emplace<FAccessValidatorsConnected>();

        for (void (*Connect)(ECS::FRegistry&) : ComponentAccessValidators())
        {
            Connect(Registry);
        }

        // Create and destroy both route through the registry's entity records, so this covers every path.
        Registry.OnEntityCreated().Connect<&ValidateEntityStructuralWrite>();
        Registry.OnEntityDestroyed().Connect<&ValidateEntityStructuralWrite>();
    }
#endif
}

namespace Lumina::ECS::Utils
{
    struct FComponentTypeCache
    {
        TVector<uint32> SiblingIndices;

        struct FEntry
        {
            ECS::FSparseSet*   Set;
            CStruct*            Struct;
            FName               Name;
        };
        TVector<FEntry> Entries;

        void Build(ECS::FRegistry& Registry)
        {
            Entries.Reset();
            for (Lumina::ECS::FSparseSet* SetPtr : Registry.GetActiveStorages())
            {
                ECS::FSparseSet& Set = *SetPtr;
                if (Set.IsEmpty() || Set.GetTypeInfo().bDerived)
                {
                    continue;
                }

                if (CStruct* StructType = FindComponentStructByTypeId(Set.GetTypeInfo().TypeID))
                {
                    Entries.Emplace(&Set, StructType, StructIdentity(StructType));
                }
            }

            // Storage order follows first use, so sorting by name is what makes the same entity write the same bytes.
            Algo::StableSort(Entries, [](const FEntry& A, const FEntry& B) { return FStringView(*A.Name) < FStringView(*B.Name); });
        }
    };

    // A null cache builds one for this entity alone, which is pointless for a bulk save.
    static bool SerializeEntityWrite(FArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity& Entity, const FComponentTypeCache* Cache, const FOmitComponent& Omit);

    LUM_DISABLE_DEPRECATION_WARNINGS
    // Goes with REGISTRY_PARENT_LINKS's predecessor format, so it is deleted together with FRelationshipComponent.
    static void ReadLegacyRelationship(FArchive& Ar, ECS::FEntity Entity, FParentLinks* Links)
    {
        bool bHasRelationship = false;
        Ar << bHasRelationship;
        if (!bHasRelationship)
        {
            return;
        }

        FRelationshipComponent Legacy;
        Ar << Legacy.Children << Legacy.First << Legacy.Prev << Legacy.Next << Legacy.Parent;
        if (Links == nullptr || Legacy.Parent.IsNull())
        {
            return;
        }

        Links->Links.Emplace(Entity, Legacy.Parent, ECS::FHierarchy::AppendPosition);
        if (!Legacy.Next.IsNull())
        {
            Links->LegacyNextSibling[Entity] = Legacy.Next;
        }
    }
    LUM_RESTORE_DEPRECATION_WARNINGS

    void FParentLinks::Apply(ECS::FRegistry& Registry)
    {
        // A legacy file only names each child's next sibling, so its indices come from walking those chains.
        if (!LegacyNextSibling.IsEmpty())
        {
            THashMap<ECS::FEntity, FLink*> ByChild;
            THashSet<ECS::FEntity> HasPrev;
            for (FLink& Link : Links)
            {
                ByChild[Link.Child] = &Link;
            }
            for (const auto& [Child, Next] : LegacyNextSibling)
            {
                HasPrev.Add(Next);
            }
            for (FLink& Head : Links)
            {
                if (HasPrev.Contains(Head.Child))
                {
                    continue;
                }
                uint32 Index = 0;
                for (FLink* Cursor = &Head; Cursor != nullptr; ++Index)
                {
                    Cursor->SiblingIndex = Index;
                    const auto Next = LegacyNextSibling.Find(Cursor->Child);
                    const auto NextLink = Next != nullptr ? ByChild.Find(*Next) : nullptr;
                    Cursor = NextLink != nullptr && (*NextLink)->Parent == Head.Parent ? (*NextLink) : nullptr;
                }
            }
            LegacyNextSibling.Reset();
        }

        // Ascending index per parent, so inserting each one at its index rebuilds the saved order.
        Algo::StableSort(Links, [](const FLink& A, const FLink& B)
        {
            return A.Parent != B.Parent ? A.Parent < B.Parent : A.SiblingIndex < B.SiblingIndex;
        });

        for (const FLink& Link : Links)
        {
            if (Registry.IsValid(Link.Child) && Registry.IsValid(Link.Parent))
            {
                Registry.AttachChild(Link.Child, Link.Parent, Link.SiblingIndex);
            }
        }
        Links.Reset();
    }

    bool SerializeEntity(FArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity& Entity, FParentLinks* Links, const FOmitComponent& Omit)
    {
        if (Ar.IsWriting())
        {
            return SerializeEntityWrite(Ar, Registry, Entity, nullptr, Omit);
        }
        else if (Ar.IsReading())
        {
            Ar.SerializeEntityId(Entity.Value);

            if (!Registry.IsValid(Entity))
            {
                ECS::FEntity New = Registry.Create(Entity);
                ALERT_IF_NOT(New == Entity);
                Entity = New;
            }

            if (Ar.GetFileVersion() >= (int32)ELuminaEngineVersion::REGISTRY_PARENT_LINKS)
            {
                ECS::FEntity Parent;
                uint32 SiblingIndex = 0;
                Ar.SerializeEntityId(Parent.Value);
                Ar << SiblingIndex;
                if (!Parent.IsNull())
                {
                    if (Links != nullptr)
                    {
                        Links->Links.Emplace(Entity, Parent, SiblingIndex);
                    }
                    else if (Registry.IsValid(Parent))
                    {
                        Registry.AttachChild(Entity, Parent, SiblingIndex);
                    }
                }
            }
            else
            {
                ReadLegacyRelationship(Ar, Entity, Links);
            }

            size_t NumComponents = 0;
            Ar << NumComponents;

            if (NumComponents > Ar.GetMaxSerializeSize())
            {
                LOG_ERROR("Archiver corrupted: entity claims {} components (max {})", NumComponents, Ar.GetMaxSerializeSize());
                Ar.SetHasError(true);
                return false;
            }

            // Held after the loop, so a held-components entry read later for this entity cannot replace them.
            TVector<SHeldValue> Unloaded;

            for (size_t i = 0; i < NumComponents; ++i)
            {
                FName TypeName;
                Ar << TypeName;

                int64 ComponentSize = 0;
                Ar << ComponentSize;

                int64 ComponentStart = Ar.Tell();

                if (CStruct* Struct = ResolveStructByName(TypeName))
                {
                    LUMINA_PROFILE_SECTION_NAMED(*Struct->GetName());
                    if (Struct == STagComponent::StaticStruct())
                    {
                        STagComponent NewTagComponent;
                        Struct->SerializeProperties(Ar, &NewTagComponent);
                        const ECS::TComponentStorage<STagComponent> TagStorage =
                            Registry.NamedStorage<STagComponent>(NewTagComponent.Tag);

                        if (!TagStorage.Contains(Entity))
                        {
                            TagStorage.Emplace(Entity, NewTagComponent);
                        }
                    }
                    else
                    {
                        if (const FComponentOps* Ops = Struct->GetComponentOps())
                        {
                            Ops->EmplaceSerialized(Registry, Entity, Ar);
                        }
                        else
                        {
                            LOG_WARN("[ECS] Entity {}: '{}' is reflected but not a component; skipping ({} bytes).",
                                (uint32)Entity, TypeName, ComponentSize);
                        }
                    }
                }
                else
                {
                    SHeldValue& Held = Unloaded.EmplaceGetRef();
                    Held.TypeName = TypeName;
                    if (Held.Data.Cut(Ar, ComponentSize))
                    {
                        LOG_WARN("[ECS] Entity {}: component type '{}' is not loaded; holding its {} bytes until it is.", (uint32)Entity, TypeName, ComponentSize);
                    }
                    else
                    {
                        Unloaded.Pop();
                        LOG_WARN("[ECS] Entity {}: skipping unknown component '{}' ({} bytes), which this archive cannot hold.", (uint32)Entity, TypeName, ComponentSize);
                    }
                }

                int64 ComponentEnd = ComponentSize + ComponentStart;
                Ar.Seek(ComponentEnd);
            }

            for (SHeldValue& Held : Unloaded)
            {
                MissingComponents::Hold(Registry, Entity, Move(Held));
            }
            if (Registry.TryGet<SMissingComponents>(Entity) != nullptr)
            {
                MissingComponents::Restore(Registry, Entity);
            }
        }
        
        return !Ar.HasError();
    }

    static bool SerializeEntityWrite(FArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity& Entity, const FComponentTypeCache* Cache, const FOmitComponent& Omit)
    {
        Ar.SerializeEntityId(Entity.Value);

        ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Entity);
        uint32 SiblingIndex = 0;
        if (!Parent.IsNull())
        {
            SiblingIndex = Cache != nullptr ? Cache->SiblingIndices[Entity.GetIndex()] : Registry.GetHierarchy().GetSiblingIndex(Entity);
        }
        Ar.SerializeEntityId(Parent.Value);
        Ar << SiblingIndex;

        int64 NumComponentsPos = Ar.Tell();
        size_t NumComponents = 0;
        Ar << NumComponents;

        // A one-entity write builds its own; the bulk path shares one across the whole registry.
        FComponentTypeCache LocalCache;
        if (Cache == nullptr)
        {
            LocalCache.Build(Registry);
            Cache = &LocalCache;
        }

        for (const FComponentTypeCache::FEntry& Entry : Cache->Entries)
        {
            if (!Entry.Set->Contains(Entity) || (Omit && Omit(Entity, Entry.Set->GetTypeInfo().TypeID)))
            {
                continue;
            }

            FName Name = Entry.Name;
            Ar << Name;

            int64 ComponentStart = Ar.Tell();

            int64 ComponentSize = 0;
            Ar << ComponentSize;

            int64 StartOfComponentData = Ar.Tell();

            {
                LUMINA_PROFILE_SECTION_NAMED(*Name);
                Entry.Struct->SerializeProperties(Ar, Entry.Set->GetRaw(Entity));
            }

            int64 EndOfComponentData = Ar.Tell();

            ComponentSize = EndOfComponentData - StartOfComponentData;

            Ar.Seek(ComponentStart);
            Ar << ComponentSize;
            Ar.Seek(EndOfComponentData);

            NumComponents++;
        }

        int64 SizeBefore = Ar.Tell();
        Ar.Seek(NumComponentsPos);
        Ar << NumComponents;
        Ar.Seek(SizeBefore);

        return !Ar.HasError();
    }

    bool SerializeRegistry(FArchive& Ar, ECS::FRegistry& Registry, bool (*ShouldWrite)(const ECS::FRegistry&, ECS::FEntity), const FOmitComponent& Omit)
    {
        LUMINA_PROFILE_SCOPE();
        if (Ar.IsWriting())
        {
            Registry.Compact();

            // Built once for the whole walk, which is what FComponentTypeCache saves per entity.
            FComponentTypeCache TypeCache;
            TypeCache.Build(Registry);
            Registry.GetHierarchy().BuildSiblingIndices(TypeCache.SiblingIndices);

            int64 PreSerializePos = Ar.Tell();

            int32 NumEntitiesSerialized = 0;
            Ar << NumEntitiesSerialized;

            Registry.ForEachEntityExcept<FEditorComponent, FTransientEntityTag>([&](ECS::FEntity Entity)
            {
                if (ShouldWrite != nullptr && !ShouldWrite(Registry, Entity))
                {
                    return;
                }

                int64 PreEntityPos = Ar.Tell();

                int64 EntitySaveSize = 0;
                Ar << EntitySaveSize;

                bool bSuccess = SerializeEntityWrite(Ar, Registry, Entity, &TypeCache, Omit);
                if (!bSuccess)
                {
                    // Rewind to before this entity's data and continue with next entity
                    Ar.Seek(PreEntityPos);
                    return;
                }

                NumEntitiesSerialized++;

                int64 PostEntityPos = Ar.Tell();

                // Calculate actual size written (excluding the size field itself)
                EntitySaveSize = PostEntityPos - PreEntityPos - sizeof(int64);
        
                // Go back and write the correct size
                Ar.Seek(PreEntityPos);
                Ar << EntitySaveSize;
        
                // Return to end position to continue with next entity
                Ar.Seek(PostEntityPos);
            });
    
            int64 PostSerializePos = Ar.Tell();

            LOG_INFO("[ECS] Saved registry: {} entities written, {} live in the registry",
                NumEntitiesSerialized, Registry.NumEntities());

            // Go back and write the actual number of successfully serialized entities
            Ar.Seek(PreSerializePos);
            Ar << NumEntitiesSerialized;

            // Return to end of all serialized data
            Ar.Seek(PostSerializePos);
        }
        else if (Ar.IsReading())
        {
            int32 NumEntitiesSerialized = 0;
            Ar << NumEntitiesSerialized;

            if (NumEntitiesSerialized < 0 || (size_t)NumEntitiesSerialized > Ar.GetMaxSerializeSize())
            {
                LOG_ERROR("Archiver corrupted: registry claims {} entities (max {})", NumEntitiesSerialized, Ar.GetMaxSerializeSize());
                Ar.SetHasError(true);
                return false;
            }

            LOG_INFO("[ECS] Loading registry: {} entities claimed by the archive", NumEntitiesSerialized);

            // A child can come before its parent in the file, so links attach once every entity exists.
            FParentLinks Links;

            const bool bPriorError = Ar.HasError();
            Ar.SetHasError(false);

            for (int32 i = 0; i < NumEntitiesSerialized; ++i)
            {
                int64 EntitySaveSize = 0;
                Ar << EntitySaveSize;

                int64 PreEntityPos = Ar.Tell();
                const int64 Total = Ar.TotalSize();
                if (Ar.HasError() || EntitySaveSize < 0 || (Total > 0 && EntitySaveSize > Total - PreEntityPos))
                {
                    LOG_ERROR("Archiver corrupted: entity {} of {} claims {} bytes", i, NumEntitiesSerialized, EntitySaveSize);
                    Ar.SetHasError(true);
                    break;
                }

                ECS::FEntity NewEntity = ECS::NullEntity;
                bool bSuccess = ECS::Utils::SerializeEntity(Ar, Registry, NewEntity, &Links);

                // Clear the per-entity error so one corrupt entity cannot poison the calls after it.
                Ar.SetHasError(false);

                if (!bSuccess || NewEntity == ECS::NullEntity)
                {
                    // Skip to the next entity using the saved size
                    LOG_ERROR("Failed to serialize entity: {}", NewEntity.Value);
                    Ar.Seek(PreEntityPos + EntitySaveSize);
                    continue;
                }

                int64 PostEntityPos = Ar.Tell();
                int64 ActualBytesRead = PostEntityPos - PreEntityPos;

                if (ActualBytesRead != EntitySaveSize)
                {
                    // Data mismatch, seek to correct position to stay aligned
                    LOG_ERROR("Entity Serialization Mismatch For {}: Expected: {} - Read: {}", NewEntity.Value, EntitySaveSize, ActualBytesRead);
                    Ar.Seek(PreEntityPos + EntitySaveSize);
                }
            }

            Links.Apply(Registry);

            if (bPriorError)
            {
                Ar.SetHasError(true);
            }
        }

        return !Ar.HasError();
    }

    // Found rather than created, so asking about a tag nobody carries allocates no storage.
    bool EntityHasTag(const ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& Tag)
    {
        const ECS::FSparseSet* Storage = Registry.FindNamedStorage(ECS::GetComponentTypeID<STagComponent>(), Tag);
        return Storage != nullptr && Storage->Contains(Entity);
    }

    namespace
    {
        template<typename TFunc>
        void ForEachTagStorage(const ECS::FRegistry& Registry, ECS::FEntity Entity, TFunc&& Func)
        {
            const ECS::FComponentTypeID TagType = ECS::GetComponentTypeID<STagComponent>();
            const ECS::FSparseSet* Unnamed = Registry.FindStorage(TagType);
            for (ECS::FSparseSet* Storage : Registry.GetActiveStorages())
            {
                if (Storage != Unnamed && Storage->GetTypeInfo().TypeID == TagType && Storage->Contains(Entity))
                {
                    Func(*Storage);
                }
            }
        }
    }

    void ForEachEntityTag(const ECS::FRegistry& Registry, ECS::FEntity Entity, TFunctionRef<void(const FName&)> Func)
    {
        ForEachTagStorage(Registry, Entity, [&](ECS::FSparseSet& Storage)
        {
            Func(static_cast<const STagComponent*>(Storage.GetRaw(Entity))->Tag);
        });
    }

    FName GetEntityTag(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        FName First;
        ForEachEntityTag(Registry, Entity, [&](const FName& Tag)
        {
            First = First.IsNone() ? Tag : First;
        });
        return First;
    }

    void SetEntityTag(ECS::FRegistry& Registry, ECS::FEntity Entity, const FName& Tag)
    {
        if (!Registry.IsValid(Entity))
        {
            return;
        }

        // Gathered first, since removing reshapes the storages being walked.
        TVector<ECS::FSparseSet*> Tagged;
        ForEachTagStorage(Registry, Entity, [&](ECS::FSparseSet& Storage) { Tagged.Add(&Storage); });
        for (ECS::FSparseSet* Storage : Tagged)
        {
            Storage->RemoveEntity(Entity);
        }
        Registry.Remove<STagComponent>(Entity);

        if (!Tag.IsNone())
        {
            Registry.NamedStorage<STagComponent>(Tag).Emplace(Entity).Tag = Tag;
        }
    }

    void RebuildTagStorages(ECS::FRegistry& Registry)
    {
        Registry.View<STagComponent>().ForEach([&](ECS::FEntity Entity, STagComponent& Component)
        {
            if (!Component.Tag.IsNone())
            {
                Registry.NamedStorage<STagComponent>(Component.Tag).EmplaceOrReplace(Entity, Component);
            }
        });

        // Left behind, the unnamed copy would read as one more tag beside the per-tag one.
        Registry.ClearComponent<STagComponent>();
    }
    
    bool HasComponent(ECS::FRegistry& Registry, ECS::FEntity Entity, const CStruct* Type)
    {
        const FComponentOps* Ops = Type != nullptr ? Type->GetComponentOps() : nullptr;
        return Ops != nullptr && Ops->Has(Registry, Entity) != 0;
    }

    void DestroyEntityHierarchy(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        if (Entity == ECS::NullEntity || !Registry.IsValid(Entity))
        {
            return;
        }

        // A cascading registry announces the root while its subtree still stands, which a level instance below it needs to save.
        if (Registry.DestroysDescendantsWithParent())
        {
            Registry.Destroy(Entity);
            return;
        }

        // Children before their parents, so a registry that orphans on destroy never sees one outlive its parent.
        TVector<ECS::FEntity> Subtree;
        Registry.GetHierarchy().ForEachDescendant(Entity, [&](ECS::FEntity Descendant) { Subtree.Add(Descendant); });
        for (int32 Index = Subtree.Num(); Index-- > 0;)
        {
            if (Registry.IsValid(Subtree[Index]))
            {
                Registry.Destroy(Subtree[Index]);
            }
        }
        Registry.Destroy(Entity);
    }

    namespace
    {
        // Remap in place through Map, or clear to null when bClearUnmapped; ECS::NullEntity is left alone.
        void RemapEntityHandle(uint32& Value, const THashMap<ECS::FEntity, ECS::FEntity>& Map, bool bClearUnmapped)
        {
            const ECS::FEntity Stored = static_cast<ECS::FEntity>(Value);
            if (Stored == ECS::NullEntity)
            {
                return;
            }

            auto It = Map.Find(Stored);
            if (It != nullptr)
            {
                Value = static_cast<uint32>((*It).Value);
            }
            else if (bClearUnmapped)
            {
                Value = static_cast<uint32>((static_cast<ECS::FEntity>(ECS::NullEntity)).Value);
            }
        }

        // One pass over the flattened list, NOT one per super, since Link already folded the supers in.
        template<typename Visitor>
        void ForEachEntityRefInStruct(CStruct* Struct, void* Data, Visitor& Visit)
        {
            for (FProperty* Property : Struct->GetProperties())
            {
                if (Property->IsA(EPropertyTypeFlags::Entity))
                {
                    uint32 Value = 0;
                    Property->GetValue(Data, &Value);
                    Visit(Value);
                    Property->SetValue(Data, Value);
                }
                else if (Property->IsA(EPropertyTypeFlags::Struct))
                {
                    if (CStruct* Inner = static_cast<FStructProperty*>(Property)->GetStruct())
                    {
                        ForEachEntityRefInStruct(Inner, Property->GetValuePtr<void>(Data), Visit);
                    }
                }
                else if (Property->IsA(EPropertyTypeFlags::Vector))
                {
                    FArrayProperty* ArrayProperty = static_cast<FArrayProperty*>(Property);
                    FProperty* Inner = ArrayProperty->GetInternalProperty();
                    if (Inner == nullptr)
                    {
                        continue;
                    }

                    void* ArrayPtr = Property->GetValuePtr<void>(Data);

                    if (Inner->IsA(EPropertyTypeFlags::Entity))
                    {
                        ArrayProperty->ForEach<uint32>(ArrayPtr, [&](uint32* Elem, SIZE_T)
                        {
                            Visit(*Elem);
                        });
                    }
                    else if (Inner->IsA(EPropertyTypeFlags::Struct))
                    {
                        if (CStruct* ElemStruct = static_cast<FStructProperty*>(Inner)->GetStruct())
                        {
                            ArrayProperty->ForEach(ArrayPtr, [&](void* Elem, SIZE_T)
                            {
                                ForEachEntityRefInStruct(ElemStruct, Elem, Visit);
                            });
                        }
                    }
                }
            }
        }

        template<typename Visitor>
        void ForEachEntityRefInComponent(const CStruct* Struct, void* Value, Visitor& Visit)
        {
            ForEachEntityRefInStruct(const_cast<CStruct*>(Struct), Value, Visit);

            // A script is an object the component holds, so its reflected properties are invisible to the component's own walk.
            if (Struct == SEntityScriptComponent::StaticStruct())
            {
                for (const TStrongObjectPtr<CEntityScript>& Held : static_cast<SEntityScriptComponent*>(Value)->Scripts)
                {
                    if (CEntityScript* Script = Held.Get(); Script != nullptr && Script->GetClass() != nullptr)
                    {
                        ForEachEntityRefInStruct(Script->GetClass(), Script, Visit);
                    }
                }
            }
        }

        template<typename Visitor>
        void ForEachEntityRefOnEntity(ECS::FRegistry& Registry, ECS::FEntity Entity, Visitor& Visit)
        {
            for (Lumina::ECS::FSparseSet* Storage : Registry.GetActiveStorages())
            {
                if (Storage->Contains(Entity))
                {
                    if (CStruct* Struct = FindComponentStructByTypeId(Storage->GetTypeInfo().TypeID))
                    {
                        ForEachEntityRefInComponent(Struct, Storage->GetRaw(Entity), Visit);
                    }
                }
            }
        }
    }

    // --- Reflection / queries + misc ---

    void RemapEntityReferences(ECS::FRegistry& Registry, ECS::FEntity Entity, const THashMap<ECS::FEntity, ECS::FEntity>& Map, bool bClearUnmapped)
    {
        for (Lumina::ECS::FSparseSet* Storage : Registry.GetActiveStorages())
        {
            if (Storage->Contains(Entity))
            {
                RemapEntityReferences(FindComponentStructByTypeId(Storage->GetTypeInfo().TypeID), Storage->GetRaw(Entity), Map, bClearUnmapped);
            }
        }
    }

    void RemapEntityReferences(const CStruct* Struct, void* Value, const THashMap<ECS::FEntity, ECS::FEntity>& Map, bool bClearUnmapped)
    {
        if (Struct == nullptr || Value == nullptr)
        {
            return;
        }
        auto Visit = [&](uint32& Handle)
        {
            RemapEntityHandle(Handle, Map, bClearUnmapped);
        };
        ForEachEntityRefInComponent(Struct, Value, Visit);

        // A held value cannot be read until its type returns, so it records the remap instead.
        if (Struct == SEntityScriptComponent::StaticStruct())
        {
            for (SHeldValue& Held : static_cast<SEntityScriptComponent*>(Value)->Pending)
            {
                Held.RemapEntities(Map, bClearUnmapped);
            }
        }
        else if (Struct == SMissingComponents::StaticStruct())
        {
            for (SHeldValue& Held : static_cast<SMissingComponents*>(Value)->Entries)
            {
                Held.RemapEntities(Map, bClearUnmapped);
            }
        }
    }

    void RemapEntityReferences(CObject* Object, const THashMap<ECS::FEntity, ECS::FEntity>& Map, bool bClearUnmapped)
    {
        if (Object != nullptr)
        {
            RemapEntityReferences(Object->GetClass(), Object, Map, bClearUnmapped);
        }
    }

    void CollectEntityReferences(ECS::FRegistry& Registry, ECS::FEntity Entity, TVector<ECS::FEntity>& Out)
    {
        auto Visit = [&](uint32& Value)
        {
            const ECS::FEntity Referenced = static_cast<ECS::FEntity>(Value);
            if (Referenced != ECS::NullEntity)
            {
                Out.Add(Referenced);
            }
        };
        ForEachEntityRefOnEntity(Registry, Entity, Visit);
    }

    FName NewStableID(FStringView Seed)
    {
        const FGuid Guid = Seed.IsEmpty() ? FGuid::New() : FGuid::NewDeterministic(Seed);
        return FName(Guid.ToShortString());
    }

    void AssignMissingEntityGuids(ECS::FRegistry& Registry, FStringView Seed)
    {
        TVector<ECS::FEntity> Missing;
        Registry.ForEachEntityExcept<SEntityGuidComponent, FTransientEntityTag>([&](ECS::FEntity Entity) { Missing.Add(Entity); });
        for (ECS::FEntity Entity : Missing)
        {
            const FString EntitySeed = Seed.IsEmpty() ? FString() : Format("{}/{}", Seed, Entity.GetIndex());
            Registry.Emplace<SEntityGuidComponent>(Entity).Guid = NewStableID(EntitySeed.View());
        }
    }

    bool IsEntityLocalComponent(uint32 ID)
    {
        return ECS::FComponentTypeRegistry::Get().GetInfo((ECS::FComponentTypeID)ID).bDerived
            || ID == ECS::GetComponentTypeID<FSelectedInEditorComponent>()
            || ID == ECS::GetComponentTypeID<FHideInSceneOutliner>()
            || ID == ECS::GetComponentTypeID<FEditorComponent>()
            || ID == ECS::GetComponentTypeID<FTransientEntityTag>()
            || ID == ECS::GetComponentTypeID<FHiddenInEditorTag>()
            || ID == ECS::GetComponentTypeID<SStreamedEntityComponent>()
            || ID == ECS::GetComponentTypeID<SEntityGuidComponent>();
    }

    bool IsMarkedTransient(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        return Registry.HasAll<FTransientEntityTag>(Entity) && !Registry.HasAll<SStreamedEntityComponent>(Entity);
    }

    void ForEachOwnedDescendant(const ECS::FRegistry& Registry, ECS::FEntity Root, TFunctionRef<void(ECS::FEntity)> Func)
    {
        const SStreamedEntityComponent* RootStreamed = Registry.TryGet<ECS::Read<SStreamedEntityComponent>>(Root);
        const ECS::FEntity RootLevel = RootStreamed != nullptr ? RootStreamed->Instance : ECS::NullEntity;
        Registry.GetHierarchy().ForEachDescendantPruned(Root, [&](ECS::FEntity Entity)
        {
            const SStreamedEntityComponent* Streamed = Registry.TryGet<ECS::Read<SStreamedEntityComponent>>(Entity);
            if (Streamed != nullptr && Streamed->Instance != RootLevel)
            {
                return false;
            }
            Func(Entity);
            return true;
        });
    }

    void CopyEntities(ECS::FRegistry& Source, ECS::FRegistry& Dest, THashMap<ECS::FEntity, ECS::FEntity>& OutMap,
        const TVector<ECS::FEntity>* SourceEntities, bool(*ExtraSkipStorage)(uint32), const THashMap<ECS::FEntity, ECS::FEntity>* AlreadyInDest)
    {
        if (SourceEntities != nullptr)
        {
            for (ECS::FEntity SrcE : *SourceEntities)
            {
                if (Source.IsValid(SrcE))
                {
                    OutMap[SrcE] = Dest.Create();
                }
            }
        }
        else
        {
            Source.ForEachEntity([&](ECS::FEntity SrcE)
            {
                OutMap[SrcE] = Dest.Create();
            });
        }

        for (Lumina::ECS::FSparseSet* SrcSetPtr : Source.GetActiveStorages())
        {
            const Lumina::ECS::FComponentTypeID ID = SrcSetPtr->GetTypeInfo().TypeID;
            Lumina::ECS::FSparseSet& SrcSet = *SrcSetPtr;
            if (IsEntityLocalComponent(ID)
                || ID == ECS::GetComponentTypeID<SRigidBodyComponent>()
                || (ExtraSkipStorage != nullptr && ExtraSkipStorage(ID)))
            {
                continue;
            }

            CStruct* CompStruct = FindComponentStructByTypeId(ID);
            if (CompStruct == nullptr)
            {
                continue;
            }
            const FComponentOps* Ops = CompStruct->GetComponentOps();

            for (ECS::FEntity SrcE : SrcSet)
            {
                auto It = OutMap.Find(SrcE);
                if (It == nullptr)
                {
                    continue;
                }

                ECS::FEntity DestE = (*It);
                void* SrcCompPtr = SrcSet.GetRaw(SrcE);

                // Each tag has its own storage, and copied by type alone every tag of an entity would land in one unnamed slot.
                if (ID == ECS::GetComponentTypeID<STagComponent>())
                {
                    const STagComponent& Tag = *static_cast<const STagComponent*>(SrcCompPtr);
                    Dest.NamedStorage<STagComponent>(Tag.Tag).EmplaceOrReplace(DestE, Tag);
                    continue;
                }

                Ops->EmplaceCopy(Dest, DestE, SrcCompPtr);
            }
        }

        // Copying the live body id makes the physics scene skip creation as already existing.
        for (auto& [SrcE, DestE] : OutMap)
        {
            if (const SRigidBodyComponent* SrcBody = Source.TryGet<SRigidBodyComponent>(SrcE))
            {
                SRigidBodyComponent NewBody = *SrcBody;
                Dest.EmplaceOrReplace<SRigidBodyComponent>(DestE, NewBody);
            }
        }

        // A link whose parent was not copied is dropped, so that child becomes a root of the copy.
        const ECS::FHierarchy& SourceHierarchy = Source.GetHierarchy();
        TVector<uint32> SiblingIndices;
        SourceHierarchy.BuildSiblingIndices(SiblingIndices);

        FParentLinks Links;
        for (const auto& [SrcE, DestE] : OutMap)
        {
            const auto ParentIt = OutMap.Find(SourceHierarchy.GetParent(SrcE));
            if (ParentIt != nullptr)
            {
                Links.Links.Emplace(DestE, (*ParentIt), SiblingIndices[SrcE.GetIndex()]);
            }
        }
        Links.Apply(Dest);

        // References escaping the copied set are cleared, so a stale id cannot alias an unrelated entity.
        THashMap<ECS::FEntity, ECS::FEntity> Known;
        if (AlreadyInDest != nullptr)
        {
            Known = *AlreadyInDest;
            for (const auto& [SrcE, DestE] : OutMap)
            {
                Known[SrcE] = DestE;
            }
        }
        for (auto& [SrcE, DestE] : OutMap)
        {
            RemapEntityReferences(Dest, DestE, AlreadyInDest != nullptr ? Known : OutMap, /*bClearUnmapped*/ true);
        }
    }
}
