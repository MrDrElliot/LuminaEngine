#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "Core/Engine/Engine.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Log/Log.h"
#include "Net/NetPrediction.h"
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
#include "World/Entity/Components/TagComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Systems/SystemContext.h"
#include "World/World.h"
#include "World/Net/NetInterpolation.h"
#include "World/WorldContext.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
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
                    // Copied out first, since adding to the same pool can move the parent's component.
                    SNetworkComponent Inherited = Registry.Get<ECS::Read<SNetworkComponent>>(Parent);
                    Inherited.NetGUID       = SNetGUID{};
                    Inherited.LocalRole     = ENetRole::None;
                    Inherited.RemoteRole    = ENetRole::None;
                    Inherited.PredictedBy   = 0;
                    Inherited.PredictionKey = 0;
                    Inherited.bInherited    = true;
                    Inherited.bProxyPhysicsConfigured = false;
                    Inherited.AuthoredBodyType.Reset();
                    Registry.Emplace<SNetworkComponent>(Child, Inherited);
                    if (OutAdded != nullptr)
                    {
                        OutAdded->Add(Child);
                    }
                }
                InheritNetworking(Registry, Child, OutAdded);
            });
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

                // The server tracks live stable ids so a runtime destroy can be despawned to clients.
                if (bAuthority)
                {
                    State.KnownStableGuids.Add(Net.NetGUID.Value);
                }
            }

            State.SubLevelStart    = StableId;
            State.NextSubLevelBase = StableId;
            LOG_DISPLAY("[Net] Adopted {} stable networked entities ({})", Networked.Num(), bAuthority ? "authority" : "proxy");

            if (bAuthority)
            {
                CWorld** World = Registry.Ctx().Find<CWorld*>();
                AdoptStreamedLevels(World != nullptr ? *World : nullptr, Registry, State);
            }
        }

        // Carries the baseline so later updates send only changes, and is recipient-independent.
        void WriteSpawnMessage(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity, uint32 Guid, uint32 Owner,
            const FVector3& Pos, const FQuat& Rot, const FVector3& Scale, TVector<uint8>& OutMsg)
        {
            FNetArchive Writer(OutMsg);
            Net::BindWriters(Writer, State);
            uint8 Type = static_cast<uint8>(ENetMessage::SpawnEntity);
            Writer << Type;
            Net::WriteNetGuid(Writer, Guid);
            WriteVarUInt(Writer, Owner);

            // Seeded only once, since other clients may still be owed a change that seeding again would mark as sent.
            if (!Registry.HasAll<FComponentRepState>(Entity))
            {
                CollectBaseline(Registry, State, Entity, Guid, &Registry.Emplace<FComponentRepState>(Entity), nullptr);
            }

            Net::WriteSpawnComponents(Writer, Registry, State, Entity);
            Net::WriteScriptManifest(Writer, Registry, Entity);
            Net::WriteScriptStates(Writer, Registry, Entity);

            NetQuantize::FQuantizedVector::FromVector(Pos).Write(Writer);
            NetQuantize::FQuantizedQuat::FromQuat(Rot).Write(Writer);
            NetQuantize::FQuantizedVector::FromVector(Scale, NetQuantize::ScaleQuantum).Write(Writer);
        }

        void WriteDespawnMessage(uint32 Guid, TVector<uint8>& OutMsg)
        {
            FNetArchive Writer(OutMsg);
            uint8 Type = static_cast<uint8>(ENetMessage::DespawnEntity);
            Writer << Type;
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

            // A server's stable GUID is still despawned for clients, since ReplicateStableDespawns treats a missing entry as dead.
            const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
            if (State->GuidTable.Find(Net.NetGUID) == Entity)
            {
                State->GuidTable.Unregister(Net.NetGUID);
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
            for (auto [Entity, Net] : Registry.View<ECS::Read<SNetworkComponent>>().Each())
            {
                if (Net.bNetLoadOnClient && Net.NetGUID.Value == 0)
                {
                    Unnamed.Add(Entity);
                }
            }
            for (const ECS::FEntity Entity : Unnamed)
            {
                MintDynamicId(Registry, State, Entity);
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

        void ReplicateStableDespawns(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            LUMINA_PROFILE_SCOPE();
            for (int32 i = 0; i < State.KnownStableGuids.Num(); )
            {
                const uint32 Guid = State.KnownStableGuids[i];
                const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
                if (Entity == ECS::NullEntity || !Registry.IsValid(Entity))
                {
                    TVector<uint8> Buffer;
                    WriteDespawnMessage(Guid, Buffer);
                    SendRemoval(State, Guid, Buffer);
                    ++State.Stats.DespawnsSent;
                    State.GuidTable.Unregister(SNetGUID{ Guid });
                    State.KnownStableGuids.RemoveAt(i);
                }
                else
                {
                    ++i;
                }
            }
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

        // Client, create + link a server-spawned entity, then apply its components.
        void ApplySpawnEntity(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size)
        {
            LUMINA_PROFILE_SCOPE();
            FNetArchive Reader(Data, Size);
            uint8 Type = 0;
            Reader << Type;
            const uint32 Guid  = Net::ReadNetGuid(Reader);
            const uint32 Owner = ReadVarUInt(Reader);
            if (Reader.HasError() || FindLiveEntity(Registry, State, Guid) != ECS::NullEntity)
            {
                return; // malformed, or we already have this entity
            }

            Net::BindReaders(Reader, State);
            const ECS::FEntity Entity = Registry.Create();
            Net::ReadSpawnComponents(Reader, Registry, State, Entity);
            if (!Reader.HasError())
            {
                const uint32 ScriptCount = Net::ReadScriptManifest(Reader, Registry, Entity);
                Net::ReadScriptStates(Reader, Registry, Entity, ScriptCount);
            }
            State.References.Assign(Guid);

            // Spawn pose
            NetQuantize::FQuantizedVector QPos;
            QPos.Read(Reader);
            NetQuantize::FQuantizedQuat   QRot;
            QRot.Read(Reader);
            NetQuantize::FQuantizedVector QScale;
            QScale.Read(Reader);

            // A script's OnAttach ran while the states were read, and it may have destroyed what it was attached to.
            if (!Registry.IsValid(Entity))
            {
                return;
            }
            if (Reader.HasError())
            {
                Registry.Destroy(Entity);
                return;
            }

            if (STransformComponent* T = Registry.TryGet<ECS::Write<STransformComponent>>(Entity))
            {
                T->SetLocation(QPos.ToVector());
                T->SetRotation(QRot.ToQuat());
                T->SetScale(QScale.ToVector(NetQuantize::ScaleQuantum));
            }

            // A spawned tag arrives as the component alone, and lookups read the per-tag storage it belongs in.
            if (const STagComponent* Tag = Registry.TryGet<ECS::Read<STagComponent>>(Entity))
            {
                const FName TagName = Tag->Tag;
                ECS::Utils::SetEntityTag(Registry, Entity, TagName);
            }

            if (!Registry.IsValid(Entity))
            {
                return;
            }
            SNetworkComponent& Net = Registry.GetOrEmplace<SNetworkComponent>(Entity);
            Net.NetGUID            = SNetGUID{ Guid };
            Net.OwningConnectionId = Owner;
            State.GuidTable.Register(Net.NetGUID, Entity);
            NoteArrival(State, Guid);

            // Taken before any script runs, so an owner's first write to a Sync field is seen as a change.
            ScriptNet::TrackSync(Registry, Entity);

            // Now that this entity's NetGUID is registered, reparent any children that were waiting on it.
            Net::DrainPendingAttach(Registry, State, Guid, Entity);

            SNetEntitySpawnedEvent Spawned;
            Spawned.Entity             = Entity;
            Spawned.NetGUID            = Guid;
            Spawned.OwningConnectionId = Owner;
            ECS::SendEventIfRead(State.Events, Spawned);

            ResolvePredictedSpawn(Registry, State, Entity);
        }

        // Client, destroy a despawned entity.
        void ApplyDespawnEntity(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size)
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
            if (Entity != ECS::NullEntity)
            {
                SNetEntityDespawnedEvent Despawned;
                Despawned.Entity  = Entity;
                Despawned.NetGUID = Guid;
                ECS::SendEventIfRead(State.Events, Despawned);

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

            Registry.Remove<SNetworkComponent, FRepTransform, FNetInterpolation, FComponentRepState, FNetDirty, FScriptSyncState, FNetPredictionClient,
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
                    State.KnownStableGuids.RemoveSingleSwap(Guid);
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
