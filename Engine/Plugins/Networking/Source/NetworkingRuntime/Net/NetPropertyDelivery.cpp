#include "RuntimePCH.h"
#include "NetPropertyDelivery.h"

#include "Core/Serialization/NetArchive.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"

namespace Lumina::NetProperties
{
    namespace
    {
        constexpr int32 kHeaderBytes = 1 + sizeof(uint32);

        constexpr float kLossSmoothing   = 1.0f / 64.0f;
        constexpr float kBackOffPerSecond = 1.0f;
        constexpr float kClimbPerSecond   = 0.1f;

        void NoteOutcome(FNetPropertyDelivery& Delivery, bool bLost)
        {
            Delivery.Loss += ((bLost ? 1.0f : 0.0f) - Delivery.Loss) * kLossSmoothing;
        }

        void GiveUp(FNetPropertyDelivery& Delivery, const FNetSentPacket& Packet)
        {
            for (const FNetSentState& State : Packet.States)
            {
                Owe(Delivery, State.Guid, State.Since, Packet.SentAt);
            }
            Delivery.LostPoses.Append(Packet.Poses);
            NoteOutcome(Delivery, true);
        }
    }

    void NoteReceived(FNetPropertyAcks& Acks, uint32 Seq)
    {
        if (Acks.Latest == 0)
        {
            Acks.Latest = Seq;
            Acks.Bits   = 0;
        }
        else if (Seq > Acks.Latest)
        {
            // The old newest becomes bit Shift - 1, and anything pushed past the last bit is forgotten.
            constexpr uint32 Window = FNetPropertyAcks::Window;
            const uint32 Shift = Seq - Acks.Latest;
            Acks.Bits   = Shift > Window ? 0ull : (Shift == Window ? 0ull : Acks.Bits << Shift) | (1ull << (Shift - 1));
            Acks.Latest = Seq;
        }
        else if (Seq < Acks.Latest && Acks.Latest - Seq <= FNetPropertyAcks::Window)
        {
            Acks.Bits |= 1ull << (Acks.Latest - Seq - 1);
        }
        Acks.bUntold = true;
    }

    bool WriteAck(FNetPropertyAcks& Acks, double Now, TVector<uint8>& OutBatch)
    {
        constexpr double kRepeatSeconds = 0.1;
        if (Acks.Latest == 0 || (!Acks.bUntold && (Acks.RepeatAt == 0.0 || Now < Acks.RepeatAt)))
        {
            return false;
        }
        Acks.RepeatAt = Acks.bUntold ? Now + kRepeatSeconds : 0.0;
        Acks.bUntold  = false;

        TVector<uint8> Msg;
        FNetArchive Writer(Msg);
        uint8 Type = static_cast<uint8>(ENetMessage::PropertyAck);
        Writer << Type;
        WriteVarUInt(Writer, Acks.Latest);
        // What is missing, which is nearly always nothing.
        WriteVarUInt(Writer, static_cast<uint32>(~Acks.Bits));
        WriteVarUInt(Writer, static_cast<uint32>(~Acks.Bits >> 32));
        Net::AppendFramedMessage(OutBatch, Msg.GetData(), static_cast<SIZE_T>(Msg.Num()));
        return true;
    }

    bool ReadAck(const uint8* Msg, SIZE_T Size, uint32& OutLatest, uint64& OutBits)
    {
        FNetArchive Reader(Msg, Size);
        uint8 Type = 0;
        Reader << Type;
        OutLatest = ReadVarUInt(Reader);
        const uint64 MissingLow  = ReadVarUInt(Reader);
        const uint64 MissingHigh = ReadVarUInt(Reader);
        OutBits = ~(MissingLow | (MissingHigh << 32));
        return !Reader.HasError() && OutLatest != 0;
    }

    void Owe(FNetPropertyDelivery& Delivery, uint32 Guid, uint32 Since, double Now)
    {
        if (FNetOwedState* Existing = Delivery.Owed.Find(Guid))
        {
            Existing->Since = Math::Min(Existing->Since, Since);
            Existing->At    = Math::Min(Existing->At, Now);
            return;
        }
        Delivery.Owed.Add(Guid, FNetOwedState{ Since, Now });
    }

    FNetSentPacket& BeginPacket(FNetPropertyDelivery& Delivery, double Now)
    {
        FNetSentPacket& Packet = Delivery.InFlight.EmplaceGetRef();
        Packet.Seq    = Delivery.NextSeq++;
        Packet.SentAt = Now;
        return Packet;
    }

    int32 Pack(FNetPropertyDelivery& Delivery, double Now, const TVector<FNetOwedPick>& Picks, int32 BudgetBytes, FStateOf StateOf,
        TVector<TVector<uint8>>& OutPackets, int32& OutCount)
    {
        OutCount = 0;
        int32 Used = 0;
        TVector<uint8> Body;

        const auto Close = [&]
        {
            if (Body.IsEmpty())
            {
                return;
            }
            if (OutCount == OutPackets.Num())
            {
                OutPackets.EmplaceGetRef();
            }
            TVector<uint8>& Out = OutPackets[OutCount++];
            Out.Reset();
            Net::AppendFramedMessage(Out, Body.GetData(), static_cast<SIZE_T>(Body.Num()));
            Used += Out.Num();
            Body.Reset();
        };

        for (const FNetOwedPick& Pick : Picks)
        {
            if (Used + Body.Num() >= BudgetBytes)
            {
                break;
            }
            const FNetOwedState* Owed = Delivery.Owed.Find(Pick.Guid);
            if (Owed == nullptr)
            {
                continue;
            }
            const uint32 Since = Owed->Since;
            Delivery.Owed.Remove(Pick.Guid);

            const TSpan<const uint8> Message = StateOf(Pick, Since);
            if (Message.IsEmpty())
            {
                continue;
            }

            // A message larger than the budget still goes, alone in its own packet.
            if (!Body.IsEmpty() && Body.Num() + static_cast<int32>(Net::FrameBytes(Message.Num())) + Message.Num() > kPacketBudgetBytes)
            {
                Close();
            }
            if (Body.IsEmpty())
            {
                const FNetSentPacket& Packet = BeginPacket(Delivery, Now);
                FNetArchive Writer(Body);
                uint8 Type = static_cast<uint8>(ENetMessage::PropertyPacket);
                Writer << Type;
                uint32 Seq = Packet.Seq;
                Writer << Seq;
            }
            Net::AppendFramedMessage(Body, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
            Delivery.InFlight.Last().States.Emplace(Pick.Guid, Since);
        }
        Close();
        return Used;
    }

    SIZE_T ReadPacketHeader(const uint8* Msg, SIZE_T Size, uint32& OutSeq)
    {
        FNetArchive Reader(Msg, Size);
        uint8 Type = 0;
        Reader << Type;
        Reader << OutSeq;
        return Reader.HasError() ? 0 : static_cast<SIZE_T>(kHeaderBytes);
    }

    uint32 ApplyAck(FNetPropertyDelivery& Delivery, uint32 Latest, uint64 Bits)
    {
        // Naming a packet never sent would write off everything in flight and have it all sent again.
        if (Latest >= Delivery.NextSeq)
        {
            return 0;
        }
        uint32 Lost = 0;
        Delivery.InFlight.RemoveAll([&](const FNetSentPacket& Packet)
        {
            if (Packet.Seq > Latest)
            {
                return false;
            }
            const uint32 Behind = Latest - Packet.Seq;
            const bool bArrived = Behind == 0 || (Behind <= FNetPropertyAcks::Window && (Bits & (1ull << (Behind - 1))) != 0);
            if (!bArrived)
            {
                GiveUp(Delivery, Packet);
                ++Lost;
            }
            else
            {
                NoteOutcome(Delivery, false);
            }
            return true;
        });
        return Lost;
    }

    uint32 Expire(FNetPropertyDelivery& Delivery, double Now, double Timeout)
    {
        uint32 Lost = 0;
        Delivery.InFlight.RemoveAll([&](const FNetSentPacket& Packet)
        {
            if (Now - Packet.SentAt < Timeout)
            {
                return false;
            }
            GiveUp(Delivery, Packet);
            ++Lost;
            return true;
        });
        return Lost;
    }

    void AdaptRate(FNetPropertyDelivery& Delivery, float DeltaTime)
    {
        const float Scale = Delivery.Loss > kCongestedLoss
            ? Delivery.RateScale * Math::Exp(-kBackOffPerSecond * DeltaTime)
            : Delivery.RateScale + kClimbPerSecond * DeltaTime;
        Delivery.RateScale = Math::Clamp(Scale, kLeastRateScale, 1.0f);
    }
}
