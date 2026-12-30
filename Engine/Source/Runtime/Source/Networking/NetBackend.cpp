#include "RuntimePCH.h"
#include "Networking/NetBackend.h"

#include "Core/Engine/EngineURL.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectIteration.h"
#include "Core/Object/ProjectClass.h"
#include "Core/Object/ScriptClass.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Threading/Thread.h"
#include "Log/Log.h"
#include "Networking/INetworkRuntime.h"
#include "Networking/NetMessages.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptNet.h"
#include "World/ECS/EventQueue.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Net/NetInterpolation.h"
#include "World/World.h"
#include "World/WorldContext.h"

namespace Lumina
{
    namespace NetBackendInternal
    {
        // Bump on any change to the bytes written here, which the schema cannot see for itself.
        constexpr uint32 WireFormat = 2;

        enum class EPacket : uint8
        {
            Hello,
            Refusal,
            Rpc,
            Message,
            State,
            AskState,
            TearOff,
            Transfer,
        };

        // On every entity a backend bound, so one that is destroyed takes its id with it.
        struct FNetIdentity
        {
            uint32 NetId  = 0;
            uint32 Owner  = 0;
            bool   bDirty = false;

            // On a client, the numbers of the components the host last said it has.
            TVector<uint32> Synced;
        };

        // Dead entities are swept out of the id map once it has doubled since the last sweep, starting here.
        constexpr int32 MinForgetAt = 256;

        void WriteKind(FNetArchive& Writer, EPacket Kind)
        {
            uint8 Byte = static_cast<uint8>(Kind);
            Writer << Byte;
        }

        // Netcode often hears from its socket on a thread of its own, where touching the world would corrupt it.
        bool RefuseOffThread(const char* Function)
        {
            const bool bOffThread = !Threading::IsMainThread();
            if (bOffThread)
            {
                LOG_ERROR("[Net] CNetBackend::{} was called off the game thread, so it did nothing. Queue what arrived and hand it over in OnUpdate.", Function);
            }
            return bOffThread;
        }

        SNetPacket MakePacket(ENetMessageTarget Target, uint32 Connection = 0, uint32 NetId = 0)
        {
            SNetPacket Packet;
            Packet.Target     = Target;
            Packet.Connection = Connection;
            Packet.NetId      = NetId;
            return Packet;
        }

        SNetPacket MakeRpcPacket(ENetMessageTarget Target, uint32 Connection, uint32 NetId, FScriptRpcCall& Call)
        {
            SNetPacket Packet = MakePacket(Target, Connection, NetId);
            Packet.bReliable  = Call.IsReliable();
            FNetArchive Writer(Packet.Bytes);
            WriteKind(Writer, EPacket::Rpc);
            WriteVarUInt(Writer, NetId);
            Call.Serialize(Writer);
            return Packet;
        }

        // Each field is written apart from the rest, so the receiver can tell which ones differ from what it has. One this client may not have has no size.
        void WriteFields(FNetArchive& Writer, const CStruct& Struct, void* Data, ENetRecipient To, TVector<uint8>& Values, TVector<uint32>& Offsets)
        {
            Struct.NetSerializeSyncFlat(Writer, Data, Values, Offsets);
            const TSpan<const FNetField> Fields = Struct.GetNetFields();
            WriteVarUInt(Writer, static_cast<uint32>(Fields.Num()));
            for (int32 Field = 0; Field < Fields.Num(); ++Field)
            {
                if (!Fields[Field].Reaches(To))
                {
                    WriteVarUInt(Writer, 0);
                    continue;
                }
                const uint32 Size = Offsets[Field + 1] - Offsets[Field];
                WriteVarUInt(Writer, Size + 1);
                Writer.Serialize(Values.GetData() + Offsets[Field], Size);
            }
        }

        // What arrived for one script or component, less the fields that already hold what was sent.
        struct FArrivedFields
        {
            TVector<uint8>  Values;
            TVector<uint8>  Mask;
            // Zero ended, as script handlers are found by.
            TVector<char>   Names;

            // False when the bytes are damaged or the sender's type has other fields.
            bool Read(FNetArchive& Reader, const CStruct& Struct, void* Data)
            {
                const TSpan<const FNetField> Fields = Struct.GetNetFields();
                Struct.NetSerializeSyncFlat(Reader, Data, Held, HeldOffsets);
                Values.Reset();
                Names.Reset();
                Mask.Init(0, (Fields.Num() + 7) / 8);
                if (ReadVarUInt(Reader) != static_cast<uint32>(Fields.Num()))
                {
                    return false;
                }
                for (int32 Field = 0; Field < Fields.Num(); ++Field)
                {
                    const uint32 Coded = ReadVarUInt(Reader);
                    if (Coded == 0 && !Reader.HasError())
                    {
                        continue;
                    }
                    const uint32 Size  = Coded - 1;
                    const int32  Start = Values.Num();
                    if (Reader.HasError() || static_cast<int64>(Size) > Reader.TotalSize() - Reader.Tell())
                    {
                        return false;
                    }
                    Values.SetNum(Start + static_cast<int32>(Size));
                    Reader.Serialize(Values.GetData() + Start, Size);

                    const TSpan<const uint8> Sent(Values.GetData() + Start, Size);
                    const TSpan<const uint8> Have(Held.GetData() + HeldOffsets[Field], HeldOffsets[Field + 1] - HeldOffsets[Field]);
                    if (Algo::Equal(Sent, Have))
                    {
                        Values.SetNum(Start);
                        continue;
                    }
                    Mask[Field >> 3] |= static_cast<uint8>(1u << (Field & 7));
                    const char* const Name = *Fields[Field].Property->GetPropertyName();
                    Names.Append(Name, Name + strlen(Name) + 1);
                }
                return !Reader.HasError();
            }

        private:

            TVector<uint8>  Held;
            TVector<uint32> HeldOffsets;
        };

        SNetAddress AddressOf(const FWorldContext& Context)
        {
            SNetAddress Address;
            Address.Host    = Context.NetMode == ENetMode::Client ? Context.NetHost : FString();
            Address.Port    = Context.NetPort;
            Address.Options = Context.NetOptions;
            return Address;
        }

        TStrongObjectPtr<CNetBackend> Create()
        {
            CClass* const Class = FindProjectClass<CNetBackend>();
            if (Class != nullptr && HasNetworkRuntime())
            {
                LOG_WARN_ONCE("[Net] {} is not used while the Networking plugin is enabled. Disable the plugin in the project to run on it.", Class->GetName());
                return nullptr;
            }
            return Class != nullptr ? NewObject<CNetBackend>(Class) : nullptr;
        }

        // The game asked for a session nothing here can give it, so it is told the way a failed join is and plays on alone.
        void FallBackToStandalone(CWorld& World, FWorldContext& Context)
        {
            const bool bClient = Context.NetMode == ENetMode::Client;
            const char* const Remedy = Context.Backend != nullptr
                ? "the project's network backend declined it"
                : "no networking is installed. Enable the Networking plugin, or derive a class from CNetBackend";
            if (bClient)
            {
                LOG_ERROR("[Net] '{}' cannot connect to {}:{}, since {}.", *World.GetName(), *Context.NetHost, Context.NetPort, Remedy);
            }
            else
            {
                LOG_ERROR("[Net] '{}' cannot host on port {}, since {}.", *World.GetName(), Context.NetPort, Remedy);
            }

            Context.NetMode = ENetMode::Standalone;
            if (bClient)
            {
                SNetSessionEvent Event;
                Event.Kind   = ENetSessionEventKind::LeftHost;
                Event.Reason = ENetLeaveReason::ConnectFailed;
                ECS::SendEvent(World.GetEventQueues(), Event);
            }
        }
    }

    FString SNetAddress::GetOption(const FString& Key) const
    {
        return FURL::FindOption(Options, Key);
    }

    //~ What a backend tells the engine

    void CNetBackend::NotifyJoinedHost(uint32 InLocalConnection)
    {
        if (NetBackendInternal::RefuseOffThread("NotifyJoinedHost") || World == nullptr || bJoined)
        {
            return;
        }
        bJoined         = true;
        LocalConnection = InLocalConnection;
        Refusal         = ENetLeaveReason::None;
        if (FWorldContext* Context = World->GetWorldContext())
        {
            Context->NetMode      = ENetMode::Client;
            Context->bNetAnswered = true;
        }

        // What was bound before this peer knew its own id could not tell which of it is this peer's.
        for (const auto& [NetId, Entity] : Entities.GuidToEntity)
        {
            if (World->GetEntityRegistry().IsValid(Entity))
            {
                RefreshControl(Entity);
            }
        }
        RaiseSessionEvent(ENetSessionEventKind::JoinedHost, 0, ENetLeaveReason::None);

        // First of everything sent, so a host whose build differs reads nothing else from this one.
        SNetPacket Hello = NetBackendInternal::MakePacket(ENetMessageTarget::Host);
        FNetArchive Writer(Hello.Bytes);
        NetBackendInternal::WriteKind(Writer, NetBackendInternal::EPacket::Hello);
        FNetSchema Mine = GetSchema();
        Mine.Serialize(Writer);
        OnSend(Hello);
    }

    // The level keeps the connection it was played as, so what this peer owned does not change hands while it is offline.
    void CNetBackend::NotifyLeftHost(ENetLeaveReason Reason)
    {
        if (NetBackendInternal::RefuseOffThread("NotifyLeftHost"))
        {
            return;
        }
        bJoined = false;
        RaiseSessionEvent(ENetSessionEventKind::LeftHost, 0, Refusal != ENetLeaveReason::None ? Refusal : Reason);
        Refusal = ENetLeaveReason::None;
    }

    void CNetBackend::NotifyClientJoined(uint32 Connection)
    {
        if (!NetBackendInternal::RefuseOffThread("NotifyClientJoined") && Connection != 0 && !Clients.Contains(Connection))
        {
            // A backend may hand a number out again at once, and its new holder owns none of what the last one did.
            if (Departed.Contains(Connection))
            {
                ReleaseDeparted();
            }
            Clients.Add(Connection);
            Unverified.Add(Connection);
            RaiseSessionEvent(ENetSessionEventKind::ClientJoined, Connection, ENetLeaveReason::None);
        }
    }

    void CNetBackend::NotifyClientLeft(uint32 Connection)
    {
        if (!NetBackendInternal::RefuseOffThread("NotifyClientLeft") && Clients.Contains(Connection))
        {
            Clients.Remove(Connection);
            Unverified.Remove(Connection);
            Departed.Add(Connection);
            RaiseSessionEvent(ENetSessionEventKind::ClientLeft, Connection, ENetLeaveReason::None);
        }
    }

    // A frame after the leave event, so its readers still see what the player held.
    void CNetBackend::ReleaseDeparted()
    {
        const TVector<uint32> Gone = Move(Departed);
        Departed.Reset();
        if (Gone.IsEmpty() || World == nullptr)
        {
            return;
        }
        TVector<ECS::FEntity> Held;
        for (const auto& [NetId, Entity] : Entities.GuidToEntity)
        {
            if (const uint32 Owner = GetOwner(Entity); Owner != 0 && Gone.Contains(Owner))
            {
                Held.Add(Entity);
            }
        }
        for (const ECS::FEntity Entity : Held)
        {
            SetOwner(Entity, 0);
        }
    }

    void CNetBackend::RaiseSessionEvent(ENetSessionEventKind Kind, uint32 Connection, ENetLeaveReason Reason) const
    {
        if (World != nullptr)
        {
            SNetSessionEvent Event;
            Event.Kind         = Kind;
            Event.ConnectionId = Connection;
            Event.Reason       = Reason;
            ECS::SendEvent(World->GetEventQueues(), Event);
        }
    }

    const FNetSchema& CNetBackend::GetSchema()
    {
        if (Schema.Format == 0)
        {
            Schema = FNetSchema::Build(NetBackendInternal::WireFormat);
        }
        return Schema;
    }

    uint32 CNetBackend::GetBuildHash()
    {
        return GetSchema().GetHash();
    }

    bool CNetBackend::Refuse(uint32 Connection, ENetLeaveReason Reason)
    {
        if (!Clients.Contains(Connection))
        {
            return false;
        }
        SNetPacket Packet = NetBackendInternal::MakePacket(ENetMessageTarget::Client, Connection);
        FNetArchive Writer(Packet.Bytes);
        NetBackendInternal::WriteKind(Writer, NetBackendInternal::EPacket::Refusal);
        uint8 Code = static_cast<uint8>(Reason);
        Writer << Code;
        OnSend(Packet);
        if (!OnKick(Connection, Reason == ENetLeaveReason::Banned))
        {
            return false;
        }
        NotifyClientLeft(Connection);
        return true;
    }

    //~ Entities

    void CNetBackend::BindEntity(ECS::FEntity Entity, uint32 NetId, uint32 Owner)
    {
        if (NetBackendInternal::RefuseOffThread("BindEntity") || World == nullptr || NetId == 0 || !World->GetEntityRegistry().IsValid(Entity))
        {
            return;
        }
        if (FindNetId(Entity) == NetId)
        {
            SetOwnerOf(Entity, Owner);
            return;
        }
        UnbindEntity(Entity);
        ForgetDestroyed();

        // An entity copied from a bound one still carries that one's component.
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        Registry.GetOrEmplace<NetBackendInternal::FNetIdentity>(Entity) = { NetId, Owner };
        Entities.Register(SNetGUID{ NetId }, Entity);
        ScriptNet::TrackSync(Registry, Entity);
        RefreshControl(Entity);

        if (!IsHost())
        {
            SNetEntitySpawnedEvent Spawned;
            Spawned.Entity             = Entity;
            Spawned.NetGUID            = NetId;
            Spawned.OwningConnectionId = Owner;
            ECS::SendEventIfRead(&World->GetEventQueues(), Spawned);
            for (const uint32 Holder : References.TakeHoldersOf(NetId))
            {
                AskForState(Holder);
            }
        }
    }

    void CNetBackend::UnbindEntity(ECS::FEntity Entity)
    {
        const uint32 NetId = NetBackendInternal::RefuseOffThread("UnbindEntity") ? 0u : FindNetId(Entity);
        if (NetId == 0)
        {
            return;
        }
        Unbind(Entity, NetId);
        if (!IsHost())
        {
            SNetEntityDespawnedEvent Despawned;
            Despawned.Entity  = Entity;
            Despawned.NetGUID = NetId;
            ECS::SendEventIfRead(&World->GetEventQueues(), Despawned);
        }
    }

    void CNetBackend::Unbind(ECS::FEntity Entity, uint32 NetId)
    {
        Entities.Unregister(SNetGUID{ NetId });
        World->GetEntityRegistry().Remove<NetBackendInternal::FNetIdentity>(Entity);
        NetInterpolation::Release(*World, Entity);
    }

    // The entity lives on as one of this peer's own.
    void CNetBackend::LetGo(ECS::FEntity Entity)
    {
        if (const uint32 NetId = FindNetId(Entity); NetId != 0)
        {
            Unbind(Entity, NetId);
            SNetEntityTornOffEvent TornOff;
            TornOff.Entity = Entity;
            ECS::SendEventIfRead(&World->GetEventQueues(), TornOff);
        }
    }

    void CNetBackend::TearOff(ECS::FEntity Entity)
    {
        if (!IsHost() || FindNetId(Entity) == 0)
        {
            return;
        }
        TVector<ECS::FEntity> Leaving = { Entity };
        World->GetEntityRegistry().GetHierarchy().ForEachDescendant(Entity, [&](ECS::FEntity Child) { Leaving.Add(Child); });
        for (const ECS::FEntity Each : Leaving)
        {
            const uint32 NetId = FindNetId(Each);
            if (NetId != 0 && !Clients.IsEmpty())
            {
                SNetPacket Packet = NetBackendInternal::MakePacket(ENetMessageTarget::Clients, 0, NetId);
                FNetArchive Writer(Packet.Bytes);
                NetBackendInternal::WriteKind(Writer, NetBackendInternal::EPacket::TearOff);
                WriteVarUInt(Writer, NetId);
                OnSend(Packet);
            }
            LetGo(Each);
        }
    }

    void CNetBackend::ForgetDestroyed()
    {
        if (static_cast<int32>(Entities.GuidToEntity.Num()) < Math::Max(ForgetAt, NetBackendInternal::MinForgetAt))
        {
            return;
        }
        TVector<uint32> Destroyed;
        for (const auto& [NetId, Entity] : Entities.GuidToEntity)
        {
            if (!World->GetEntityRegistry().IsValid(Entity))
            {
                Destroyed.Add(NetId);
            }
        }
        for (const uint32 NetId : Destroyed)
        {
            Entities.Unregister(SNetGUID{ NetId });
        }
        ForgetAt = static_cast<int32>(Entities.GuidToEntity.Num()) * 2;
    }

    uint32 CNetBackend::FindNetId(ECS::FEntity Entity) const
    {
        if (World == nullptr || !World->GetEntityRegistry().IsValid(Entity))
        {
            return 0;
        }
        // A copied entity copies the component too, and only the one that was bound holds the id.
        const auto* Identity = World->GetEntityRegistry().TryGet<ECS::Read<NetBackendInternal::FNetIdentity>>(Entity);
        return Identity != nullptr && Entities.Find(SNetGUID{ Identity->NetId }) == Entity ? Identity->NetId : 0u;
    }

    ECS::FEntity CNetBackend::FindEntity(uint32 NetId) const
    {
        const ECS::FEntity Entity = World != nullptr ? Entities.Find(SNetGUID{ NetId }) : ECS::NullEntity;
        return Entity != ECS::NullEntity && World->GetEntityRegistry().IsValid(Entity) ? Entity : ECS::NullEntity;
    }

    uint32 CNetBackend::GetOwner(ECS::FEntity Entity) const
    {
        return FindNetId(Entity) != 0 ? World->GetEntityRegistry().Get<ECS::Read<NetBackendInternal::FNetIdentity>>(Entity).Owner : 0u;
    }

    void CNetBackend::SetOwnerOf(ECS::FEntity Entity, uint32 Owner)
    {
        SNetOwnershipChangedEvent Changed;
        Changed.Entity             = Entity;
        Changed.PreviousOwner      = GetOwner(Entity);
        Changed.OwningConnectionId = Owner;
        if (Changed.PreviousOwner != Owner)
        {
            World->GetEntityRegistry().Get<NetBackendInternal::FNetIdentity>(Entity).Owner = Owner;
            RefreshControl(Entity);
            ECS::SendEventIfRead(&World->GetEventQueues(), Changed);
        }
    }

    // An entity this peer now moves stops following the poses another sent, and one it does not is left to the peer that does.
    void CNetBackend::RefreshControl(ECS::FEntity Entity) const
    {
        if (GetOwner(Entity) == LocalConnection)
        {
            NetInterpolation::Release(*World, Entity);
        }
        else if (!IsHost())
        {
            World->GetEntityRegistry().EmplaceOrReplace<SNetProxyTag>(Entity);
        }
    }

    bool CNetBackend::SetOwner(ECS::FEntity Entity, uint32 Connection)
    {
        if (!IsHost() || FindNetId(Entity) == 0)
        {
            return false;
        }
        SetOwnerOf(Entity, Connection);
        MarkDirty(Entity);
        return true;
    }

    ECS::FEntity CNetBackend::FindOwnedPawn(uint32 Connection) const
    {
        ECS::FEntity Owned = ECS::NullEntity;
        for (const auto& [NetId, Entity] : Entities.GuidToEntity)
        {
            if (FindEntity(NetId) == ECS::NullEntity || GetOwner(Entity) != Connection)
            {
                continue;
            }
            if (World->GetEntityRegistry().HasAll<SCharacterControllerComponent>(Entity))
            {
                return Entity;
            }
            Owned = Owned == ECS::NullEntity ? Entity : Owned;
        }
        return Owned;
    }

    void CNetBackend::BindEntityIds(FNetArchive& Ar) const
    {
        Ar.EntityToNetGUID = [this](uint32 Raw) { return FindNetId(static_cast<ECS::FEntity>(Raw)); };
        Ar.NetGUIDToEntity = [this](uint32 NetId) { return static_cast<uint32>(FindEntity(NetId)); };
    }

    //~ Sending

    bool CNetBackend::IsHost() const
    {
        return World != nullptr && World->GetNetMode() != ENetMode::Client;
    }

    bool CNetBackend::SendRpc(ECS::FEntity Entity, FScriptRpcCall& Call)
    {
        using namespace NetBackendInternal;

        ENetMessageTarget Target = ENetMessageTarget::Host;
        uint32 Connection = 0;
        if (IsHost())
        {
            const bool bToOwner = Call.Target == ERpcTarget::Owner;
            Target     = bToOwner ? ENetMessageTarget::Client : ENetMessageTarget::Clients;
            Connection = bToOwner ? GetOwner(Entity) : 0u;
            if (Call.Target == ERpcTarget::Host || (bToOwner && Connection == 0))
            {
                return false;
            }
            if (Clients.IsEmpty())
            {
                return true;
            }
        }
        else if (!bJoined)
        {
            return false;
        }

        const uint32 NetId = FindNetId(Entity);
        if (NetId == 0)
        {
            return false;
        }

        // What changed before the call goes out ahead of it, such as handing the entity to the owner it is for.
        if (IsHost() && World->GetEntityRegistry().Get<ECS::Read<FNetIdentity>>(Entity).bDirty)
        {
            SendEntityState(Entity, 0);
        }
        Call.Caller = LocalConnection;
        OnSend(MakeRpcPacket(Target, Connection, NetId, Call));
        return true;
    }

    bool CNetBackend::SendNetMessage(const FNetMessageRoute& Route, ECS::FComponentTypeID TypeID, const void* Message)
    {
        using namespace NetBackendInternal;

        const ENetMessageTarget Target = Route.Target;
        const uint32 Connection = Route.Connection;
        const bool bHost = IsHost();
        const bool bHere = bHost && NetMessages::IsForHost(Target, Connection);
        if (bHere)
        {
            NetMessages::Deliver(World->GetEventQueues(), TypeID, Message, 0);
        }
        const bool bNoneRemote = Target == ENetMessageTarget::Host || (Target == ENetMessageTarget::Client && !Clients.Contains(Connection));
        if (bHost ? bNoneRemote || Clients.IsEmpty() : !bJoined || Target != ENetMessageTarget::Host)
        {
            return bHere;
        }

        SNetPacket Packet = MakePacket(Target == ENetMessageTarget::Everyone ? ENetMessageTarget::Clients : Target, Connection);
        FNetArchive Writer(Packet.Bytes);
        BindEntityIds(Writer);
        WriteKind(Writer, EPacket::Message);
        if (!NetMessages::Write(Writer, TypeID, Message))
        {
            return false;
        }
        Packet.bReliable = Route.IsReliable();
        if (Packet.Target != ENetMessageTarget::Clients || Route.Range <= 0.0f)
        {
            OnSend(Packet);
            return true;
        }

        // A copy, since sending runs the project's code, which may drop a client.
        const TVector<uint32> Asked = Clients;
        Packet.Target = ENetMessageTarget::Client;
        for (const uint32 Client : Asked)
        {
            const ECS::FEntity Pawn = FindOwnedPawn(Client);
            if (Pawn == ECS::NullEntity || Route.Reaches(World->GetEntityTransform(Pawn).GetLocation()))
            {
                Packet.Connection = Client;
                OnSend(Packet);
            }
        }
        return true;
    }

    bool CNetBackend::SendTransfer(uint32 Connection, FStringView Address)
    {
        if (!IsHost() || !Clients.Contains(Connection))
        {
            return false;
        }
        SNetPacket Packet = NetBackendInternal::MakePacket(ENetMessageTarget::Client, Connection);
        FNetArchive Writer(Packet.Bytes);
        NetBackendInternal::WriteKind(Writer, NetBackendInternal::EPacket::Transfer);
        FString Text(Address.GetData(), Address.Len());
        Writer << Text;
        OnSend(Packet);
        return true;
    }

    void CNetBackend::MarkDirty(ECS::FEntity Entity)
    {
        if (!IsHost() || FindNetId(Entity) == 0)
        {
            return;
        }
        bool& bDirty = World->GetEntityRegistry().Get<NetBackendInternal::FNetIdentity>(Entity).bDirty;
        if (!bDirty)
        {
            bDirty = true;
            Dirty.Add(Entity);
        }
    }

    void CNetBackend::SendEntityState(ECS::FEntity Entity, uint32 Connection)
    {
        const uint32 NetId = NetBackendInternal::RefuseOffThread("SendEntityState") ? 0u : FindNetId(Entity);
        if (IsHost() && NetId != 0)
        {
            if (Connection == 0)
            {
                World->GetEntityRegistry().Get<NetBackendInternal::FNetIdentity>(Entity).bDirty = false;
            }
            const uint32 Owner = GetOwner(Entity);
            const auto Send = [&](ENetMessageTarget Target, uint32 Client)
            {
                SNetPacket Packet = NetBackendInternal::MakePacket(Target, Client, NetId);
                WriteState(Entity, Client == 0 ? ENetRecipient::Anyone : Client == Owner ? ENetRecipient::Owner : ENetRecipient::Other, Packet.Bytes);
                OnSend(Packet);
            };
            if (Connection != 0)
            {
                Send(ENetMessageTarget::Client, Connection);
            }
            else if (!HasNetAudiences(Entity))
            {
                Send(ENetMessageTarget::Clients, 0);
            }
            else
            {
                // A copy, since sending runs the project's code, which may drop a client.
                const TVector<uint32> Asked = Clients;
                for (const uint32 Client : Asked)
                {
                    Send(ENetMessageTarget::Client, Client);
                }
            }
        }
    }

    bool CNetBackend::HasNetAudiences(ECS::FEntity Entity) const
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        const SEntityScriptComponent* Held = Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Entity);
        return (Held != nullptr && Algo::AnyOf(Held->Scripts, [](const TStrongObjectPtr<CEntityScript>& Script) { return Script != nullptr && Script->GetClass()->HasNetAudiences(); }))
            || Algo::AnyOf(SyncComponents, [&](const CStruct* Struct) { return Struct->HasNetAudiences() && Struct->GetComponentOps()->Has(Registry, Entity); });
    }

    // A script compares its own Sync fields, while a component only has the tick it was last written on.
    void CNetBackend::MarkChangedComponents()
    {
        const uint32 Since = SeenChanges.Advance();
        for (const CStruct* Struct : SyncComponents)
        {
            ECS::FSparseSet* Pool = World->GetEntityRegistry().FindStorage(Struct->GetComponentOps()->GetTypeID());
            if (Pool == nullptr)
            {
                continue;
            }
            if (!Pool->IsTrackingChanges())
            {
                Pool->TrackChanges();
            }
            if (!Clients.IsEmpty())
            {
                Pool->ForEachChangedSince(Since, [this](ECS::FEntity Entity, uint32) { MarkDirty(Entity); });
                Pool->ForEachRemovedSince(Since, [this](ECS::FEntity Entity) { MarkDirty(Entity); });
            }
        }
    }

    void CNetBackend::WriteState(ECS::FEntity Entity, ENetRecipient To, TVector<uint8>& OutBytes) const
    {
        using namespace NetBackendInternal;

        FNetArchive Writer(OutBytes);
        BindEntityIds(Writer);
        WriteKind(Writer, EPacket::State);
        WriteVarUInt(Writer, FindNetId(Entity));
        WriteVarUInt(Writer, GetOwner(Entity));

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        TVector<uint8>  Values;
        TVector<uint32> Offsets;
        const SEntityScriptComponent* Held = Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Entity);
        const int32 NumScripts = Held != nullptr ? Held->Scripts.Num() : 0;
        WriteVarUInt(Writer, static_cast<uint32>(NumScripts));
        for (int32 Index = 0; Index < NumScripts; ++Index)
        {
            if (CEntityScript* Script = Held->Scripts[Index].Get())
            {
                WriteFields(Writer, *Script->GetClass(), Script, To, Values, Offsets);
            }
            else
            {
                WriteVarUInt(Writer, 0);
            }
        }

        // Numbered from 1, so 0 ends them.
        for (int32 Index = 0; Index < SyncComponents.Num(); ++Index)
        {
            if (void* Data = SyncComponents[Index]->GetComponentOps()->GetUnmarked(Registry, Entity))
            {
                WriteVarUInt(Writer, static_cast<uint32>(Index) + 1);
                WriteFields(Writer, *SyncComponents[Index], Data, To, Values, Offsets);
            }
        }
        WriteVarUInt(Writer, 0);
    }

    //~ Receiving

    void CNetBackend::Receive(uint32 Sender, const TVector<uint8>& Bytes)
    {
        using namespace NetBackendInternal;

        // A host hears only clients it was told about, never taking their word for whose bytes these are, and a client hears only its host.
        const bool bHost = IsHost();
        if (RefuseOffThread("Receive") || World == nullptr || (bHost ? !Clients.Contains(Sender) : Sender != 0))
        {
            return;
        }

        FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
        BindEntityIds(Reader);
        uint8 Kind = 0;
        Reader << Kind;
        if (Reader.HasError())
        {
            return;
        }
        if (bHost && static_cast<EPacket>(Kind) != EPacket::Hello && Unverified.Contains(Sender))
        {
            LOG_WARN_ONCE("[Net][Host] Client {} sent something before saying which build it runs, so it was dropped. Call NotifyClientJoined before Receive, and deliver reliable packets in order.", Sender);
            return;
        }
        switch (static_cast<EPacket>(Kind))
        {
        case EPacket::Hello:
            if (bHost)
            {
                ReceiveHello(Reader, Sender);
            }
            break;
        case EPacket::Refusal:
            if (!bHost)
            {
                ReceiveRefusal(Reader);
            }
            break;
        case EPacket::Rpc:
            ReceiveRpc(Reader, Sender);
            break;
        case EPacket::Message:
            NetMessages::Read(Reader, World->GetEventQueues(), bHost ? Sender : 0u);
            break;
        case EPacket::State:
            if (!bHost)
            {
                ReceiveState(Reader);
            }
            break;
        case EPacket::AskState:
            if (bHost)
            {
                SendEntityState(FindEntity(ReadVarUInt(Reader)), Sender);
            }
            break;
        case EPacket::TearOff:
            if (!bHost)
            {
                LetGo(FindEntity(ReadVarUInt(Reader)));
            }
            break;
        case EPacket::Transfer:
            if (FString Address; !bHost)
            {
                Reader << Address;
                FollowTransfer(World, Address);
            }
            break;
        }
    }

    void CNetBackend::ReceiveHello(FNetArchive& Reader, uint32 Sender)
    {
        FNetSchema Theirs;
        Theirs.Serialize(Reader);
        if (!Reader.HasError() && Theirs == GetSchema())
        {
            Unverified.Remove(Sender);
            return;
        }
        LOG_ERROR("[Net][Host] Client {} runs another build, whose {} differ from this one's, so it is refused.", Sender, *GetSchema().Difference(Theirs));
        if (!Refuse(Sender, ENetLeaveReason::ProtocolMismatch))
        {
            // The backend kept the connection, so the engine stops listening to it instead.
            NotifyClientLeft(Sender);
        }
    }

    // Kept for when the backend reports the connection gone, since it cannot tell why it was.
    void CNetBackend::ReceiveRefusal(FNetArchive& Reader)
    {
        uint8 Code = 0;
        Reader << Code;
        const bool bKnown = !Reader.HasError() && Code <= static_cast<uint8>(ENetLeaveReason::HostTraveling);
        Refusal = bKnown ? static_cast<ENetLeaveReason>(Code) : ENetLeaveReason::None;
        LOG_WARN("[Net][Client] The host refused this player ({}).", Code);
    }

    void CNetBackend::ReceiveRpc(FNetArchive& Reader, uint32 Sender)
    {
        using namespace NetBackendInternal;

        const uint32 NetId = ReadVarUInt(Reader);
        FScriptRpcCall Call;
        const ECS::FEntity Entity = FindEntity(NetId);
        if (!Call.Serialize(Reader) || Entity == ECS::NullEntity)
        {
            return;
        }
        if (!IsHost())
        {
            ScriptNet::QueueRpc(*World, Entity, Call.ScriptIndex, Call.RpcId, Call.Caller, Move(Call.Payload));
            return;
        }

        const uint32 Owner = GetOwner(Entity);
        Call.Caller = Sender;
        if (!ScriptNet::AcceptRpc(*World, Entity, Owner, Call))
        {
            return;
        }

        // Copied, since sending runs the project's code, which may find a client gone.
        const TVector<uint32> Receivers = Call.Target == ERpcTarget::Owner ? TVector<uint32>{ Owner } : Clients;
        SNetPacket Packet = MakeRpcPacket(ENetMessageTarget::Client, 0, NetId, Call);
        for (const uint32 Connection : Receivers)
        {
            if (Connection != Sender)
            {
                Packet.Connection = Connection;
                OnSend(Packet);
            }
        }
    }

    void CNetBackend::AskForState(uint32 NetId)
    {
        SNetPacket Packet = NetBackendInternal::MakePacket(ENetMessageTarget::Host, 0, NetId);
        FNetArchive Writer(Packet.Bytes);
        NetBackendInternal::WriteKind(Writer, NetBackendInternal::EPacket::AskState);
        WriteVarUInt(Writer, NetId);
        OnSend(Packet);
    }

    void CNetBackend::ReceiveState(FNetArchive& Reader)
    {
        const uint32 NetId = ReadVarUInt(Reader);
        const ECS::FEntity Entity = FindEntity(NetId);
        const uint32 Owner      = ReadVarUInt(Reader);
        const uint32 NumScripts = ReadVarUInt(Reader);
        if (Reader.HasError() || Entity == ECS::NullEntity)
        {
            return;
        }
        SetOwnerOf(Entity, Owner);

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        NetBackendInternal::FArrivedFields Arrived;
        const auto Apply = [&](const CStruct& Struct, void* Data)
        {
            FNetArchive Values(Arrived.Values.GetData(), static_cast<SIZE_T>(Arrived.Values.Num()));
            Values.NetGUIDToEntity = [this](uint32 Referenced)
            {
                References.Name(Referenced);
                return static_cast<uint32>(FindEntity(Referenced));
            };
            Struct.NetReadSyncMasked(Values, Data, Arrived.Mask.GetData());
            References.Assign(NetId);
        };
        for (uint32 Index = 0; Index < NumScripts; ++Index)
        {
            CEntityScript* Script = ScriptNet::ScriptAt(Registry, Entity, Index);
            if (Script == nullptr || !Arrived.Read(Reader, *Script->GetClass(), Script))
            {
                LOG_WARN_ONCE("[Net] An entity's scripts differ from the host's, so its Sync fields were dropped.");
                return;
            }
            if (Arrived.Names.IsEmpty())
            {
                continue;
            }
            const uint32 NamesSize = static_cast<uint32>(Arrived.Names.Num());
            ScriptNet::BeginSyncArrival(Registry, Entity, *Script, Arrived.Names.GetData(), NamesSize);
            Apply(*Script->GetClass(), Script);
            ScriptNet::QueueSyncArrival(*World, Entity, Index, Arrived.Names.GetData(), NamesSize);
        }

        TVector<uint32> Listed;
        for (uint32 Number = ReadVarUInt(Reader); Number != 0; Number = ReadVarUInt(Reader))
        {
            if (Reader.HasError() || Number > static_cast<uint32>(SyncComponents.Num()))
            {
                return;
            }
            const CStruct& Struct = *SyncComponents[static_cast<int32>(Number) - 1];
            const FComponentOps& Ops = *Struct.GetComponentOps();
            void* const Held = Ops.GetUnmarked(Registry, Entity);
            void* const Data = Held != nullptr ? Held : Ops.EmplaceDefault(Registry, Entity);
            if (!Arrived.Read(Reader, Struct, Data))
            {
                return;
            }
            Listed.Add(Number);
            if (!Arrived.Names.IsEmpty())
            {
                Apply(Struct, Data);
                Ops.Patch(Registry, Entity);
            }
        }

        // Only what the host once had here goes when it no longer does, since a client may add components of its own.
        const TVector<uint32> Before = Move(Registry.Get<NetBackendInternal::FNetIdentity>(Entity).Synced);
        Registry.Get<NetBackendInternal::FNetIdentity>(Entity).Synced = Listed;
        for (const uint32 Number : Before)
        {
            if (!Listed.Contains(Number))
            {
                SyncComponents[static_cast<int32>(Number) - 1]->GetComponentOps()->Remove(Registry, Entity);
            }
        }
    }

    //~ Lifetime

    bool CNetBackend::Open(const FWorldContext& Context)
    {
        const SNetAddress Address = NetBackendInternal::AddressOf(Context);
        if (IsServerMode(Context.NetMode))
        {
            if (!bHosting || HostedPort != Address.Port)
            {
                bHosting   = OnHost(Address);
                HostedPort = Address.Port;
            }
            return bHosting;
        }
        if (!bJoined)
        {
            bAsked = true;
            return OnConnect(Address);
        }
        return true;
    }

    void CNetBackend::SetWorld(CWorld* InWorld)
    {
        World           = InWorld;
        bWorldChanged   = bStarted;
        Entities        = FNetGUIDTable();
        References      = FNetReferences();
        ForgetAt        = 0;
        LocalConnection = bJoined ? LocalConnection : 0;
        Dirty.Reset();
        Departed.Reset();
        SyncComponents.Reset();
        if (World != nullptr)
        {
            ForEachComponentStruct([this](CStruct* Struct)
            {
                if (Struct->GetComponentOps() != nullptr && !Struct->GetNetFields().IsEmpty())
                {
                    SyncComponents.Add(Struct);
                }
            });
            Algo::Sort(SyncComponents, [](const CStruct* A, const CStruct* B) { return strcmp(*A->GetName(), *B->GetName()) < 0; });
        }
    }

    void CNetBackend::Begin()
    {
        if (!bStarted)
        {
            bStarted = true;
            OnStart();
        }
        else if (bWorldChanged)
        {
            bWorldChanged = false;
            const bool bFollowed = bJoined;
            const TVector<uint32> Known = Clients;
            OnWorldChanged();

            // Every level is told who is here, since what a game sets up for a player went with the last one.
            if (bFollowed && bJoined)
            {
                RaiseSessionEvent(ENetSessionEventKind::JoinedHost, 0, ENetLeaveReason::None);
            }
            for (const uint32 Connection : Known)
            {
                if (Clients.Contains(Connection))
                {
                    RaiseSessionEvent(ENetSessionEventKind::ClientJoined, Connection, ENetLeaveReason::None);
                }
            }
        }
    }

    void CNetBackend::Update(float DeltaTime)
    {
        ReleaseDeparted();
        OnUpdate(DeltaTime);
        if (IsHost())
        {
            MarkChangedComponents();
        }

        // Taken first, since sending runs the project's code, which may mark more.
        const TVector<ECS::FEntity> Marked = Move(Dirty);
        Dirty.Reset();
        for (const ECS::FEntity Entity : Marked)
        {
            if (FindNetId(Entity) == 0 || !World->GetEntityRegistry().Get<ECS::Read<NetBackendInternal::FNetIdentity>>(Entity).bDirty)
            {
                continue;
            }
            if (Clients.IsEmpty())
            {
                World->GetEntityRegistry().Get<NetBackendInternal::FNetIdentity>(Entity).bDirty = false;
                continue;
            }
            SendEntityState(Entity, 0);
        }
    }

    void CNetBackend::Stop()
    {
        if (bStarted)
        {
            OnStop();
        }
        SetWorld(nullptr);
        bStarted = false;
    }

    bool NetBackends::IsAvailable()
    {
        return HasNetworkRuntime() || !FindProjectClasses<CNetBackend>().IsEmpty();
    }

    void NetBackends::Attach(CWorld& World, FWorldContext& Context, CNetBackend* Carried)
    {
        if (Context.Type != EWorldType::Game)
        {
            return;
        }
        Context.Backend = Carried != nullptr ? TStrongObjectPtr<CNetBackend>(Carried) : NetBackendInternal::Create();
        if (Context.Backend != nullptr)
        {
            Context.Backend->SetWorld(&World);

            // A level opened with no address is still the host's to govern while the player follows one, and nobody's once a host the backend joined by itself is gone.
            const CNetBackend& Backend = *Context.Backend;
            const bool bFollows = Context.NetMode == ENetMode::Standalone && Backend.IsJoined();
            const bool bAlone   = Context.NetMode == ENetMode::Client && Carried != nullptr && !Backend.IsJoined() && !Backend.WasAskedToConnect();
            Context.NetMode = bFollows ? ENetMode::Client : bAlone ? ENetMode::Standalone : Context.NetMode;
        }
    }

    void NetBackends::Update(CWorld& World, FWorldContext& Context, float DeltaTime)
    {
        // Held, since a backend may open another level from its own update.
        const TStrongObjectPtr<CNetBackend> Backend = Context.Backend;
        if (Backend != nullptr)
        {
            Backend->Begin();
        }
        if (Context.NetMode != ENetMode::Standalone && !Context.bNetAnswered)
        {
            Context.bNetAnswered = true;
            if (!GetNetworkRuntime().OpenWorld(&World))
            {
                NetBackendInternal::FallBackToStandalone(World, Context);
            }
        }
        if (Backend != nullptr)
        {
            Backend->Update(DeltaTime);
        }
    }

    void NetBackends::Reload(CWorld& World, FWorldContext& Context)
    {
        const bool bScripted = Context.Backend != nullptr && Cast<CScriptClass>(Context.Backend->GetClass()) != nullptr;
        if (Context.Type != EWorldType::Game || (Context.Backend != nullptr && !bScripted))
        {
            if (Context.Backend != nullptr)
            {
                Context.Backend->ForgetSchema();
            }
            return;
        }

        // A world that was asked to connect or host asks the new instance again, and one its backend joined by itself starts over alone.
        const bool bJoinedBySelf = bScripted && Context.NetMode == ENetMode::Client && !Context.Backend->WasAskedToConnect();
        Stop(Context);
        Context.NetMode      = bJoinedBySelf ? ENetMode::Standalone : Context.NetMode;
        Context.bNetAnswered = false;
        Attach(World, Context, nullptr);
    }

    void NetBackends::Stop(FWorldContext& Context)
    {
        if (const TStrongObjectPtr<CNetBackend> Backend = Move(Context.Backend))
        {
            Backend->Stop();
        }
        Context.Backend = nullptr;
    }
}
