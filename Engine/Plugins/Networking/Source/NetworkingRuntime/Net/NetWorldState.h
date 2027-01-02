#pragma once

#include "Memory/SmartPtr.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Containers/String.h"
#include "Containers/Algorithm.h"
#include "Core/Math/Math.h"
#include "Core/Math/Transform.h"
#include "GUID/GUID.h"
#include "UI/UIDocumentRef.h"
#include "Networking/NetSchema.h"
#include "Networking/NetworkTypes.h"
#include "Scripting/ScriptNet.h"
#include "Net/INetworkTransport.h"
#include "World/ECS/EventQueue.h"
#include "World/Net/NetGUID.h"
#include "Net/NetBlocks.h"
#include "Net/NetInterest.h"
#include "Net/NetReplicationGraph.h"
#include "Net/NetReplication.h"
#include "Net/NetPrediction.h"
#include "Net/NetPrefabs.h"
#include "Systems/NetworkSystem.h"
#include "Net/NetPropertyDelivery.h"

namespace Lumina
{
    class CObject;
    class CStruct;
    class CClass;
    class FProperty;
    class FNetCountingTransport;

    // Where a server tick's network time goes, for the -netstats breakdown.
    enum class ENetPhase : uint8
    {
        Extract, Schedule, Relevancy, Messages, Exports, Payloads, Send, Flush, Count
    };

    // The server's reserved peer id (authority, owns connection 0).
    inline constexpr uint32 ServerPeerId = 0;

    // Leading byte on every Data-channel packet so the receiver can route it.
    enum class ENetMessage : uint8
    {
        TransformSnapshot = 1,
        ScriptRpc         = 2,
        AssignPeerId      = 3, // server to client, assigns its peer id
        OwnershipUpdate   = 4, // server to clients, ownership table
        SpawnEntity       = 5, // server to clients, spawn with components
        DespawnEntity     = 6, // server to clients, despawn
        PropertyUpdate    = 7, // server to clients, replicated components and script fields of one entity
        ClientTransform   = 8, // client to server, owned-entity transforms
        Welcome           = 9, // server to client, which level to load
        ClientReady       = 10,// client to server, map loaded, request baseline
        ObjectExport      = 11,// CObject net-index map
        AssetExport       = 12,// SUIDocumentRef net-index map
        NameExport        = 13,// FName net-index map
        MoveCommands      = 14,// client to host, predicted character input
        MoveAck           = 15,// host to owner, the state a move produced
        SimStart          = 16,// host to client, a deterministic simulation session and the client's player slot
        SimInput          = 17,// either way, one player's inputs for consecutive simulation ticks
        SimChecksum       = 18,// either way, a digest of the simulation state at a tick
        PropertyPacket    = 19,// host to client, numbered unreliable PropertyUpdates
        PropertyAck       = 20,// client to host, which property packets arrived
        PropertyFence     = 21,// host to client, reliably after spawns, the first property packet that may touch them
        TearOffEntity     = 22,// host to clients, the entity stops being networked and stays as a local copy
        EventMessage      = 23,// either way, a net message raised as an event where it lands
        LoadSubLevel      = 24,// host to client, stream a level in under the ids the host gave it
        UnloadSubLevel    = 25,// host to client, stream a level out
        SubLevelReady     = 26,// client to host, a level finished streaming in
        Transfer          = 27,// host to client, the address of the host to go on to
        StateRequest      = 28,// client to host, entities whose state named one that was not here yet
    };

    // How a client finds the instance a host streams a level under, since only a map entity has the same handle on both.
    enum class ENetLevelLocator : uint8
    {
        MapEntity, // placed in the map, so its handle matches
        Nested,    // placed in another streamed level, found by that level's base and its level index
        Spawned,   // placed by the host at runtime, which the client places too
    };

    // A level streamed into this world, whose networked entities hold the stable ids Base plus their level index.
    struct FNetSubLevel
    {
        ECS::FEntity Instance = ECS::NullEntity;
        uint32 Base  = 0;
        uint32 Count = 0;

        // Client, the instance was placed here for the host, so it goes when the level does.
        bool bSpawnedHere = false;

        // Host, the change tick its entities were as every client loads them.
        uint32 AuthoredTick = 0;

        // Host, the clients that have the level loaded, the only ones its entities replicate to.
        THashSet<uint32> ReadyClients;

        // Host, the despawns and tear-offs of its entities since it loaded, replayed to each client once that client has it.
        TVector<uint8> Removals;

        // Host, the LoadSubLevel message, the same for every client.
        TVector<uint8> LoadMessage;
    };

    // Client, a level the host streamed in whose instance this world cannot find yet, since the level placing it is still loading.
    struct FNetSubLevelRequest
    {
        uint32 Base  = 0;
        uint32 Count = 0;
        ENetLevelLocator Locator = ENetLevelLocator::MapEntity;
        uint32 Entity     = 0; // the map entity's handle, or the outer level's base
        uint32 LevelIndex = 0;
        FGuid  Level;
        FTransform Transform;
    };

    // CObject-ref net-index cache, exported once over a reliable stream and replayed to late joiners.
    struct FNetObjectMap
    {
        THashMap<FGuid, uint32>    GuidToIndex;    // outgoing object index
        THashMap<uint32, FGuid>    IndexToGuid;    // outgoing on assign, incoming from export
        THashMap<uint32, TWeakObjectPtr<CObject>> IndexToObject;  // incoming resolved cache
        THashSet<uint32>           FailedIndices;  // incoming, GUIDs that did not load
        TVector<uint32>            PendingExports; // outgoing, assigned but not yet sent
        uint32                     NextIndex = 1;  // 0 is null
        bool                       bLoggedRefusal = false; // an out-of-range index was reported, incoming refusal or outgoing exhaustion
    };

    // SUIDocumentRef net-index cache. Same export-once model as FNetObjectMap, keyed by GUID else Path.
    struct FNetAssetMap
    {
        THashMap<FName, uint32>     KeyToIndex;     // outgoing asset key index
        THashMap<uint32, SUIDocumentRef> IndexToRef;     // outgoing on assign, incoming from export
        TVector<uint32>             PendingExports; // outgoing, assigned but not yet sent
        uint32                      NextIndex = 1;  // 0 is null
        bool                        bLoggedRefusal = false; // an out-of-range index was reported, incoming refusal or outgoing exhaustion
    };
    
    // FName net-index cache, exporting the string once since a peer can only resolve text it has interned.
    struct FNetNameMap
    {
        THashMap<FName, uint32> KeyToIndex;     // outgoing name -> index
        THashMap<uint32, FName> IndexToName;    // outgoing on assign, incoming from export
        TVector<uint32>         PendingExports; // outgoing, assigned but not yet sent
        uint32                  NextIndex = 1;  // 0 is NAME_None
        bool                    bLoggedRefusal = false; // an out-of-range index was reported, incoming refusal or outgoing exhaustion
    };

    // Replication instrumentation for the network debug tool, where per-tick fields refresh each tick and Peak and OversizedSnapshotDrops are cumulative.
    struct FNetReplicationStats
    {
        uint32 MovementFrameBytes      = 0; // size of the LARGEST TransformSnapshot frame this tick (vs cap)
        uint32 MovementTotalBytes      = 0; // total transform bytes this tick across all chunked frames
        uint32 MovementEntityCount     = 0; // total entities sent this tick
        uint16 MovementChunks          = 0; // number of snapshot frames the entities were split across
        uint32 PeakMovementFrameBytes  = 0; // high-water mark of the largest single frame
        uint32 OversizedSnapshotDrops  = 0; // frames that still exceeded the cap (should stay 0 with chunking)
        uint32 ReliableBatchBytes      = 0; // last tick's reliable datagram size
        uint32 UnreliableBatchBytes    = 0; // last tick's unreliable datagram size
        uint16 SpawnsSent              = 0; // last tick (summed across clients)
        uint16 DespawnsSent            = 0; // last tick (summed across clients)
        uint16 PropertyUpdatesSent     = 0; // last tick
        uint32 RelevantAvg             = 0; // avg relevant entities per client (interest management)
        uint32 RelevantMax             = 0; // max relevant entities on any one client
        uint32 PropertyPacketsLost     = 0; // cumulative, property packets a client missed and whose entities went again
    };

    // The replicated component types, built with the session so a type a script reload rebinds reaches the next session.
    struct NETWORKINGRUNTIME_API FReplTypeTable
    {
        FReplTypeTable();
        ~FReplTypeTable();
        FReplTypeTable(const FReplTypeTable&) = delete;
        FReplTypeTable& operator = (const FReplTypeTable&) = delete;

        struct FEntry
        {
            CStruct*             Struct = nullptr;
            const FComponentOps* Ops    = nullptr;

            // What a component sent whole is written against, null for a tag.
            void*                Default = nullptr;

            // Host, one has changed since clients were first told of it, so what others like it were told is worth keeping.
            mutable bool         bChanges = false;
        };

        // Sorted by name, so peers that agree on the schema agree on the order and the wire carries an index.
        TVector<FEntry> ByIndex;
        TVector<int32>  TypeIdToIndex;

        // The types with a field that only the owner, or everyone but the owner, is sent.
        TVector<uint32> WithAudiences;
    };

    // Ownership-table entry, as sent in an OwnershipUpdate message.
    struct FNetOwnerRecord
    {
        uint32 Guid  = 0;
        uint32 Owner = 0;
    };

    // One entity the host is comparing with what clients were told of it.
    struct FNetDirtyEntity
    {
        ECS::FEntity        Entity = ECS::NullEntity;
        uint32              Guid   = 0;
        FNetDirty*          Dirty  = nullptr;
        FComponentRepState* Sent   = nullptr;
        bool                bNews  = false;
    };

    struct FNetWrittenComponent
    {
        ECS::FEntity Entity;
        uint32       WireIndex = 0;
    };

    // Reused by the serial replication and prediction paths, which never overlap in a tick.
    struct FNetReplicationScratch
    {
        TVector<uint8>           Buffer;
        TVector<uint8>           Mask;
        TVector<CStruct*>        AppliedTypes;
        TVector<char>            Names;
        TVector<FNetMoveCommand> MoveCommands;
    };

    // Host, a call made on an entity before it had an id, sent once it has one.
    struct FNetEarlyCall
    {
        ECS::FEntity   Entity = ECS::NullEntity;
        FScriptRpcCall Call;
    };

    // Host, a reliable call that some client could not take for want of the entity, which goes to it after the spawn.
    struct FNetMissedCall
    {
        uint32         Guid   = 0;
        uint32         Caller = 0;
        uint32         Owner  = 0; // the one client it is for, 0 for every client
        uint32         Tick   = 0; // FNetRecords::Tick
        TVector<uint8> Message;
    };

    // Per-world networking state.
    struct FNetWorldState
    {
        FReplTypeTable                ReplTypes;

        // What a peer must match to join, taken as the session starts.
        FNetSchema                    Schema;

        TUniquePtr<INetworkTransport> Transport;

        // The same transport when -netstats wrapped it in a byte counter.
        FNetCountingTransport*        CountingTransport = nullptr;

        // The world's own registry, which entity references need to find an entity's NetGUID.
        ECS::FRegistry*               Registry = nullptr;

        // The world's event queues, null when a test drives replication without a world.
        ECS::FEventQueues*            Events = nullptr;

        // Server, connections that left last tick, whose entities are released this tick so leave readers still find them.
        TVector<uint32>               DepartedConnections;

        // Client side, link to the server. Invalid until ConnectToServer succeeds.
        FConnectionHandle             ServerConnection;

        // Host, every open connection, joined or not.
        int32                         ConnectedClients = 0;

        // Host, clients that finished joining, in join order. Replication and gameplay only ever see these.
        TVector<uint32>               ReadyClientIds;

        // Host, when each connection that has not finished joining arrived, so one that never does is dropped.
        THashMap<uint32, double>      PendingJoins;

        // Host, the URL options each joined client gave, such as its player name.
        THashMap<uint32, FString>     ClientOptions;

        // Host, what a client must give as its password option to join, empty for an open session.
        FString                       SessionPassword;

        // Host, the most clients that may be connected at once.
        uint32                        MaxClients = 0;

        // Host, each client's slot in the deterministic simulation, so a relayed message carries its sender's real slot.
        THashMap<uint32, uint32>      SimPlayerOfConnection;

        // The reliable calls and net messages owed to each connection, in the order they were made.
        THashMap<uint32, TVector<uint8>> PendingMessages;

        // The unreliable calls and net messages, which may overtake everything else.
        THashMap<uint32, TVector<uint8>> PendingUnreliable;

        TVector<FNetEarlyCall>           EarlyCalls;

        // Kept until every client has been serviced since, which is when an entity a call was about would have spawned there.
        TVector<FNetMissedCall>          MissedCalls;

        // Periodic stats line, on when the process was started with -netstats=Seconds.
        float                         StatsTimer = 0.0f;
        double                        StatsTickStart = 0.0;
        float                         StatsFrameMsMax = 0.0f;
        double                        StatsFrameMsSum = 0.0;
        double                        StatsReceiveMsSum = 0.0;
        double                        PhaseMsSum[static_cast<uint32>(ENetPhase::Count)] = {};
        double                        PhaseMsMax[static_cast<uint32>(ENetPhase::Count)] = {};
        double                        StatsSendMsSum = 0.0;
        float                         StatsSendMsMax = 0.0f;
        uint32                        StatsFrames = 0;
        uint64                        StatsLastSent = 0;
        uint64                        StatsLastReceived = 0;

        // This peer's unique id. ServerPeerId on the server, the assigned handle on a client.
        uint32                        LocalPeerId = ServerPeerId;

        FNetPropertyAcks              PropertyAcks;

        // Client, a local stand-in for a spawn this peer asked the host for, waiting on the host's copy.
        struct FPredictedSpawn
        {
            ECS::FEntity StandIn = ECS::NullEntity;
            double       Expire = 0.0;
            bool         bKeepStandIn = true;
        };
        THashMap<uint32, FPredictedSpawn> PredictedSpawns;
        uint32                        NextPredictionKey = 1;

        // Server, entities whose owner changed, sent only to clients that hold them and to the owner.
        TVector<ECS::FEntity>         OwnershipChanged;

        // Server, joiners still owed the owners of map entities, which no spawn message carries.
        TVector<uint32>               OwnershipJoiners;

        // Host, counts the property diffs, so a client's news can be told apart by when it changed.
        uint32                        PropertyChange = 1;

        // Host, the entities the last property diff found news about.
        THashSet<uint32>              ChangedGuids;
        TVector<FNetDirtyEntity>      DirtyScratch;

        // The one that mints reference indices, and one per worker that leaves what needs a mint to it.
        TUniquePtr<Net::FNetDiffer>          Minter;
        TVector<TUniquePtr<Net::FNetDiffer>> Differs;

        // Client side, set once the link to the server is established.
        bool                          bClientConnected = false;

        // NetGUID to entity map for this world. Stable ids are adopted once at init.
        FNetGUIDTable                 GuidTable;

        // Dynamic-entity destruction is event-driven, so MaintainDynamicLifetime only assigns GUIDs.

        // Host, the map's own entities destroyed since the last send, whose copies every client still has.
        TVector<uint32>               LostMapGuids;

        // Whether this peer named the map's entities, and so tells the others when one is gone.
        bool                          bHost = false;

        FNetChangeReader              NamingChanges;
        FNetChangeReader              RoleChanges;
        TVector<ECS::FEntity>         ChangedNetworking;

        // The peer the roles were last worked out for, since being given another id changes all of them.
        uint32                        RolesFor = 0;

        // Server, entities torn off since the last send, whose networking ends before anything replicates this tick.
        TVector<ECS::FEntity>         PendingTearOffs;

        // Host, the despawns and tear-offs of the map's own entities, replayed to each joiner, whose fresh map still has them networked.
        TVector<uint8>                MapRemovals;

        // Counts the maps this host has been on, so a client still loading one it has left is not taken for ready.
        uint32                        MapSerial = 0;

        bool                          bInitialized = false;
        bool                          bStableEntitiesAdopted = false;

        // Client side, ClientReady sent to the server once the link is up.
        bool                          bClientReadySent = false;

        // Client side, this world already matches the host's map, so joining finishes here rather than after travel.
        bool                          bWelcomed = false;

        // Client side, each session event reaches this world's scripts once.
        bool                          bJoinDispatched = false;
        bool                          bLeaveDispatched = false;
        ENetLeaveReason               PendingLeaveReason = ENetLeaveReason::None;
        double                        ConnectStartTime = -1.0;

        // Newest server time received, mirrored into FNetInterpClock for the render clock.
        double                        LatestServerTime   = 0.0;

        // Client, the newest pose of each entity that could not take it yet, because it has not spawned here, is attached, or is this client's to move.
        THashMap<uint32 /*guid*/, NetworkSystemInternal::FNetReceivedPose> HeldPoses;

        // Net-index caches. Only a host exports, so a client keeps the one set its host sent.
        FNetObjectMap                    OutObjects;
        FNetAssetMap                     OutAssets;
        FNetNameMap                      OutNames;
        FNetObjectMap                    InObjects;
        FNetAssetMap                     InAssets;
        FNetNameMap                      InNames;

        // Client, which states name which entities, and the holders to ask the host for again at the next send.
        FNetReferences                   References;
        TVector<uint32>                  StaleHolders;

        // Client, the next predicted move, above every one this peer has sent, so a character it takes over again is not ignored as old news.
        uint32                           NextMoveSeq = 1;

        // Replication-layer instrumentation surfaced by the network debug tool.
        FNetReplicationStats             Stats;

        //~ Interest management (server), shared by every client.
        FNetRecords                      Records;

        // Per-connection relevancy and send schedule, created on connect and erased on disconnect without touching GuidTable.
        THashMap<uint32, FNetClientView> ClientViews;

        // Host, the change tick of the last scan for writes to replicated component fields.
        uint32                           SyncChangeTick = 0;

        // Host, the change tick the map's entities were as every client loads them.
        uint32                           AuthoredTick = 0;
        TVector<FNetWrittenComponent>    SyncChangeScratch;

        // Host and client, the streamed levels this world holds, sorted by Base.
        TVector<FNetSubLevel> SubLevels;

        // Host, the first stable id past the map's own, and the next one free, since a level's ids are never handed out twice in a session.
        uint32 SubLevelStart    = NetGUID_DynamicStart;
        uint32 NextSubLevelBase = NetGUID_DynamicStart;

        // Client, levels the host streamed in whose instance is not here yet.
        TVector<FNetSubLevelRequest> SubLevelRequests;

        // Every open connection's, or on a client its link to the host.
        TVector<FConnectionStats> GetConnectionStats() const
        {
            TVector<FConnectionStats> All;
            const auto Gather = [&](FConnectionHandle Connection)
            {
                FConnectionStats Stats;
                if (Transport->GetConnectionStats(Connection, Stats))
                {
                    All.Add(Stats);
                }
            };
            Gather(ServerConnection);
            for (const auto& [Connection, View] : ClientViews)
            {
                Gather(FConnectionHandle{ Connection });
            }
            return All;
        }

        FNetSubLevel* FindSubLevelOf(uint32 Guid)
        {
            return const_cast<FNetSubLevel*>(static_cast<const FNetWorldState*>(this)->FindSubLevelOf(Guid));
        }

        const FNetSubLevel* FindSubLevelOf(uint32 Guid) const
        {
            const auto It = Algo::UpperBound(SubLevels, Guid, [](uint32 Value, const FNetSubLevel& Level) { return Value < Level.Base; });
            if (It == SubLevels.begin())
            {
                return nullptr;
            }
            const FNetSubLevel& Level = *(It - 1);
            return Guid - Level.Base < Level.Count ? &Level : nullptr;
        }

        // Map entities exist on every client and a streamed level's on those that loaded it, while a spawned one only on clients it is relevant to.
        bool HoldsEntity(uint32 Connection, uint32 Guid) const
        {
            if (Guid < NetGUID_DynamicStart)
            {
                if (Guid < SubLevelStart)
                {
                    return true;
                }
                const FNetSubLevel* Level = FindSubLevelOf(Guid);
                return Level != nullptr && Level->ReadyClients.Contains(Connection);
            }
            const auto View = ClientViews.Find(Connection);
            return View != nullptr && View->Relevant.Contains(Guid);
        }

        // Host, what is written once a tick for every client that is sent the same.
        TNetBlocks<FNetPoseBlock>        PoseBlocks;
        TNetBlocks<FNetStateBlock>       StateBlocks;

        // Host, when the records were last updated, and the latest update long enough ago that whatever has not moved since is at rest.
        struct FRecentTick
        {
            uint32 Tick = 0;
            double Time = 0.0;
        };
        TVector<FRecentTick>             RecentTicks;
        uint32                           RestTick = 0;

        // Of every prefab spawned over the network so far.
        THashMap<const CPrefab*, TUniquePtr<FNetPrefabLayout>> PrefabLayouts;

        // Reused buffer for the per-tick transport Service() drain (avoids reallocating it every frame).
        TVector<FNetworkEvent>           ServiceEvents;

        // Client, replicated children keyed by entity whose parent has not spawned yet, since relevancy spawn order is not guaranteed.
        THashMap<uint32, uint32> PendingAttach;

        FNetReplicationScratch ReplicationScratch;

        // One slot per Jobs::GetThreadSlot(), sized to Jobs::GetNumThreadSlots() before each client-parallel pass.
        TVector<FNetInterestScratch>                                  InterestScratch;
        TVector<TVector<NetworkSystemInternal::FTransformSendRecord>> PoseScratch;
        mutable TVector<TVector<FNetOwnerRecord>>                     OwnershipPickedScratch;
    };
}
