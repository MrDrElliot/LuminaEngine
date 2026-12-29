#include "RuntimePCH.h"
#include "WorldSaveState.h"

#include "SaveGameArchive.h"
#include "SaveGameComponent.h"
#include "Core/Object/Class.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptableObject.h"
#include "World/ECS/CommandBus.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/LevelInstanceComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TagComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Subsystems/LevelStreamingSubsystem.h"
#include "World/Subsystems/SaveGameSubsystem.h"
#include "World/World.h"

namespace Lumina::SaveGame
{
    namespace
    {
        constexpr uint32 WorldStateMagic   = 0x5357534C;
        constexpr uint32 WorldStateVersion = 2;
        constexpr uint32 StreamedLevelsVersion = 2;
        constexpr uint32 StreamedLevelMagic = 0x534C5653;

        // Version plus one per entity slot, so a zero is a slot the level never filled.
        struct FLevelEntities
        {
            TVector<uint32> VersionPlusOne;
        };

        enum class EMatch : uint8
        {
            LevelId,
            SaveKey,
            NamePath,
            Respawn,
        };

        struct FRecord
        {
            ECS::FEntity Saved;
            EMatch       Match = EMatch::LevelId;
            FString      Key;
            ECS::FEntity SavedParent;
        };

        struct FComponentEntry
        {
            ECS::FSparseSet* Set    = nullptr;
            CStruct*         Struct = nullptr;
        };

        bool ReadCount(FArchive& Ar, uint32& Count, const char* What)
        {
            Ar << Count;
            if (Ar.HasError() || !Ar.CanHoldCount(Count))
            {
                LOG_ERROR("Save game: {} count {} is more than the file holds, so it is damaged.", What, Count);
                Ar.SetHasError(true);
                return false;
            }
            return true;
        }

        void SerializeTransform(FArchive& Ar, FTransform& Transform)
        {
            FVector3 Location = Transform.GetLocation();
            FQuat    Rotation = Transform.GetRotation();
            FVector3 Scale    = Transform.GetScale();
            Ar << Location << Rotation << Scale;
            if (Ar.IsReading())
            {
                Transform.SetLocation(Location);
                Transform.SetRotation(Rotation);
                Transform.SetScale(Scale);
            }
        }

        bool IsScriptStruct(const CStruct* Struct)
        {
            return Struct == SEntityScriptComponent::StaticStruct();
        }

        // A script whose class has a SaveGame field, counted by class so a load can tell two of the same apart.
        template<typename TFunc>
        void ForEachSavedScript(ECS::FRegistry& Registry, ECS::FEntity Entity, TFunc&& Func)
        {
            SEntityScriptComponent* Component = Registry.TryGet<SEntityScriptComponent>(Entity);
            if (Component == nullptr)
            {
                return;
            }
            THashMap<const CClass*, uint32> Ordinals;
            for (const TStrongObjectPtr<CEntityScript>& Held : Component->Scripts)
            {
                CEntityScript* Script = Held.Get();
                if (Script == nullptr || !HasSaveGameProperties(Script->GetClass()))
                {
                    continue;
                }
                Func(Script, Ordinals[Script->GetClass()]++);
            }
        }

        CEntityScript* FindScript(ECS::FRegistry& Registry, ECS::FEntity Entity, const CClass* Class, uint32 Ordinal)
        {
            SEntityScriptComponent* Component = Registry.TryGet<SEntityScriptComponent>(Entity);
            if (Component == nullptr)
            {
                return nullptr;
            }
            for (const TStrongObjectPtr<CEntityScript>& Held : Component->Scripts)
            {
                CEntityScript* Script = Held.Get();
                if (Script != nullptr && Script->GetClass() == Class && Ordinal-- == 0)
                {
                    return Script;
                }
            }
            return nullptr;
        }

        TVector<FComponentEntry> GatherComponents(ECS::FRegistry& Registry, bool bSaveGameOnly)
        {
            TVector<FComponentEntry> Entries;
            for (ECS::FSparseSet* Set : Registry.GetActiveStorages())
            {
                if (Set->IsEmpty() || Set->GetTypeInfo().bDerived)
                {
                    continue;
                }
                CStruct* Struct = FindComponentStructByTypeId(Set->GetTypeInfo().TypeID);
                if (Struct == nullptr || Struct->GetComponentOps() == nullptr)
                {
                    continue;
                }
                if (bSaveGameOnly && (IsScriptStruct(Struct) || !HasSaveGameProperties(Struct)))
                {
                    continue;
                }
                Entries.Emplace(Set, Struct);
            }
            return Entries;
        }

        // The game rebuilds it, or its level streams it in again and keeps its state in that level's own block.
        bool IsTransient(const ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            return Registry.HasAll<FTransientEntityTag>(Entity);
        }

        bool IsRespawnable(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            const SSaveGameComponent* Marker = Registry.TryGet<ECS::Read<SSaveGameComponent>>(Entity);
            return Marker != nullptr && Marker->bRespawn && Marker->SaveKey.IsNone() && !IsLevelEntity(Registry, Entity) && !IsTransient(Registry, Entity);
        }

        bool HasSaveData(ECS::FRegistry& Registry, ECS::FEntity Entity, const TVector<FComponentEntry>& SaveGameComponents)
        {
            if (Registry.HasAll<SSaveGameComponent>(Entity))
            {
                return true;
            }
            for (const FComponentEntry& Entry : SaveGameComponents)
            {
                if (Entry.Set->Contains(Entity))
                {
                    return true;
                }
            }
            bool bHasScript = false;
            ForEachSavedScript(Registry, Entity, [&](CEntityScript*, uint32) { bHasScript = true; });
            return bHasScript;
        }

        CLevelStreamingSubsystem* LevelStreamingOf(ECS::FRegistry& Registry)
        {
            CWorld** World = Registry.Ctx().Find<CWorld*>();
            return World != nullptr && *World != nullptr ? (*World)->GetLevelStreaming() : nullptr;
        }

        // Roots only, since a respawned entity brings its whole subtree.
        TVector<ECS::FEntity> GatherRespawnRoots(ECS::FRegistry& Registry)
        {
            TVector<ECS::FEntity> Roots;
            const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
            for (ECS::FEntity Entity : Registry.View<SSaveGameComponent>())
            {
                if (!IsRespawnable(Registry, Entity))
                {
                    continue;
                }
                bool bUnderAnother = false;
                for (ECS::FEntity Up = Hierarchy.GetParent(Entity); !Up.IsNull(); Up = Hierarchy.GetParent(Up))
                {
                    if (IsRespawnable(Registry, Up))
                    {
                        bUnderAnother = true;
                        break;
                    }
                }
                if (!bUnderAnother)
                {
                    Roots.Add(Entity);
                }
            }
            return Roots;
        }

        FName EntityName(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            const SNameComponent* Name = Registry.TryGet<ECS::Read<SNameComponent>>(Entity);
            return Name != nullptr ? Name->Name : FName();
        }

        // The key a runtime-built entity is found by when it has no SaveKey, its names from the root down.
        class FEntityNamePaths
        {
        public:

            explicit FEntityNamePaths(ECS::FRegistry& InRegistry)
                : Registry(&InRegistry)
            {}

            FString Get(ECS::FEntity Entity)
            {
                TVector<FString> Segments;
                for (ECS::FEntity Current = Entity; !Current.IsNull(); Current = Registry->GetHierarchy().GetParent(Current))
                {
                    const FName Name = EntityName(*Registry, Current);
                    FString Segment = Name.IsNone() ? FString("?") : FString(*Name);
                    if (const uint32 Ordinal = NameOrdinal(Current, Name); Ordinal > 0)
                    {
                        Segment += Format("#{}", Ordinal);
                    }
                    Segments.Add(Move(Segment));
                }

                FString Path;
                for (int32 Index = Segments.Num(); Index-- > 0;)
                {
                    Path += Segments[Index];
                    if (Index > 0)
                    {
                        Path += "/";
                    }
                }
                return Path;
            }

        private:

            // Earlier same-named siblings, or for a root the same-named roots created before it.
            uint32 NameOrdinal(ECS::FEntity Entity, const FName& Name)
            {
                const ECS::FHierarchy& Hierarchy = Registry->GetHierarchy();
                const ECS::FEntity Parent = Hierarchy.GetParent(Entity);
                if (Parent.IsNull())
                {
                    CountRoots();
                    const auto Found = RootOrdinals.Find(Entity);
                    return Found != nullptr ? (*Found) : 0u;
                }
                uint32 Ordinal = 0;
                for (ECS::FEntity Sibling = Hierarchy.GetFirstChild(Parent); !Sibling.IsNull() && Sibling != Entity; Sibling = Hierarchy.GetNextSibling(Sibling))
                {
                    Ordinal += EntityName(*Registry, Sibling) == Name ? 1u : 0u;
                }
                return Ordinal;
            }

            void CountRoots()
            {
                if (bRootsCounted)
                {
                    return;
                }
                bRootsCounted = true;
                TVector<ECS::FEntity> Roots;
                for (ECS::FEntity Entity : Registry->View<SNameComponent>())
                {
                    if (Registry->GetHierarchy().GetParent(Entity).IsNull())
                    {
                        Roots.Add(Entity);
                    }
                }
                Algo::Sort(Roots, [&](ECS::FEntity A, ECS::FEntity B) { return Registry->GetCreationSerial(A) < Registry->GetCreationSerial(B); });
                THashMap<FName, uint32> Seen;
                for (ECS::FEntity Root : Roots)
                {
                    RootOrdinals.TryAdd(Root, Seen[EntityName(*Registry, Root)]++);
                }
            }

            ECS::FRegistry*                Registry;
            THashMap<ECS::FEntity, uint32> RootOrdinals;
            bool                           bRootsCounted = false;
        };

        class FEntityMatcher
        {
        public:

            explicit FEntityMatcher(ECS::FRegistry& InRegistry)
                : Registry(&InRegistry)
                , NamePaths(InRegistry)
            {}

            ECS::FEntity Find(const FRecord& Record)
            {
                switch (Record.Match)
                {
                case EMatch::LevelId:
                    return Registry->IsValid(Record.Saved) && IsLevelEntity(*Registry, Record.Saved) ? Record.Saved : ECS::NullEntity;
                case EMatch::SaveKey:
                    {
                        BuildKeys();
                        const auto Found = ByKey.Find(Record.Key);
                        return Found != nullptr ? (*Found) : ECS::NullEntity;
                    }
                case EMatch::NamePath:
                    {
                        BuildPaths();
                        const auto Found = ByPath.Find(Record.Key);
                        return Found != nullptr ? (*Found) : ECS::NullEntity;
                    }
                default:
                    return ECS::NullEntity;
                }
            }

        private:

            void BuildKeys()
            {
                if (bKeysBuilt)
                {
                    return;
                }
                bKeysBuilt = true;
                for (ECS::FEntity Entity : Registry->View<SSaveGameComponent>())
                {
                    const FName& Key = Registry->Get<SSaveGameComponent>(Entity).SaveKey;
                    if (!Key.IsNone())
                    {
                        ByKey.TryAdd(FString(*Key), Entity);
                    }
                }
            }

            void BuildPaths()
            {
                if (bPathsBuilt)
                {
                    return;
                }
                bPathsBuilt = true;
                for (ECS::FEntity Entity : Registry->View<SNameComponent>())
                {
                    ByPath.TryAdd(NamePaths.Get(Entity), Entity);
                }
            }

            ECS::FRegistry*              Registry;
            FEntityNamePaths             NamePaths;
            THashMap<FString, ECS::FEntity> ByKey;
            THashMap<FString, ECS::FEntity> ByPath;
            bool                         bKeysBuilt  = false;
            bool                         bPathsBuilt = false;
        };

        void WriteSaveGameBlocks(FArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity,
            const TVector<FComponentEntry>& SaveGameComponents, ESaveGameProperties Which)
        {
            WriteCounted(Ar, [&]
            {
                uint32 Count = 0;
                for (const FComponentEntry& Entry : SaveGameComponents)
                {
                    if (!Entry.Set->Contains(Entity))
                    {
                        continue;
                    }
                    FName Name = Entry.Struct->GetName();
                    Ar << Name;
                    WriteSized(Ar, [&] { SerializeProperties(Ar, Entry.Struct, Entry.Set->GetRaw(Entity), Which); });
                    ++Count;
                }
                return Count;
            });

            WriteCounted(Ar, [&]
            {
                uint32 Count = 0;
                ForEachSavedScript(Registry, Entity, [&](CEntityScript* Script, uint32 Ordinal)
                {
                    FName ClassName = Script->GetClass()->GetName();
                    Ar << ClassName << Ordinal;
                    WriteSized(Ar, [&] { SerializeProperties(Ar, Script->GetClass(), Script, Which); });
                    ++Count;
                });
                return Count;
            });
        }

        void ReadSaveGameBlocks(FArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity, bool bAttachMissingScripts)
        {
            uint32 ComponentCount = 0;
            if (!ReadCount(Ar, ComponentCount, "component"))
            {
                return;
            }
            for (uint32 Index = 0; Index < ComponentCount && !Ar.HasError(); ++Index)
            {
                FName StructName;
                int64 Size = 0;
                Ar << StructName << Size;
                const int64 Start = Ar.Tell();

                CStruct* Struct = FindComponentStruct(*StructName);
                const FComponentOps* Ops = Struct != nullptr ? Struct->GetComponentOps() : nullptr;
                void* Data = Ops != nullptr ? Ops->Emplace(Registry, Entity) : nullptr;
                if (Data != nullptr)
                {
                    SerializeProperties(Ar, Struct, Data, ESaveGameProperties::SaveGame);
                    Ops->Patch(Registry, Entity);
                }
                else
                {
                    LOG_WARN("Save game: component '{}' is gone, so its saved fields are skipped.", *StructName);
                }
                Ar.Seek(Start + Size);
            }

            uint32 ScriptCount = 0;
            if (!ReadCount(Ar, ScriptCount, "script"))
            {
                return;
            }
            for (uint32 Index = 0; Index < ScriptCount && !Ar.HasError(); ++Index)
            {
                FName ClassName;
                uint32 Ordinal = 0;
                int64 Size = 0;
                Ar << ClassName << Ordinal << Size;
                const int64 Start = Ar.Tell();

                CClass* Class = FScriptableRegistry::ResolveClass(ClassName);
                CEntityScript* Script = Class != nullptr ? FindScript(Registry, Entity, Class, Ordinal) : nullptr;
                if (Script == nullptr && Class != nullptr && bAttachMissingScripts)
                {
                    Script = EntityScripts::Attach(Registry, Entity, Class);
                }
                if (Script != nullptr)
                {
                    SerializeProperties(Ar, Class, Script, ESaveGameProperties::SaveGame);
                }
                else
                {
                    LOG_WARN("Save game: script '{}' could not be found or attached, so its saved fields are skipped.", *ClassName);
                }
                Ar.Seek(Start + Size);
            }
        }

        // A bare registry has no world, so nothing is listening.
        void BroadcastToWorld(ECS::FRegistry& Registry, FScriptDelegate CSaveGameSubsystem::* Event)
        {
            CWorld** World = Registry.Ctx().Find<CWorld*>();
            if (World != nullptr && *World != nullptr)
            {
                ((*World)->GetSaveGames()->*Event).Broadcast();
            }
        }

        bool WriteRegistry(FSaveGameArchive& Ar, ECS::FRegistry& Registry)
        {
            BroadcastToWorld(Registry, &CSaveGameSubsystem::OnSaving);

            const TVector<FComponentEntry> AllComponents      = GatherComponents(Registry, false);
            const TVector<FComponentEntry> SaveGameComponents = GatherComponents(Registry, true);
            const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();

            TVector<FRecord> Records;
            THashSet<ECS::FEntity> Covered;

            for (ECS::FEntity Root : GatherRespawnRoots(Registry))
            {
                auto AddRespawn = [&](ECS::FEntity Entity)
                {
                    if (IsTransient(Registry, Entity))
                    {
                        return false;
                    }
                    Records.Emplace(Entity, EMatch::Respawn, FString(), Hierarchy.GetParent(Entity));
                    Covered.Add(Entity);
                    return true;
                };
                AddRespawn(Root);
                Hierarchy.ForEachDescendantPruned(Root, AddRespawn);
            }

            FEntityNamePaths NamePaths(Registry);
            uint32 Unmatchable = 0;
            Registry.ForEachEntity([&](ECS::FEntity Entity)
            {
                if (Covered.Contains(Entity) || IsTransient(Registry, Entity) || !HasSaveData(Registry, Entity, SaveGameComponents))
                {
                    return;
                }

                const SSaveGameComponent* Marker = Registry.TryGet<ECS::Read<SSaveGameComponent>>(Entity);
                FRecord Record;
                Record.Saved = Entity;
                if (Marker != nullptr && !Marker->SaveKey.IsNone())
                {
                    Record.Match = EMatch::SaveKey;
                    Record.Key   = *Marker->SaveKey;
                }
                else if (IsLevelEntity(Registry, Entity))
                {
                    Record.Match = EMatch::LevelId;
                }
                else if (!EntityName(Registry, Entity).IsNone())
                {
                    Record.Match = EMatch::NamePath;
                    Record.Key   = NamePaths.Get(Entity);
                }
                else
                {
                    ++Unmatchable;
                    return;
                }
                Records.Add(Move(Record));
            });

            if (Unmatchable > 0)
            {
                LOG_WARN("Save game: {} runtime entities with SaveGame data have no name, no SaveKey and no SSaveGameComponent, so a load could not find them and they were left out.", Unmatchable);
            }

            uint32 Magic = WorldStateMagic;
            uint32 Version = WorldStateVersion;
            Ar << Magic << Version;

            uint32 RecordCount = (uint32)Records.Num();
            Ar << RecordCount;
            for (FRecord& Record : Records)
            {
                uint8 Match = (uint8)Record.Match;
                Ar << Record.Saved.Value << Match;
                if (Record.Match == EMatch::SaveKey || Record.Match == EMatch::NamePath)
                {
                    Ar << Record.Key;
                }
                if (Record.Match == EMatch::Respawn)
                {
                    Ar << Record.SavedParent.Value;
                }
            }

            TVector<ECS::FEntity> Destroyed;
            if (const FLevelEntities* Level = Registry.Ctx().Find<FLevelEntities>())
            {
                for (int32 Index = 0; Index < Level->VersionPlusOne.Num(); ++Index)
                {
                    const uint32 Stored = Level->VersionPlusOne[Index];
                    const ECS::FEntity Entity(Index, Stored - 1u);
                    if (Stored != 0 && !Registry.IsValid(Entity))
                    {
                        Destroyed.Add(Entity);
                    }
                }
            }
            uint32 DestroyedCount = (uint32)Destroyed.Num();
            Ar << DestroyedCount;
            for (ECS::FEntity& Entity : Destroyed)
            {
                Ar << Entity.Value;
            }

            for (const FRecord& Record : Records)
            {
                const ECS::FEntity Entity = Record.Saved;
                WriteSized(Ar, [&]
                {
                    if (Record.Match == EMatch::Respawn)
                    {
                        WriteCounted(Ar, [&]
                        {
                            uint32 Count = 0;
                            THashSet<CStruct*> Written;
                            for (const FComponentEntry& Entry : AllComponents)
                            {
                                if (!Entry.Set->Contains(Entity) || !Written.TryAdd(Entry.Struct))
                                {
                                    continue;
                                }
                                FName Name = Entry.Struct->GetName();
                                Ar << Name;
                                WriteSized(Ar, [&] { Entry.Struct->SerializeProperties(Ar, Entry.Set->GetRaw(Entity)); });
                                ++Count;
                            }
                            return Count;
                        });
                        WriteSaveGameBlocks(Ar, Registry, Entity, SaveGameComponents, ESaveGameProperties::SaveGameOnly);
                        return;
                    }

                    const SSaveGameComponent* Marker = Registry.TryGet<ECS::Read<SSaveGameComponent>>(Entity);
                    const STransformComponent* Transform = Registry.TryGet<ECS::Read<STransformComponent>>(Entity);
                    bool bTransform = Marker != nullptr && Marker->bSaveTransform && Transform != nullptr;
                    Ar << bTransform;
                    if (bTransform)
                    {
                        FTransform Local = Transform->Transform;
                        SerializeTransform(Ar, Local);
                    }
                    WriteSaveGameBlocks(Ar, Registry, Entity, SaveGameComponents, ESaveGameProperties::SaveGame);
                });
            }

            TVector<TPair<FString, TVector<uint8>>> StreamedLevels;
            if (CLevelStreamingSubsystem* Streaming = LevelStreamingOf(Registry))
            {
                Streaming->CaptureSaveState(StreamedLevels);
            }
            uint32 LevelCount = (uint32)StreamedLevels.Num();
            Ar << LevelCount;
            for (TPair<FString, TVector<uint8>>& Level : StreamedLevels)
            {
                Ar << Level.Key << Level.Value;
            }
            return !Ar.HasError();
        }

        bool ReadRegistry(FSaveGameArchive& Ar, ECS::FRegistry& Registry)
        {
            if (ECS::FCommandBus::ShouldDefer())
            {
                LOG_ERROR("Save game: a world can only be restored from the game thread outside a parallel pass.");
                return false;
            }

            uint32 Magic = 0;
            uint32 Version = 0;
            Ar << Magic << Version;
            if (Magic != WorldStateMagic || Version == 0 || Version > WorldStateVersion)
            {
                LOG_ERROR("Save game: the world state is not one this engine can read (magic {:x}, version {}).", Magic, Version);
                Ar.SetHasError(true);
                return false;
            }

            uint32 RecordCount = 0;
            if (!ReadCount(Ar, RecordCount, "record"))
            {
                return false;
            }
            TVector<FRecord> Records(RecordCount);
            for (FRecord& Record : Records)
            {
                uint8 Match = 0;
                Ar << Record.Saved.Value << Match;
                Record.Match = (EMatch)Match;
                if (Record.Match == EMatch::SaveKey || Record.Match == EMatch::NamePath)
                {
                    Ar << Record.Key;
                }
                if (Record.Match == EMatch::Respawn)
                {
                    Ar << Record.SavedParent.Value;
                }
            }

            uint32 DestroyedCount = 0;
            if (!ReadCount(Ar, DestroyedCount, "destroyed entity"))
            {
                return false;
            }
            TVector<ECS::FEntity> Destroyed(DestroyedCount);
            for (ECS::FEntity& Entity : Destroyed)
            {
                Ar << Entity.Value;
            }
            if (Ar.HasError())
            {
                return false;
            }

            for (ECS::FEntity Entity : Destroyed)
            {
                if (Registry.IsValid(Entity) && IsLevelEntity(Registry, Entity))
                {
                    Registry.Destroy(Entity);
                }
            }

            // What the save respawns replaces what this session spawned, so nothing is doubled.
            for (ECS::FEntity Root : GatherRespawnRoots(Registry))
            {
                if (Registry.IsValid(Root))
                {
                    ECS::Utils::DestroyEntityHierarchy(Registry, Root);
                }
            }

            THashMap<ECS::FEntity, ECS::FEntity> Map;
            TVector<ECS::FEntity> Targets(RecordCount, ECS::NullEntity);
            FEntityMatcher Matcher(Registry);
            uint32 Unmatched = 0;
            for (uint32 Index = 0; Index < RecordCount; ++Index)
            {
                const FRecord& Record = Records[Index];
                const ECS::FEntity Target = Record.Match == EMatch::Respawn ? Registry.Create() : Matcher.Find(Record);
                Targets[Index] = Target;
                if (!Target.IsNull())
                {
                    Map[Record.Saved] = Target;
                }
                else
                {
                    ++Unmatched;
                }
            }
            if (Unmatched > 0)
            {
                LOG_WARN("Save game: {} saved entities have nothing to restore into in this world, so their data is skipped.", Unmatched);
            }

            Ar.TranslateEntity = [&](ECS::FEntity Saved)
            {
                if (const auto Found = Map.Find(Saved); Found != nullptr)
                {
                    return (*Found);
                }
                return Registry.IsValid(Saved) && IsLevelEntity(Registry, Saved) ? Saved : ECS::NullEntity;
            };

            bool bRespawnedAny = false;
            for (uint32 Index = 0; Index < RecordCount && !Ar.HasError(); ++Index)
            {
                const FRecord& Record = Records[Index];
                const ECS::FEntity Target = Targets[Index];
                int64 Size = 0;
                Ar << Size;
                const int64 Start = Ar.Tell();
                if (Target.IsNull())
                {
                    Ar.Seek(Start + Size);
                    continue;
                }

                if (Record.Match == EMatch::Respawn)
                {
                    bRespawnedAny = true;
                    uint32 ComponentCount = 0;
                    if (!ReadCount(Ar, ComponentCount, "component"))
                    {
                        break;
                    }
                    for (uint32 Component = 0; Component < ComponentCount && !Ar.HasError(); ++Component)
                    {
                        FName StructName;
                        int64 ComponentSize = 0;
                        Ar << StructName << ComponentSize;
                        const int64 ComponentStart = Ar.Tell();
                        CStruct* Struct = FindComponentStruct(*StructName);
                        if (const FComponentOps* Ops = Struct != nullptr ? Struct->GetComponentOps() : nullptr)
                        {
                            Ops->EmplaceSerialized(Registry, Target, Ar);
                        }
                        else
                        {
                            LOG_WARN("Save game: component '{}' is gone, so its saved fields are skipped.", *StructName);
                        }
                        Ar.Seek(ComponentStart + ComponentSize);
                    }

                    ReadSaveGameBlocks(Ar, Registry, Target, false);
                }
                else
                {
                    bool bTransform = false;
                    Ar << bTransform;
                    if (bTransform)
                    {
                        FTransform Local;
                        SerializeTransform(Ar, Local);
                        if (STransformComponent* Transform = Registry.TryGet<STransformComponent>(Target))
                        {
                            Transform->SetTransform(Local);
                        }
                    }
                    ReadSaveGameBlocks(Ar, Registry, Target, true);
                }
                Ar.Seek(Start + Size);
            }

            for (uint32 Index = 0; Index < RecordCount; ++Index)
            {
                const FRecord& Record = Records[Index];
                if (Record.Match != EMatch::Respawn || Targets[Index].IsNull() || Record.SavedParent.IsNull())
                {
                    continue;
                }
                const ECS::FEntity Parent = Ar.TranslateEntity(Record.SavedParent);
                if (Registry.IsValid(Parent))
                {
                    Registry.AttachChild(Targets[Index], Parent);
                }
            }
            Ar.TranslateEntity = {};

            // Before the levels, whose scripts may ready here and look an entity up by its tag.
            if (bRespawnedAny)
            {
                ECS::Utils::RebuildTagStorages(Registry);
            }

            if (Version >= StreamedLevelsVersion && !Ar.HasError())
            {
                uint32 LevelCount = 0;
                if (!ReadCount(Ar, LevelCount, "streamed level"))
                {
                    return false;
                }
                THashMap<FString, TVector<uint8>> StreamedLevels;
                for (uint32 Index = 0; Index < LevelCount && !Ar.HasError(); ++Index)
                {
                    FString Key;
                    TVector<uint8> Bytes;
                    Ar << Key << Bytes;
                    StreamedLevels[Move(Key)] = Move(Bytes);
                }
                if (CLevelStreamingSubsystem* Streaming = LevelStreamingOf(Registry); Streaming != nullptr && !Ar.HasError())
                {
                    Streaming->RestoreSaveState(Move(StreamedLevels));
                }
            }

            BroadcastToWorld(Registry, &CSaveGameSubsystem::OnRestored);
            return !Ar.HasError();
        }
    }

    void RecordLevelEntities(ECS::FRegistry& Registry)
    {
        FLevelEntities& Level = Registry.Ctx().Emplace<FLevelEntities>();
        Registry.ForEachEntity([&](ECS::FEntity Entity)
        {
            const uint32 Index = Entity.GetIndex();
            if (Index >= static_cast<uint32>(Level.VersionPlusOne.Num()))
            {
                Level.VersionPlusOne.SetNum(Index + 1, 0u);
            }
            Level.VersionPlusOne[Index] = Entity.GetVersion() + 1u;
        });
    }

    bool IsLevelEntity(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const FLevelEntities* Level = Registry.Ctx().Find<FLevelEntities>();
        const uint32 Index = Entity.GetIndex();
        return Level != nullptr && !Entity.IsNull() && Index < static_cast<uint32>(Level->VersionPlusOne.Num())
            && Level->VersionPlusOne[Index] == Entity.GetVersion() + 1u;
    }

    bool SerializeRegistry(FArchive& Ar, ECS::FRegistry& Registry)
    {
        LUMINA_PROFILE_SCOPE();
        FSaveGameArchive SaveAr(Ar);
        return Ar.IsWriting() ? WriteRegistry(SaveAr, Registry) : ReadRegistry(SaveAr, Registry);
    }

    void WriteStreamedLevel(TVector<uint8>& Out, ECS::FRegistry& Registry, TSpan<const ECS::FEntity> Entities, TSpan<const FName> Ids)
    {
        LUMINA_PROFILE_SCOPE();
        const TVector<FComponentEntry> SaveGameComponents = GatherComponents(Registry, true);

        Out.Reset();
        FMemoryWriter Writer(Out);
        FSaveGameArchive Ar(Writer);
        uint32 Magic = StreamedLevelMagic;
        Ar << Magic;

        WriteCounted(Ar, [&]
        {
            uint32 Count = 0;
            for (uint32 Index = 0; Index < (uint32)Entities.Num(); ++Index)
            {
                ECS::FEntity Entity = Entities[Index];
                const bool bDestroyed = !Registry.IsValid(Entity);
                if (Ids[Index].IsNone() || (!bDestroyed && !HasSaveData(Registry, Entity, SaveGameComponents)))
                {
                    continue;
                }

                FString Id = Ids[Index].ToString();
                bool bAlive = !bDestroyed;
                Ar << Id << Entity.Value << bAlive;
                if (bAlive)
                {
                    WriteSized(Ar, [&]
                    {
                        const SSaveGameComponent* Marker = Registry.TryGet<ECS::Read<SSaveGameComponent>>(Entity);
                        const STransformComponent* Transform = Registry.TryGet<ECS::Read<STransformComponent>>(Entity);
                        bool bTransform = Marker != nullptr && Marker->bSaveTransform && Transform != nullptr;
                        Ar << bTransform;
                        if (bTransform)
                        {
                            FTransform Local = Transform->Transform;
                            SerializeTransform(Ar, Local);
                        }
                        WriteSaveGameBlocks(Ar, Registry, Entity, SaveGameComponents, ESaveGameProperties::SaveGame);
                    });
                }
                ++Count;
            }
            return Count;
        });
    }

    bool ReadStreamedLevel(const TVector<uint8>& In, ECS::FRegistry& Registry, TSpan<const ECS::FEntity> Entities, TSpan<const FName> Ids)
    {
        LUMINA_PROFILE_SCOPE();
        FMemoryReader Reader(In);
        FSaveGameArchive Ar(Reader);
        uint32 Magic = 0;
        Ar << Magic;
        uint32 Count = 0;
        if (Magic != StreamedLevelMagic || !ReadCount(Ar, Count, "streamed entity"))
        {
            LOG_ERROR("Save game: a streamed level's saved state is damaged, so the level keeps its authored state.");
            return false;
        }

        THashMap<FString, ECS::FEntity> ById;
        THashSet<FString> Missing;
        for (uint32 Index = 0; Index < (uint32)Entities.Num(); ++Index)
        {
            if (Ids[Index].IsNone())
            {
                continue;
            }
            if (Registry.IsValid(Entities[Index]))
            {
                ById.TryAdd(Ids[Index].ToString(), Entities[Index]);
            }
            else
            {
                Missing.Add(Ids[Index].ToString());
            }
        }

        struct FPending
        {
            ECS::FEntity Target;
            int64 Start = 0;
            int64 Size = 0;
        };
        TVector<FPending> Alive;
        THashMap<ECS::FEntity, ECS::FEntity> Map;
        for (uint32 Index = 0; Index < Count && !Ar.HasError(); ++Index)
        {
            FString Id;
            ECS::FEntity Saved;
            bool bAlive = false;
            Ar << Id << Saved.Value << bAlive;

            const auto Found = ById.Find(Id);
            const ECS::FEntity Target = Found != nullptr ? (*Found) : ECS::NullEntity;
            if (!bAlive)
            {
                Missing.Remove(Id);
                if (Registry.IsValid(Target))
                {
                    Registry.Destroy(Target);
                }
                continue;
            }

            int64 Size = 0;
            Ar << Size;
            const int64 Start = Ar.Tell();
            if (!Target.IsNull())
            {
                Map[Saved] = Target;
                Alive.Add({ Target, Start, Size });
            }
            Ar.Seek(Start + Size);
        }

        // Every record is matched before any is read, so a reference between two of the level's entities lands on the new copy.
        Ar.TranslateEntity = [&](ECS::FEntity Saved)
        {
            if (const auto Found = Map.Find(Saved); Found != nullptr)
            {
                return (*Found);
            }
            return Registry.IsValid(Saved) && IsLevelEntity(Registry, Saved) ? Saved : ECS::NullEntity;
        };
        for (const FPending& Entry : Alive)
        {
            Ar.Seek(Entry.Start);
            bool bTransform = false;
            Ar << bTransform;
            if (bTransform)
            {
                FTransform Local;
                SerializeTransform(Ar, Local);
                if (STransformComponent* Transform = Registry.TryGet<STransformComponent>(Entry.Target))
                {
                    Transform->SetTransform(Local);
                }
            }
            ReadSaveGameBlocks(Ar, Registry, Entry.Target, true);
        }
        Ar.TranslateEntity = {};
        return !Ar.HasError() && Missing.IsEmpty();
    }
}
