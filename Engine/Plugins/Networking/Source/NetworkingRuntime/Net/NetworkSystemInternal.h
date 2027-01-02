#pragma once

#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "Net/NetWorldState.h"
#include "Networking/NetworkEvents.h"
#include "Systems/NetworkSystem.h"
#include "World/Entity/Systems/SystemContext.h"

namespace Lumina
{
    struct FNetMessageRoute;
    struct SDefaultWorldSettings;

    // What the network system's source files share with each other and with nothing else.
    namespace NetworkSystemInternal
    {
        //~ NetEntityLifetime.cpp

        // Host, sends a despawn or tear-off to every client that holds the entity, and keeps it for each one that loads the map or level later.
        void SendRemoval(FNetWorldState& State, uint32 Guid, const TVector<uint8>& Message);

        // Host, everything To may have of what the part holds, so later updates send only changes.
        void WriteSpawn(FNetArchive& Writer, ECS::FRegistry& Registry, const FNetWorldState& State, const FNetSpawnPart& Part, const FVector3& Pos, const FQuat& Rot,
            const FVector3& Scale, ENetRecipient To);

        // Starts the record of what clients were told about everything the spawn brings, which has to be before it is written.
        void NoteSpawnSent(ECS::FRegistry& Registry, const FNetWorldState& State, const FNetSpawnPart& Part, TVector<ECS::FEntity>& OutMet);

        // Host, remembers what a spawn just told of components that tend to change, so their first change need not repeat the rest.
        void KeepAsTold(ECS::FRegistry& Registry, FNetWorldState& State, TSpan<const ECS::FEntity> Entities);

        // Client, an id has its entity, so the states that named it can be asked for again.
        void NoteArrival(FNetWorldState& State, uint32 Guid);

        //~ NetSubLevels.cpp

        // Host, the levels streamed in before networking started, numbered after the map's own ids.
        void AdoptStreamedLevels(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State);

        // Client, places and loads each level the host streamed in whose instance can now be found.
        void ProcessSubLevelRequests(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State);

        // Host, a joiner loads the map fresh, so it is told each level streamed in since.
        void SendSubLevelsToJoiner(FNetWorldState& State, FConnectionHandle Connection);
        void ForgetSubLevelClient(FNetWorldState& State, uint32 Connection);

        //~ NetOwnership.cpp

        // A socket attachment poses itself from its parent's bone on every peer, so a streamed local would fight it.
        bool StreamsMovement(ECS::FRegistry& Registry, ECS::FEntity Entity, const SNetworkComponent& Net);

        // One message per client, since each only learns owners of entities it holds plus the ones it owns.
        void AppendOwnership(const FNetWorldState& State, uint32 Thread, uint32 Connection, const TVector<FNetOwnerRecord>& Changes,
                             const TVector<FNetOwnerRecord>* JoinerTable, TVector<uint8>& Reliable);

        // Client, apply an ownership table. Roles refresh from it on the same tick.
        NETWORKINGRUNTIME_API void ApplyOwnershipUpdate(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size);

        // Keeps proxy physics from fighting replication, configuring each proxy once.
        NETWORKINGRUNTIME_API void ConfigureProxyPhysics(ECS::FRegistry& Registry, CWorld* World);

        //~ NetPropertySync.cpp

        // Host, the entity is looked at in the next diff, along with whatever the caller names of it.
        NETWORKINGRUNTIME_API FNetDirty& MarkDirty(ECS::FRegistry& Registry, ECS::FEntity Entity);

        // Host, everything from here on is a change to what the clients load, the tick of which this returns.
        NETWORKINGRUNTIME_API uint32 TrackReplicatedChanges(ECS::FRegistry& Registry, FNetWorldState& State);

        // Host, the clients learn of the entity's new owner, and get what that lets them have.
        NETWORKINGRUNTIME_API void NoteOwnerChange(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity);

        // What a client counts as when the fields some may not have are written for it.
        ENetRecipient RecipientOf(uint32 Owner, uint32 Connection);

        // Diffs each dirty entity once for every client, then clears the tag. What each client is told of it is up to its own budget.
        NETWORKINGRUNTIME_API void ReplicateDirtyProperties(ECS::FRegistry& Registry, FNetWorldState& State);

        // False when the entity has not spawned here yet or a reference's export has not arrived, so the host should send it again.
        NETWORKINGRUNTIME_API bool ApplyPropertyUpdate(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size);

        // Client, asks the host again for the states whose references have entities now.
        NETWORKINGRUNTIME_API void SendStateRequests(FNetWorldState& State);
        NETWORKINGRUNTIME_API void ApplyStateRequest(ECS::FRegistry& Registry, FNetWorldState& State, uint32 Sender, const uint8* Data, SIZE_T Size);

        // CScriptSyncSystem compares Sync fields only where this marks the entity networked, so a standalone script costs it nothing.
        void TrackScriptSync(ECS::FRegistry& Registry, bool bServer);

        //~ NetworkSystem.cpp

        // Client, the first numbered packet that may touch entities whose spawns came before it.
        NETWORKINGRUNTIME_API void ApplyPropertyFence(FNetWorldState& State, const uint8* Data, SIZE_T Size);

        //~ NetTransformStream.cpp

        // Writes the poses of a group that the block is for.
        void WritePoseBlock(const FNetRecords& Records, uint32 RestTick, TVector<FTransformSendRecord>& Scratch, FNetPoseBlock& Block);

        // Packs blocks of poses into the numbered datagrams of one client's outbox.
        class FNetSnapshotWriter
        {
        public:

            FNetSnapshotWriter(FNetOutbox& InOutbox, FNetPropertyDelivery& InDelivery, double InNow, double InServerTime)
                : Outbox(InOutbox)
                , Delivery(InDelivery)
                , Now(InNow)
                , ServerTime(InServerTime)
            {}

            // Told is what the client is owed again should a datagram with some of the block in it not arrive.
            void Add(const FNetPoseBlock& Block, const FNetSentPoses& Told);
            void AddNothing();
            void Finish();

        private:

            void Begin();

            FNetOutbox&           Outbox;
            FNetPropertyDelivery& Delivery;
            const double          Now;
            const double          ServerTime;
            int32                 Start = -1; // of the datagram being filled, -1 for none
        };

        // Drops the poses of what this peer now moves itself, or what stopped streaming, which would pull it back to where another peer last had it.
        NETWORKINGRUNTIME_API void DropFollowedPoses(ECS::FRegistry& Registry);
        void SendOwnedTransforms(ECS::FRegistry& Registry, FNetWorldState& State, float DeltaTime);

        // Client, buffer each received pose into the entity's ring; the interp system writes the smoothed pose.
        NETWORKINGRUNTIME_API void ApplyTransformSnapshot(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size);

        //~ NetServerReplication.cpp

        // Host, decides what each client is owed this tick and builds its reliable and unreliable packets.
        NETWORKINGRUNTIME_API void ServerReplicateRelevant(ECS::FRegistry& Registry, FNetWorldState& State, const SDefaultWorldSettings& Settings, float DeltaTime, double ServerTime);

        //~ NetRpcDispatch.cpp

        // The server always trusts its own idea of the sender, never the caller id a client wrote.
        void ReceiveScriptRpc(ECS::FRegistry& Registry, FNetWorldState& State, bool bServer, uint32 Sender, const uint8* Data, SIZE_T Size);
        // Host, the id every peer knows Entity by, given to it now if it is too new to have one, or 0 when it is not networked.
        NETWORKINGRUNTIME_API uint32 NameEntity(FNetWorldState& State, ECS::FEntity Entity);

        // Joined clients a message for everyone reaches, by where each one's character was when the last tick went out.
        NETWORKINGRUNTIME_API TVector<uint32> ClientsReachedBy(const FNetWorldState& State, const FNetMessageRoute& Route);

        // Writes the message once for all of Connections, to leave with this tick. An entity it names that is too new for an id is given one, and goes out ahead of it.
        NETWORKINGRUNTIME_API bool QueueEventMessage(FNetWorldState& State, TSpan<const uint32> Connections, bool bReliable, ECS::FComponentTypeID TypeID, const void* Message);
        NETWORKINGRUNTIME_API void ApplyEventMessage(FNetWorldState& State, uint32 Sender, const uint8* Data, SIZE_T Size);

        // Host, sends Call to every client it is meant for but its caller, each after the entity it is about.
        NETWORKINGRUNTIME_API void SendToClients(FNetWorldState& State, uint32 Guid, uint32 Owner, FScriptRpcCall& Call);
        NETWORKINGRUNTIME_API void SendEarlyCalls(ECS::FRegistry& Registry, FNetWorldState& State);

        // Sends what is queued for one connection now, for a host about to close it.
        void FlushMessages(FNetWorldState& State, uint32 Connection);
        void FlushMessages(FNetWorldState& State);

        //~ NetConnections.cpp

        // Opens the world's transport, which listens on a host and dials or adopts a carried connection on a client.
        void StartSession(CWorld* World, FNetWorldState& State, bool bServer);

        void HandleConnected(CWorld* World, FNetWorldState& State, bool bServer, FConnectionHandle Connection);
        void HandleDisconnected(CWorld* World, FNetWorldState& State, bool bServer, FConnectionHandle Connection, uint32 Code);

        // The joining handshake. False when Type is not part of it and the message is someone else's.
        NETWORKINGRUNTIME_API bool HandleSessionMessage(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, bool bServer, FConnectionHandle Connection,
            ENetMessage Type, const uint8* Data, SIZE_T Size);

        // Host, whether a client finished joining, which is when the host starts taking gameplay messages from it.
        bool HasJoined(const FNetWorldState& State, uint32 Connection);

        // The part of an address that names the player's machine or account, which a ban holds on to.
        FString BanKey(const INetworkTransport& Transport, FConnectionHandle Connection);

        // Host, closes a client's connection and tells it why.
        void RefuseClient(FNetWorldState& State, uint32 Connection, ENetLeaveReason Reason);
        // False once a client sends more than CNetworkSettings::MaxBytesFromClient lets it, and it is kicked.
        NETWORKINGRUNTIME_API bool MaySend(FNetWorldState& State, uint32 Connection, SIZE_T Bytes, double Now);
        void SendTransfer(FNetWorldState& State, uint32 Connection, FStringView Address);

        // Host, drops connections that never finished joining.
        void TickHostSession(FNetWorldState& State);

        // Client, gives up on a host that never answers and finishes joining one that does.
        void TickClientSession(CWorld* World, FNetWorldState& State);

        // Runs the tick after the leave event, so its readers and the scripts it fans out to still see what the player held.
        void ReleaseDepartedConnections(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State);
    }
}
