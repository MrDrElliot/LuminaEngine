#pragma once

#include "World/ECS/Registry.h"


#include "Platform/GenericPlatform.h"
#include "Containers/Vector.h"
#include "Containers/Function.h"
#include "Containers/FunctionRef.h"
#include "Core/Object/Class.h"
#include "Core/Serialization/NetArchive.h"
#include "Net/INetworkTransport.h"

namespace Lumina
{
    class INetworkTransport;
    class CObject;
    struct FScriptRpcCall;
    struct FConnectionHandle;
    struct FNetObjectMap;
    struct FNetAssetMap;
    struct FNetNameMap;
    struct FNetWorldState;
    struct FReplTypeTable;
    struct FComponentRepState;
    struct SNetworkComponent;
    enum class ESendMode : uint8;
    enum class ENetMessage : uint8;

    // Host, this networked entity has news waiting for the next diff, which always looks at its scripts and its parent.
    struct FNetDirty
    {
        static constexpr uint32 kMaxComponentTypes = 1024;

        // By wire index, the components written, gained or lost since the last diff.
        uint64 Components[kMaxComponentTypes / 64] = {};

        // Another client owns it now, so what only its owner or everyone else may have goes out again.
        bool bOwnerChanged = false;

        // It was attached or detached.
        bool bReparented = false;

        // The components named go out even when nothing wrote them.
        bool bAsked = false;

        void Name(uint32 WireIndex) { Components[WireIndex / 64] |= uint64(1) << (WireIndex % 64); }
    };

    namespace Net
    {
        // Max bytes for one framed message. AppendFramedMessage drops anything larger.
        inline constexpr SIZE_T MaxFramedMessageSize = 0xFFFF;

        // Bump on any change to the bytes written by hand, such as a message's layout, which the schema cannot see for itself.
        inline constexpr uint32 WireFormat = 17;

        // Compact NetGUID codec that moves the dynamic flag to the LSB so both ranges varint to 1-2 bytes. Every wire NetGUID goes through this pair.
        void   WriteNetGuid(FNetArchive& Ar, uint32 Guid);
        NETWORKINGRUNTIME_API uint32 ReadNetGuid (FNetArchive& Ar);

        // What an update says of one component.
        enum class EComponentNews : uint8
        {
            Fields,
            Removed,
            Whole,
        };
        inline constexpr uint32 kNewsBits = 2;

        // Which component follows and what is told of it, in the bits that number the types both peers have. An error when there is no such type.
        NETWORKINGRUNTIME_API void SerializeNews(FNetArchive& Ar, const FReplTypeTable& Types, uint32& WireIndex, EComponentNews& News);

        // What else an update tells, in the low bits of its component count.
        enum EUpdateNews : uint8
        {
            UpdateNews_Parent  = 1 << 0,
            UpdateNews_Scripts = 1 << 1,
        };
        inline constexpr uint32 kUpdateNewsBits = 2;

        // Which parts of a spawned entity follow, a bit each.
        enum ESpawnNews : uint8
        {
            SpawnNews_Components   = 1 << 0,
            SpawnNews_Tags         = 1 << 1,
            SpawnNews_Scripts      = 1 << 2,
            SpawnNews_ScriptStates = 1 << 3,
        };

        // Reused buffers of one thread that compares entities, and what an archive needs to write references.
        struct FNetDiffer
        {
            TVector<uint8>  HookBytes;
            FNetArchive     Hooks{ HookBytes };
            FNetFieldValues Values;
            TVector<uint8>  Whole;
            uint32          WholeBits = 0;

            // Set when something referred to has no index yet, which only a differ made to mint may give it.
            bool bNeedsMint = false;
        };

        // Host, makes a differ that mints an index for whatever is new.
        NETWORKINGRUNTIME_API void BindMinting(FNetDiffer& Differ, FNetWorldState& State);

        // Host, an archive that only looks indices up and so runs beside others, and that says when something had none yet.
        NETWORKINGRUNTIME_API void BindLooking(FNetArchive& Ar, const FNetWorldState& State, bool& bNeedsMint);

        // Host, brings what clients were told of one component up to date, and says whether that is news. A differ that needs a mint changes nothing.
        NETWORKINGRUNTIME_API bool DiffComponent(FNetDiffer& Differ, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity,
            FComponentRepState& Sent, uint32 WireIndex, bool bAsked);

        // Host, the same for every script's Sync fields. Sets bHeldBack when a rate-limited field has to wait, so the entity stays dirty.
        NETWORKINGRUNTIME_API bool DiffScripts(FNetDiffer& Differ, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity,
            FComponentRepState& Sent, bool& bHeldBack);

        // Whether clients are sent different states of the entity depending on which of them owns it.
        bool HasAudiences(ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity);

        // The parent an update names, 0 when the entity has none that replicates.
        uint32 GetReplicatedParentGuid(ECS::FRegistry& Registry, ECS::FEntity Entity);

        // True when Parent replicates to clients, so a child sends its local transform, otherwise world since the client has no parent to compose against.
        bool ParentReplicates(ECS::FRegistry& Registry, ECS::FEntity Parent);

        // What a client's copy of a spawned entity already is before it reads anything, so the host leaves that out. Nothing for one made from scratch.
        struct FNetAuthored
        {
            ECS::FRegistry*     Registry = nullptr;
            ECS::FEntity        Entity   = ECS::NullEntity;

            // Its replicated components, by wire index.
            TSpan<const uint32> Components;

            // Where each entity it names went, null when it names none.
            const THashMap<ECS::FEntity, ECS::FEntity>* Copies = nullptr;

            // The networking it inherits there, null when it has its own.
            const SNetworkComponent* Inherited = nullptr;
        };

        // Everything To may have of the entity that differs from what it was authored as. The pose of one placed by the spawn itself is left out.
        void WriteSpawnedEntity(FNetArchive& Ar, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity, const FNetAuthored& Authored,
            bool bPlaced, ENetRecipient To);
        void ReadSpawnedEntity(FNetArchive& Ar, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity);

        // A parent guid of 0 detaches, and an unspawned parent is retried when it spawns.
        void ApplyReplicatedParent(ECS::FRegistry& Registry, ECS::FEntity Child, uint32 ParentGuid);

        // Host, notes what clients were just told of the components that tend to change, in a differ that only looks up.
        void KeepAsTold(FNetDiffer& Differ, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity, FComponentRepState& Sent);

        // Client, recreate/refresh components on Entity, then apply the replicated attachment link. True when script fields follow.
        NETWORKINGRUNTIME_API bool ReadEntityComponents(FNetArchive& Ar, ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity);

        // The components, parent and script fields that changed after Since, as the last diff saw them. False when none of it is To's to hear. Only copies, so any thread may write any client's.
        NETWORKINGRUNTIME_API bool WriteEntitySince(FNetArchive& Ar, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity,
            const FComponentRepState& Sent, uint32 Since, ENetRecipient To);

        // Client, applies each script's changed fields and tells it which ones changed.
        void ReadEntityScripts(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity);

        // One framed ScriptRpc message.
        void AppendScriptRpc(TVector<uint8>& Batch, uint32 Guid, FScriptRpcCall& Call);

        // Client, reparent children deferred waiting on NewEntity, called right after its NetGUID is registered.
        void DrainPendingAttach(ECS::FRegistry& Registry, FNetWorldState& State, uint32 NewGuid, ECS::FEntity NewEntity);

        //~ Packet batching concatenates many small messages per tick into one datagram, and every packet on the wire is a batch.

        // What goes before a message of Size bytes to tell how long it is, as WriteVarUInt does.
        constexpr uint32 FrameBytes(SIZE_T Size) { return Size < 0x80 ? 1u : Size < 0x4000 ? 2u : 3u; }

        // Append one framed message to a batch buffer.
        NETWORKINGRUNTIME_API void AppendFramedMessage(TVector<uint8>& Batch, const uint8* Msg, SIZE_T MsgSize);

        // Append NumEntries as framed "Type, uint16 Count, entries" messages, split so each fits the frame. WriteEntry returns false to skip one.
        void AppendCountedMessages(TVector<uint8>& Batch, ENetMessage Type, int32 NumEntries, TFunctionRef<bool(FNetArchive&, int32)> WriteEntry);

        // Send a single message as a 1-message batch (RPC, peer-id handshake).
        void SendFramed(INetworkTransport& Transport, FConnectionHandle Connection, const uint8* Msg, SIZE_T MsgSize, uint8 Channel, ESendMode Mode);

        // Split a received batch into its framed messages.
        NETWORKINGRUNTIME_API void ForEachFramedMessage(const uint8* Data, SIZE_T Size, const TFunction<void(const uint8*, SIZE_T)>& Fn);

        //~ Net-index caches send references as a varint index, with identity exported once and resolved in the sender's index space.

        // What the traffic breakdowns call a message type.
        const char* MessageName(uint32 Type);

        // Bind the index caches on an archive, the writer using the host's outgoing maps and the reader the ones it sent.
        NETWORKINGRUNTIME_API void BindWriters(FNetArchive& Ar, FNetWorldState& State);
        NETWORKINGRUNTIME_API void BindReaders(FNetArchive& Ar, FNetWorldState& State);

        // Entity ids alone, which every peer shares, for a payload that may be relayed past the peer that wrote it.
        NETWORKINGRUNTIME_API void BindEntityIds(FNetArchive& Ar, FNetWorldState& State);

        // Apply refuses indices at or past this, so a peer can never grow another's incoming maps or name table without bound.
        inline constexpr uint32 MaxIncomingNetIndex = 1u << 16;

        // Build/apply the index-to-identity export messages (reliable). Build appends framed messages to a batch; Apply ingests one message into a map.
        NETWORKINGRUNTIME_API void BuildObjectExport(const FNetObjectMap& Map, const TVector<uint32>& Indices, TVector<uint8>& Batch);
        NETWORKINGRUNTIME_API void ApplyObjectExport(FNetObjectMap& Map, const uint8* Data, SIZE_T Size);
        NETWORKINGRUNTIME_API void BuildAssetExport(const FNetAssetMap& Map, const TVector<uint32>& Indices, TVector<uint8>& Batch);
        NETWORKINGRUNTIME_API void ApplyAssetExport(FNetAssetMap& Map, const uint8* Data, SIZE_T Size);
        NETWORKINGRUNTIME_API void BuildNameExport(const FNetNameMap& Map, const TVector<uint32>& Indices, TVector<uint8>& Batch);
        NETWORKINGRUNTIME_API void ApplyNameExport(FNetNameMap& Map, const uint8* Data, SIZE_T Size);
    }
}
