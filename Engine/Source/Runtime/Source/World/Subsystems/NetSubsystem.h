#pragma once

#include "Containers/Vector.h"
#include "Core/Delegates/ScriptDelegate.h"
#include "Core/Object/ObjectMacros.h"
#include "Networking/NetKeptMessages.h"
#include "Networking/NetMessages.h"
#include "Networking/NetworkEvents.h"
#include "World/ECS/Entity.h"
#include "World/ECS/EventQueue.h"
#include "World/Net/NetInterpolation.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "NetSubsystem.generated.h"

namespace Lumina
{
    class CNetBackend;

    // Networked entities, ownership and connections, and the session events C++ and C# subscribe to.
    REFLECT()
    class RUNTIME_API CNetSubsystem : public CWorldSubsystem
    {
        GENERATED_BODY()

    public:

        //~ Session events, broadcast at the start of the frame after the session changed, outside any system and even while paused.

        // Host. A client finished joining, with its connection id.
        PROPERTY(Hidden)
        TScriptDelegate<uint32> OnClientJoined;

        // Host. A client left, told before anything it owned changes hands.
        PROPERTY(Hidden)
        TScriptDelegate<uint32> OnClientLeft;

        // Client. This peer finished joining its host.
        PROPERTY(Hidden)
        FScriptDelegate OnJoinedHost;

        // Client. The session ended, or never came up, for the reason given.
        PROPERTY(Hidden)
        TScriptDelegate<ENetLeaveReason> OnLeftHost;

        // Both. An entity changed owner, told on the host when it reassigns one and on a client once it hears of it.
        PROPERTY(Hidden)
        TScriptDelegate<SNetOwnershipChangedEvent> OnOwnershipChanged;

        // Client. A replicated entity's local copy was created with its baseline applied.
        PROPERTY(Hidden)
        TScriptDelegate<SNetEntitySpawnedEvent> OnEntitySpawned;

        // Client. A replicated entity's local copy was destroyed, so only its NetGUID still names it.
        PROPERTY(Hidden)
        TScriptDelegate<SNetEntityDespawnedEvent> OnEntityDespawned;

        // Both. An entity stopped being networked and lives on as a local entity.
        PROPERTY(Hidden)
        TScriptDelegate<SNetEntityTornOffEvent> OnEntityTornOff;

        // Client. A spawn this peer predicted was confirmed by the host, or refused, or never answered.
        PROPERTY(Hidden)
        TScriptDelegate<SNetPredictedSpawnEvent> OnPredictedSpawnResolved;

        // Called by the world at frame start, before the pause check, so a join while paused is still told.
        void DispatchSessionEvents();

        // True on the host, a dedicated server and a standalone world, the peers whose word is final.
        FUNCTION()
        bool IsHost();

        // True when this peer controls Entity, which a standalone world and an unnetworked entity always do.
        FUNCTION()
        bool IsOwner(ECS::FEntity Entity);

        // Another peer controls Entity, so this one only mirrors it.
        FUNCTION()
        bool IsProxy(ECS::FEntity Entity);

        // The connection the RPC or Sync write being applied came from, or this peer's own when none is.
        FUNCTION()
        uint32 GetRpcCaller();

        // This peer's own connection, which is 0 on a host and in a standalone world.
        FUNCTION()
        uint32 GetLocalConnection();

        // The remote connections that finished joining, which only a host can see.
        FUNCTION()
        void GetConnections(TVector<uint32>& OutConnections);

        // Where a connection comes from, an IP and port or a Steam address. A client asking with 0 gets its host.
        FUNCTION()
        FString GetConnectionAddress(uint32 ConnectionId);

        // Round trip to a connection in milliseconds. A client asking with 0 gets its host.
        FUNCTION()
        uint32 GetPing(uint32 ConnectionId);

        // Host only. An option the client put on the address it joined with, such as name in host?name=Ada.
        FUNCTION()
        FString GetConnectionOption(uint32 ConnectionId, const FString& Key);

        // Host only. Removes a client, which hears Kicked, or Banned when bBan also refuses it for the rest of this run.
        FUNCTION()
        bool Kick(uint32 ConnectionId, bool bBan = false);

        // Host only. Sends a client on to another server, such as the one that runs the next zone, whose options can carry a ticket for it to check.
        FUNCTION()
        bool TransferClient(uint32 ConnectionId, const FString& Address);

        // The project's own netcode for this world, or null when it runs on the Networking plugin or on none.
        FUNCTION()
        CNetBackend* GetBackend();

        // Needs an SNetworkComponent on the entity, or a CNetBackend that bound it.
        FUNCTION()
        bool IsEntityNetworked(ECS::FEntity Entity);

        FUNCTION()
        uint32 GetOwner(ECS::FEntity Entity);

        // Host only, a client asking is refused.
        FUNCTION()
        bool SetOwner(ECS::FEntity Entity, uint32 ConnectionId);

        // Host only. Takes Entity and what inherited its networking away from one client, or gives it back. A map entity stays where the level put it and only stops updating.
        FUNCTION()
        bool SetVisibleTo(ECS::FEntity Entity, uint32 ConnectionId, bool bVisible);

        // Host only. The SNetworkComponent layers a client that joined is sent, as a mask, which is all of them until this narrows it.
        FUNCTION()
        bool SetVisibleLayers(uint32 ConnectionId, uint32 Layers);

        // Resends the entity's replicated component fields.
        FUNCTION()
        void MarkEntityDirty(ECS::FEntity Entity);

        // Host only. Stops replicating the entity and its children, and every client keeps simulating its own copy instead of despawning it.
        FUNCTION()
        void TearOff(ECS::FEntity Entity);

        //~ Net messages. A system that runs alongside others may call these too, and what it sends then goes out at its flush, in schedule order, and answers true.

        // Raised where Target says as an event of T, which a system reads with a TEventReader<T> and finds Sender filled in. Connection names the client for Target Client.
        template<typename T>
        bool Send(ENetMessageTarget Target, const T& Message, uint32 Connection = 0, ENetFlags Flags = ENetFlags::None)
        {
            return SendRouted({ .Target = Target, .Connection = Connection, .Flags = Flags }, Message);
        }

        // Host only. The same for the clients whose own character is within Range meters of Location, such as a shot only they could hear.
        template<typename T>
        bool SendNear(const T& Message, const FVector3& Location, float Range, ENetFlags Flags = ENetFlags::None)
        {
            return SendRouted({ .Target = ENetMessageTarget::Clients, .Flags = Flags, .Center = Location, .Range = Range }, Message);
        }

        template<typename T>
        bool SendRouted(const FNetMessageRoute& Route, const T& Message)
        {
            static_assert(std::is_base_of_v<SNetMessage, T>, "A net message derives from SNetMessage.");
            return SendMessageOfType(Route, ECS::GetComponentTypeID<T>(), &Message);
        }

        bool SendMessageOfType(const FNetMessageRoute& Route, ECS::FComponentTypeID TypeID, const void* Message);

        // Host only. Sends Message to every client, and to each that joins later until one with the same Key takes its place or Forget drops it.
        template<typename T>
        bool Keep(const T& Message, uint64 Key = 0)
        {
            static_assert(std::is_base_of_v<SNetMessage, T>, "A net message derives from SNetMessage.");
            return KeepMessageOfType(ECS::GetComponentTypeID<T>(), Key, &Message);
        }

        // Host only. Clients that join from now on are not told, and false when nothing was kept under Key.
        template<typename T>
        bool Forget(uint64 Key = 0)
        {
            return ForgetMessageOfType(ECS::GetComponentTypeID<T>(), Key);
        }

        // Host only. The same for every message of T, such as when another save is loaded into the world.
        template<typename T>
        void ForgetAll()
        {
            ForgetMessagesOfType(ECS::GetComponentTypeID<T>());
        }

        bool KeepMessageOfType(ECS::FComponentTypeID TypeID, uint64 Key, const void* Message);
        bool ForgetMessageOfType(ECS::FComponentTypeID TypeID, uint64 Key);
        void ForgetMessagesOfType(ECS::FComponentTypeID TypeID);

        // The C# side of Keep and Forget.
        FUNCTION(ScriptInternal)
        bool KeepScriptMessage(uint32 TypeId, uint64 Key, void* Message);

        FUNCTION(ScriptInternal)
        bool ForgetScriptMessage(uint32 TypeId, uint64 Key);

        FUNCTION(ScriptInternal)
        void ForgetScriptMessages(uint32 TypeId);

        // The C# side of Send, naming its event by queue id.
        FUNCTION(ScriptInternal)
        bool SendScriptMessage(uint32 Target, uint32 Connection, uint32 TypeId, void* Message, ENetFlags Flags, FVector3 Center, float Range);

        // Where a C# message keeps its Sender and the entities and names it carries, as byte offsets, and what its fields are.
        FUNCTION(ScriptInternal)
        static void RegisterScriptMessage(uint32 TypeId, uint32 SenderOffset, void* EntityOffsets, uint32 NumEntities, void* NameOffsets, uint32 NumNames, const FString& Fields);

        FUNCTION()
        uint32 EntityToNetId(ECS::FEntity Entity);

        FUNCTION()
        ECS::FEntity NetIdToEntity(uint32 NetId);

        // A host is always joined, and a client is once its handshake finished.
        FUNCTION()
        bool IsJoined();

        // The entity a connection owns, preferring one with a character controller.
        FUNCTION()
        ECS::FEntity GetOwnedPawn(uint32 ConnectionId);

        // Draws Entity where another peer says it is, moving smoothly from one pose to the next while its own physics stands aside. Time is in seconds on one clock all of the world's poses share, usually the server's. Ignored for a networked entity this peer owns.
        FUNCTION()
        void AddRemotePose(ECS::FEntity Entity, double Time, FVector3 Location, FQuat Rotation);

        // The same for a character, whose crouching and jumps then show as they do on the peer moving it.
        FUNCTION()
        void AddRemoteCharacterPose(ECS::FEntity Entity, double Time, FVector3 Location, FQuat Rotation, bool bCrouched, int32 JumpCount);

        // This peer moves Entity again, from where it now stands.
        FUNCTION()
        void StopRemoteMovement(ECS::FEntity Entity);

        // How far behind, and how smoothly, remote poses are drawn. The Networking plugin sets this from its own project settings.
        FUNCTION()
        void SetSmoothing(const SNetSmoothing& Smoothing);

        // Client, StandIn shows a spawn before the host makes it. Send the key with the request, 0 means a host or standalone world, which spawns for real.
        FUNCTION()
        uint32 PredictSpawn(ECS::FEntity StandIn, bool bKeepStandIn = true);

        // Host, call the frame Entity spawns, with the connection and key the request carried.
        FUNCTION()
        void ConfirmPredictedSpawn(ECS::FEntity Entity, uint32 ConnectionId, uint32 Key);

    private:

        // What the host tells each client that joins, before anyone else hears of the join.
        FNetKeptMessages Kept;

        ECS::TEventReader<SNetSessionEvent> SessionEvents;
        ECS::TEventReader<SNetOwnershipChangedEvent> OwnershipEvents;
        ECS::TEventReader<SNetEntitySpawnedEvent> SpawnEvents;
        ECS::TEventReader<SNetEntityDespawnedEvent> DespawnEvents;
        ECS::TEventReader<SNetEntityTornOffEvent> TearOffEvents;
        ECS::TEventReader<SNetPredictedSpawnEvent> PredictedSpawnEvents;
    };

    // The net subsystem of World, for a system param that has no CWorld definition to ask.
    RUNTIME_API CNetSubsystem* GetSystemNet(CWorld& World);

    // A system member that sends the net message T, which declares the send as TEventWriter does for an event, so no reader of T runs beside it.
    template<typename T>
    class TNetMessageWriter
    {
        static_assert(std::is_base_of_v<SNetMessage, T>, "A net message derives from SNetMessage.");

    public:

        TNetMessageWriter() { RegisterSystemParam(this, GetOps()); }

        // As the CNetSubsystem call of the same name, and false in a world without networking.
        bool Send(ENetMessageTarget Target, const T& Message, uint32 Connection = 0, ENetFlags Flags = ENetFlags::None) const
        {
            CNetSubsystem* Net = GetNet();
            return Net != nullptr && Net->Send(Target, Message, Connection, Flags);
        }

        bool SendNear(const T& Message, const FVector3& Location, float Range, ENetFlags Flags = ENetFlags::None) const
        {
            CNetSubsystem* Net = GetNet();
            return Net != nullptr && Net->SendNear(Message, Location, Range, Flags);
        }

        bool Keep(const T& Message, uint64 Key = 0) const
        {
            CNetSubsystem* Net = GetNet();
            return Net != nullptr && Net->Keep(Message, Key);
        }

        bool Forget(uint64 Key = 0) const
        {
            CNetSubsystem* Net = GetNet();
            return Net != nullptr && Net->template Forget<T>(Key);
        }

        void ForgetAll() const
        {
            if (CNetSubsystem* Net = GetNet())
            {
                Net->template ForgetAll<T>();
            }
        }

    private:

        CWorld* World = nullptr;

        CNetSubsystem* GetNet() const
        {
            DEBUG_ASSERT(World != nullptr, "A net message writer sends only as a member of an entity system");
            return World != nullptr ? GetSystemNet(*World) : nullptr;
        }

        static const FSystemParamOps& GetOps()
        {
            static const FSystemParamOps Ops
            {
                .Bind    = [](void* Param, CWorld& InWorld) { static_cast<TNetMessageWriter*>(Param)->World = &InWorld; },
                .Declare = [](const void*, FSystemAccess& Access) { DeclareParamSends(Access, static_cast<uint32>(ECS::GetComponentTypeID<T>())); },
            };
            return Ops;
        }
    };
}
