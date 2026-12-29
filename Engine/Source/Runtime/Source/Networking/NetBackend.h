#pragma once

#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Threading/Sync.h"
#include "Networking/NetSchema.h"
#include "Networking/NetworkEvents.h"
#include "Networking/NetworkTypes.h"
#include "World/ECS/Entity.h"
#include "World/ECS/SparseSet.h"
#include "World/Net/NetGUID.h"
#include "NetBackend.generated.h"

namespace Lumina
{
    class CWorld;
    class FNetArchive;
    struct FScriptRpcCall;
    struct FWorldContext;

    // Where a world was asked to connect to, or the port and options it was asked to host with.
    REFLECT()
    struct RUNTIME_API SNetAddress
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FString Host;

        PROPERTY(Hidden)
        int32 Port = 7777;

        // Every key=value pair the address carried, split by '?'.
        PROPERTY(Hidden)
        FString Options;

        FUNCTION()
        FString GetOption(const FString& Key) const;
    };

    // Bytes the engine wants delivered, which the peer that gets them hands to CNetBackend::Receive. Only another copy of the game can read them, so a service that is not one talks to its backend in a protocol of its own.
    REFLECT()
    struct RUNTIME_API SNetPacket
    {
        GENERATED_BODY()

        // A client sends only to the host, and a host to one client or to all of them.
        PROPERTY(Hidden)
        ENetMessageTarget Target = ENetMessageTarget::Host;

        // The client this is for when Target is Client.
        PROPERTY(Hidden)
        uint32 Connection = 0;

        // The bound entity an RPC or Sync update is about, or 0, so a host may leave out the clients nowhere near it.
        PROPERTY(Hidden)
        uint32 NetId = 0;

        // Reliable packets have to arrive in the order they were sent.
        PROPERTY(Hidden)
        bool bReliable = true;

        PROPERTY(Hidden)
        TVector<uint8> Bytes;
    };

    // A project's own netcode, used in place of the Networking plugin. Derive one class, in C++ or C#, and every game world gets an instance, which moves on to the next level until its session ends.
    REFLECT(Scriptable)
    class RUNTIME_API CNetBackend : public CObject
    {
        GENERATED_BODY()

    public:

        //~ What a backend overrides, all of it called on the game thread.

        // Answered on the default object before an instance exists, so a project can keep more than one backend and choose.
        FUNCTION()
        virtual bool ShouldCreate() { return true; }

        // The first frame of the first world, before it is asked to connect or host.
        FUNCTION()
        virtual void OnStart() {}

        // Every frame ahead of the game, paused or not, which is where to read what arrived.
        FUNCTION()
        virtual void OnUpdate(float DeltaTime) {}

        // The first frame of a level that replaced the last one. Every connection is still up, and every bound entity is gone.
        FUNCTION()
        virtual void OnWorldChanged() {}

        FUNCTION()
        virtual void OnStop() {}

        // The game opened an address. Return true once an attempt is under way, and report how it ends with NotifyJoinedHost or NotifyLeftHost. Opening a second address starts over on a new instance.
        FUNCTION()
        virtual bool OnConnect(const SNetAddress& Address) { return false; }

        // The game opened a level to host. Return true when players can now reach it.
        FUNCTION()
        virtual bool OnHost(const SNetAddress& Address) { return false; }

        // RPCs, net messages and Sync fields leave through here. A backend that never overrides it has none of them. Packet is only valid during the call.
        FUNCTION()
        virtual void OnSend(const SNetPacket& Packet) {}

        // Host only. Drop this client once what was sent to it is out, and refuse it from now on with bBan.
        FUNCTION()
        virtual bool OnKick(uint32 Connection, bool bBan) { return false; }

        // Host only. Where a client came from and the options it joined with, written the way a player types them to join.
        FUNCTION()
        virtual FString GetClientAddress(uint32 Connection) { return {}; }

        // Round trip in milliseconds, with 0 naming the host.
        FUNCTION()
        virtual int32 GetPing(uint32 Connection) { return 0; }

        //~ What a backend tells the engine, on the game thread.

        // The world now follows a host, so it becomes a client if it was not one, and OnJoinedHost runs.
        FUNCTION()
        void NotifyJoinedHost(uint32 LocalConnection = 1);

        // A host that refused this peer already said why, and the game hears that in place of Reason.
        FUNCTION()
        void NotifyLeftHost(ENetLeaveReason Reason);

        // Host only, and before anything the client sent is handed to Receive. Connection is any id but 0, which is the host's own.
        FUNCTION()
        void NotifyClientJoined(uint32 Connection);

        FUNCTION()
        void NotifyClientLeft(uint32 Connection);

        // Bytes another peer was given in OnSend. Sender is the client they came from, or 0 for the host.
        FUNCTION()
        void Receive(uint32 Sender, const TVector<uint8>& Bytes);

        // Gives Entity the id every peer knows it by and the connection that controls it, which ownership, RPCs, Sync fields and entity references all go by. Binding it again under the same id only changes the owner.
        FUNCTION()
        void BindEntity(ECS::FEntity Entity, uint32 NetId, uint32 Owner = 0);

        // Comes before destroying an entity another peer despawned, so OnEntityDespawned runs for it.
        FUNCTION()
        void UnbindEntity(ECS::FEntity Entity);

        // Host only. Sends one client the entity's owner and Sync fields, for a client that just learned of it.
        FUNCTION()
        void SendEntityState(ECS::FEntity Entity, uint32 Connection);

        // The same on every peer that can read this one's packets. The engine compares it when a client joins, and a backend can to refuse one sooner or to match players by build.
        FUNCTION()
        uint32 GetBuildHash();

        FUNCTION()
        bool IsJoined() const { return bJoined; }

        FUNCTION(ScriptInternal, NotNull)
        CWorld* GetWorld() const { return World; }

        //~ What the engine asks a backend, through INetworkRuntime.

        uint32 GetLocalConnection() const { return LocalConnection; }
        const TVector<uint32>& GetClients() const { return Clients; }
        int32 GetNumBound() const { return static_cast<int32>(Entities.GuidToEntity.Num()); }

        uint32 FindNetId(ECS::FEntity Entity) const;
        ECS::FEntity FindEntity(uint32 NetId) const;
        ECS::FEntity FindOwnedPawn(uint32 Connection) const;
        uint32 GetOwner(ECS::FEntity Entity) const;
        bool SetOwner(ECS::FEntity Entity, uint32 Connection);

        // Tells a client why it has to go, then has the backend drop it.
        bool Refuse(uint32 Connection, ENetLeaveReason Reason);
        void TearOff(ECS::FEntity Entity);

        void MarkDirty(ECS::FEntity Entity);
        bool SendRpc(ECS::FEntity Entity, FScriptRpcCall& Call);
        bool SendNetMessage(ENetMessageTarget Target, uint32 Connection, ECS::FComponentTypeID TypeID, const void* Message);
        bool SendTransfer(uint32 Connection, FStringView Address);
        void BindEntityIds(FNetArchive& Ar) const;

        // Takes on the role Context was opened with, which a session carried over from the last level already has.
        bool Open(const FWorldContext& Context);

        // Whether the game asked for the host it follows, rather than the backend joining one by itself.
        bool WasAskedToConnect() const { return bAsked; }

        // A script reload may have changed what the classes of this build sync.
        void ForgetSchema() { Schema = {}; }

        // Null leaves the last world, and what was bound in it with it.
        void SetWorld(CWorld* InWorld);
        void Begin();
        void Update(float DeltaTime);
        void Stop();

    private:

        bool IsHost() const;
        void RaiseSessionEvent(ENetSessionEventKind Kind, uint32 Connection, ENetLeaveReason Reason) const;
        void SetOwnerOf(ECS::FEntity Entity, uint32 Owner);
        void RefreshControl(ECS::FEntity Entity) const;
        void ReleaseDeparted();
        void Unbind(ECS::FEntity Entity, uint32 NetId);
        void LetGo(ECS::FEntity Entity);
        void ForgetDestroyed();
        const FNetSchema& GetSchema();

        void MarkChangedComponents();
        void WriteState(ECS::FEntity Entity, TVector<uint8>& OutBytes) const;
        void ReceiveState(FNetArchive& Reader);
        void AskForState(uint32 NetId);
        void ReceiveRpc(FNetArchive& Reader, uint32 Sender);
        void ReceiveHello(FNetArchive& Reader, uint32 Sender);
        void ReceiveRefusal(FNetArchive& Reader);

        CWorld*               World = nullptr;
        TVector<uint32>       Clients;
        // Joined, and not yet known to run this build, so nothing else they send is read.
        TVector<uint32>       Unverified;
        // Left since the last update, and still named as the owner of what they held.
        TVector<uint32>       Departed;
        FNetGUIDTable         Entities;
        FNetReferences        References;
        TVector<ECS::FEntity> Dirty;
        // Every component type with Sync fields, in the order both peers number them by.
        TVector<CStruct*>     SyncComponents;
        ECS::FChangeCursor    SeenChanges;
        FNetSchema            Schema;
        ENetLeaveReason       Refusal         = ENetLeaveReason::None;
        int32                 ForgetAt        = 0;
        uint32                LocalConnection = 0;
        int32                 HostedPort      = 0;
        bool                  bHosting        = false;
        bool                  bAsked          = false;
        bool                  bJoined         = false;
        bool                  bStarted        = false;
        bool                  bWorldChanged   = false;

        // Messages a system sent from a worker, since OnSend runs on the game thread.
        FMutex                OutboxLock;
        TVector<SNetPacket>   Outbox;
    };

    // Drives each world's backend, as WorldSubsystems does for subsystems.
    namespace NetBackends
    {
        // Whether a game started now could connect or host, through a plugin or a backend of the project's.
        NODISCARD RUNTIME_API bool IsAvailable();

        // Gives a game world the project's backend, or Carried from the level before it. None is made while a netcode plugin does the job.
        RUNTIME_API void Attach(CWorld& World, FWorldContext& Context, CNetBackend* Carried);

        // Start of a frame, before the pause check. Has the netcode answer for the role a world was opened with, and updates its backend.
        RUNTIME_API void Update(CWorld& World, FWorldContext& Context, float DeltaTime);

        // Rebuilds a scripted backend against the classes a reload brought in, which drops its connection.
        RUNTIME_API void Reload(CWorld& World, FWorldContext& Context);

        RUNTIME_API void Stop(FWorldContext& Context);
    }
}
