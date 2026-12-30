#pragma once

#include "Containers/Vector.h"
#include "Memory/SmartPtr.h"
#include "ModuleAPI.h"
#include "Networking/NetSession.h"
#include "Networking/NetworkTypes.h"
#include "World/ECS/Registry.h"

namespace Lumina
{
    class CWorld;
    class CStruct;
    class FNetArchive;
    struct FNetMessageRoute;
    struct FScriptRpcCall;
    enum class ENetMode : uint8;

    // What a netcode plugin implements. A project that brings its own netcode derives CNetBackend instead, which the engine answers through this too.
    class INetworkRuntime
    {
    public:

        virtual ~INetworkRuntime() = default;

        // Process lifecycle, driven by FEngine.
        virtual void Initialize() {}
        virtual void Shutdown() {}
        virtual void Update() {}

        // The first frame of a world opened as a host or client. False refuses the role, and the world plays on standalone.
        virtual bool OpenWorld(CWorld* World) { return true; }

        // Host only. Gives every ready client a player slot and starts the world's deterministic simulation on all of them.
        virtual bool StartSimulationSession(CWorld* World, const CStruct* InputStruct, uint64 Seed) { return false; }

        // Clients currently connected to this world, for anything that reports it. Zero without netcode.
        virtual int32 GetConnectedClientCount(const CWorld* World) const { return 0; }

        // A map change is about to replace OldWorld with NewWorld, so the netcode can move live connections across instead of dropping them.
        virtual void OnWorldTraveling(CWorld* OldWorld, CWorld* NewWorld, ENetMode NewMode) {}

        // A client drops server-owned entities here, and the netcode decides which those are.
        virtual void OnWorldEntitiesLoaded(CWorld* World) {}

        // An entity's parent changed, which replication may need to observe.
        virtual void OnEntityAttachmentChanged(CWorld* World, ECS::FEntity Entity) {}

        // A level instance copied its level in, Entities in level order, before the level's scripts ready.
        virtual void OnLevelInstantiated(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities) {}

        // A level instance is about to destroy what it brought in.
        virtual void OnLevelUnloading(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities) {}

        //~ The gameplay surface scripts reach through. A world with no netcode answers as standalone.

        // This peer's connection id, 0 on the host and on a standalone world.
        virtual uint32 GetLocalConnectionId(const CWorld* World) const { return 0; }

        // Server, the remote connections that finished joining, in join order.
        virtual void GetConnectionIds(const CWorld* World, TVector<uint32>& OutIds) const {}

        // Where ConnectionId comes from, such as an IP and port or a Steam address. A client asking with 0 gets its host.
        virtual FString GetConnectionAddress(const CWorld* World, uint32 ConnectionId) const { return {}; }

        // Round trip to ConnectionId in milliseconds. A client asking with 0 gets its host.
        virtual uint32 GetConnectionPing(const CWorld* World, uint32 ConnectionId) const { return 0; }

        // Host only. A URL option the client joined with, such as its name, or empty when it gave none.
        virtual FString GetConnectionOption(const CWorld* World, uint32 ConnectionId, FStringView Key) const { return {}; }

        // Host only. Removes a client and tells it why, and with bBan refuses it for the rest of this run.
        virtual bool KickConnection(CWorld* World, uint32 ConnectionId, bool bBan) { return false; }

        // Host only. Sends a client on to the host at Address, whose options go with it as they would for a player opening that address.
        virtual bool TransferConnection(CWorld* World, uint32 ConnectionId, FStringView Address) { return false; }

        virtual bool IsEntityNetworked(const CWorld* World, ECS::FEntity Entity) const { return false; }

        // The connection that controls Entity, 0 when the host does.
        virtual uint32 GetEntityOwner(const CWorld* World, ECS::FEntity Entity) const { return 0; }

        // Server only, so a client asking is refused rather than silently diverging.
        virtual bool SetEntityOwner(CWorld* World, ECS::FEntity Entity, uint32 ConnectionId) { return false; }

        // Server only. Takes Entity away from one client, or gives it back. False when this netcode sends every client everything.
        virtual bool SetEntityVisibleTo(CWorld* World, ECS::FEntity Entity, uint32 ConnectionId, bool bVisible) { return false; }

        // Server only. The SNetworkComponent layers a client is sent, as a mask.
        virtual bool SetConnectionLayers(CWorld* World, uint32 ConnectionId, uint32 Layers) { return false; }

        // A replicated field on Entity changed, so the server diffs it on the next send.
        virtual void MarkEntityDirty(CWorld* World, ECS::FEntity Entity) {}

        // Main thread. Sends a message of event type TypeID where Route says, raised there as that event with its sender written in. False when it cannot go.
        virtual bool SendNetMessage(CWorld* World, const FNetMessageRoute& Route, ECS::FComponentTypeID TypeID, const void* Message) { return false; }

        // Server only. Ends networking for Entity and the networked entities under it, leaving every peer its own local copy.
        virtual void TearOff(CWorld* World, ECS::FEntity Entity) {}

        // The id both peers know an entity by, 0 when it has none.
        virtual uint32 EntityToNetId(const CWorld* World, ECS::FEntity Entity) const { return 0; }
        virtual ECS::FEntity NetIdToEntity(const CWorld* World, uint32 NetId) const { return ECS::NullEntity; }

        // Sends an RPC on one of Entity's scripts where its target says, filling in the caller. False when it could not be routed.
        virtual bool SendScriptRpc(CWorld* World, ECS::FEntity Entity, FScriptRpcCall& Call) { return false; }

        // Client, the session with the host is up and this world matches the host's map.
        virtual bool IsJoined(const CWorld* World) const { return false; }

        // An entity ConnectionId owns, preferring one with a character controller, or the null entity.
        virtual ECS::FEntity FindOwnedPawn(const CWorld* World, uint32 ConnectionId) const { return ECS::NullEntity; }

        // Client, marks a local stand-in for a spawn it is asking the host for and returns the key to send along, 0 on a host.
        virtual uint32 PredictSpawn(CWorld* World, ECS::FEntity StandIn, bool bKeepStandIn) { return 0; }

        // Host, ties a new spawn to the key a client sent, set the frame it spawns so the client pairs it with its stand-in.
        virtual void ConfirmPredictedSpawn(CWorld* World, ECS::FEntity Entity, uint32 ConnectionId, uint32 Key) {}

        // Binds the entity ids every peer shares onto Ar, so a reflected value carrying an entity reads alike on every peer.
        virtual void BindEntityIds(const CWorld* World, FNetArchive& Ar) const {}

        //~ Sessions, which belong to the process and outlive any one world. CSessionSubsystem is the gameplay face of these.

        // Lists a session and, when its settings name a map, has World open it as a listen server.
        virtual bool CreateSession(CWorld* World, const SNetSessionSettings& Settings) { return false; }

        // Takes a created session off every list, or leaves a joined one.
        virtual void LeaveSession() {}

        // The session this process created or joined, or null when it is in none.
        virtual const SNetSessionInfo* GetSession() const { return nullptr; }

        // Starts a search on the named service, or on all of them when Service is empty.
        virtual bool FindSessions(FStringView Service) { return false; }
        virtual bool IsFindingSessions() const { return false; }

        // What the last search found, nearest first, good until the next search starts.
        virtual TSpan<const SNetSessionInfo> GetFoundSessions() const { return {}; }

        // Has World dial a found session, with Options going to the host as the joining player's URL options.
        virtual bool JoinSession(CWorld* World, const SNetSessionInfo& Session, FStringView Options) { return false; }
    };

    // Installs a plugin's netcode for every world and returns the one it replaces. Null hands worlds back to the project's CNetBackend.
    RUNTIME_API INetworkRuntime* SetNetworkRuntime(INetworkRuntime* Runtime);

    // Always answers, as standalone when neither a plugin nor the project brings netcode.
    RUNTIME_API INetworkRuntime& GetNetworkRuntime();

    // Whether a plugin installed its netcode.
    RUNTIME_API bool HasNetworkRuntime();

    // Client, leaves for the host its own host sent it to with TransferConnection.
    RUNTIME_API void FollowTransfer(CWorld* World, FStringView Address);
}
