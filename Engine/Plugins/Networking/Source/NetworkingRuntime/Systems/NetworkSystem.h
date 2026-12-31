#pragma once
#include "World/Entity/Systems/ExclusiveSystem.h"
#include "World/ECS/Registry.h"
#include "Core/Math/Math.h"
#include "World/Net/NetInterpolation.h"
#include "Net/NetReplicationGraph.h"
#include "NetworkSystem.generated.h"

namespace Lumina
{
    struct FNetWorldState;
    class FNetArchive;
    class CWorld;

    // Exported so the replication tests can drive spawn and despawn without a transport.
    namespace NetworkSystemInternal
    {
        // The wire encoding is chosen by tier at write time and mirrored by tier at read time.
        struct FTransformSendRecord
        {
            uint32      Guid = 0;
            ENetLODTier Tier = ENetLODTier::Near;
            FVector3    Pos;
            FQuat       Rot;
            bool        bScale = false;
            FVector3    Scale  = FVector3(1.0f);
            bool        bCharacter = false;
            int8        Pitch      = 0;
            uint8       MoveState  = 0;
            FNetChangeSeq Seq;
        };

        // A pose as it came off the wire.
        struct FNetReceivedPose
        {
            FNetInterpSample    Sample;
            TOptional<FVector3> Scale;

            // A character's view pitch, in the steps the wire carries.
            TOptional<int8>     Pitch;

            // The packet it came in.
            uint32              Seq = 0;
        };

        NETWORKINGRUNTIME_API void WriteTransformRecord(FNetArchive& Writer, const FTransformSendRecord& R, const FVector3& Anchor);
        NETWORKINGRUNTIME_API bool ReadTransformIntoRing(ECS::FRegistry& Registry, FNetWorldState& State, FNetArchive& Reader, double SampleTime,
            uint32 OwnerGate, const FVector3& Anchor, uint32 Seq = 0);

        // Client, hands over the poses whose entity can take them now, and forgets those sent before the last spawns.
        NETWORKINGRUNTIME_API void ReleaseHeldPoses(ECS::FRegistry& Registry, FNetWorldState& State);
        // Host, the entity at a pose relative to its parent, with every node of its prefab that comes along.
        NETWORKINGRUNTIME_API void WriteSpawnMessage(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity, const FVector3& Pos, const FQuat& Rot,
            const FVector3& Scale, ENetRecipient To, TVector<uint8>& OutMsg);
        NETWORKINGRUNTIME_API void WriteDespawnMessage(uint32 Guid, TVector<uint8>& OutMsg);
        // Host, gives new networked entities their ids, and the children that inherit their networking theirs in the same tick.
        NETWORKINGRUNTIME_API void MaintainDynamicLifetime(ECS::FRegistry& Registry, FNetWorldState& State);

        // A PropertyUpdate with everything about the entity that changed after Since, or nothing when no diff has seen it.
        NETWORKINGRUNTIME_API void WriteStateSince(ECS::FRegistry& Registry, const FNetWorldState& State, uint32 Guid, uint32 Since, uint32 Connection, TVector<uint8>& OutMsg);

        // Client, applies a numbered property packet and acknowledges it only when every update in it landed.
        NETWORKINGRUNTIME_API void ApplyPropertyPacket(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size);

        // Gives every descendant of Parent without a network component of its own a copy of its parent's, adding each one to OutAdded.
        NETWORKINGRUNTIME_API void InheritNetworking(ECS::FRegistry& Registry, ECS::FEntity Parent, TVector<ECS::FEntity>* OutAdded = nullptr);

        // Client, records StandIn as waiting on the host's copy and returns the key to send with the request.
        NETWORKINGRUNTIME_API uint32 BeginPredictedSpawn(FNetWorldState& State, ECS::FEntity StandIn, bool bKeepStandIn, double Expire);

        // Client, pairs a spawn the host made for this peer with the stand-in waiting on it.
        NETWORKINGRUNTIME_API void ResolvePredictedSpawn(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity);

        // Client, gives up on stand-ins whose host copy never came, destroying them.
        NETWORKINGRUNTIME_API void ExpirePredictedSpawns(ECS::FRegistry& Registry, FNetWorldState& State, double Now);

        // A client is AutonomousProxy for what it owns and SimulatedProxy for the rest, and tags what it only mirrors, uploads or has yet to freeze.
        NETWORKINGRUNTIME_API void RefreshNetRoles(ECS::FRegistry& Registry, FNetWorldState& State, bool bServer);
        NETWORKINGRUNTIME_API void ApplySpawnEntity(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size);
        NETWORKINGRUNTIME_API void ApplyDespawnEntity(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size);

        // Host, marks every networked entity dirty that had a Sync field written, or gained or lost a component, since the last scan.
        NETWORKINGRUNTIME_API void MarkSyncChanges(ECS::FRegistry& Registry, FNetWorldState& State);

        // Host, ends networking for the entities torn off since the last send, owing each client that held one a message to keep its copy.
        NETWORKINGRUNTIME_API void ProcessTearOffs(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State);
        NETWORKINGRUNTIME_API void ApplyTearOff(ECS::FRegistry& Registry, CWorld* World, FNetWorldState& State, const uint8* Data, SIZE_T Size);
        NETWORKINGRUNTIME_API void OnNetworkComponentDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity);
        NETWORKINGRUNTIME_API void WriteOwnedTransforms(ECS::FRegistry& Registry, float DeltaTime, TVector<uint8>& OutBatch);
        NETWORKINGRUNTIME_API void ApplyClientTransform(ECS::FRegistry& Registry, FNetWorldState& State, uint32 SenderConn, double ServerNow, const uint8* Data, SIZE_T Size);

        // Sorted by entity id, which deserialization recreates identically, so references match with no spawn.
        NETWORKINGRUNTIME_API void AdoptStableNetworkEntities(ECS::FRegistry& Registry, FNetWorldState& State, bool bAuthority);

        // Makes the world's net state and numbers its map, once, before anything in play can change it. Every peer does it as the map loads.
        NETWORKINGRUNTIME_API FNetWorldState& AdoptWorld(CWorld* World);
        NETWORKINGRUNTIME_API void ReplicateMapDespawns(FNetWorldState& State);

        // Host, numbers a streamed level's networked entities and tells joined clients to load it. Client, does the same under the host's numbers and reports it ready.
        NETWORKINGRUNTIME_API void OnLevelInstantiated(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities);

        // Host, retires the level's ids without a despawn for each and tells joined clients to unload it.
        NETWORKINGRUNTIME_API void OnLevelUnloading(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities);

        NETWORKINGRUNTIME_API void ApplyLoadSubLevel(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size);
        NETWORKINGRUNTIME_API void ApplyUnloadSubLevel(CWorld* World, ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size);

        // Host, a client has the level, so its entities start replicating there, led by what changed since the level loaded.
        NETWORKINGRUNTIME_API void ApplySubLevelReady(FNetWorldState& State, uint32 Connection, const uint8* Data, SIZE_T Size);
    }

    // Per-world networking driver.
    REFLECT(Networked)
    class CNetworkSystem : public CExclusiveSystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;

        void OnExclusiveUpdate(const SExclusiveContext& Context) override;

    private:

        // Takes what the other peers sent since the last frame.
        void ReceiveFrame(const SExclusiveContext& Context, FNetWorldState& State, bool bServer);

        TResMut<FNetInterpClock> Clock;
    };
}
