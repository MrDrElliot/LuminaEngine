#include "RuntimePCH.h"
#include "World/ECS/Registry.h"
#include "Memory/Memcpy.h"
#include "EntityUtils.h"
#include "Components/CharacterComponent.h"
#include "Components/DirtyComponent.h"
#include "Components/EditorComponent.h"
#include "Components/EntityGuidComponent.h"
#include "Components/EntityTags.h"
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
                if (Set.IsEmpty())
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
    static bool SerializeEntityWrite(FArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity& Entity, const FComponentTypeCache* Cache);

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

    bool SerializeEntity(FArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity& Entity, FParentLinks* Links)
    {
        if (Ar.IsWriting())
        {
            return SerializeEntityWrite(Ar, Registry, Entity, nullptr);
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

    static bool SerializeEntityWrite(FArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity& Entity, const FComponentTypeCache* Cache)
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
            if (!Entry.Set->Contains(Entity))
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

    bool SerializeRegistry(FArchive& Ar, ECS::FRegistry& Registry, bool (*ShouldWrite)(const ECS::FRegistry&, ECS::FEntity))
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

                bool bSuccess = SerializeEntityWrite(Ar, Registry, Entity, &TypeCache);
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

                MarkTransformDirty(Registry, NewEntity);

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

    bool EntityHasTag(const FName& Tag, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        return Registry.NamedStorage<STagComponent>(Tag).Contains(Entity);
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

        ClearEntityTag(Registry, Entity);
        if (!Tag.IsNone())
        {
            Registry.NamedStorage<STagComponent>(Tag).Emplace(Entity).Tag = Tag;
        }
    }

    void ClearEntityTag(ECS::FRegistry& Registry, ECS::FEntity Entity)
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
    
    // --- Hierarchy ---

    void ReparentEntity(ECS::FRegistry& Registry, ECS::FEntity Child, ECS::FEntity Parent, bool bPreserveWorld)
    {
        if (Child == Parent)
        {
            LOG_ERROR("Cannot parent an entity to itself!");
            return;
        }

        if (Child == ECS::NullEntity)
        {
            LOG_ERROR("Cannot parent a null entity!");
            return;
        }

        if (Parent != ECS::NullEntity && Registry.GetHierarchy().IsDescendantOf(Parent, Child))
        {
            LOG_ERROR("Cannot create circular hierarchy - parent is a descendant of child!");
            return;
        }

        STransformComponent& ChildTransform = Registry.Get<STransformComponent>(Child);

        if (Registry.GetHierarchy().GetParent(Child) == Parent)
        {
            return;
        }

        FTransform NewLocalTransform;
        if (bPreserveWorld)
        {
            const FTransform ChildWorld = ChildTransform.ComputeWorldTransform();
            NewLocalTransform = Parent != ECS::NullEntity
                ? ChildWorld.GetRelativeTo(Registry.Get<ECS::Read<STransformComponent>>(Parent).ComputeWorldTransform())
                : ChildWorld;
        }

        // RemoveFromParent bakes the world into the local, which would undo a caller asking to keep its local.
        if (Registry.GetHierarchy().GetParent(Child) != ECS::NullEntity)
        {
            Registry.DetachFromParent(Child);
        }

        if (Parent != ECS::NullEntity)
        {
            Registry.AttachChild(Child, Parent);
        }

        if (Parent != ECS::NullEntity && Registry.HasAny<SDisabledTag>(Parent))
        {
            if (!Registry.HasAny<SDisabledTag>(Child))
            {
                Registry.Emplace<SDisabledTag>(Child);
            }
        }

        if (bPreserveWorld)
        {
            ChildTransform.SetLocalTransform(NewLocalTransform); // marks the transform dirty
        }
        else
        {
            // Keep the replicated local; recompose world under the new parent next resolve.
            MarkTransformDirty(Registry, Child);
        }

        // An attachment change may have to reach clients, which is the netcode's business.
        if (INetworkRuntime* NetRuntime = GetNetworkRuntime())
        {
            if (CWorld** WorldPtr = Registry.Ctx().Find<CWorld*>())
            {
                NetRuntime->OnEntityAttachmentChanged(*WorldPtr, Child);
            }
        }
    }

    void DestroyEntityHierarchy(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        if (Entity == ECS::NullEntity || !Registry.IsValid(Entity))
        {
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

    void DetachImmediateChildren(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        Registry.GetHierarchy().ForEachChild(Entity, [&](ECS::FEntity Child)
        {
            RemoveFromParent(Registry, Child);
        });
    }

    void RemoveFromParent(ECS::FRegistry& Registry, ECS::FEntity Child)
    {
        if (Registry.GetHierarchy().GetParent(Child) == ECS::NullEntity)
        {
            return;
        }

        // Snapshot the world transform while the parent chain is intact; see SetEntityWorldTransform.
        FTransform WorldSnapshot;
        bool bHasTransform = false;
        if (const STransformComponent* TransformComponent = Registry.TryGet<ECS::Read<STransformComponent>>(Child))
        {
            WorldSnapshot = TransformComponent->ComputeWorldTransform();
            bHasTransform = true;
        }

        Registry.DetachFromParent(Child);

        // Bake the snapshot back as local so the detached entity keeps its world placement.
        if (bHasTransform)
        {
            SetEntityWorldTransform(Registry, Child, WorldSnapshot);
        }
    }

    bool HasComponent(ECS::FRegistry& Registry, ECS::FEntity Entity, const CStruct* Type)
    {
        const FComponentOps* Ops = Type != nullptr ? Type->GetComponentOps() : nullptr;
        return Ops != nullptr && Ops->Has(Registry, Entity) != 0;
    }
    
    // The propagation's own state, behind the part the header lets a component read inline.
    struct CACHE_ALIGN FTransformPropagationState : FTransformPropagation
    {
        FMutex ResolveGuard;

        // Preorder slots of the changed hierarchical rows, one list per worker, then the subtree ranges that cover them.
        TVector<TVector<uint32>>      HierBySlot;
        TVector<uint32>               HierScratch;
        TVector<uint32>               RangeStarts;
        TVector<uint8>                SlotMarks;
        TVector<STransformComponent*> SlotTransforms;
        TVector<uint32>               SlotRows;

        FTransformPropagationState()
        {
            HierBySlot.SetNum(Jobs::IsRuntimeRunning() ? Jobs::GetNumThreadSlots() : 1);
        }
    };

    namespace
    {
        // Rows per scan job, so a quiet pool of a few thousand transforms stays on the calling thread.
        constexpr uint32 kPropagateScanChunk = 16384;

        // The rebind inside re-derives bIsFlat, both ways.
        void OnHierarchyChanged(FTransformPropagationState*, ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            MarkTransformDirty(Registry, Entity);
        }

        const FTransformPropagationState* FindPropagationState(const ECS::FRegistry& Registry)
        {
            const TUniquePtr<FTransformPropagationState>* Holder = Registry.Ctx().Find<TUniquePtr<FTransformPropagationState>>();
            return Holder != nullptr ? Holder->get() : nullptr;
        }

        FTransformPropagationState* EnsurePropagationState(ECS::FRegistry& Registry)
        {
            if (TUniquePtr<FTransformPropagationState>* Holder = Registry.Ctx().Find<TUniquePtr<FTransformPropagationState>>())
            {
                return Holder->get();
            }

            FTransformPropagationState& State = *Registry.Ctx().Emplace<TUniquePtr<FTransformPropagationState>>(MakeUnique<FTransformPropagationState>());
            State.PropagatedTick.store(ECS::FSparseSet::AdvanceChangeTick(), std::memory_order_release);
            Registry.OnHierarchyChanged().Connect<&OnHierarchyChanged>(&State);

            // A load links children before this state exists, so they raised no signal and would keep a never-propagated world transform.
            const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
            if (Hierarchy.NumLinked() != 0)
            {
                Hierarchy.EnsureOrder();
                for (ECS::FEntity Linked : Hierarchy.GetOrder())
                {
                    OnHierarchyChanged(&State, Registry, Linked);
                }
            }
            return &State;
        }
    }

    FTransformPropagation* EnsureTransformPropagation(ECS::FRegistry& Registry)
    {
        return EnsurePropagationState(Registry);
    }

    bool IsEntityTransformFlat(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        return !Registry.GetHierarchy().IsLinked(Entity);
    }

    bool HasUnpropagatedTransforms(const ECS::FRegistry& Registry)
    {
        const FTransformPropagationState* State = FindPropagationState(Registry);
        const ECS::FSparseSet* Pool = Registry.FindStorage(ECS::GetComponentTypeID<STransformComponent>());
        return State != nullptr && Pool != nullptr && Pool->HasAnyChangeSince(State->PropagatedTick.load(std::memory_order_acquire));
    }

    void CollectChangedSince(const ECS::FSparseSet& Pool, uint32 Since, TVector<ECS::FEntity>& Out)
    {
        Out.Reset();
        if (!Pool.HasAnyChangeSince(Since))
        {
            return;
        }

        const uint32 NumRows   = Pool.GetDenseSize();
        const uint32 NumChunks = (NumRows + kPropagateScanChunk - 1u) / kPropagateScanChunk;
        if (NumChunks <= 1u || !Jobs::IsRuntimeRunning())
        {
            Pool.ForEachChangedSince(Since, [&](ECS::FEntity Entity, uint32) { Out.Add(Entity); });
            return;
        }

        // Counted, then written at each chunk's offset, so the workers share no list and the result keeps dense order.
        TVector<uint32> Offsets;
        Offsets.Init(0u, (int32)NumChunks + 1);
        const auto ChunkEnd = [&](uint32 Chunk) { return Math::Min(NumRows, (Chunk + 1u) * kPropagateScanChunk); };
        Jobs::ParallelFor(NumChunks, [&](uint32 Chunk)
        {
            uint32 Count = 0;
            Pool.ForEachChangedSince(Since, [&](ECS::FEntity, uint32) { ++Count; }, Chunk * kPropagateScanChunk, ChunkEnd(Chunk));
            Offsets[(int32)Chunk + 1] = Count;
        }, 1);
        for (uint32 Chunk = 0; Chunk < NumChunks; ++Chunk)
        {
            Offsets[(int32)Chunk + 1] += Offsets[(int32)Chunk];
        }

        Out.SetNum((int32)Offsets.Last());
        Jobs::ParallelFor(NumChunks, [&](uint32 Chunk)
        {
            ECS::FEntity* Write = Out.GetData() + Offsets[(int32)Chunk];
            Pool.ForEachChangedSince(Since, [&](ECS::FEntity Entity, uint32) { *Write++ = Entity; }, Chunk * kPropagateScanChunk, ChunkEnd(Chunk));
        }, 1);
    }

    FTransform ComputeWorldTransform(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const auto XFormStorage = Registry.FindStorage<STransformComponent>();
        if (!XFormStorage || !XFormStorage.Contains(Entity))
        {
            return FTransform();
        }
        const ECS::FSparseSet& Pool = *XFormStorage.GetSet();
        const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();

        // With no propagation yet, no parented world transform was ever written, so the whole chain is composed.
        const FTransformPropagationState* State = FindPropagationState(Registry);
        const uint32 Propagated = State != nullptr ? State->PropagatedTick.load(std::memory_order_acquire) : 0u;
        const auto IsStale = [&](ECS::FEntity Link) { return State == nullptr || Pool.HasChangedSince(Link, Propagated); };

        // Everything above the highest ancestor stamped since the last propagation still has a current world, so the walk stops being needed there.
        TInlineVector<ECS::FEntity, 64> Chain;
        int32 TopmostStale = -1;

        ECS::FEntity Current = Entity;
        while (Current != ECS::NullEntity)
        {
            if (IsStale(Current))
            {
                TopmostStale = Chain.Num();
            }
            Chain.Add(Current);

            const ECS::FEntity Parent = Hierarchy.GetParent(Current);
            if (Parent == ECS::NullEntity || !Registry.IsValid(Parent) || !XFormStorage.Contains(Parent))
            {
                break;
            }
            Current = Parent;
        }

        if (TopmostStale < 0)
        {
            return XFormStorage.Read(Entity).GetWorldTransform();
        }

        FTransform World = XFormStorage.Read(Chain[TopmostStale]).LocalTransform;
        if (TopmostStale + 1 < Chain.Num())
        {
            World = XFormStorage.Read(Chain[TopmostStale + 1]).GetWorldTransform() * World;
        }
        for (int32 i = TopmostStale - 1; i >= 0; --i)
        {
            World = World * XFormStorage.Read(Chain[i]).LocalTransform;
        }
        return World;
    }

    namespace
    {
        void PropagateChangedSince(ECS::FRegistry& Registry, FTransformPropagationState& State, uint32 Since, uint32 Now)
        {
            auto TransformStorage = Registry.GetStorage<STransformComponent>();
            ECS::FSparseSet& Pool = *TransformStorage.GetSet();

            const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
            const bool bAnyHierarchy = Hierarchy.NumLinked() != 0;
            if (bAnyHierarchy)
            {
                Hierarchy.EnsureOrder();
            }

            for (TVector<uint32>& Slot : State.HierBySlot)
            {
                Slot.Reset();
            }

            // Bevy's mark step. A changed flat row is already current, since its world is its local, so only hierarchy rows seed a subtree.
            const uint32 NumRows = Pool.GetDenseSize();
            auto ScanChunk = [&](const Jobs::FRange& Chunk)
            {
                uint32 Worker = Jobs::GetThreadSlot();
                if (Worker >= static_cast<uint32>(State.HierBySlot.Num())) { Worker = 0; }
                TVector<uint32>& WorkerSlots = State.HierBySlot[Worker];

                Pool.ForEachChangedSince(Since, [&](ECS::FEntity Entity, uint32 Row)
                {
                    const uint32 OrderSlot = bAnyHierarchy ? Hierarchy.GetSlotOfLive(Entity) : ECS::FHierarchy::NoSlot;
                    if (OrderSlot != ECS::FHierarchy::NoSlot)
                    {
                        WorkerSlots.Add(OrderSlot);
                        return;
                    }
                    // A cleared bIsFlat outlives the link it described until the next bind, and reads WorldTransform until then.
                    STransformComponent& Transform = TransformStorage.GetAtDense(Row);
                    if (!Transform.bIsFlat)
                    {
                        Transform.WorldTransform = Transform.LocalTransform;
                    }
                }, Chunk.Start, Chunk.End);
            };

            LUMINA_PROFILE_VALUE("Transform/Rows", NumRows);
            if (NumRows > kPropagateScanChunk)
            {
                LUMINA_PROFILE_SECTION("ScanChanged");
                Jobs::ParallelFor(NumRows, ScanChunk, kPropagateScanChunk);
            }
            else
            {
                ScanChunk(Jobs::FRange{ 0, NumRows, 0 });
            }

            TVector<uint32>& DirtySlots = State.HierScratch;
            DirtySlots.Reset();
            {
                size_t Total = 0;
                for (const TVector<uint32>& Slot : State.HierBySlot)
                {
                    Total += Slot.Num();
                }

                DirtySlots.Reserve(IntCastChecked<int32>(Total));
                for (const TVector<uint32>& Slot : State.HierBySlot)
                {
                    DirtySlots.Append(Slot);
                }
            }

            if (DirtySlots.IsEmpty())
            {
                return;
            }

            const TVector<ECS::FEntity>& Order = Hierarchy.GetOrder();
            const TVector<uint32>& SubtreeSizes = Hierarchy.GetSubtreeSizes();
            const TVector<uint32>& ParentSlots  = Hierarchy.GetParentSlots();

            // Ascending slots make a changed descendant of a changed ancestor fall inside the ancestor's range.
            TVector<uint32>& RangeStarts = State.RangeStarts;
            RangeStarts.Reset();
            uint32 RangeTotal = 0;

            constexpr size_t SortedDirtyRatio = 16;
            if (DirtySlots.Num() * SortedDirtyRatio < static_cast<size_t>(Order.Num()))
            {
                Algo::Sort(DirtySlots);

                uint32 CoveredEnd = 0;
                for (const uint32 Slot : DirtySlots)
                {
                    if (Slot < CoveredEnd)
                    {
                        continue;
                    }
                    RangeStarts.Add(Slot);
                    CoveredEnd = Slot + SubtreeSizes[Slot];
                    RangeTotal += SubtreeSizes[Slot];
                }
            }
            else
            {
                // Most of the tree changed, so one pass over a mark per slot beats sorting the slots.
                TVector<uint8>& Marks = State.SlotMarks;
                Marks.Init(0, Order.Num());
                for (const uint32 Slot : DirtySlots)
                {
                    Marks[Slot] = 1;
                }

                const uint32 NumSlots = (uint32)Order.Num();
                for (uint32 Slot = 0; Slot < NumSlots;)
                {
                    if (Marks[Slot] == 0)
                    {
                        ++Slot;
                        continue;
                    }
                    RangeStarts.Add(Slot);
                    RangeTotal += SubtreeSizes[Slot];
                    Slot += SubtreeSizes[Slot];
                }
            }

            TVector<STransformComponent*>& SlotTransforms = State.SlotTransforms;
            if (SlotTransforms.Num() < Order.Num())
            {
                SlotTransforms.SetNum(Order.Num());
            }

            // Like Bevy's set_if_neq, a world transform that comes out the same leaves its row unstamped, so readers of Changed skip it.
            auto ResolveRange = [&](uint32 RangeIndex)
            {
                const uint32 Begin = RangeStarts[RangeIndex];
                const uint32 End   = Begin + SubtreeSizes[Begin];

                // Every parent inside the range was written earlier in this walk, so only the head looks outside it.
                const uint32 HeadParent = ParentSlots[Begin];
                const STransformComponent* HeadParentTransform = HeadParent != ECS::FHierarchy::NoSlot ? TransformStorage.TryRead(Order[HeadParent]) : nullptr;

                for (uint32 Slot = Begin; Slot < End; ++Slot)
                {
                    const uint32 Row = Pool.FindLiveDense(Order[Slot]);
                    STransformComponent* T = Row != ECS::FSparseSet::InvalidDenseIndex ? &TransformStorage.GetAtDense(Row) : nullptr;
                    SlotTransforms[Slot] = T;
                    if (T == nullptr)
                    {
                        continue;
                    }

                    const FTransform* ParentWorld = nullptr;
                    if (Slot == Begin)
                    {
                        ParentWorld = HeadParentTransform != nullptr ? &HeadParentTransform->GetWorldTransform() : nullptr;
                    }
                    else if (const STransformComponent* InRange = SlotTransforms[ParentSlots[Slot]])
                    {
                        ParentWorld = &InRange->WorldTransform;
                    }

                    const FTransform World = ParentWorld != nullptr ? *ParentWorld * T->LocalTransform : T->LocalTransform;
                    if (!(World == T->WorldTransform))
                    {
                        T->WorldTransform = World;
                        Pool.SetChangeTickAt(Row, Now);
                    }
                }
            };

            Pool.NoteStampTick(Now);

            LUMINA_PROFILE_VALUE("Transform/Ranges", RangeStarts.Num());
            LUMINA_PROFILE_VALUE("Transform/RangeEntities", RangeTotal);
            if (RangeTotal > 1000 && RangeStarts.Num() > 1)
            {
                LUMINA_PROFILE_SECTION("ResolveRanges");
                Jobs::ParallelFor((uint32)RangeStarts.Num(), [&](uint32 RangeIndex) { ResolveRange(RangeIndex); });
            }
            else
            {
                for (uint32 RangeIndex = 0; RangeIndex < (uint32)RangeStarts.Num(); ++RangeIndex)
                {
                    ResolveRange(RangeIndex);
                }
            }
        }
    }

    void PropagateTransforms(ECS::FRegistry& Registry)
    {
        LUMINA_PROFILE_SCOPE();

        ValidateSystemAccess(static_cast<uint32>(ECS::GetComponentTypeID<STransformComponent>()), true, "Write<STransformComponent>");

        FTransformPropagationState& State = *EnsurePropagationState(Registry);
        FScopeLock ResolveLock(State.ResolveGuard);

        auto TransformStorage = Registry.GetStorage<STransformComponent>();
        ECS::FSparseSet& Pool = *TransformStorage.GetSet();
        const uint32 Since = State.PropagatedTick.load(std::memory_order_relaxed);
        if (!Pool.HasAnyChangeSince(Since))
        {
            return;
        }

        // Every write before this call stamped at most Now, and the world transforms written below stamp Now, so the next pass sees neither again.
        const uint32 Now = ECS::FSparseSet::AdvanceChangeTick();
        PropagateChangedSince(Registry, State, Since, Now);
        State.PropagatedTick.store(Now, std::memory_order_release);
    }

    // --- Entity transform accessors ---

    FQuat GetEntityRotation(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        auto* Transform = Registry.TryGet<ECS::Read<STransformComponent>>(Entity);
        return Transform ? Transform->ComputeWorldTransform().GetRotation() : FQuat{};
    }

    FVector3 GetEntityScale(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        auto* Transform = Registry.TryGet<ECS::Read<STransformComponent>>(Entity);
        return Transform ? Transform->ComputeWorldTransform().GetScale() : FVector3{};
    }

    void SetEntityScale(ECS::FRegistry& Registry, ECS::FEntity Entity, const FVector3& Scale)
    {
        if (const STransformComponent* Transform = Registry.TryGet<ECS::Read<STransformComponent>>(Entity))
        {
            FTransform NewLocal = Transform->LocalTransform;
            NewLocal.SetScale(Scale);
            SetEntityLocalTransformIfChanged(Registry, Entity, NewLocal);
        }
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

    void SetEntityWorldRotation(ECS::FRegistry& Registry, ECS::FEntity Entity, const FQuat& WorldRotation)
    {
        const STransformComponent* Transform = Registry.TryGet<ECS::Read<STransformComponent>>(Entity);
        if (Transform == nullptr)
        {
            return;
        }

        FQuat LocalRotation = WorldRotation;
        if (const ECS::FEntity ParentEntity = Registry.GetHierarchy().GetParent(Entity); ParentEntity != ECS::NullEntity)
        {
            if (const STransformComponent* Parent = Registry.TryGet<ECS::Read<STransformComponent>>(ParentEntity))
            {
                LocalRotation = Parent->ComputeWorldTransform().InverseTransformRotation(WorldRotation);
            }
        }

        FTransform NewLocal = Transform->LocalTransform;
        NewLocal.SetRotation(LocalRotation);
        SetEntityLocalTransformIfChanged(Registry, Entity, NewLocal);
    }

    void SetEntityWorldTransform(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& WorldTransform)
    {
        FTransform NewLocal = WorldTransform;
        if (const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Entity); Parent != ECS::NullEntity)
        {
            if (const STransformComponent* ParentTransform = Registry.TryGet<ECS::Read<STransformComponent>>(Parent))
            {
                NewLocal = WorldTransform.GetRelativeTo(ParentTransform->ComputeWorldTransform());
            }
        }
        SetEntityLocalTransformIfChanged(Registry, Entity, NewLocal);
    }

    bool SetEntityLocalTransformIfChanged(ECS::FRegistry& Registry, ECS::FEntity Entity, const FTransform& LocalTransform)
    {
        ValidateSystemAccess(static_cast<uint32>(ECS::GetComponentTypeID<STransformComponent>()), true, "Write<STransformComponent>");

        // Read first, so gameplay re-asserting a pose every frame never stamps the entity and its subtree as moved.
        const STransformComponent* Current = Registry.TryGet<ECS::Read<STransformComponent>>(Entity);
        if (Current == nullptr || Current->LocalTransform == LocalTransform)
        {
            return false;
        }
        Registry.Get<STransformComponent>(Entity).SetLocalTransform(LocalTransform);
        return true;
    }

    void DestroyEntity(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        Registry.Destroy(Entity);
    }

    FName NewStableID(FStringView Seed)
    {
        const FGuid Guid = Seed.IsEmpty() ? FGuid::New() : FGuid::NewDeterministic(Seed);
        return FName(Guid.ToShortString());
    }

    void AssignMissingEntityGuids(ECS::FRegistry& Registry, FStringView Seed)
    {
        TVector<ECS::FEntity> Missing;
        Registry.ForEachEntityExcept<SEntityGuidComponent>([&](ECS::FEntity Entity) { Missing.Add(Entity); });
        for (ECS::FEntity Entity : Missing)
        {
            const FString EntitySeed = Seed.IsEmpty() ? FString() : Format("{}/{}", Seed, Entity.GetIndex());
            Registry.Emplace<SEntityGuidComponent>(Entity).Guid = NewStableID(EntitySeed.View());
        }
    }

    void SetEntityBodyType(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        Registry.EmplaceOrReplace<FNeedsPhysicsBodyUpdate>(Entity);
    }

    void MarkTransformDirty(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        // Before the stamp, since a state created after it would start past the stamp and miss it.
        EnsurePropagationState(Registry);

        // Mutable access is the change, as with any other write.
        if (STransformComponent* Transform = Registry.TryGet<STransformComponent>(Entity))
        {
            // A bit-copied component points at its source registry and that entity.
            Transform->Bind(Registry, Entity);
        }
    }
}
