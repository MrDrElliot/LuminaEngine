#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Components/RepTransformComponent.h"
#include "Core/Engine/Engine.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Log/Log.h"
#include "Net/NetPrediction.h"
#include "Net/NetPrefabs.h"
#include "Net/NetReplication.h"
#include "Net/NetReplicationGraph.h"
#include "Net/NetSimulation.h"
#include "Net/NetWorldState.h"
#include "Net/ScriptRepState.h"
#include "Networking/NetworkEvents.h"
#include "Physics/PhysicsScene.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptNet.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/LevelInstanceComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/TransformUtils.h"
#include "World/Entity/Systems/SystemContext.h"
#include "World/World.h"
#include "World/Net/NetInterpolation.h"
#include "World/WorldContext.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
        namespace
        {
            SNetworkComponent InheritFrom(const SNetworkComponent& Parent)
            {
                SNetworkComponent Inherited = Parent;
                Inherited.NetGUID       = SNetGUID{};
                Inherited.LocalRole     = ENetRole::None;
                Inherited.RemoteRole    = ENetRole::None;
                Inherited.PredictedBy   = 0;
                Inherited.PredictionKey = 0;
                Inherited.bInherited    = true;
                Inherited.bProxyPhysicsConfigured = false;
                Inherited.AuthoredBodyType.Reset();
                return Inherited;
            }
        }

        void InheritNetworking(ECS::FRegistry& Registry, ECS::FEntity Parent, TVector<ECS::FEntity>* OutAdded)
        {
            Registry.GetHierarchy().ForEachChild(Parent, [&](ECS::FEntity Child)
            {
                // A level instance's content arrives on each peer at its own time, so it is numbered with its level.
                if (Registry.HasAll<SLevelInstanceComponent>(Child) || Registry.HasAll<SNetLocalTag>(Child))
                {
                    return;
                }
                if (!Registry.HasAll<SNetworkComponent>(Child))
                {
                    Registry.Emplace<SNetworkComponent>(Child, InheritFrom(Registry.Get<ECS::Read<SNetworkComponent>>(Parent)));
                    if (OutAdded != nullptr)
                    {
                        OutAdded->Add(Child);
                    }
                }
                InheritNetworking(Registry, Child, OutAdded);
            });
        }

        namespace
        {
            const char* NameOf(ENetMode Mode)
            {
                switch (Mode)
                {
                case ENetMode::Standalone:      return "Standalone";
                case ENetMode::Client:          return "Client";
                case ENetMode::ListenServer:    return "ListenServer";
                case ENetMode::DedicatedServer: return "DedicatedServer";
                }
                return "Unknown";
            }

            // Client, what only the host runs goes. A server-only parent's children inherit that, and go with it.
            void RemoveServerOnly(ECS::FRegistry& Registry)
            {
                TVector<ECS::FEntity> Networked;
                for (ECS::FEntity Entity : Registry.View<ECS::Read<SNetworkComponent>>())
                {
                    Networked.Add(Entity);
                }
                for (ECS::FEntity Entity : Networked)
                {
                    InheritNetworking(Registry, Entity);
                }

                // Collected first, since destroying while iterating the view it came from is the hazard.
                TVector<ECS::FEntity> ServerOnly;
                for (auto [Entity, Net] : Registry.View<ECS::Read<SNetworkComponent>>().Each())
                {
                    if (!Net.bNetLoadOnClient)
                    {
                        ServerOnly.Add(Entity);
                    }
                }
                for (ECS::FEntity Entity : ServerOnly)
                {
                    Registry.Destroy(Entity);
                }
            }
        }

        // Sorted by entity id, which deserialization recreates identically, so references match with no spawn.
        void AdoptStableNetworkEntities(ECS::FRegistry& Registry, FNetWorldState& State, bool bAuthority)
        {
            TVector<ECS::FEntity> Networked;
            for (ECS::FEntity Entity : Registry.View<ECS::Read<SNetworkComponent>>())
            {
                if (!Registry.HasAll<SStreamedEntityComponent>(Entity))
                {
                    Networked.Add(Entity);
                }
            }

            // Both peers load the same map, so both inherit into the same children and number them alike.
            for (int32 Index = 0, Authored = Networked.Num(); Index < Authored; ++Index)
            {
                InheritNetworking(Registry, Networked[Index], &Networked);
            }

            Algo::Sort(Networked, [](ECS::FEntity A, ECS::FEntity B)
            {
                return (A).Value < (B).Value;
            });

            State.bHost = bAuthority;
            uint32 StableId = 1; // stable range is [1, NetGUID_DynamicStart)
            for (ECS::FEntity Entity : Networked)
            {
                SNetworkComponent& Net = Registry.Get<ECS::Write<SNetworkComponent>>(Entity);
                if (!Net.bNetLoadOnClient)
                {
                    continue;
                }
                Net.NetGUID            = SNetGUID{ StableId++ };
                Net.OwningConnectionId = 0;
                State.GuidTable.Register(Net.NetGUID, Entity);
            }

            State.SubLevelStart          = StableId;
            State.NextSubLevelBase       = StableId;
            State.bStableEntitiesAdopted = true;
            LOG_DISPLAY("[Net] Adopted {} stable networked entities ({})", Networked.Num(), bAuthority ? "authority" : "proxy");

            if (bAuthority)
            {
                // What loading marked is how every client loads it too.
                Registry.ClearComponent<FNetDirty>();
                TrackReplicatedChanges(Registry, State);
                CWorld** World = Registry.Ctx().Find<CWorld*>();
                AdoptStreamedLevels(World != nullptr ? *World : nullptr, Registry, State);
            }
        }

        FNetWorldState& AdoptWorld(CWorld* World)
        {
            ECS::FRegistry& Registry = World->GetEntityRegistry();
            if (FNetWorldState* Known = Registry.Ctx().Find<FNetWorldState>())
            {
                return *Known;
            }
            FNetWorldState& State = Registry.Ctx().Emplace<FNetWorldState>();
            State.Registry = &Registry;
            State.Events   = &World->GetEventQueues();
            LOG_DISPLAY("[Net] World '{}' net mode = {}", *World->GetName(), NameOf(World->GetNetMode()));

            const bool bServer = World->IsNetServer();
            if (!bServer)
            {
                RemoveServerOnly(Registry);
            }
            Registry.GetSignals<SNetworkComponent>().OnDestroy.Connect<&OnNetworkComponentDestroyed>();
            AdoptStableNetworkEntities(Registry, State, bServer);
            return State;
        }

        void NoteSpawnSent(ECS::FRegistry& Registry, const FNetWorldState& State, const FNetSpawnPart& Part, TVector<ECS::FEntity>& OutMet)
        {
            Part.ForEachBrought([&](ECS::FEntity Entity, int32)
            {
                if (!Registry.HasAll<FComponentRepState>(Entity))
                {
                    OutMet.Add(Entity);
                    FComponentRepState& Sent = Registry.Emplace<FComponentRepState>(Entity);
                    Sent.ToldTick   = State.SyncChangeTick;
                    Sent.ParentGuid = Net::GetReplicatedParentGuid(Registry, Entity);
                }
            });
        }

        void WriteSpawn(FNetArchive& Writer, ECS::FRegistry& Registry, const FNetWorldState& State, const FNetSpawnPart& Part, const FVector3& Pos, const FQuat& Rot,
            const FVector3& Scale, ENetRecipient To)
        {
            const ECS::FEntity Top = Part.Entities[0];
            uint8 Type = static_cast<uint8>(ENetMessage::SpawnEntity);
            Writer << Type;
            Net::WriteNetGuid(Writer, Registry.Get<ECS::Read<SNetworkComponent>>(Top).NetGUID.Value);
            WriteVarUInt(Writer, Registry.Get<ECS::Read<SNetworkComponent>>(Top).OwningConnectionId);
            Net::WriteNetGuid(Writer, Net::GetReplicatedParentGuid(Registry, Top));
            NetQuantize::FQuantizedVector::FromVector(Pos).Write(Writer);
            NetQuantize::FQuantizedQuat::FromQuat(Rot).Write(Writer);
            NetQuantize::FQuantizedVector::FromVector(Scale, NetQuantize::ScaleQuantum).Write(Writer);
            Net::WriteSpawnPart(Writer, Registry, Part);

            THashMap<ECS::FEntity, ECS::FEntity> Copies;
            const auto NodeAt = [&](int32 Index) -> const FNetPrefabLayout::FNode& { return Part.Layout->Nodes[Part.Top + Index]; };
            for (int32 Index = 0; Part.Layout != nullptr && Index < Part.Entities.Num(); ++Index)
            {
                if (Part.Entities[Index] != ECS::NullEntity) { Copies.Add(NodeAt(Index).Entity, Part.Entities[Index]); }
            }
            Part.ForEachBrought([&](ECS::FEntity Entity, int32 Index)
            {
                Net::FNetAuthored Authored;
                SNetworkComponent Inherited;
                if (Part.Layout != nullptr)
                {
                    const FNetPrefabLayout::FNode& Node = NodeAt(Index);
                    Authored.Registry   = &Part.Layout->Prefab->Registry;
                    Authored.Entity     = Node.Entity;
                    Authored.Components = Node.Components;
                    Authored.Copies     = Node.bNamesEntities ? &Copies : nullptr;
                }
                if (Index > 0)
                {
                    Inherited = InheritFrom(Registry.Get<ECS::Read<SNetworkComponent>>(Registry.GetHierarchy().GetParent(Entity)));
                    Authored.Inherited = &Inherited;
                }
                Net::WriteSpawnedEntity(Writer, Registry, State, Entity, Authored, Index == 0, To);
            });
        }

        void WriteSpawnMessage(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity, const FVector3& Pos, const FQuat& Rot, const FVector3& Scale,
            ENetRecipient To, TVector<uint8>& OutMsg)
        {
            const FNetSpawnPart Part = Net::GatherSpawnPart(Registry, State, Entity);
            TVector<ECS::FEntity> Met;
            NoteSpawnSent(Registry, State, Part, Met);
            FNetArchive Writer(OutMsg);
            Net::BindWriters(Writer, State);
            WriteSpawn(Writer, Registry, State, Part, Pos, Rot, Scale, To);
            KeepAsTold(Registry, State, Met);
        }

        void WriteDespawnMessage(uint32 Guid, TVector<uint8>& OutMsg)
        {
            FNetArchive Writer(OutMsg);
            uint8  Type  = static_cast<uint8>(ENetMessage::DespawnEntity);
            uint16 Count = 1;
            Writer << Type;
            Writer << Count;
            Net::WriteNetGuid(Writer, Guid);
        }

        // Runs on the game thread with synchronous signals, so the GuidTable mutation is safe.
        void OnNetworkComponentDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            FNetWorldState* State = Registry.Ctx().Find<FNetWorldState>();
            if (State == nullptr)
            {
                return;
            }
            State->PendingAttach.Remove(static_cast<uint32>(Entity.Value));

            const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
            if (State->GuidTable.Find(Net.NetGUID) == Entity)
            {
                State->GuidTable.Unregister(Net.NetGUID);
                if (State->bHost && Net.NetGUID.Value < NetGUID_DynamicStart)
                {
                    State->LostMapGuids.Add(Net.NetGUID.Value);
                }
            }
        }

        // A client may have destroyed its copy locally, which leaves nothing to despawn and must not block a respawn.
        ECS::FEntity FindLiveEntity(ECS::FRegistry& Registry, const FNetWorldState& State, uint32 Guid)
        {
            const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
            return Registry.IsValid(Entity) ? Entity : ECS::NullEntity;
        }

        // Assigns NetGUIDs to newly-spawned dynamic entities, with destruction handled by the destroy hook.
        // Also names the children that inherit its networking, so a spawned prefab spawns whole.
        void MintDynamicId(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Root)
        {
            const auto Mint = [&](ECS::FEntity Entity)
            {
                if (Registry.Get<ECS::Read<SNetworkComponent>>(Entity).bNetLoadOnClient)
                {
                    SNetworkComponent& Net = Registry.Get<ECS::Write<SNetworkComponent>>(Entity);
                    Net.NetGUID = State.GuidTable.AllocateDynamic();
                    State.GuidTable.Register(Net.NetGUID, Entity);
                }
            };
            if (Registry.Get<ECS::Read<SNetworkComponent>>(Root).NetGUID.Value != 0)
            {
                return;
            }
            Mint(Root);
            TVector<ECS::FEntity> Inherited;
            InheritNetworking(Registry, Root, &Inherited);
            for (const ECS::FEntity Entity : Inherited)
            {
                Mint(Entity);
            }
        }

        void MaintainDynamicLifetime(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            LUMINA_PROFILE_SCOPE();
            // Gathered first, since naming one adds networking to its children in the same pool.
            TVector<ECS::FEntity> Unnamed;
            State.NamingChanges.Collect(Registry, Unnamed);
            for (const ECS::FEntity Entity : Unnamed)
            {
                const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
                if (Net.bNetLoadOnClient && Net.NetGUID.Value == 0)
                {
                    MintDynamicId(Registry, State, Entity);
                }
            }
        }

        uint32 NameEntity(FNetWorldState& State, ECS::FEntity Entity)
        {
            const SNetworkComponent* Net = State.Registry != nullptr && State.Registry->IsValid(Entity) ? State.Registry->TryGet<ECS::Read<SNetworkComponent>>(Entity) : nullptr;
            if (Net == nullptr)
            {
                return 0;
            }
            if (Net->NetGUID.Value == 0 && Net->bReplicates && Net->bNetLoadOnClient)
            {
                MintDynamicId(*State.Registry, State, Entity);
                Net = State.Registry->TryGet<ECS::Read<SNetworkComponent>>(Entity);
            }
            return Net->NetGUID.Value;
        }

        void SendRemoval(FNetWorldState& State, uint32 Guid, const TVector<uint8>& Message)
        {
            for (auto& [Connection, View] : State.ClientViews)
            {
                if (View.bJoined && State.HoldsEntity(Connection, Guid))
                {
                    Net::AppendFramedMessage(View.PendingRemovals, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
                }
                View.Relevant.Remove(Guid);
            }
            if (Guid < State.SubLevelStart)
            {
                Net::AppendFramedMessage(State.MapRemovals, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
            }
            else if (FNetSubLevel* Level = Guid < NetGUID_DynamicStart ? State.FindSubLevelOf(Guid) : nullptr)
            {
                Net::AppendFramedMessage(Level->Removals, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
            }
        }

        void NoteArrival(FNetWorldState& State, uint32 Guid)
        {
            State.StaleHolders.Append(State.References.TakeHoldersOf(Guid));
        }

        void ReplicateMapDespawns(FNetWorldState& State)
        {
            for (const uint32 Guid : State.LostMapGuids)
            {
                TVector<uint8> Buffer;
                WriteDespawnMessage(Guid, Buffer);
                SendRemoval(State, Guid, Buffer);
                ++State.Stats.DespawnsSent;
            }
            State.LostMapGuids.Reset();
        }

        // On the host's copy of a kept stand-in, so the stand-in goes when the host's copy does.
        struct FNetStandIn
        {
            ECS::FEntity Entity = ECS::NullEntity;
        };

        uint32 BeginPredictedSpawn(FNetWorldState& State, ECS::FEntity StandIn, bool bKeepStandIn, double Expire)
        {
            const uint32 Key = State.NextPredictionKey;
            State.NextPredictionKey = Key == UINT32_MAX ? 1 : Key + 1;
            State.PredictedSpawns.Add(Key, FNetWorldState::FPredictedSpawn{ StandIn, Expire, bKeepStandIn });
            return Key;
        }

        void ResolvePredictedSpawn(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity)
        {
            const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
            FNetWorldState::FPredictedSpawn Spawn;
            if (Net.PredictionKey == 0 || Net.PredictedBy != State.LocalPeerId || !State.PredictedSpawns.RemoveAndCopyValue(Net.PredictionKey, Spawn))
            {
                return;
            }

            SNetPredictedSpawnEvent Resolved;
            Resolved.StandIn       = Spawn.StandIn;
            Resolved.Authoritative = Entity;
            Resolved.Key           = Net.PredictionKey;
            Resolved.bConfirmed    = true;

            // A kept stand-in already shows this spawn here, even if it has since hit something, so the host's copy stays hidden.
            if (Spawn.bKeepStandIn)
            {
                Registry.Emplace<SDisabledTag>(Entity);
                if (Registry.IsValid(Spawn.StandIn))
                {
                    Registry.Emplace<FNetStandIn>(Entity).Entity = Spawn.StandIn;
                }
            }
            else if (Registry.IsValid(Spawn.StandIn))
            {
                Registry.Destroy(Spawn.StandIn);
            }
            ECS::SendEventIfRead(State.Events, Resolved);
        }

        void ExpirePredictedSpawns(ECS::FRegistry& Registry, FNetWorldState& State, double Now)
        {
            for (auto It = State.PredictedSpawns.begin(); It != State.PredictedSpawns.end();)
            {
                if (It->Value.Expire > Now)
                {
                    ++It;
                    continue;
                }
                SNetPredictedSpawnEvent Refused;
                Refused.StandIn = It->Value.StandIn;
                Refused.Key     = It->Key;
                if (Registry.IsValid(It->Value.StandIn))
                {
                    Registry.Destroy(It->Value.StandIn);
                }
                ECS::SendEventIfRead(State.Events, Refused);
                It = State.PredictedSpawns.Remove(It);
            }
        }

        // Client, makes what the host spawned, as its prefab has it or from nothing, and brings it up to the host's.
        void ApplySpawnEntity(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size)
        {
            LUMINA_PROFILE_SCOPE();
            FNetArchive Reader(Data, Size);
            uint8 Type = 0;
            Reader << Type;
            const uint32 Guid       = Net::ReadNetGuid(Reader);
            const uint32 Owner      = ReadVarUInt(Reader);
            const uint32 ParentGuid = Net::ReadNetGuid(Reader);
            NetQuantize::FQuantizedVector Pos;
            Pos.Read(Reader);
            NetQuantize::FQuantizedQuat Rot;
            Rot.Read(Reader);
            NetQuantize::FQuantizedVector Scale;
            Scale.Read(Reader);
            if (Reader.HasError() || FindLiveEntity(Registry, State, Guid) != ECS::NullEntity)
            {
                return; // malformed, or we already have this entity
            }

            Net::BindReaders(Reader, State);
            TVector<FNetArrival>  Arrived;
            TVector<ECS::FEntity> Made;
            if (!Net::MakeSpawnPart(Reader, Registry, State, Guid, Arrived, Made))
            {
                return;
            }

            // All of them first, since each may name any other.
            for (const FNetArrival& Arrival : Arrived)
            {
                // One that had come loose from this copy arrived by itself, and is back with it now.
                if (const ECS::FEntity Loose = FindLiveEntity(Registry, State, Arrival.Guid); Loose != ECS::NullEntity) { Registry.Destroy(Loose); }
                State.GuidTable.Register(SNetGUID{ Arrival.Guid }, Arrival.Entity);

                // A pose kept from before this spawn was sent is from when the client last had the entity.
                const FNetReceivedPose* Held = State.HeldPoses.Find(Arrival.Guid);
                if (Held != nullptr && Held->Seq < State.PropertyAcks.Floor)
                {
                    State.HeldPoses.Remove(Arrival.Guid);
                }
            }

            const ECS::FEntity Top = Arrived[0].Entity;
            for (const FNetArrival& Arrival : Arrived)
            {
                if (Arrival.Entity != Top && !Registry.HasAll<SNetworkComponent>(Arrival.Entity))
                {
                    Registry.Emplace<SNetworkComponent>(Arrival.Entity, InheritFrom(Registry.Get<ECS::Read<SNetworkComponent>>(Registry.GetHierarchy().GetParent(Arrival.Entity))));
                }
                Net::ReadSpawnedEntity(Reader, Registry, State, Arrival.Entity);
                if (Reader.HasError())
                {
                    LOG_WARN("[Net] A spawn message could not be read, so what it spawned is missing here.");
                    for (const FNetArrival& Undone : Arrived) { State.GuidTable.Unregister(SNetGUID{ Undone.Guid }); }
                    ECS::Utils::DestroyEntityHierarchy(Registry, Top);
                    return;
                }
                State.References.Assign(Arrival.Guid);

                SNetworkComponent& Net = Registry.GetOrEmplace<SNetworkComponent>(Arrival.Entity);
                Net.NetGUID            = SNetGUID{ Arrival.Guid };
                Net.OwningConnectionId = Owner;
            }
            if (STransformComponent* Placed = Registry.TryGet<ECS::Write<STransformComponent>>(Top))
            {
                Placed->SetLocation(Pos.ToVector());
                Placed->SetRotation(Rot.ToQuat());
                Placed->SetScale(Scale.ToVector(NetQuantize::ScaleQuantum));
            }
            Net::ApplyReplicatedParent(Registry, Top, ParentGuid);

            for (const FNetArrival& Arrival : Arrived)
            {
                NoteArrival(State, Arrival.Guid);

                // Taken before any script runs, so an owner's first write to a Sync field is seen as a change.
                ScriptNet::TrackSync(Registry, Arrival.Entity);

                // Now that it can be found, whatever was waiting to hang from it does.
                Net::DrainPendingAttach(Registry, State, Arrival.Guid, Arrival.Entity);
            }
            EntityScripts::AttachSpawned(Registry, Made);

            // A script may have destroyed any of them as it attached.
            for (const FNetArrival& Arrival : Arrived)
            {
                if (Registry.IsValid(Arrival.Entity))
                {
                    SNetEntitySpawnedEvent Spawned;
                    Spawned.Entity             = Arrival.Entity;
                    Spawned.NetGUID            = Arrival.Guid;
                    Spawned.OwningConnectionId = Owner;
                    ECS::SendEventIfRead(State.Events, Spawned);
                }
            }
            if (Registry.IsValid(Top))
            {
                ResolvePredictedSpawn(Registry, State, Top);
            }
        }

        // Client, what is still attached below Entity but was not named along with it stays, waiting for it in case it comes back.
        void KeepAttached(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity, uint32 Guid)
        {
            TVector<ECS::FEntity> Kept;
            const auto Look = [&](const auto& Self, ECS::FEntity Parent) -> void
            {
                Registry.GetHierarchy().ForEachChild(Parent, [&](ECS::FEntity Child)
                {
                    const SNetworkComponent* Net = Registry.TryGet<ECS::Read<SNetworkComponent>>(Child);
                    if (Net != nullptr && Net->NetGUID.Value != 0 && State.GuidTable.Find(Net->NetGUID) == Child) { Kept.Add(Child); }
                    else                                                                                         { Self(Self, Child); }
                });
            };
            Look(Look, Entity);
            for (const ECS::FEntity Child : Kept)
            {
                const uint32 ParentGuid = Net::GetReplicatedParentGuid(Registry, Child);
                ECS::Utils::ReparentEntity(Registry, Child, ECS::NullEntity);
                State.PendingAttach[static_cast<uint32>(Child.Value)] = ParentGuid != 0 ? ParentGuid : Guid;
            }
        }

        // Client, destroys everything the message names.
        void ApplyDespawnEntity(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8  Type  = 0;
            uint16 Count = 0;
            Reader << Type;
            Reader << Count;

            TVector<FNetArrival> Leaving;
            for (uint32 Left = Count; Left > 0; --Left)
            {
                const uint32 Guid = Net::ReadNetGuid(Reader);
                if (Reader.HasError())
                {
                    break;
                }
                const ECS::FEntity Entity = FindLiveEntity(Registry, State, Guid);
                State.GuidTable.Unregister(SNetGUID{ Guid });
                if (Entity != ECS::NullEntity)
                {
                    Leaving.Emplace(Entity, Guid);
                    SNetEntityDespawnedEvent Despawned;
                    Despawned.Entity  = Entity;
                    Despawned.NetGUID = Guid;
                    ECS::SendEventIfRead(State.Events, Despawned);
                }
            }

            for (const auto& [Entity, Guid] : Leaving)
            {
                // It may have gone with the one before.
                if (!Registry.IsValid(Entity))
                {
                    continue;
                }
                KeepAttached(Registry, State, Entity, Guid);
                if (const FNetStandIn* StandIn = Registry.TryGet<ECS::Read<FNetStandIn>>(Entity); StandIn != nullptr && Registry.IsValid(StandIn->Entity))
                {
                    Registry.Destroy(StandIn->Entity);
                }
                Registry.Destroy(Entity);
            }
        }

        void WriteTearOffMessage(uint32 Guid, TVector<uint8>& OutMsg)
        {
            FNetArchive Writer(OutMsg);
            uint8 Type = static_cast<uint8>(ENetMessage::TearOffEntity);
            Writer << Type;
            Net::WriteNetGuid(Writer, Guid);
        }

        // Leaves Entity a plain local entity, its solver body back to the motion it was authored with if a proxy had frozen it.
        void StripNetworking(ECS::FRegistry& Registry, CWorld* World, FNetWorldState& State, ECS::FEntity Entity)
        {
            const TOptional<EBodyType> Authored = Registry.Get<ECS::Read<SNetworkComponent>>(Entity).AuthoredBodyType;
            NetInterpolation::ThawBody(Registry, World != nullptr ? World->GetPhysicsScene() : nullptr, Entity, Authored);

            Registry.Remove<SNetworkComponent, FNetUploadedPose, FNetUnfrozenProxy, FNetInterpolation, FComponentRepState, FNetDirty, FScriptSyncState, FNetPredictionClient,
                            FNetPredictionServer, FNetCharacterDrive, SNetProxyTag, SNetDrivenTransformTag>(Entity);

            SNetEntityTornOffEvent TornOff;
            TornOff.Entity = Entity;
            ECS::SendEventIfRead(State.Events, TornOff);
        }

        void CollectNetworkedHierarchy(ECS::FRegistry& Registry, ECS::FEntity Entity, TVector<ECS::FEntity>& Out)
        {
            if (Registry.HasAll<SNetworkComponent>(Entity) && !Out.Contains(Entity))
            {
                Out.Add(Entity);
            }
            Registry.GetHierarchy().ForEachChild(Entity, [&](ECS::FEntity Child)
            {
                CollectNetworkedHierarchy(Registry, Child, Out);
            });
        }

        // Ahead of any replication this tick, so nothing more is sent for a torn-off entity and no client despawns its copy.
        void ProcessTearOffs(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State)
        {
            if (State.PendingTearOffs.IsEmpty())
            {
                return;
            }

            TVector<ECS::FEntity> Torn;
            for (ECS::FEntity Root : State.PendingTearOffs)
            {
                if (Registry.IsValid(Root))
                {
                    CollectNetworkedHierarchy(Registry, Root, Torn);
                }
            }
            State.PendingTearOffs.Reset();

            for (ECS::FEntity Entity : Torn)
            {
                const uint32 Guid = Registry.Get<ECS::Read<SNetworkComponent>>(Entity).NetGUID.Value;
                if (Guid != 0)
                {
                    TVector<uint8> Msg;
                    WriteTearOffMessage(Guid, Msg);
                    SendRemoval(State, Guid, Msg);
                    if (State.GuidTable.Find(SNetGUID{ Guid }) == Entity)
                    {
                        State.GuidTable.Unregister(SNetGUID{ Guid });
                    }
                }
                StripNetworking(Registry, World, State, Entity);
            }
        }

        void ApplyTearOff(ECS::FRegistry& Registry, CWorld* World, FNetWorldState& State, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8 Type = 0;
            Reader << Type;
            const uint32 Guid = Net::ReadNetGuid(Reader);
            if (Reader.HasError())
            {
                return;
            }
            const ECS::FEntity Entity = FindLiveEntity(Registry, State, Guid);
            State.GuidTable.Unregister(SNetGUID{ Guid });
            if (Entity != ECS::NullEntity && Registry.HasAll<SNetworkComponent>(Entity))
            {
                StripNetworking(Registry, World, State, Entity);
            }
        }
    }
}
