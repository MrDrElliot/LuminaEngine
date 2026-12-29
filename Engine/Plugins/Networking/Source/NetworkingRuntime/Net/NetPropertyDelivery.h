#pragma once

#include "Containers/FunctionRef.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    // Property changes go host to client in numbered unreliable packets on their own channel, so a lost one never holds up the rest.
    inline constexpr uint8 NetPropertyChannel = 2;
    inline constexpr uint8 NetChannelCount    = 3;

    // Client, the property packets that arrived, reported to the host as the newest and a bitfield of the 32 before it.
    struct FNetPropertyAcks
    {
        uint32 Latest = 0;
        uint32 Bits   = 0;

        // Packets older than this were sent before a spawn this client already holds, so applying them could undo it.
        uint32 Floor  = 0;

        // Each ack goes out on two ticks, so one lost ack rarely costs a resend.
        uint8  Repeats = 0;
    };

    // An entity in a property packet, and the change the client was owed everything after.
    struct FNetSentState
    {
        uint32 Guid  = 0;
        uint32 Since = 0;
    };

    struct FNetPropertyPacket
    {
        uint32                 Seq    = 0;
        double                 SentAt = 0.0;
        TVector<FNetSentState> States;
    };

    // Everything that changed after Since is still to go to the client, as it is when it goes. Zero owes it the whole state.
    struct FNetOwedState
    {
        uint32 Since = 0;
        double At    = 0.0;
    };

    struct FNetOwedPick
    {
        uint32 Guid     = 0;
        float  Priority = 0.0f;
    };

    // Host, one client's property delivery. It holds what the client is owed rather than bytes, so changes merge while they wait and a lost packet only puts its own back.
    struct FNetPropertyDelivery
    {
        THashMap<uint32 /*guid*/, FNetOwedState> Owed;
        TVector<FNetPropertyPacket>              InFlight;
        uint32                                   NextSeq = 1;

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
        NETWORKINGRUNTIME_API bool WriteAck(FNetPropertyAcks& Acks, TVector<uint8>& OutBatch);
        NETWORKINGRUNTIME_API bool ReadAck(const uint8* Msg, SIZE_T Size, uint32& OutLatest, uint32& OutBits);

        NETWORKINGRUNTIME_API void Owe(FNetPropertyDelivery& Delivery, uint32 Guid, uint32 Since, double Now);

        // Writes one entity's changes after Since as a PropertyUpdate, or nothing when it has none to tell.
        using FWriteState = TFunctionRef<void(uint32 Guid, uint32 Since, TVector<uint8>& OutMsg)>;

        // Packs the picked entities in order into framed PropertyPacket batches, one per datagram, until BudgetBytes are spent. The rest stay owed. Returns the bytes used.
        NETWORKINGRUNTIME_API int32 Pack(FNetPropertyDelivery& Delivery, double Now, const TVector<FNetOwedPick>& Picks, int32 BudgetBytes, FWriteState Write,
            TVector<TVector<uint8>>& OutPackets, int32& OutCount);

        // Reads a PropertyPacket's sequence and returns where its framed messages start, or 0 when it is malformed.
        NETWORKINGRUNTIME_API SIZE_T ReadPacketHeader(const uint8* Msg, SIZE_T Size, uint32& OutSeq);

        // A sequenced channel never delivers an older packet after a newer one, so any gap below the newest ack is lost. Returns how many were.
        NETWORKINGRUNTIME_API uint32 ApplyAck(FNetPropertyDelivery& Delivery, uint32 Latest, uint32 Bits);

        // Catches a lost packet that no later one reveals. Returns how many were given up on.
        NETWORKINGRUNTIME_API uint32 Expire(FNetPropertyDelivery& Delivery, double Now, double Timeout);

        // Backs off quickly while packets go missing and climbs back slowly, as a shared link needs.
        NETWORKINGRUNTIME_API void AdaptRate(FNetPropertyDelivery& Delivery, float DeltaTime);
    }
}
