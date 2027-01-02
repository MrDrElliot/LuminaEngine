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
    struct FNetPoseBlock;
    struct FNetStateBlock;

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
        NETREC_OwnerOnly      = 1 << 2, // nobody but its owner may know of it
        NETREC_Hidden         = 1 << 3, // some clients may not know of it, which its decider's FNetHiddenFrom names
        NETREC_Movement       = 1 << 4, // replicates a streamed transform; else spawn/relevancy only
        NETREC_Character      = 1 << 5, // a character whose view pitch and movement state ride with its pose
        NETREC_Local          = 1 << 6, // its pose is relative to a parent that replicates
        NETREC_Placeless      = 1 << 7, // it has no place in the world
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
        double                        PosedAt   = 0.0;             // when it last moved as far as anyone is told, which its NetUpdateFrequency paces
        bool                          bPoseHeld = false;           // it has moved since and waits for its rate to let that out

        //~ Where FNetRecords has it filed. What inherited its networking goes wherever the record it inherited it from does.
        uint32                        Group           = Constants::kIndexNoneU32;
        uint32                        FiledGuid       = 0;         // what the group knows it by
        uint32                        NewsAt          = 0;         // FNetWorldState::PropertyChange when its state last changed
        uint32                        Carrier         = Constants::kIndexNoneU32;
        int32                         CarriedRow      = 0;         // in the carrier's Carried
        bool                          bListedOwned    = false;
        bool                          bHead           = false;     // counted in the group's Heads
        bool                          bTouched        = false;     // waiting to be read again
        bool                          bRidesParent    = false;     // carried and posed relative to its parent, so it reads the same wherever that goes
        uint32                        LayersExemptFor = 0;         // the connection that owns it and so sees it even though it sees none of its layers
        TVector<uint32>               Carried;

        //~ What a send writes of it once for everyone it goes to.
        uint32                        BroughtAt       = 0;         // FNetRecords::Tick when the spawn of its carrier last brought it along
        FNetStateBlock*               Blocks          = nullptr;
    };

    // From where a group is heard of.
    enum class ENetReach : uint8
    {
        Nearby,
        Everywhere,
        Placeless, // everywhere, and as if it were right there
    };

    // Who may hear of a group, and from how far.
    struct FNetAudience
    {
        uint32    Layers     = 1;                        // SNetworkComponent::VisibilityLayers
        uint32    Owner      = 0;                        // the connection that hears of it whatever layers it sees, 0 for none
        bool      bOwnerOnly = false;                    // and nobody else does
        ENetReach Reach      = ENetReach::Nearby;
        uint32    Level      = 0;                        // the first id of the streamed level it is part of, 0 for anything else
        uint32    Hidden     = Constants::kIndexNoneU32; // the record it was made for when that is hidden from some clients

        bool operator==(const FNetAudience&) const = default;
    };

    // The square a group covers.
    struct FNetPlot
    {
        int32 Cell = -1;
        int32 Tile = 0;  // in the cell
        int32 Part = -1; // in the tile once a crowd split it, -1 for all of it

        bool operator==(const FNetPlot&) const = default;
    };

    // Records that stand together and have the same audience. A client hears of all of them or of none, so what they did is written once for everyone listening.
    struct FNetGroup
    {
        struct FMember
        {
            uint32 Guid   = 0;
            uint32 Record = 0;
        };

        struct FMove
        {
            uint32 At       = 0; // FNetRecords::Tick
            uint32 Record   = 0;
            uint32 Guid     = 0;
            bool   bArrived = false;
        };

        struct FNews
        {
            uint32 Change = 0; // FNetWorldState::PropertyChange
            uint32 Guid   = 0;
        };

        FNetPlot         Plot;
        FNetAudience     Audience;
        uint32           Serial     = 0; // tells it from the group that had its slot before
        FVector3         Center;
        float            HalfSize   = 0.0f;
        uint32           NewestPose = 0; // FNetRecords::Tick when one of them last moved
        TVector<FMember> Members;        // by Guid
        int32            Heads      = 0; // of them, those no other record carries

        // Who came and went and whose state changed, oldest first, for as long as some client has yet to hear of it.
        TVector<FMove>   Moves;
        TVector<FNews>   News;

        // What a send writes of it once for everyone it goes to.
        FNetPoseBlock*   Blocks     = nullptr;

        bool             IsPrivate() const { return Audience.bOwnerOnly; }
    };

    // Uniform 2D grid over the XZ plane, each cell listing the groups that stand in it and are not for one client alone.
    struct FNetGrid
    {
        static constexpr int32 MaxDim = 512;

        // Groups are about this wide, so how far a client sees is right to within one.
        static constexpr float TileSize = 16.0f;

        // A crowded tile is split this many ways along each side, so the nearest few hundred can be told from the rest.
        static constexpr int32 PartsPerSide = 4;
        static constexpr int32 SplitAbove   = 64;
        static constexpr int32 MergeBelow   = 32;

        struct FTile
        {
            int32 Count  = 0;
            bool  bSplit = false;
        };

        struct FCell
        {
            TVector<uint32> Groups;
            TVector<FTile>  Tiles; // empty until something stands in the cell
        };

        FVector3       Origin;   // world min corner; X and Z used
        float          CellSize = 0.0f;
        int32          DimX     = 0;
        int32          DimZ     = 0;
        int32          TilesPerSide = 1;
        TVector<FCell> Cells;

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

        // Where a record at P goes, by how the tiles are split right now unless it takes the whole of one.
        NETWORKINGRUNTIME_API FNetPlot PlotAt(const FVector3& P, bool bWholeTile = false) const;

        // P, or the closest place to it that the grid covers.
        FVector3 Inside(const FVector3& P) const
        {
            return FVector3(Math::Clamp(P.x, Origin.x, Origin.x + CellSize * static_cast<float>(DimX)), P.y,
                            Math::Clamp(P.z, Origin.z, Origin.z + CellSize * static_cast<float>(DimZ)));
        }

        // The middle of a plot, and half of its width.
        NETWORKINGRUNTIME_API FVector3 CenterOf(const FNetPlot& Plot, float& OutHalfSize) const;
    };

    // Every replicating entity, each kept in a slot of its own from tick to tick, so a send reads again only what changed since the last.
    struct FNetRecords
    {
        static constexpr uint32 None = Constants::kIndexNoneU32;

        TVector<FNetRecord>      Slots;
        TVector<FNetGroup>       Groups;
        FNetGrid                 Grid;

        // The groups every client hears of regardless of distance.
        TVector<uint32>          Everywhere;

        // The groups only one connection hears of.
        THashMap<uint32, TVector<uint32>> Private;

        // connId -> slot of the entity that connection owns (its pawn), for O(1) viewpoint lookup.
        THashMap<uint32, uint32> OwnerToRecord;

        // Counts the updates, so a pose change is stamped with a number the entity never had before, even after it stopped streaming for a while.
        uint32                   Tick = 0;

        // The first id of each streamed level, in order.
        TVector<uint32>          LevelStarts;

        //~ Kept by NetGraph::UpdateRecords.
        ECS::FChangeCursor       Changes;
        ECS::FChangeCursor       Removals;
        TVector<uint32>          SlotByEntity;  // by entity index
        TVector<uint32>          Free;
        TVector<uint32>          FreeGroups;
        TVector<uint32>          Talking;       // the groups with Moves or News
        TVector<uint32>          Owned;
        TVector<uint32>          Touched;
        TVector<TVector<uint32>> Refile;        // per worker
        TVector<TVector<uint32>> Held;          // per worker, what moved before its rate let it
        double                   ReadAt = 0.0;  // when UpdateRecords last ran
        TVector<FNetPlot>        Uneven;        // in tiles that were just split or merged
        THashMap<uint32, uint32> Choosy;        // the layers of each connection that does not see all of them
        uint32                   NextSerial   = 1;
        bool                     bOwnersStale = false;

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

    // What a client knows of one entity.
    struct FRelevantEntry
    {
        uint32 Record      = 0;      // its slot in FNetRecords
        uint32 TakenUpAt   = 0;      // FNetRecords::Tick when the client was given it
        uint32 KnownNews   = 0;      // while it lingers, the FNetWorldState::PropertyChange the client knows it up to
        bool   bDynamic    = false;  // runtime-spawned -> per-client spawn/despawn applies
        bool   bLingers    = false;  // in no group the client watches, so it goes unless it is back in time
        double LeftAt      = 0.0;    // since when it lingers
        double StateSentAt = -1.0e9; // server time when the client was last told of a property change
    };

    // A group that a client hears of, and how much of it that client has been told.
    struct FNetWatch
    {
        uint32      Group      = 0;
        uint32      Serial     = 0;
        ENetLODTier Tier       = ENetLODTier::Near;
        ENetLODTier SentTier   = ENetLODTier::Near; // the precision the client holds its poses at
        uint32      SeenAt     = 0;                 // FNetRecords::Tick when it was last in range
        float       DistanceSq = 0.0f;              // to its closest edge
        double      WatchedAt  = 0.0;

        //~ FNetRecords::Tick. The client was sent every pose up to Since, and a second time each that came to rest up to RestSince.
        uint32      Since      = 0;
        uint32      RestSince  = 0;
        double      SentAt     = -1.0e9;
    };

    // A block of poses one client is owed this tick.
    struct FNetPoseWish
    {
        int32                Watch    = 0; // in FNetClientView::Watches
        const FNetPoseBlock* Block    = nullptr;
        float                Priority = 0.0f;
    };

    // An entity the client is given this tick, by its spawn or by what changed about it since the map was authored.
    struct FNetClientOp
    {
        uint32                Guid         = 0;
        const FNetStateBlock* Block        = nullptr;
        bool                  bWithCarrier = false; // given along with what carries it, whose spawn may have brought it
    };

    // What one client is sent this tick, kept from tick to tick for its memory.
    struct FNetOutbox
    {
        //~ Found by NetInterest::Listen.
        TVector<FNetClientOp>   Ops;
        TVector<uint32>         Despawns;
        TVector<FNetPoseWish>   Poses;
        TVector<FNetOwedPick>   States;
        int32                   Allowance = 0; // bytes

        //~ Whole batches, and where each movement datagram ends.
        TVector<uint8>          Reliable;
        TVector<uint8>          Movement;
        TVector<int32>          MovementEnds;
        TVector<TVector<uint8>> StatePackets;
        int32                   StatePacketCount = 0;

        uint32                  PosesSent   = 0;
        uint32                  SpawnsSent  = 0;
        uint32                  PacketsLost = 0;
    };

    // Per-connection relevancy view. Keyed by NetGUID. Never touches the global GuidTable.
    struct FNetClientView
    {
        THashMap<uint32 /*guid*/, FRelevantEntry> Relevant;
        TVector<FNetWatch>                        Watches;
        TVector<uint32>                           Lingering; // guids in Relevant

        // How far it has read what the groups have to tell, FNetRecords::Tick and FNetWorldState::PropertyChange, 0 until it was first serviced.
        uint32 MovesRead = 0;
        uint32 NewsRead  = 0;

        // The client finished joining, and until then the host takes nothing from it but its request to.
        bool bJoined = false;

        // Seconds of its full allowance the client has sent ahead of time.
        double SentAhead     = 0.0;
        double SentAheadTime = 0.0;

        // Clients are serviced at the send rate on staggered ticks, so each tick carries only a share of them.
        double NextServiceTime = -1.0;
        double LastServiceTime = -1.0;

        // When the client last got a movement packet, on the clock those carry.
        double LastSnapshotTime = -1.0;

        // The first dynamic id given out since this client was last serviced, so it knows of no entity from there on.
        uint32 UnseenGuid = NetGUID_DynamicStart;

        // Ownership and level changes, sent after the tick's spawns and ahead of its calls.
        TVector<uint8> PendingReliable;

        // Despawns and tear-offs, sent after the tick's calls, which may be about the entity that is leaving.
        TVector<uint8> PendingRemovals;

        FNetPropertyDelivery Properties;
        FNetOutbox           Outbox;

        // CNetSubsystem::SetVisibleLayers, and what the records were last read with.
        static constexpr uint32 kEveryLayer = ~0u;
        uint32 Layers     = kEveryLayer;
        uint32 ReadLayers = kEveryLayer;
    };

    namespace NetGraph
    {
        // Drops what stopped being networked. Cheap enough for every tick, which it needs, since a pool only remembers its recent removals.
        NETWORKINGRUNTIME_API void ForgetRemoved(ECS::FRegistry& Registry, FNetRecords& Records);

        // Brings the records up to date with everything that changed since the last call. A connection owning several entities anchors on the NETREC_Character one, else the lowest NetGUID.
        NETWORKINGRUNTIME_API void UpdateRecords(ECS::FRegistry& Registry, const SDefaultWorldSettings& Settings, FNetRecords& Records, double ServerTime);

        // The entity whose networking settings hold for Entity, the topmost of those it inherited them through.
        NETWORKINGRUNTIME_API ECS::FEntity DeciderOf(const ECS::FRegistry& Registry, ECS::FEntity Entity);

        // Forgets what every client has read of the groups, and the groups that stand empty after that.
        NETWORKINGRUNTIME_API void ForgetTold(FNetRecords& Records, uint32 MovesRead, uint32 NewsRead);

        // Something about the entity changed that whoever hears of it is to be told.
        NETWORKINGRUNTIME_API void NoteNews(FNetRecords& Records, uint32 Slot, uint32 Change);

        // Notes which layers the connection sees, since what it owns reaches it whatever layer that is on.
        NETWORKINGRUNTIME_API void SetLayers(FNetRecords& Records, uint32 Connection, uint32 Layers);

        NETWORKINGRUNTIME_API void SetVisibleTo(ECS::FRegistry& Registry, ECS::FEntity Entity, uint32 Connection, bool bVisible);

        // The client left, and its id may name another later.
        NETWORKINGRUNTIME_API void ForgetClient(ECS::FRegistry& Registry, FNetRecords& Records, uint32 Connection);

        // The shortest gap between sends to an entity's tier, zero for every service.
        NETWORKINGRUNTIME_API float TierPeriod(ENetLODTier Tier, const SDefaultWorldSettings& Settings);

        // How much waiting counts for something this far from the client, so a full budget goes to what is near and rotates through the rest.
        inline float Nearness(float Distance) { return 1.0f / (1.0f + Distance / 15.0f); }

        // Assign a tier from XZ distance to the viewpoint, using the settings' tier distances + leave radius.
        NETWORKINGRUNTIME_API ENetLODTier TierForDistanceSq(float DistSq, const SDefaultWorldSettings& Settings);
    }
}
