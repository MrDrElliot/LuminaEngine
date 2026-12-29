#include "MCPSceneTools.h"
#include "World/ECS/Registry.h"

#include "Agent/AgentAssetResolve.h"
#include "Agent/AgentEntityToken.h"
#include "Agent/AgentObjectEdit.h"
#include "Agent/AgentPropertyPath.h"
#include "Agent/AgentToolMarshal.h"
#include "Agent/AgentToolRegistry.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "MCPTextMatch.h"
#include "Scene/SceneOps.h"
#include "Scripting/EntityScript.h"
#include "Session/SessionOps.h"
#include "UI/Tools/EditorEntityUtils.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TagComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/World.h"
#include "World/WorldManager.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina::MCP
{
    namespace MCPSceneToolsInternal
    {
        constexpr const char* GSceneNoWorldEditor = "No world editor is open, so there is no scene to work on.";

        FString SceneEntityName(const ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            const SNameComponent* Name = Registry.TryGet<ECS::Read<SNameComponent>>(Entity);
            return Name != nullptr ? FString(*Name->Name.ToString()) : FString("Entity");
        }

        bool ResolveSceneEntity(ECS::FRegistry* Registry, const FString& Token, ECS::FEntity& OutEntity, FString& OutError)
        {
            return Registry != nullptr && Agent::FEntityTokens::Resolve(*Registry, FStringView(Token), OutEntity, OutError);
        }

        TVector<ECS::FEntity> ResolveSceneEntities(ECS::FRegistry& Registry, const TVector<FString>& Tokens, TVector<FString>& OutSkipped)
        {
            TVector<ECS::FEntity> Entities;
            for (const FString& Token : Tokens)
            {
                ECS::FEntity Entity = ECS::NullEntity;
                FString Error;
                if (Agent::FEntityTokens::Resolve(Registry, FStringView(Token), Entity, Error))
                {
                    Entities.Add(Entity);
                }
                else
                {
                    OutSkipped.Add(Token);
                }
            }
            return Entities;
        }

        // Values come back as text because a free-form component tree has no fixed reflected shape.
        FJsonValue DescribeEntityComponentValues(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            FJsonValue Components = FJsonValue::MakeObject();

            ForEachComponentStruct([&](CStruct* Reflected)
            {
                if (!ECS::Utils::HasComponent(Registry, Entity, Reflected))
                {
                    return;
                }

                const FString Key(*Reflected->GetName().ToString());

                // The direct op table hands back the live pointer, which the meta trampoline will not.
                const FComponentOps* Ops = FindComponentOps(FStringView(Reflected->GetName().ToString()));
                void* Data = Ops != nullptr ? Ops->Get(Registry, Entity) : nullptr;

                if (Data == nullptr)
                {
                    Components.Set(Key, FJsonValue::MakeObject());
                    return;
                }

                FJsonValue Written;
                Components.Set(Key, Agent::WriteStruct(Reflected, Data, Written).IsValid()
                    ? Move(Written)
                    : FJsonValue::MakeObject());
            });

            if (const SEntityScriptComponent* Scripts = Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Entity))
            {
                for (const TStrongObjectPtr<CEntityScript>& Held : Scripts->Scripts)
                {
                    CEntityScript* Script = Held.Get();
                    if (Script == nullptr || Script->GetClass() == nullptr)
                    {
                        continue;
                    }

                    FJsonValue Written;
                    Components.Set(FStringView(*Script->GetClass()->GetName().ToString()),
                        Agent::WriteStruct(Script->GetClass(), Script, Written).IsValid() ? Move(Written) : FJsonValue::MakeObject());
                }
            }

            return Components;
        }

        // Entity fields store a raw handle, so the ids every other tool hands out are swapped in for it here.
        bool ResolveEntityTokenFields(const ECS::FRegistry& Registry, FProperty* Property, FJsonValue& Value, FString& OutError)
        {
            if (Property->GetType() == EPropertyTypeFlags::Vector && Value.IsArray())
            {
                FProperty* Inner = static_cast<FArrayProperty*>(Property)->GetInternalProperty();
                for (FJsonValue& Element : Value.AsArray())
                {
                    if (Inner != nullptr && !ResolveEntityTokenFields(Registry, Inner, Element, OutError))
                    {
                        return false;
                    }
                }
                return true;
            }

            if (!Property->IsA(EPropertyTypeFlags::Entity) || !Value.IsString())
            {
                return true;
            }

            const FStringView Token = Value.AsString();
            ECS::FEntity Resolved = ECS::NullEntity;
            if (!Token.IsEmpty() && !Agent::FEntityTokens::Resolve(Registry, Token, Resolved, OutError))
            {
                return false;
            }

            Value = FJsonValue(static_cast<uint32>(Resolved));
            return true;
        }

        CEntityScript* FindEntityScriptByName(ECS::FRegistry& Registry, ECS::FEntity Entity, FStringView Name)
        {
            const SEntityScriptComponent* Component = Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Entity);
            if (Component == nullptr || Name.IsEmpty())
            {
                return nullptr;
            }

            for (const TStrongObjectPtr<CEntityScript>& Held : Component->Scripts)
            {
                CEntityScript* Script = Held.Get();
                if (Script == nullptr || Script->GetClass() == nullptr)
                {
                    continue;
                }

                const FString Full = Script->GetClass()->GetName().ToString();
                if (EqualsIgnoreCase(FStringView(Full), Name))
                {
                    return Script;
                }

                const int32 Dot = FStringView(Full).FindLastOf('.');
                if (Dot != Constants::kIndexNone && EqualsIgnoreCase(FStringView(Full).Mid(Dot + 1), Name))
                {
                    return Script;
                }
            }
            return nullptr;
        }

        SEntityInfo MakeSceneEntityInfo(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            SEntityInfo Info;
            Info.Id   = Agent::FEntityTokens::Mint(Registry, Entity);
            Info.Name = SceneEntityName(Registry, Entity);
            if (const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Entity); Parent != ECS::NullEntity)
            {
                Info.Parent = Agent::FEntityTokens::Mint(Registry, Parent);
            }
            if (const SPrefabInstanceComponent* Instance = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity))
            {
                Info.Prefab      = Instance->SourcePrefab ? FString(*Instance->SourcePrefab->GetName()) : FString("<missing>");
                Info.bPrefabRoot = Instance->bIsRoot;
            }
            return Info;
        }

        FString SceneFind(const SFindEntitiesParams& In, SFindEntitiesResult& Out)
        {
            FString SceneError;
            ECS::FRegistry* ScenePtr = SessionOps::GetSceneRegistry(SceneError);
            if (ScenePtr == nullptr)
            {
                return SceneError;
            }

            ECS::FRegistry& Registry = *ScenePtr;
            const int32 Limit = In.Limit > 0 ? In.Limit : 100;
            const int32 Offset = In.Offset > 0 ? In.Offset : 0;

            auto Visit = [&](ECS::FEntity Entity)
            {
                // Generated entities such as forest tiles would bury what the level actually holds.
                if (Registry.HasAny<FTransientEntityTag>(Entity) || !ContainsText(FStringView(SceneEntityName(Registry, Entity)), In.Contains))
                {
                    return;
                }
                ++Out.Matched;
                if (Out.Matched > Offset && Out.Entities.Num() < Limit)
                {
                    Out.Entities.Add(MakeSceneEntityInfo(Registry, Entity));
                }
            };

            if (In.Tag.IsEmpty())
            {
                for (auto Entity : Registry.View<SNameComponent>())
                {
                    Visit(Entity);
                }
                return {};
            }

            if (const ECS::FSparseSet* Storage = Registry.FindNamedStorage(ECS::GetComponentTypeID<STagComponent>(), FName(*In.Tag)))
            {
                for (const ECS::FEntity Entity : *Storage)
                {
                    if (!Entity.IsTombstone())
                    {
                        Visit(Entity);
                    }
                }
            }
            return {};
        }

        FString SceneSelect(const SSelectEntitiesParams& In, SSelectEntitiesResult& Out)
        {
            FString SceneError;
            ECS::FRegistry* ScenePtr = SessionOps::GetSceneRegistry(SceneError);
            if (ScenePtr == nullptr)
            {
                return SceneError;
            }

            TVector<ECS::FEntity> Entities;
            for (const FString& Token : In.Entities)
            {
                ECS::FEntity Entity = ECS::NullEntity;
                FString Error;
                if (!Agent::FEntityTokens::Resolve(*ScenePtr, FStringView(Token), Entity, Error))
                {
                    return Error;
                }
                Entities.Add(Entity);
            }

            if (!SessionOps::SelectEntities(Entities, SceneError))
            {
                return SceneError;
            }
            Out.Selected = Entities.Num();
            return {};
        }

        FString SceneListSystems(const SListSystemsParams& In, SListSystemsResult& Out)
        {
            FString Error;
            CWorld* World = SessionOps::GetSceneWorld(Error);
            if (World == nullptr)
            {
                return Error;
            }

            TVector<CWorld::FSystemInfo> Infos;
            World->GetAllSystems(Infos);
            for (const CWorld::FSystemInfo& Info : Infos)
            {
                const FString Name(*Info.Name.ToString());
                if (!ContainsTextFold(FStringView(Name), In.Contains))
                {
                    continue;
                }
                SSystemListing& Listing = Out.Systems.EmplaceGetRef();
                Listing.Name = Name;
                Listing.bEnabled = Info.bEnabled;
                for (EUpdateStage Stage : Info.Stages)
                {
                    Listing.Stages.Add((int32)Stage);
                }
                for (FName System : Info.RunsAfter)
                {
                    Listing.RunsAfter.Emplace(*System.ToString());
                }
                for (FName System : Info.RunsBefore)
                {
                    Listing.RunsBefore.Emplace(*System.ToString());
                }
            }

            TVector<FSystemScheduleEntry> Schedule;
            World->GetSystemSchedule(Schedule);
            for (const FSystemScheduleEntry& Entry : Schedule)
            {
                const FString Name(*Entry.Name.ToString());
                if (!ContainsTextFold(FStringView(Name), In.Contains))
                {
                    continue;
                }
                SScheduledSystem& Scheduled = Out.Schedule.EmplaceGetRef();
                Scheduled.Name       = Name;
                Scheduled.Stage      = Entry.Stage;
                Scheduled.Batch      = Entry.Batch;
                Scheduled.BatchSize  = Entry.BatchSize;
                Scheduled.bExclusive = Entry.bExclusive;
            }
            return {};
        }

        FString SceneListTags(const SListTagsParams& In, SListTagsResult& Out)
        {
            FString SceneError;
            ECS::FRegistry* ScenePtr = SessionOps::GetSceneRegistry(SceneError);
            if (ScenePtr == nullptr)
            {
                return SceneError;
            }

            ECS::FRegistry& Registry = *ScenePtr;
            const ECS::FComponentTypeID TagType = ECS::GetComponentTypeID<STagComponent>();
            for (ECS::FSparseSet* Storage : Registry.GetActiveStorages())
            {
                if (Storage->GetTypeInfo().TypeID != TagType)
                {
                    continue;
                }

                // The unnamed storage mixes every tag, so only a storage that is its own tag's named one counts.
                const STagComponent* First = nullptr;
                int32 Live = 0;
                for (const ECS::FEntity Entity : *Storage)
                {
                    if (Entity.IsTombstone())
                    {
                        continue;
                    }
                    if (First == nullptr)
                    {
                        First = static_cast<const STagComponent*>(Storage->GetRaw(Entity));
                    }
                    ++Live;
                }
                if (First == nullptr || Registry.FindNamedStorage(TagType, First->Tag) != Storage)
                {
                    continue;
                }

                const FString Tag(*First->Tag.ToString());
                if (ContainsText(FStringView(Tag), In.Contains))
                {
                    STagCount& Count = Out.Tags.EmplaceGetRef();
                    Count.Tag      = Tag;
                    Count.Entities = Live;
                }
            }

            return {};
        }

        FString SceneListComponentTypes(const SListComponentTypesParams& In, SListComponentTypesResult& Out)
        {
            ForEachComponentStruct([&](CStruct* Reflected)
            {
                // The editor hides these from its own picker, so an agent should not see them either.
                if (Reflected->HasMeta("HideInComponentList"))
                {
                    return;
                }

                const FString Name(*Reflected->GetName().ToString());
                if (!ContainsText(FStringView(Name), In.Contains))
                {
                    return;
                }

                SComponentTypeInfo Info;
                Info.Name        = Name;
                Info.DisplayName = FString(*Reflected->MakeDisplayName());
                Info.Category    = Reflected->HasMeta("Category") ? Reflected->GetMeta("Category") : FString("General");

                Out.Types.Add(Move(Info));
            });

            return {};
        }

        FString SceneCreateEntity(const SCreateEntityParams& In, SCreateEntityResult& Out)
        {
            FString SceneError;
            ECS::FRegistry* ScenePtr = GetEditableSceneRegistry(SceneError);
            if (ScenePtr == nullptr)
            {
                return SceneError;
            }

            CWorld* World = SessionOps::GetSceneWorld(SceneError);
            if (World == nullptr)
            {
                return GSceneNoWorldEditor;
            }

            // Resolved before the transaction opens, so an unknown name costs no snapshot.
            TVector<CStruct*> Types;
            for (const FString& Name : In.Components)
            {
                CStruct* Type = SceneOps::ResolveComponentType(FStringView(Name));
                if (Type != nullptr)
                {
                    Types.Add(Type);
                    Out.Attached.Add(Name);
                }
                else
                {
                    Out.Skipped.Add(Name);
                }
            }

            ECS::FRegistry& Registry = *ScenePtr;
            const FName EntityName(In.Name.IsEmpty() ? "Entity" : *In.Name);

            ECS::FEntity Created = ECS::NullEntity;

            SessionOps::RunCreationTransacted("Create Entity (agent)", [&]()
            {
                Created = World->ConstructEntity(EntityName);
                if (Created == ECS::NullEntity)
                {
                    return;
                }

                SessionOps::AdoptCreatedEntity(Created);

                for (CStruct* Type : Types)
                {
                    const SceneOps::FAddComponentPlan Plan =
                        SceneOps::PlanAddComponent(Registry, TVector<ECS::FEntity>{ Created }, Type);

                    SceneOps::ApplyAddComponent(Registry, Plan, Type);
                }
            }, SceneError);

            if (Created == ECS::NullEntity)
            {
                return "The world refused to create the entity.";
            }

            Out.Entity = Agent::FEntityTokens::Mint(Registry, Created);

            return {};
        }

        FString SceneGroundHeight(const SGroundHeightParams& In, SGroundHeightResult& Out)
        {
            FJsonValue Points;
            if (!FJsonValue::Parse(In.Points, Points) || !Points.IsArray())
            {
                return "Points is an array of [x,z] pairs.";
            }

            // Only a playing or simulating world has collision, and without it every point would read as open air.
            CWorld* World = FindGameWorld();
            if (World == nullptr)
            {
                return "No game is playing. Start one with editor.play first, since only a playing world has collision to probe.";
            }
            for (const FJsonValue& Point : Points.AsArray())
            {
                if (!Point.IsArray() || Point.Num() < 2 || !Point[0].IsNumber() || !Point[1].IsNumber() || !Point[Point.Num() - 1].IsNumber())
                {
                    return "Each point is [x,z].";
                }
                Out.Heights.Add(GroundHeightAt(World, Point[0].AsFloat(), Point[Point.Num() - 1].AsFloat()));
            }
            return {};
        }

        FString SceneCameraGet(const SSceneCameraParams& In, SSceneCameraResult& Out)
        {
            FString Error;
            CWorld* World = In.bEditorWorld ? nullptr : FindGameWorld();
            Out.World = World != nullptr ? "Game" : "Editor";
            if (World == nullptr)
            {
                World = SessionOps::GetSceneWorld(Error);
            }
            if (World == nullptr)
            {
                return Error.IsEmpty() ? FString("No world is open.") : Error;
            }

            const ECS::FEntity Camera = World->GetCamera()->GetActiveCameraEntity();
            const STransformComponent* Transform = Camera != ECS::NullEntity && World->IsValidEntity(Camera)
                ? World->TryGetComponent<ECS::Read<STransformComponent>>(Camera) : nullptr;
            if (Transform == nullptr)
            {
                return "The world has no live camera.";
            }

            const FTransform CameraWorld = World->GetEntityTransform(Camera);
            const FVector3 Location = CameraWorld.GetLocation();
            const FVector3 Rotation = Math::Degrees(Math::YawFirstEulerAngles(CameraWorld.GetRotation()));
            FVector3 Forward = CameraWorld.TransformDirection(FVector3(0.0f, 0.0f, -1.0f));
            Out.FOV = 90.0f;
            if (const SCameraComponent* Component = World->TryGetComponent<ECS::Read<SCameraComponent>>(Camera))
            {
                Forward = Component->GetForwardVector();
                Out.FOV = Component->FOV;
            }

            Out.Location = { Location.x, Location.y, Location.z };
            Out.Rotation = { Rotation.x, Rotation.y, Rotation.z };
            Out.Forward = { Forward.x, Forward.y, Forward.z };
            Out.ShotKey = Lumina::Format("{{\"Time\":0,\"Location\":[{:.2f},{:.2f},{:.2f}],\"Rotation\":[{:.2f},{:.2f},{:.2f}],\"FOV\":{:.1f}}}",
                Location.x, Location.y, Location.z, Rotation.x, Rotation.y, Rotation.z, Out.FOV);
            return {};
        }

        FString EntityDescribe(const SDescribeEntityParams& In, SDescribeEntityResult& Out)
        {
            FString Error;
            ECS::FRegistry* ScenePtr = SessionOps::GetSceneRegistry(Error);
            ECS::FEntity Entity = ECS::NullEntity;
            if (!ResolveSceneEntity(ScenePtr, In.Entity, Entity, Error))
            {
                return Error;
            }

            ECS::FRegistry& Registry = *ScenePtr;
            Out.Name = SceneEntityName(Registry, Entity);

            const FJsonValue Components = DescribeEntityComponentValues(Registry, Entity);
            Out.Components = Components.ToString();
            return {};
        }

        FString EntityAddComponent(const SEntityComponentParams& In, SEntityComponentResult& Out)
        {
            FString Error;
            ECS::FRegistry* ScenePtr = GetEditableSceneRegistry(Error);
            ECS::FEntity Entity = ECS::NullEntity;
            if (!ResolveSceneEntity(ScenePtr, In.Entity, Entity, Error))
            {
                return Error;
            }

            ECS::FRegistry& Registry = *ScenePtr;
            CStruct* Type = SceneOps::ResolveComponentType(FStringView(In.Component));
            if (!Type)
            {
                return Lumina::Format(
                    "No component type is named '{}'. Use scene.list_component_types.", In.Component);
            }

            const SceneOps::FAddComponentPlan Plan =
                SceneOps::PlanAddComponent(Registry, TVector<ECS::FEntity>{ Entity }, Type);

            if (!Plan.HasWork())
            {
                Out.bAlreadyPresent = true;
                return {};
            }

            FString SceneError;
            if (!SessionOps::AddComponent(TVector<ECS::FEntity>{ Entity }, Type, SceneError))
            {
                return SceneError;
            }

            Out.bAdded = true;
            return {};
        }

        FString EntityDetachScript(ECS::FRegistry& Registry, ECS::FEntity Entity, CEntityScript* Script,
            const SEntityComponentParams& In, SEntityComponentResult& Out)
        {
            FString SceneError;
            bool bDetached = false;
            SessionOps::RunComponentTransacted("Remove Script (agent)", Entity, SEntityScriptComponent::StaticStruct(), [&]()
            {
                bDetached = EntityScripts::Remove(Registry, Entity, Script);
            }, SceneError);

            Out.bRemoved = bDetached;
            return bDetached
                ? FString()
                : Lumina::Format("{} could not be detached from '{}'.", In.Component, SceneEntityName(Registry, Entity));
        }

        FString EntityRemoveComponent(const SEntityComponentParams& In, SEntityComponentResult& Out)
        {
            FString SceneError;
            ECS::FRegistry* ScenePtr = GetEditableSceneRegistry(SceneError);
            ECS::FEntity Entity = ECS::NullEntity;
            if (!ResolveSceneEntity(ScenePtr, In.Entity, Entity, SceneError))
            {
                return SceneError;
            }

            ECS::FRegistry& Registry = *ScenePtr;

            CStruct* Type = SceneOps::ResolveComponentType(FStringView(In.Component));
            if (Type == nullptr || !ECS::Utils::HasComponent(Registry, Entity, Type))
            {
                // A script is not a component, so removing one detaches it rather than the holder.
                if (CEntityScript* Script = FindEntityScriptByName(Registry, Entity, FStringView(In.Component)))
                {
                    return EntityDetachScript(Registry, Entity, Script, In, Out);
                }

                return Lumina::Format(
                    "'{}' has no component or script named '{}'.", SceneEntityName(Registry, Entity), In.Component);
            }

            SessionOps::RemoveComponentTransacted("Remove Component (agent)", Entity, Type, SceneError);

            Out.bRemoved = !ECS::Utils::HasComponent(Registry, Entity, Type);
            if (!Out.bRemoved)
            {
                return Lumina::Format("{} could not be removed from '{}'.",
                    In.Component, SceneEntityName(Registry, Entity));
            }

            return {};
        }

        FString EntityAddScript(ECS::FRegistry& Registry, ECS::FEntity Entity, CClass* ScriptClass,
            const SEntityScriptParams& In, SEntityScriptResult& Out)
        {
            FString SceneError;
            CEntityScript* Script = nullptr;
            SessionOps::RunComponentTransacted("Add Script (agent)", Entity, SEntityScriptComponent::StaticStruct(), [&]()
            {
                Script = EntityScripts::Attach(Registry, Entity, ScriptClass);
            }, SceneError);

            if (Script == nullptr)
            {
                return Lumina::Format("'{}' could not be attached.", In.ScriptClass);
            }

            Out.bAdded = true;
            return {};
        }

        FString EntityRemoveScript(ECS::FRegistry& Registry, ECS::FEntity Entity, CClass* ScriptClass,
            const SEntityScriptParams& In, SEntityScriptResult& Out)
        {
            if (EntityScripts::Find(Registry, Entity, ScriptClass) == nullptr)
            {
                return Lumina::Format("'{}' has no {} script.", SceneEntityName(Registry, Entity), In.ScriptClass);
            }

            FString SceneError;
            SessionOps::RunComponentTransacted("Remove Script (agent)", Entity, SEntityScriptComponent::StaticStruct(), [&]()
            {
                CEntityScript* Script = EntityScripts::Find(Registry, Entity, ScriptClass);
                Out.bRemoved = Script != nullptr && EntityScripts::Remove(Registry, Entity, Script);
            }, SceneError);

            if (!Out.bRemoved)
            {
                return Lumina::Format("'{}' could not be removed.", In.ScriptClass);
            }
            return {};
        }

        FString EntityEditScript(const SEntityScriptParams& In, SEntityScriptResult& Out)
        {
            FString Error;
            ECS::FRegistry* ScenePtr = GetEditableSceneRegistry(Error);
            ECS::FEntity Entity = ECS::NullEntity;
            if (!ResolveSceneEntity(ScenePtr, In.Entity, Entity, Error))
            {
                return Error;
            }

            CClass* ScriptClass = Agent::FindClassByName(FStringView(In.ScriptClass), CEntityScript::StaticClass(), Error);
            if (ScriptClass == nullptr)
            {
                return Error;
            }

            return In.Action == EEntityScriptAction::Remove
                ? EntityRemoveScript(*ScenePtr, Entity, ScriptClass, In, Out)
                : EntityAddScript(*ScenePtr, Entity, ScriptClass, In, Out);
        }

        // Scripts are subobjects, not assets, so entity.set_property cannot put one in SEntityScriptComponent.

        // Tags live one per named storage, as the editor's tag chips add them, so an entity can carry several.
        FString EntityEditTags(const SEntityTagParams& In, SEntityTagResult& Out)
        {
            const bool bAdd = In.Action == EEntityTagAction::Add;

            FString SceneError;
            ECS::FRegistry* ScenePtr = GetEditableSceneRegistry(SceneError);
            if (ScenePtr == nullptr)
            {
                return SceneError;
            }
            if (In.Tag.IsEmpty())
            {
                return "Tag is empty.";
            }

            ECS::FRegistry& Registry = *ScenePtr;
            const TVector<ECS::FEntity> Entities = ResolveSceneEntities(Registry, In.Entities, Out.Skipped);
            if (Entities.IsEmpty())
            {
                return "None of the ids named a live entity.";
            }

            const FName Tag(*In.Tag);
            SessionOps::RunTransacted(bAdd ? "Add Tag (agent)" : "Remove Tag (agent)", [&]()
            {
                ECS::TComponentStorage<STagComponent> Storage = Registry.NamedStorage<STagComponent>(Tag);
                for (ECS::FEntity Entity : Entities)
                {
                    if (bAdd == Storage.Contains(Entity))
                    {
                        continue;
                    }
                    if (bAdd)
                    {
                        Storage.Emplace(Entity).Tag = Tag;
                    }
                    else
                    {
                        Storage.RemoveEntity(Entity);
                    }
                    ++Out.Changed;
                }
            }, SceneError, Entities);

            return {};
        }

        FString EntitySetProperty(const SSetPropertyParams& In, SSetPropertyResult& Out)
        {
            FString Error;
            ECS::FRegistry* ScenePtr = GetEditableSceneRegistry(Error);
            ECS::FEntity Entity = ECS::NullEntity;
            if (!ResolveSceneEntity(ScenePtr, In.Entity, Entity, Error))
            {
                return Error;
            }

            ECS::FRegistry& Registry = *ScenePtr;
            CStruct* Reflected = nullptr;
            const FComponentOps* Ops = nullptr;
            void* Data = nullptr;

            CStruct* Type = SceneOps::ResolveComponentType(FStringView(In.Component));
            if (Type != nullptr && ECS::Utils::HasComponent(Registry, Entity, Type))
            {
                Reflected = Type;
                Ops = FindComponentOps(FStringView(Reflected->GetName().ToString()));
                Data = Ops != nullptr ? Ops->Get(Registry, Entity) : nullptr;
            }
            else if (CEntityScript* Script = FindEntityScriptByName(Registry, Entity, FStringView(In.Component)))
            {
                // A script's minted class carries real FPropertys, so the instance stands in for component data.
                Reflected = Script->GetClass();
                Data = Script;
            }
            else
            {
                return Lumina::Format(
                    "'{}' has no component or script named '{}'.", SceneEntityName(Registry, Entity), In.Component);
            }

            if (Data == nullptr)
            {
                return Lumina::Format("'{}' carries no data that can be edited.", In.Component);
            }

            Agent::FResolvedProperty Target;
            if (!Agent::ResolvePropertyPath(Reflected, Data, FStringView(In.Path), Target, Error))
            {
                return Error;
            }

            FJsonValue Value;
            if (!FJsonValue::Parse(In.Value, Value))
            {
                return "Value is not JSON. Strings need quotes, so \"Torch\" rather than Torch.";
            }

            // The details panel never writes a read-only field, so an agent does not either.
            if (Target.Property->IsReadOnly())
            {
                return Lumina::Format("'{}' is read-only, so it cannot be set directly.", In.Path);
            }

            if (!ResolveEntityTokenFields(Registry, Target.Property, Value, Error))
            {
                return Error;
            }

            // Checked before any undo step opens, so a bad value leaves the history untouched.
            if (const Agent::FMarshalResult Check = Agent::ValidatePropertyValue(Value, Target.Property, FStringView(In.Path));
                !Check.IsValid())
            {
                return Check.Error;
            }

            if (const FString Refused = Agent::CheckPropertyValidator(Target, Value, FStringView(In.Path)); !Refused.IsEmpty())
            {
                return Lumina::Format("'{}' refuses that value. {}", In.Path, Refused);
            }

            FJsonValue Before;
            Agent::WriteProperty(Target.Property, Target.ValuePtr, Before);
            Out.Previous = Before.ToString();

            Agent::FMarshalResult Applied;
            auto Apply = [&]()
            {
                Applied = Agent::ReadProperty(Value, Target.Property, Target.ValuePtr, FStringView(In.Path));
            };

            FString SceneError;
            // A script lives in the entity's script list, so like the details panel it records that component.
            if (Ops == nullptr)
            {
                SessionOps::RunComponentTransacted("Set Property (agent)", Entity, SEntityScriptComponent::StaticStruct(), Apply, SceneError);
            }
            else
            {
                SessionOps::RunComponentTransacted("Set Property (agent)", Entity, Reflected, [&]()
                {
                    // A bare store reaches no hook, so the renderer keeps serving the old baked record.
                    SceneOps::FPropertyEditScope Edit(Registry, Entity, Reflected, Data, Target.Property, Target.ValuePtr);
                    Apply();
                }, SceneError);
            }

            if (!Applied.IsValid())
            {
                return Applied.Error;
            }

            FJsonValue After;
            Agent::WriteProperty(Target.Property, Target.ValuePtr, After);
            Out.Current = After.ToString();

            return {};
        }

        FString EntityDuplicate(const SDuplicateEntityParams& In, SDuplicateEntityResult& Out)
        {
            FString SceneError;
            ECS::FRegistry* ScenePtr = GetEditableSceneRegistry(SceneError);
            ECS::FEntity Source = ECS::NullEntity;
            if (!ResolveSceneEntity(ScenePtr, In.Entity, Source, SceneError))
            {
                return SceneError;
            }

            ECS::FRegistry& Registry = *ScenePtr;

            // The editor refuses the same, since a copy of one member would sit half inside the instance.
            if (const SPrefabInstanceComponent* Instance = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Source);
                Instance != nullptr && !Instance->bIsRoot)
            {
                return "That entity is part of a prefab instance; duplicate the instance root instead.";
            }

            ECS::FEntity Copy = ECS::NullEntity;
            if (!SessionOps::RunCreationTransacted("Duplicate (agent)", [&]()
            {
                Copy = SessionOps::DuplicateEntity(Source);
            }, SceneError))
            {
                return SceneError;
            }

            if (Copy == ECS::NullEntity || !Registry.IsValid(Copy))
            {
                return "The duplicate was not created.";
            }

            Out.Entity = Agent::FEntityTokens::Mint(Registry, Copy);
            return {};
        }

        FString EntitySetParent(const SSetParentParams& In, SSetParentResult& Out)
        {
            FString SceneError;
            ECS::FRegistry* ScenePtr = GetEditableSceneRegistry(SceneError);
            ECS::FEntity Child  = ECS::NullEntity;
            ECS::FEntity Parent = ECS::NullEntity;
            if (!ResolveSceneEntity(ScenePtr, In.Entity, Child, SceneError)
                || (!In.Parent.IsEmpty() && !ResolveSceneEntity(ScenePtr, In.Parent, Parent, SceneError)))
            {
                return SceneError;
            }

            // The outliner's own reparent, so a scene's rules, such as a prefab's single root, apply here too.
            if (!SessionOps::ReparentEntity(Child, Parent, In.bKeepWorldTransform, SceneError))
            {
                return SceneError;
            }

            Out.bReparented = true;
            return {};
        }

        FString EntityDestroy(const SDestroyEntitiesParams& In, SDestroyEntitiesResult& Out)
        {
            FString SceneError;
            ECS::FRegistry* ScenePtr = GetEditableSceneRegistry(SceneError);
            if (ScenePtr == nullptr)
            {
                return SceneError;
            }

            ECS::FRegistry& Registry = *ScenePtr;
            CWorld* World = SessionOps::GetSceneWorld(SceneError);

            const TVector<ECS::FEntity> Doomed = ResolveSceneEntities(Registry, In.Entities, Out.Skipped);
            if (Doomed.IsEmpty())
            {
                return "None of the ids named a live entity.";
            }

            SessionOps::RunDestroyTransacted("Delete Entity (agent)", Doomed, [&]()
            {
                for (ECS::FEntity Entity : Doomed)
                {
                    // A child already taken down with its parent is no longer valid here.
                    if (Registry.IsValid(Entity))
                    {
                        World->DestroyEntity(Entity);
                        ++Out.Destroyed;
                    }
                }
            }, SceneError);

            return {};
        }

        FString EntityFracture(const SFractureEntitiesParams& In, SFractureEntitiesResult& Out)
        {
            if (!In.Origin.IsEmpty() && In.Origin.Num() != 3)
            {
                return "Origin is [x,y,z], or empty for each entity's own location.";
            }

            // Fragments are physics bodies, so only a simulating world can break anything.
            CWorld* World = FindGameWorld();
            if (World == nullptr)
            {
                return "Fracture needs a running game, so start play first.";
            }

            ECS::FRegistry& Registry = World->GetEntityRegistry();
            const TVector<ECS::FEntity> Targets = ResolveSceneEntities(Registry, In.Entities, Out.Skipped);
            for (int32 i = 0; i < Targets.Num(); ++i)
            {
                const ECS::FEntity Entity = Targets[i];
                const FVector3 Origin = In.Origin.Num() == 3
                    ? FVector3(In.Origin[0], In.Origin[1], In.Origin[2])
                    : World->GetEntityTransform(Entity).GetLocation();
                if (World->FractureEntity(Entity, Origin, In.Strength))
                {
                    ++Out.Fractured;
                }
                else
                {
                    Out.Skipped.Add(Lumina::Format("{}", Entity.Value));
                }
            }

            return {};
        }
    }

    using namespace MCPSceneToolsInternal;

    ECS::FRegistry* GetEditableSceneRegistry(FString& OutError)
    {
        ECS::FRegistry* Registry = SessionOps::GetSceneRegistry(OutError);
        if (Registry != nullptr && SessionOps::IsSceneTargetSimulating())
        {
            OutError = "Stop play-in-editor first.";
            return nullptr;
        }
        return Registry;
    }

    CWorld* FindGameWorld()
    {
        if (Global::GWorldManager == nullptr)
        {
            return nullptr;
        }

        for (const TUniquePtr<FWorldContext>& Context : Global::GWorldManager->GetContexts())
        {
            if (Context && Context->World.IsValid() && (Context->Type == EWorldType::Game || Context->Type == EWorldType::Simulation))
            {
                return Context->World.Get();
            }
        }
        return nullptr;
    }

    FString SceneCameraSet(const SSceneCameraParams& In, SSceneCameraResult& Out)
    {
        if (In.Location.Num() != 3 || (In.Target.Num() != 3 && In.Rotation.Num() != 3))
        {
            return "Location is [x,y,z], plus a Target [x,y,z] or a Rotation [pitch,yaw,roll].";
        }

        FString Error;
        CWorld* World = SessionOps::GetSceneWorld(Error);
        if (World == nullptr)
        {
            return Error.IsEmpty() ? FString("No world is open.") : Error;
        }

        const ECS::FEntity Camera = World->GetCamera()->GetActiveCameraEntity();
        STransformComponent* Transform = Camera != ECS::NullEntity && World->IsValidEntity(Camera)
            ? World->TryGetComponent<STransformComponent>(Camera) : nullptr;
        if (Transform == nullptr)
        {
            return "The editor world has no viewport camera.";
        }

        const FVector3 Location(In.Location[0], In.Location[1], In.Location[2]);
        const FQuat Rotation = In.Target.Num() == 3
            ? Math::FindLookAtRotation(FVector3(In.Target[0], In.Target[1], In.Target[2]), Location)
            : FQuat(Math::Radians(FVector3(In.Rotation[0], In.Rotation[1], In.Rotation[2])));
        Transform->SetLocation(Location);
        Transform->SetRotation(Rotation);

        const FVector3 Euler = Math::Degrees(Math::YawFirstEulerAngles(Rotation));
        Out.World = "Editor";
        Out.Location = { Location.x, Location.y, Location.z };
        Out.Rotation = { Euler.x, Euler.y, Euler.z };
        return {};
    }

    float GroundHeightAt(float X, float Z)
    {
        FString Error;
        CWorld* World = FindGameWorld();
        if (World == nullptr)
        {
            World = SessionOps::GetSceneWorld(Error);
        }
        return World != nullptr ? GroundHeightAt(World, X, Z) : GNoGroundHeight;
    }

    float GroundHeightAt(CWorld* World, float X, float Z)
    {
        const SRayResult Hit = World->GetPhysics()->Raycast(FVector3(X, 5000.0f, Z), FVector3(X, -5000.0f, Z), ECS::NullEntity);
        return Hit.bHit ? Hit.Location.y : GNoGroundHeight;
    }
}

namespace Lumina
{
    FString CSceneToolset::Find(const SFindEntitiesParams& In, SFindEntitiesResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return SceneFind(In, Out);
    }

    FString CSceneToolset::Select(const SSelectEntitiesParams& In, SSelectEntitiesResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return SceneSelect(In, Out);
    }

    FString CSceneToolset::ListSystems(const SListSystemsParams& In, SListSystemsResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return SceneListSystems(In, Out);
    }

    FString CSceneToolset::ListTags(const SListTagsParams& In, SListTagsResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return SceneListTags(In, Out);
    }

    FString CSceneToolset::ListComponentTypes(const SListComponentTypesParams& In, SListComponentTypesResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return SceneListComponentTypes(In, Out);
    }

    FString CSceneToolset::CreateEntity(const SCreateEntityParams& In, SCreateEntityResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return SceneCreateEntity(In, Out);
    }

    FString CSceneToolset::GroundHeight(const SGroundHeightParams& In, SGroundHeightResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return SceneGroundHeight(In, Out);
    }

    FString CSceneToolset::Camera(const SSceneCameraParams& In, SSceneCameraResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return In.Action == ESceneCameraAction::Set ? SceneCameraSet(In, Out) : SceneCameraGet(In, Out);
    }


    FString CEntityToolset::Describe(const SDescribeEntityParams& In, SDescribeEntityResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return EntityDescribe(In, Out);
    }

    FString CEntityToolset::Component(const SEntityComponentParams& In, SEntityComponentResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return In.Action == EEntityComponentAction::Remove ? EntityRemoveComponent(In, Out) : EntityAddComponent(In, Out);
    }

    FString CEntityToolset::Script(const SEntityScriptParams& In, SEntityScriptResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return EntityEditScript(In, Out);
    }

    FString CEntityToolset::Tag(const SEntityTagParams& In, SEntityTagResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return EntityEditTags(In, Out);
    }

    FString CEntityToolset::SetProperty(const SSetPropertyParams& In, SSetPropertyResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return EntitySetProperty(In, Out);
    }

    FString CEntityToolset::Duplicate(const SDuplicateEntityParams& In, SDuplicateEntityResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return EntityDuplicate(In, Out);
    }

    FString CEntityToolset::SetParent(const SSetParentParams& In, SSetParentResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return EntitySetParent(In, Out);
    }

    FString CEntityToolset::Destroy(const SDestroyEntitiesParams& In, SDestroyEntitiesResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return EntityDestroy(In, Out);
    }

    FString CEntityToolset::Fracture(const SFractureEntitiesParams& In, SFractureEntitiesResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSceneToolsInternal;
        return EntityFracture(In, Out);
    }
}
