#pragma once

#include "Containers/StaticArray.h"
#include "Net/NetForwardingTransport.h"

namespace Lumina
{
    // Forwards to the real transport and tallies outgoing bytes by message type, for the -netstats breakdown.
    class FNetCountingTransport final : public FNetForwardingTransport
    {
    public:

        // Every ENetMessage has its own count, and 0 takes whatever is past them.
        static constexpr uint32 TypeCount = 32;

        using FNetForwardingTransport::FNetForwardingTransport;

        bool Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode) override
        {
            Tally(static_cast<const uint8*>(Data), Size);
            return Inner->Send(Connection, Data, Size, Channel, Mode);
        }

        void SendAll(TSpan<const FNetPacket> Packets) override
        {
            for (const FNetPacket& Packet : Packets) { Tally(static_cast<const uint8*>(Packet.Data), Packet.Size); }
            Inner->SendAll(Packets);
        }

        // Bytes per type since the last call, which also starts a new window.
        TArray<uint64, TypeCount> TakeBytesByType()
        {
            TArray<uint64, TypeCount> Result = BytesByType;
            BytesByType.Fill(0);
            return Result;
        }

    private:

        // Every payload is a run of framed messages, a 16-bit length then a type byte.
        void Tally(const uint8* Data, SIZE_T Size)
        {
            SIZE_T Offset = 0;
            while (Offset + 3 <= Size)
            {
                const SIZE_T Length = static_cast<SIZE_T>(Data[Offset]) | (static_cast<SIZE_T>(Data[Offset + 1]) << 8);
                const uint8 Type = Data[Offset + 2];
                BytesByType[Type < TypeCount ? Type : 0] += Length + 2;
                Offset += Length + 2;
            }
        }

        TArray<uint64, TypeCount> BytesByType{};
    };
}
