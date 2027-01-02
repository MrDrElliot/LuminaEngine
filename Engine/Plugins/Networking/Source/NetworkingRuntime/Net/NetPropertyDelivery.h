#pragma once

#include "Containers/FunctionRef.h"
#include "Containers/HashTable.h"
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    struct FNetStateBlock;

    // Property changes go host to client on their own channel, so a lost packet never holds up the movement.
    inline constexpr uint8 NetPropertyChannel = 2;
    inline constexpr uint8 NetChannelCount    = 3;

    // Client, the numbered packets that arrived, reported to the host as the newest and a bitfield of the ones before it.
    struct FNetPropertyAcks
    {
        static constexpr uint32 Window = 64;

        uint32 Latest = 0;
        uint64 Bits   = 0;

        // Packets older than this were sent before a spawn this client already holds, so applying them could undo it.
        uint32 Floor  = 0;

        // Something arrived that no ack has told of.
        bool   bUntold = false;

        // When the last ack goes out once more, for when it was lost and nothing later comes to make up for it. Zero once it has.
        double RepeatAt = 0.0;
    };

    // An entity in a property packet, and the change the client was owed everything after.
    struct FNetSentState
    {
        uint32 Guid  = 0;
        uint32 Since = 0;
    };

    // A group whose poses were in a movement packet, and how much of it the client had been told before.
    struct FNetSentPoses
    {
        uint32 Group     = 0;
        uint32 Serial    = 0;
        uint32 Since     = 0; // FNetWatch::Since
        uint32 RestSince = 0; // FNetWatch::RestSince
    };

    // A numbered packet the client has not confirmed yet, holding property changes or movement.
    struct FNetSentPacket
    {
        uint32                 Seq    = 0;
        double                 SentAt = 0.0;
        TVector<FNetSentState> States;
        TVector<FNetSentPoses> Poses;
    };

    // Everything that changed after Since is still to go to the client, as it is when it goes. Zero owes it the whole state.
    struct FNetOwedState
    {
        uint32 Since = 0;
        double At    = 0.0;
    };

    struct FNetOwedPick
    {
        uint32                Guid     = 0;
        float                 Priority = 0.0f;
        const FNetStateBlock* Block    = nullptr; // what changed about it, for a host that writes that once for all its clients
    };

    // Host, what one client has been sent and is still owed. It holds that rather than bytes, so changes merge while they wait and a lost packet only puts its own back.
    struct FNetPropertyDelivery
    {
        THashMap<uint32 /*guid*/, FNetOwedState> Owed;
        TVector<FNetSentPacket>                  InFlight;
        uint32                                   NextSeq = 1;

        // Poses in packets that never arrived, looked at when the client is next serviced.
        TVector<FNetSentPoses>                   LostPoses;

        // Share of recent packets that were lost, and the share of the client's byte budget the connection is trusted with because of it.
        float Loss      = 0.0f;
        float RateScale = 1.0f;
    };

    namespace NetProperties
    {
        // Keeps packets under a datagram, so a property packet is never split into fragments that all have to arrive.
        inline constexpr int32 kPacketBudgetBytes = 1100;

        // Losing more than this is a full connection rather than a noisy one, so the host sends less until it clears.
        inline constexpr float kCongestedLoss = 0.1f;
        inline constexpr float kLeastRateScale = 0.25f;

        NETWORKINGRUNTIME_API void NoteReceived(FNetPropertyAcks& Acks, uint32 Seq);

        // Writes a framed PropertyAck while the last change still has repeats left, false when there is nothing to send.
        NETWORKINGRUNTIME_API bool WriteAck(FNetPropertyAcks& Acks, double Now, TVector<uint8>& OutBatch);
        NETWORKINGRUNTIME_API bool ReadAck(const uint8* Msg, SIZE_T Size, uint32& OutLatest, uint64& OutBits);

        NETWORKINGRUNTIME_API void Owe(FNetPropertyDelivery& Delivery, uint32 Guid, uint32 Since, double Now);

        // One entity's changes since the client last heard of it as a PropertyUpdate, empty when it has none to tell.
        using FStateOf = TFunctionRef<TSpan<const uint8>(const FNetOwedPick& Pick, uint32 Since)>;

        // Starts the next numbered packet, which stays in flight until the client confirms it.
        NETWORKINGRUNTIME_API FNetSentPacket& BeginPacket(FNetPropertyDelivery& Delivery, double Now);

        // Packs the picked entities in order into framed PropertyPacket batches, one per datagram, until BudgetBytes are spent. The rest stay owed. Returns the bytes used.
        NETWORKINGRUNTIME_API int32 Pack(FNetPropertyDelivery& Delivery, double Now, const TVector<FNetOwedPick>& Picks, int32 BudgetBytes, FStateOf StateOf,
            TVector<TVector<uint8>>& OutPackets, int32& OutCount);

        // Reads a PropertyPacket's sequence and returns where its framed messages start, or 0 when it is malformed.
        NETWORKINGRUNTIME_API SIZE_T ReadPacketHeader(const uint8* Msg, SIZE_T Size, uint32& OutSeq);

        // A sequenced channel never delivers an older packet after a newer one, so any gap below the newest ack is lost. Returns how many were.
        NETWORKINGRUNTIME_API uint32 ApplyAck(FNetPropertyDelivery& Delivery, uint32 Latest, uint64 Bits);

        // Catches a lost packet that no later one reveals. Returns how many were given up on.
        NETWORKINGRUNTIME_API uint32 Expire(FNetPropertyDelivery& Delivery, double Now, double Timeout);

        // Backs off quickly while packets go missing and climbs back slowly, as a shared link needs.
        NETWORKINGRUNTIME_API void AdaptRate(FNetPropertyDelivery& Delivery, float DeltaTime);
    }
}
