#pragma once

#include "World/ECS/Registry.h"

#include "Core/Math/Math.h"
#include "Core/Serialization/NetQuantize.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Components/RepTransformComponent.h"
#include "Net/NetPropertyDelivery.h"
#include "World/Net/NetGUID.h"

namespace Lumina
{
    struct SDefaultWorldSettings;

    // Distance LOD tier for a replicated entity relative to a client's viewpoint (XZ ground distance).
    enum class ENetLODTier : uint8
    {
        Near = 0, // full rate + precision
        Mid  = 1,
        Far  = 2,
        Cull = 3, // not relevant
    };

    // Per-record flags in FNetRecord.
    enum ENetRecordFlags : uint8
    {
        NETREC_None           = 0,
        NETREC_AlwaysRelevant = 1 << 0,
        NETREC_Dynamic        = 1 << 1, // dynamic (runtime-spawned) NetGUID -> needs per-client spawn/despawn
        NETREC_Restricted     = 1 << 2, // not every client may know of it, which NetGraph::CanSee answers
        NETREC_Movement       = 1 << 4, // replicates a streamed transform; else spawn/relevancy only
        NETREC_Character      = 1 << 5, // a character whose view pitch and movement state ride with its pose
    };

    inline float ClampViewPitch(float Degrees)
    {
        return Math::Clamp(Degrees, -90.0f, 90.0f);
    }

    // A view pitch in degrees to and from the signed byte the wire carries.
    inline int8 QuantizeViewPitch(float Degrees)
    {
        const float Clamped = ClampViewPitch(Degrees);
        return static_cast<int8>(Clamped * (127.0f / 90.0f) + (Clamped >= 0.0f ? 0.5f : -0.5f));
    }

    inline float ViewPitchDegrees(int8 Quantized)
    {
        return static_cast<float>(Quantized) * (90.0f / 127.0f);
    }

    // Host, the clients that an entity, and what inherited its networking, is hidden from.
    struct FNetHiddenFrom
    {
        TVector<uint32> Connections;
    };

    // One replicating entity as the send pass reads it.
    struct FNetRecord
    {
        ECS::FEntity                  Entity    = ECS::NullEntity; // null while the slot is free
        uint32                        Guid      = 0;
        uint32                        OwnerConn = 0;               // 0 = server/unowned
        uint32                        Layers    = 1;               // SNetworkComponent::VisibilityLayers
        ECS::FEntity                  Decider   = ECS::NullEntity; // whose settings say who sees it, itself or the one it inherited them from
        uint8                         Flags     = NETREC_None;     // ENetRecordFlags
        int8                          Pitch     = 0;               // QuantizeViewPitch, meaningful with NETREC_Character
        uint8                         MoveState = 0;               // FNetCharacterMoveState, meaningful with NETREC_Character
        FVector3                      Pos;                         // what the wire carries, relative to a parent that replicates
        FVector3                      WorldPos;                    // places it in the grid and measures relevancy, stale while it is carried
        NetQuantize::FQuantizedQuat   Rot;
        NetQuantize::FQuantizedVector Scale;
        FNetChangeSeq                 Seq;                         // meaningful with NETREC_Movement

        //~ Where FNetRecords has it filed, in a cell of the grid or with the record it inherited its networking from, which takes it along everywhere.
        int32                         Cell            = -1;
        uint32                        Carrier         = Constants::kIndexNoneU32;
        int32                         Row             = 0;
        bool                          bListedOwned    = false;
        bool                          bListedRelevant = false;
        bool                          bTouched        = false;     // waiting to be read again
        bool                          bRidesParent    = false;     // carried and posed relative to its parent, so it reads the same wherever that goes
        TVector<uint32>               Carried;
    };

    // Uniform 2D grid over the XZ plane, with each record filed in the cell it stands in.
    struct FNetGrid
    {
        static constexpr int32 MaxDim = 512;

        // What the per-client cull check needs of a record, so a cell reads contiguously instead of gathering.
        struct FEntry
        {
            FVector3 WorldPos;
            uint32   Record = 0;
            uint32   Guid   = 0;
            uint8    Flags  = NETREC_None;
        };

        FVector3                 Origin;   // world min corner; X and Z used
        float                    CellSize = 0.0f;
        int32                    DimX     = 0;
        int32                    DimZ     = 0;
        TVector<TVector<FEntry>> Cells;

        // Fits the grid to the settings, emptying it and returning true when that changed its shape.
        NETWORKINGRUNTIME_API bool Fit(const SDefaultWorldSettings& Settings);

        // Clamped cell coords for a world position.
        void CellCoords(const FVector3& P, int32& OutX, int32& OutZ) const
        {
            int32 cx = static_cast<int32>((P.x - Origin.x) / CellSize);
            int32 cz = static_cast<int32>((P.z - Origin.z) / CellSize);
            OutX = cx < 0 ? 0 : (cx >= DimX ? DimX - 1 : cx);
            OutZ = cz < 0 ? 0 : (cz >= DimZ ? DimZ - 1 : cz);
        }
        int32 CellIndex(int32 cx, int32 cz) const { return cz * DimX + cx; }
        int32 CellAt(const FVector3& P) const
        {
            int32 cx, cz;
            CellCoords(P, cx, cz);
            return CellIndex(cx, cz);
        }

        // World min corner of a cell.
        FVector3 CellOrigin(int32 cx, int32 cz) const
        {
            return FVector3(Origin.x + cx * CellSize, Origin.y, Origin.z + cz * CellSize);
        }
    };

    // Every replicating entity, each kept in a slot of its own from tick to tick, so a send reads again only what changed since the last.
    struct FNetRecords
    {
        static constexpr uint32 None = Constants::kIndexNoneU32;

        TVector<FNetRecord>      Slots;
        FNetGrid                 Grid;

        // The slots every client receives regardless of distance.
        TVector<uint32>          AlwaysRelevant;

        // connId -> slot of the entity that connection owns (its pawn), for O(1) viewpoint lookup.
        THashMap<uint32, uint32> OwnerToRecord;

        // Counts the updates, so a pose change is stamped with a number the entity never had before, even after it stopped streaming for a while.
        uint32                   Tick = 0;

        //~ Kept by NetGraph::UpdateRecords.
        ECS::FChangeCursor       Changes;
        ECS::FChangeCursor       Removals;
        TVector<uint32>          SlotByEntity;  // by entity index
        TVector<uint32>          Free;
        TVector<uint32>          Owned;
        TVector<uint32>          Touched;
        TVector<TVector<uint32>> Refile;        // per worker

        uint32 Num() const { return static_cast<uint32>(Slots.Num() - Free.Num()); }

        const FNetRecord& operator[](uint32 Slot) const { return Slots[static_cast<int32>(Slot)]; }

        // The record whose distance and relevancy hold for Slot.
        uint32 CarrierOf(uint32 Slot) const
        {
            const uint32 Carrier = (*this)[Slot].Carrier;
            return Carrier != None ? Carrier : Slot;
        }

        const FVector3& PlaceOf(uint32 Slot) const { return (*this)[CarrierOf(Slot)].WorldPos; }

        uint32 SlotOf(ECS::FEntity Entity) const
        {
            const uint32 Index = Entity.GetIndex();
            const uint32 Slot  = Index < static_cast<uint32>(SlotByEntity.Num()) ? SlotByEntity[static_cast<int32>(Index)] : None;
            return Slot != None && Slots[static_cast<int32>(Slot)].Entity == Entity ? Slot : None;
        }
    };

    // Reads which entities had their networking, or the socket they hang from, change since it last looked.
    struct FNetChangeReader
    {
        ECS::FChangeCursor Cursor;

        // Reports every networked entity when it has not looked for so long that removals were forgotten.
        void Collect(ECS::FRegistry& Registry, TVector<ECS::FEntity>& Out);
    };

    // Per-(client, entity) relevancy + send-schedule state.
    struct FRelevantEntry
    {
        ENetLODTier Tier             = ENetLODTier::Near;
        float       TimeSinceSent    = 1.0e9f; // large, so a fresh entry is due at once
        float       TimeOutOfAOI     = 0.0f;   // grace accumulator once outside the leave radius
        float       TimeHeld         = 0.0f;   // how long the client has held it, so a crowd cap never drops a fresh arrival
        uint64      RelevantTick     = 0;      // == FNetWorldState::RelevancyTick when seen relevant this tick
        bool        bDynamic         = false;  // runtime-spawned -> per-client spawn/despawn applies
        bool        bBaselinePending = false;  // dynamic entity spawned this tick; hold its transform one tick (spawn carried the pose)
        bool        bNeedsBaseline   = false;  // stable entity newly relevant -> send its current pose once even if unchanged
        ENetLODTier SentTier         = ENetLODTier::Near; // the precision the client holds the pose at, which a spawn gives in full
        bool        bToldAtRest      = false;  // the last pose sent repeated the one before, so the client knows it has stopped
        FNetChangeSeq SentSeq;                 // the entity's change sequence as of the last transform sent to this client
        uint32      Record           = 0;      // its slot in FNetRecords while RelevantTick is current
        double      StateSentAt      = -1.0e9; // when the client was last told of a property change
    };

    // Per-connection relevancy view. Keyed by NetGUID. Never touches the global GuidTable.
    struct FNetClientView
    {
        THashMap<uint32 /*guid*/, FRelevantEntry> Relevant;
        bool bForceBaseline = true; // re-send every relevant pose (set on join / map travel)

        // The client finished joining, and until then the host takes nothing from it but its request to.
        bool bJoined = false;

        // Clients are serviced at the send rate on staggered ticks, so each tick carries only a share of them.
        double NextServiceTime = -1.0;
        double LastServiceTime = -1.0;
        uint64 LastServiceTick = 0;

        // When the client last got a movement packet, on the clock those carry.
        double LastSnapshotTime = -1.0;

        // The first dynamic id given out since this client was last serviced, so it knows of no entity from there on.
        uint32 UnseenGuid = NetGUID_DynamicStart;

        // Ownership and level changes, sent after the tick's spawns and ahead of its calls.
        TVector<uint8> PendingReliable;

        // Despawns and tear-offs, sent after the tick's calls, which may be about the entity that is leaving.
        TVector<uint8> PendingRemovals;

        FNetPropertyDelivery Properties;

        // CNetSubsystem::SetVisibleLayers.
        static constexpr uint32 kEveryLayer = ~0u;
        uint32 Layers = kEveryLayer;
    };

    namespace NetGraph
    {
        // Drops what stopped being networked. Cheap enough for every tick, which it needs, since a pool only remembers its recent removals.
        NETWORKINGRUNTIME_API void ForgetRemoved(ECS::FRegistry& Registry, FNetRecords& Records);

        // Brings the records up to date with everything that changed since the last call. A connection owning several entities anchors on the NETREC_Character one, else the lowest NetGUID.
        NETWORKINGRUNTIME_API void UpdateRecords(ECS::FRegistry& Registry, const SDefaultWorldSettings& Settings, FNetRecords& Records);

        // The entity whose networking settings hold for Entity, the topmost of those it inherited them through.
        NETWORKINGRUNTIME_API ECS::FEntity DeciderOf(const ECS::FRegistry& Registry, ECS::FEntity Entity);

        // Whether the client may know of the entity at all, wherever it is.
        NETWORKINGRUNTIME_API bool CanSee(const ECS::FRegistry& Registry, const FNetRecord& Record, uint32 Connection, uint32 Layers);

        NETWORKINGRUNTIME_API void SetVisibleTo(ECS::FRegistry& Registry, ECS::FEntity Entity, uint32 Connection, bool bVisible);

        // The client left, and its id may name another later.
        NETWORKINGRUNTIME_API void ForgetClient(ECS::FRegistry& Registry, uint32 Connection);

        // Whether a serviced client is owed a transform record for Entry, and whether scale must ride along.
        NETWORKINGRUNTIME_API bool IsTransformDue(const FRelevantEntry& Entry, const FNetChangeSeq& Current, bool bForceBaseline,
            const SDefaultWorldSettings& Settings, bool& bOutScale);

        // The shortest gap between sends to an entity's tier, zero for every service.
        NETWORKINGRUNTIME_API float TierPeriod(ENetLODTier Tier, const SDefaultWorldSettings& Settings);

        // How much waiting counts for something this far from the client, so a full budget goes to what is near and rotates through the rest.
        inline float Nearness(float Distance) { return 1.0f / (1.0f + Distance / 15.0f); }

        // Assign a tier from XZ distance to the viewpoint, using the settings' tier distances + leave radius.
        NETWORKINGRUNTIME_API ENetLODTier TierForDistanceSq(float DistSq, const SDefaultWorldSettings& Settings);
    }
}
