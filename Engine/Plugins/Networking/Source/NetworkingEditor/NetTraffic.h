#pragma once

#include "Containers/HashTable.h"
#include "Containers/Name.h"
#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"

namespace Lumina
{
    namespace ECS
    {
        class FRegistry;
    }
    struct FNetWorldState;

    // What a message is for.
    enum class ENetTrafficUse : uint8
    {
        Movement,
        Components,
        Spawns,
        Messages,
        Calls,
        Prediction,
        Upkeep,
        Count,
    };

    // One thing bytes went to. Part and Field are none on what a message needs of its own, and Message is none on a whole packet.
    struct FNetTrafficKey
    {
        uint32         Connection = 0;
        bool           bSent      = true;
        ENetTrafficUse Use        = ENetTrafficUse::Upkeep;
        FName          Message;

        // The prefab it was about, or the name of an entity made without one.
        FName          Entity;
        FName          Part;
        FName          Field;

        bool operator==(const FNetTrafficKey& Other) const = default;
        friend uint64 GetTypeHash(const FNetTrafficKey& Key);
    };

    struct FNetTrafficTally
    {
        uint64 Bits  = 0;
        uint32 Count = 0;
    };

    // What went by in one step of the history, by index into the keys.
    struct FNetTrafficMoment
    {
        struct FEntry
        {
            int32            Key = 0;
            FNetTrafficTally Tally;
        };
        TVector<FEntry> Entries;
    };

    enum class ENetTrafficGroup : uint8
    {
        Message,
        Entity,
        Player,
    };

    // Which part of the traffic to look at.
    struct FNetTrafficView
    {
        bool             bSent      = true;

        // 0 for everyone.
        uint32           Connection = 0;
        ENetTrafficGroup Group      = ENetTrafficGroup::Message;

        // The moments to add up, both included.
        int32            First      = 0;
        int32            Last       = 0;

        bool Takes(const FNetTrafficKey& Key) const { return Key.bSent == bSent && (Connection == 0 || Key.Connection == Connection); }
    };

    // A breakdown with the heaviest first. The one it all hangs from counts packets.
    struct FNetTrafficRow
    {
        FName                   Name;
        ENetTrafficUse          Use     = ENetTrafficUse::Upkeep;
        uint64                  Bits    = 0;

        // Of those, the ones in none of the rows below.
        uint64                  OwnBits = 0;
        uint32                  Count   = 0;
        TVector<FNetTrafficRow> Rows;
    };

    // Takes the packets one peer sends and receives apart, down to the field, and keeps the last minute of it.
    class NETWORKINGEDITOR_API FNetTraffic
    {
    public:

        static constexpr double kMomentSeconds = 0.5;
        static constexpr int32  kMoments       = 120;

        // What cannot be read counts for the message it is in, so the bytes always add up.
        void Record(ECS::FRegistry& Registry, FNetWorldState& State, uint32 Connection, bool bSent, const void* Data, SIZE_T Size);
        void Advance(double Now);
        void Clear();

        void Add(const FNetTrafficKey& Key, uint64 Bits, uint32 Count);

        NODISCARD TSpan<const FNetTrafficMoment> GetMoments() const { return TSpan<const FNetTrafficMoment>(Moments.GetData(), Moments.Num()); }
        NODISCARD TSpan<const FNetTrafficKey>    GetKeys() const    { return TSpan<const FNetTrafficKey>(Keys.GetData(), Keys.Num()); }
        NODISCARD TVector<uint32>                GetConnections() const;
        NODISCARD FNetTrafficRow                 BreakDown(const FNetTrafficView& View) const;

        // The prefab or plain name of an entity by its net id, remembered so one that has just gone still has it.
        FName EntityKind(ECS::FRegistry& Registry, const FNetWorldState& State, uint32 Guid);

        // Keeps what there is, and lets everything go by uncounted.
        bool bPaused = false;

    private:

        TVector<FNetTrafficKey>          Keys;
        THashMap<FNetTrafficKey, int32>  KeyToIndex;

        // Of the moment still going on, by key.
        TVector<FNetTrafficTally>        Current;
        double                           CurrentStart = -1.0;
        TVector<FNetTrafficMoment>       Moments;

        // By net id, in the session they were learned in.
        THashMap<uint32, FName>          EntityKinds;
        const FNetWorldState*            KindsState     = nullptr;
        uint32                           KindsMapSerial = 0;
    };

    namespace NetTraffic
    {
        // What the rest of a row went to, where the rows below it leave some over.
        inline constexpr const char* kOwnBits = "Headers and ids";

        NETWORKINGEDITOR_API const char* NameOf(ENetTrafficUse Use);

        NETWORKINGEDITOR_API FString FormatRate(double BytesPerSecond);

        // The breakdown as text, leaving out what is less than MinShare of it all.
        NETWORKINGEDITOR_API FString Describe(const FNetTrafficRow& Root, double Seconds, double MinShare);
    }
}
