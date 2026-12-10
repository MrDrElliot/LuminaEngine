#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Core/Serialization/NetArchive.h"
#include "Log/Log.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Net/ScriptRepState.h"
#include "SaveGame/WorldSaveState.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/LevelInstanceComponent.h"
#include "World/Subsystems/LevelStreamingSubsystem.h"
#include "World/Entity/TransformUtils.h"
#include "World/World.h"
#include "World/WorldContext.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
        namespace
        {
            FNetSubLevel* FindSubLevelByInstance(FNetWorldState& State, ECS::FEntity Instance)
            {
                for (FNetSubLevel& Level : State.SubLevels)
                {
                    if (Level.Instance == Instance)
                    {
                        return &Level;
                    }
                }
                return nullptr;
            }

            FNetSubLevel* FindSubLevelByBase(FNetWorldState& State, uint32 Base)
            {
                for (FNetSubLevel& Level : State.SubLevels)
                {
                    if (Level.Base == Base)
                    {
                        return &Level;
                    }
                }
                return nullptr;
            }

            void InsertSubLevel(FNetWorldState& State, FNetSubLevel&& Level)
            {
                const auto It = Algo::UpperBound(State.SubLevels, Level.Base, [](uint32 Value, const FNetSubLevel& Other) { return Value < Other.Base; });
                State.SubLevels.Insert(Move(Level), static_cast<int32>(It - State.SubLevels.begin()));
            }

            // Both peers copy the same file, so both inherit into the same entities and number them alike.
            void InheritLevelNetworking(ECS::FRegistry& Registry, TSpan<const ECS::FEntity> Entities)
            {
                TVector<ECS::FEntity> Authored;
                for (ECS::FEntity Entity : Entities)
                {
                    if (Registry.IsValid(Entity) && Registry.HasAll<SNetworkComponent>(Entity))
                    {
                        Authored.Add(Entity);
                    }
                }
                for (ECS::FEntity Entity : Authored)
                {
                    InheritNetworking(Registry, Entity);
                }
            }

            void AssignLevelIds(ECS::FRegistry& Registry, FNetWorldState& State, TSpan<const ECS::FEntity> Entities, uint32 Base, bool bAuthority)
            {
                for (uint32 Index = 0; Index < (uint32)Entities.Num(); ++Index)
                {
                    const ECS::FEntity Entity = Entities[Index];
                    SNetworkComponent* Net = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Write<SNetworkComponent>>(Entity) : nullptr;
                    if (Net == nullptr || !Net->bNetLoadOnClient)
                    {
                        continue;
                    }
                    Net->NetGUID            = SNetGUID{ Base + Index };
                    Net->OwningConnectionId = 0;
                    State.GuidTable.Register(Net->NetGUID, Entity);
                    if (bAuthority)
                    {
                        State.KnownStableGuids.Add(Net->NetGUID.Value);
                    }
                }
            }

            void WriteLevelMessage(TVector<uint8>& Out, ENetMessage Type, uint32 Base)
            {
                FNetArchive Writer(Out);
                uint8 TypeByte = static_cast<uint8>(Type);
                Writer << TypeByte;
                WriteVarUInt(Writer, Base);
            }

            bool ReadLevelMessage(const uint8* Data, SIZE_T Size, uint32& OutBase)
            {
                FNetArchive Reader(Data, Size);
                uint8 Type = 0;
                Reader << Type;
                OutBase = ReadVarUInt(Reader);
                return !Reader.HasError();
            }

            void QueueForJoinedClients(FNetWorldState& State, const TVector<uint8>& Message)
            {
                for (auto& [Connection, View] : State.ClientViews)
                {
                    if (View.bJoined)
                    {
                        Net::AppendFramedMessage(View.PendingReliable, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
                    }
                }
            }

            // How a client finds the same instance, written once and sent to every client that joins while the level is in.
            bool WriteLoadMessage(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Instance, const FNetSubLevel& Level, TVector<uint8>& Out)
            {
                const SLevelInstanceComponent* Component = Registry.TryGet<SLevelInstanceComponent>(Instance);
                if (Component == nullptr)
                {
                    return false;
                }

                FNetArchive Writer(Out);
                uint8 Type = static_cast<uint8>(ENetMessage::LoadSubLevel);
                Writer << Type;
                WriteVarUInt(Writer, Level.Base);
                WriteVarUInt(Writer, Level.Count);
                FGuid Asset = Component->Level.GetGUID();
                Writer << Asset;

                if (const SStreamedEntityComponent* Streamed = Registry.TryGet<SStreamedEntityComponent>(Instance))
                {
                    const FNetSubLevel* Outer = FindSubLevelByInstance(State, Streamed->Instance);
                    if (Outer == nullptr)
                    {
                        return false;
                    }
                    uint8 Locator = static_cast<uint8>(ENetLevelLocator::Nested);
                    Writer << Locator;
                    WriteVarUInt(Writer, Outer->Base);
                    WriteVarUInt(Writer, Streamed->LevelIndex);
                }
                else if (SaveGame::IsLevelEntity(Registry, Instance))
                {
                    uint8 Locator = static_cast<uint8>(ENetLevelLocator::MapEntity);
                    Writer << Locator;
                    uint32 Handle = Instance.Value;
                    Writer << Handle;
                }
                else
                {
                    uint8 Locator = static_cast<uint8>(ENetLevelLocator::Spawned);
                    Writer << Locator;
                    const FTransform Transform = ECS::Utils::ComputeWorldTransform(Registry, Instance);
                    FVector3 Location = Transform.GetLocation();
                    FQuat    Rotation = Transform.GetRotation();
                    FVector3 Scale    = Transform.GetScale();
                    Writer << Location.x << Location.y << Location.z;
                    Writer << Rotation.x << Rotation.y << Rotation.z << Rotation.w;
                    Writer << Scale.x << Scale.y << Scale.z;
                }
                return !Writer.HasError();
            }

            bool ReadLoadMessage(const uint8* Data, SIZE_T Size, FNetSubLevelRequest& Out)
            {
                FNetArchive Reader(Data, Size);
                uint8 Type = 0;
                Reader << Type;
                Out.Base  = ReadVarUInt(Reader);
                Out.Count = ReadVarUInt(Reader);
                Reader << Out.Level;
                uint8 Locator = 0;
                Reader << Locator;
                Out.Locator = static_cast<ENetLevelLocator>(Locator);
                switch (Out.Locator)
                {
                case ENetLevelLocator::Nested:
                    Out.Entity     = ReadVarUInt(Reader);
                    Out.LevelIndex = ReadVarUInt(Reader);
                    break;
                case ENetLevelLocator::MapEntity:
                    Reader << Out.Entity;
                    break;
                case ENetLevelLocator::Spawned:
                {
                    FVector3 Location, Scale;
                    FQuat Rotation;
                    Reader << Location.x << Location.y << Location.z;
                    Reader << Rotation.x << Rotation.y << Rotation.z << Rotation.w;
                    Reader << Scale.x << Scale.y << Scale.z;
                    Out.Transform = FTransform(Location);
                    Out.Transform.SetRotation(Rotation);
                    Out.Transform.SetScale(Scale);
                    break;
                }
                default:
                    return false;
                }
                return !Reader.HasError() && Out.Count > 0;
            }

            enum class EResolve : uint8 { Pending, Found, Refused };

            // Pending while the level that places the instance is still loading here.
            EResolve ResolveRequest(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, const FNetSubLevelRequest& Request, ECS::FEntity& OutInstance)
            {
                ECS::FEntity Instance = ECS::NullEntity;
                switch (Request.Locator)
                {
                case ENetLevelLocator::MapEntity:
                    Instance = ECS::FEntity::FromPacked(Request.Entity);
                    break;
                case ENetLevelLocator::Nested:
                {
                    const FNetSubLevel* Outer = FindSubLevelByBase(State, Request.Entity);
                    CLevelStreamingSubsystem* Streaming = World->GetLevelStreaming();
                    const TSpan<const ECS::FEntity> Entities = Outer != nullptr && Streaming != nullptr ? Streaming->GetLevelEntities(Outer->Instance) : TSpan<const ECS::FEntity>();
                    if (Request.LevelIndex >= (uint32)Entities.Num())
                    {
                        return EResolve::Pending;
                    }
                    Instance = Entities[Request.LevelIndex];
                    break;
                }
                case ENetLevelLocator::Spawned:
                {
                    OutInstance = World->ConstructEntity("LevelInstance", Request.Transform);
                    SLevelInstanceComponent& Component = Registry.Emplace<SLevelInstanceComponent>(OutInstance);
                    Component.Level        = TSoftObjectPtr<CWorld>(Request.Level);
                    Component.bLoadOnStart = false;
                    return EResolve::Found;
                }
                }

                const SLevelInstanceComponent* Component = Registry.IsValid(Instance) ? Registry.TryGet<SLevelInstanceComponent>(Instance) : nullptr;
                if (Component == nullptr || Component->Level.GetGUID() != Request.Level)
                {
                    LOG_ERROR("[Net][Client] The host streamed a level into an instance this world does not have, so it stays out here.");
                    return EResolve::Refused;
                }
                OutInstance = Instance;
                return EResolve::Found;
            }

            // As when the map loads, what only the host runs goes, its slot kept so the rest keep their level index.
            void ClientAdoptLevel(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, const FNetSubLevel& Level, TSpan<const ECS::FEntity> Entities)
            {
                TVector<ECS::FEntity> ServerOnly;
                for (ECS::FEntity Entity : Entities)
                {
                    const SNetworkComponent* Net = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity) : nullptr;
                    if (Net != nullptr && !Net->bNetLoadOnClient)
                    {
                        ServerOnly.Add(Entity);
                    }
                }
                for (ECS::FEntity Entity : ServerOnly)
                {
                    if (Registry.IsValid(Entity))
                    {
                        World->DestroyEntity(Entity);
                    }
                }

                AssignLevelIds(Registry, State, Entities, Level.Base, false);

                TVector<uint8> Ready;
                WriteLevelMessage(Ready, ENetMessage::SubLevelReady, Level.Base);
                if (State.Transport != nullptr)
                {
                    Net::SendFramed(*State.Transport, State.ServerConnection, Ready.GetData(), static_cast<SIZE_T>(Ready.Num()), 0, ESendMode::Reliable);
                }
            }

            uint32 NestingDepth(const ECS::FRegistry& Registry, ECS::FEntity Instance)
            {
                uint32 Depth = 0;
                for (const SStreamedEntityComponent* Streamed = Registry.TryGet<SStreamedEntityComponent>(Instance); Streamed != nullptr;
                    Streamed = Registry.TryGet<SStreamedEntityComponent>(Streamed->Instance))
                {
                    ++Depth;
                }
                return Depth;
            }
        }

        void ProcessSubLevelRequests(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State)
        {
            CLevelStreamingSubsystem* Streaming = World->GetLevelStreaming();
            if (Streaming == nullptr)
            {
                return;
            }

            // Rescanned after each one, since placing a level can resolve a request ahead of it.
            for (bool bProgress = true; bProgress; )
            {
                bProgress = false;
                for (int32 Index = 0; Index < State.SubLevelRequests.Num(); ++Index)
                {
                    ECS::FEntity Instance = ECS::NullEntity;
                    const EResolve Result = ResolveRequest(World, Registry, State, State.SubLevelRequests[Index], Instance);
                    if (Result == EResolve::Pending)
                    {
                        continue;
                    }

                    const FNetSubLevelRequest Request = State.SubLevelRequests[Index];
                    State.SubLevelRequests.RemoveAt(Index);
                    bProgress = true;
                    if (Result == EResolve::Found)
                    {
                        FNetSubLevel Level;
                        Level.Instance     = Instance;
                        Level.Base         = Request.Base;
                        Level.Count        = Request.Count;
                        Level.bSpawnedHere = Request.Locator == ENetLevelLocator::Spawned;

                        // A world that was standalone before it joined may have streamed the level in already.
                        if (Streaming->GetLevelState(Instance) == ELevelState::Loaded)
                        {
                            ClientAdoptLevel(World, Registry, State, Level, Streaming->GetLevelEntities(Instance));
                        }
                        else
                        {
                            Streaming->ApplyHostLoad(Instance);
                        }
                        InsertSubLevel(State, Move(Level));
                    }
                    break;
                }
            }
        }

        void AdoptStreamedLevels(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State)
        {
            CLevelStreamingSubsystem* Streaming = World != nullptr ? World->GetLevelStreaming() : nullptr;
            if (Streaming == nullptr)
            {
                return;
            }
            TVector<ECS::FEntity> Loaded;
            Streaming->GetLoadedLevels(Loaded);

            // An outer level's base is in its nested instances' locators, so outer levels go first.
            Algo::Sort(Loaded, [&](ECS::FEntity A, ECS::FEntity B)
            {
                return NestingDepth(Registry, A) < NestingDepth(Registry, B);
            });
            for (ECS::FEntity Instance : Loaded)
            {
                const TSpan<const ECS::FEntity> Entities = Streaming->GetLevelEntities(Instance);
                OnLevelInstantiated(World, Instance, Entities);
            }
        }

        void OnLevelInstantiated(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities)
        {
            ECS::FRegistry& Registry = World->GetEntityRegistry();
            FNetWorldState* State = Registry.Ctx().Find<FNetWorldState>();

            // A level streamed in before networking started is numbered with the map, once the map's own ids are known.
            if (State == nullptr || !State->bStableEntitiesAdopted)
            {
                return;
            }

            InheritLevelNetworking(Registry, Entities);

            if (World->GetNetMode() == ENetMode::Client)
            {
                if (const FNetSubLevel* Level = FindSubLevelByInstance(*State, Instance))
                {
                    ClientAdoptLevel(World, Registry, *State, *Level, Entities);
                }

                // The level may place instances other requests were waiting for.
                ProcessSubLevelRequests(World, Registry, *State);
                return;
            }

            if (FindSubLevelByInstance(*State, Instance) != nullptr)
            {
                return;
            }

            const uint32 Count = Math::Max<uint32>(1u, static_cast<uint32>(Entities.Num()));
            if (State->NextSubLevelBase > NetGUID_DynamicStart - Count)
            {
                LOG_ERROR("[Net][Server] Streamed levels used up the stable id range, so level instance {} does not replicate.", Instance.GetIndex());
                return;
            }

            FNetSubLevel Level;
            Level.Instance = Instance;
            Level.Base     = State->NextSubLevelBase;
            Level.Count    = Count;
            if (!WriteLoadMessage(World, Registry, *State, Instance, Level, Level.LoadMessage))
            {
                LOG_ERROR("[Net][Server] Level instance {} cannot be found by clients, so it does not replicate.", Instance.GetIndex());
                return;
            }
            State->NextSubLevelBase += Count;

            AssignLevelIds(Registry, *State, Entities, Level.Base, true);
            QueueForJoinedClients(*State, Level.LoadMessage);
            InsertSubLevel(*State, Move(Level));
        }

        void OnLevelUnloading(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities)
        {
            ECS::FRegistry& Registry = World->GetEntityRegistry();
            FNetWorldState* State = Registry.Ctx().Find<FNetWorldState>();
            FNetSubLevel* Level = State != nullptr ? FindSubLevelByInstance(*State, Instance) : nullptr;
            if (Level == nullptr)
            {
                return;
            }

            // Taken out before the entities go, so an unload is not sent to clients as a despawn of each one.
            const uint32 Base  = Level->Base;
            const uint32 Count = Level->Count;
            if (World->GetNetMode() != ENetMode::Client)
            {
                State->KnownStableGuids.RemoveAllSwap([&](uint32 Guid) { return Guid - Base < Count; });
                for (ECS::FEntity Entity : Entities)
                {
                    const SNetworkComponent* Net = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity) : nullptr;
                    if (Net != nullptr && Net->NetGUID.Value - Base < Count && State->GuidTable.Find(Net->NetGUID) == Entity)
                    {
                        State->GuidTable.Unregister(Net->NetGUID);
                    }
                }

                TVector<uint8> Unload;
                WriteLevelMessage(Unload, ENetMessage::UnloadSubLevel, Base);
                QueueForJoinedClients(*State, Unload);
            }
            State->SubLevels.RemoveAll([&](const FNetSubLevel& Other) { return Other.Base == Base; });
        }

        void ApplyLoadSubLevel(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size)
        {
            FNetSubLevelRequest Request;
            if (!ReadLoadMessage(Data, Size, Request))
            {
                LOG_ERROR("[Net][Client] A level the host streamed in arrived damaged, so it stays out here.");
                return;
            }
            State.SubLevelRequests.Add(Request);
            ProcessSubLevelRequests(World, Registry, State);
        }

        void ApplyUnloadSubLevel(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size)
        {
            uint32 Base = 0;
            if (!ReadLevelMessage(Data, Size, Base))
            {
                return;
            }
            State.SubLevelRequests.RemoveAll([&](const FNetSubLevelRequest& Request) { return Request.Base == Base; });

            FNetSubLevel* Level = FindSubLevelByBase(State, Base);
            CLevelStreamingSubsystem* Streaming = World->GetLevelStreaming();
            if (Level == nullptr || Streaming == nullptr)
            {
                return;
            }

            const ECS::FEntity Instance = Level->Instance;
            const bool bSpawnedHere = Level->bSpawnedHere;

            // Before any reload the host sends next, and a level still loading never reaches OnLevelUnloading.
            Streaming->ApplyHostUnload(Instance);
            State.SubLevels.RemoveAll([&](const FNetSubLevel& Other) { return Other.Base == Base; });
            if (bSpawnedHere && Registry.IsValid(Instance))
            {
                World->DestroyEntity(Instance);
            }
        }

        void ApplySubLevelReady(ECS::FRegistry& Registry, FNetWorldState& State, uint32 Connection, const uint8* Data, SIZE_T Size)
        {
            uint32 Base = 0;
            FNetSubLevel* Level = ReadLevelMessage(Data, Size, Base) ? FindSubLevelByBase(State, Base) : nullptr;
            FNetClientView* View = State.ClientViews.Find(Connection);
            if (Level == nullptr || View == nullptr || !View->bJoined)
            {
                return;
            }
            Level->ReadyClients.Add(Connection);

            // The client copied the level as authored, so it learns what changed since, the way a joiner learns the map.
            TVector<uint8> Message;
            for (uint32 Guid : Level->Destroyed)
            {
                Message.Reset();
                WriteDespawnMessage(Guid, Message);
                Net::AppendFramedMessage(View->PendingReliable, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
            }
            for (uint32 Index = 0; Index < Level->Count; ++Index)
            {
                const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Level->Base + Index });
                if (!Registry.IsValid(Entity) || !Registry.HasAll<FComponentRepState>(Entity) || !Registry.Get<ECS::Read<SNetworkComponent>>(Entity).bReplicates)
                {
                    continue;
                }
                Message.Reset();
                CollectBaseline(Registry, State, Entity, Level->Base + Index, nullptr, &Message);
                Net::AppendFramedMessage(View->PendingReliable, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
            }

            // Owners of the level's entities reach this client only now that it holds them.
            State.OwnershipJoiners.AddUnique(Connection);
        }

        bool RecordSubLevelDespawn(FNetWorldState& State, uint32 Guid)
        {
            if (Guid < State.SubLevelStart)
            {
                return false;
            }
            if (FNetSubLevel* Level = State.FindSubLevelOf(Guid))
            {
                Level->Destroyed.Add(Guid);
            }
            return true;
        }

        void SendSubLevelsToJoiner(FNetWorldState& State, FConnectionHandle Connection)
        {
            if (State.SubLevels.IsEmpty())
            {
                return;
            }
            TVector<uint8> Batch;
            for (const FNetSubLevel& Level : State.SubLevels)
            {
                Net::AppendFramedMessage(Batch, Level.LoadMessage.GetData(), static_cast<SIZE_T>(Level.LoadMessage.Num()));
            }
            State.Transport->Send(Connection, Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), 0, ESendMode::Reliable);
        }

        void ForgetSubLevelClient(FNetWorldState& State, uint32 Connection)
        {
            for (FNetSubLevel& Level : State.SubLevels)
            {
                Level.ReadyClients.Remove(Connection);
            }
        }
    }
}
