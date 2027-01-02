#include "RuntimePCH.h"
#include "NetArchive.h"

#include <algorithm>
#include <bit>
#include "Memory/Memcpy.h"

namespace Lumina
{
    FNetArchive::FNetArchive(TVector<uint8>& OutBytes)
        : WriteBytes(&OutBytes)
        , BitCursor(static_cast<int64>(OutBytes.Num()) * 8)
        , TotalBits(static_cast<int64>(OutBytes.Num()) * 8)
    {
        SetFlag(EArchiverFlags::Writing);
    }

    FNetArchive::FNetArchive(const uint8* Data, SIZE_T Size)
        : ReadBytes(Data)
        , TotalBits(static_cast<int64>(Size) * 8)
    {
        SetFlag(EArchiverFlags::Reading);
    }

    void FNetArchive::WriteUpToByte(uint32 Bits, uint32 NumBits)
    {
        const int64  End   = BitCursor + NumBits;
        const int32  First = IntCastChecked<int32>(BitCursor >> 3);
        const uint32 Shift = static_cast<uint32>(BitCursor & 7);
        const uint32 Mask  = ((1u << NumBits) - 1u) << Shift;
        const uint32 Value = (Bits << Shift) & Mask;
        if (const int32 Needed = IntCastChecked<int32>((End + 7) >> 3); WriteBytes->Num() < Needed)
        {
            WriteBytes->SetNum(Needed, 0);
        }
        uint8* Bytes = WriteBytes->GetData() + First;
        Bytes[0] = static_cast<uint8>((Bytes[0] & ~Mask) | Value);
        if (Shift + NumBits > 8)
        {
            Bytes[1] = static_cast<uint8>((Bytes[1] & ~(Mask >> 8)) | (Value >> 8));
        }
        BitCursor = End;
        TotalBits = Math::Max(BitCursor, TotalBits);
    }

    uint32 FNetArchive::ReadUpToByte(uint32 NumBits)
    {
        if (BitCursor + NumBits > TotalBits)
        {
            SetHasError(true);
            BitCursor = TotalBits;
            return 0;
        }
        const uint8* Bytes = ReadBytes + (BitCursor >> 3);
        const uint32 Shift = static_cast<uint32>(BitCursor & 7);
        uint32 Value = Bytes[0];
        if (Shift + NumBits > 8)
        {
            Value |= static_cast<uint32>(Bytes[1]) << 8;
        }
        BitCursor += NumBits;
        return (Value >> Shift) & ((1u << NumBits) - 1u);
    }

    void FNetArchive::SerializeBits(void* Value, uint32 NumBits)
    {
        if (NumBits == 0)
        {
            return;
        }

        uint8* Bytes = static_cast<uint8*>(Value);

        // A byte-aligned cursor with a whole-byte count takes the memcpy fast path.
        if ((BitCursor & 7) == 0 && (NumBits & 7) == 0)
        {
            const int64 ByteCount = NumBits / 8;
            const int64 ByteIndex = BitCursor >> 3;

            if (IsWriting())
            {
                if (WriteBytes->Num() < ByteIndex + ByteCount)
                {
                    WriteBytes->SetNum(IntCastChecked<int32>(ByteIndex + ByteCount), 0);
                }
                Memory::Memcpy(WriteBytes->GetData() + ByteIndex, Bytes, static_cast<size_t>(ByteCount));
                BitCursor += NumBits;
                TotalBits = Math::Max(BitCursor, TotalBits);
            }
            else
            {
                if (BitCursor + NumBits > TotalBits)
                {
                    SetHasError(true);
                    return;
                }
                Memory::Memcpy(Bytes, ReadBytes + ByteIndex, static_cast<size_t>(ByteCount));
                BitCursor += NumBits;
            }
            return;
        }

        // Bit path (e.g. a bool, or a multi-byte value after an odd number of bits).
        for (uint32 Done = 0; Done < NumBits; Done += 8)
        {
            const uint32 Num = Math::Min(NumBits - Done, 8u);
            if (IsWriting()) { WriteUpToByte(Bytes[Done >> 3], Num); }
            else             { Bytes[Done >> 3] = static_cast<uint8>(ReadUpToByte(Num)); }
        }
    }

    void FNetArchive::CopyReferenceHooks(const FNetArchive& From)
    {
        EntityToNetGUID       = From.EntityToNetGUID;
        NetGUIDToEntity       = From.NetGUIDToEntity;
        ObjectToNetIndex      = From.ObjectToNetIndex;
        NetIndexToObject      = From.NetIndexToObject;
        DocumentRefToNetIndex = From.DocumentRefToNetIndex;
        NetIndexToDocumentRef = From.NetIndexToDocumentRef;
        NameToNetIndex        = From.NameToNetIndex;
        NetIndexToName        = From.NetIndexToName;
    }

    void FNetArchive::Serialize(void* V, int64 Length)
    {
        if (Length > 0)
        {
            SerializeBits(V, static_cast<uint32>(Length * 8));
        }
    }

    void FNetArchive::SerializeBit(bool& bValue)
    {
        if (IsWriting())
        {
            WriteUpToByte(bValue ? 1u : 0u, 1);
        }
        else
        {
            bValue = ReadUpToByte(1) != 0;
        }
    }

    void FNetArchive::SerializePacked(uint64& Value, uint32 TypeBits)
    {
        uint32 Highest = IsWriting() ? static_cast<uint32>(std::bit_width(Value | 1u)) - 1u : 0u;
        SerializeBits(&Highest, static_cast<uint32>(std::bit_width(TypeBits - 1u)));

        // The highest bit is known from its place, except that 0 and 1 share the lowest.
        if (IsReading()) { Value = 0; }
        SerializeBits(&Value, Math::Max(Highest, 1u));
        if (IsReading() && Highest > 0) { Value |= uint64(1) << Highest; }
    }

    void FNetArchive::SerializeFieldMask(TSpan<uint8> Mask, uint32 Count)
    {
        if (Count == 0)
        {
            return;
        }
        const uint32 CountBits  = static_cast<uint32>(std::bit_width(Count));
        const uint32 NumberBits = static_cast<uint32>(std::bit_width(Count - 1u));

        uint32 Left = 0;
        bool bByNumber = false;
        if (1u + CountBits + NumberBits < Count)
        {
            if (IsWriting())
            {
                for (const uint8 Byte : Mask) { Left += static_cast<uint32>(std::popcount(Byte)); }
                bByNumber = CountBits + Left * NumberBits < Count;
            }
            SerializeBit(bByNumber);
        }
        if (!bByNumber)
        {
            SerializeBits(Mask.GetData(), Count);
            return;
        }

        SerializeBits(&Left, CountBits);
        if (IsReading()) { for (uint8& Byte : Mask) { Byte = 0; } }
        for (uint32 Next = 0; Left > 0 && !HasError(); --Left)
        {
            if (IsWriting()) { while ((Mask[Next >> 3] & (1u << (Next & 7))) == 0) { ++Next; } }
            uint32 Field = Next++;
            SerializeBits(&Field, NumberBits);
            if (Field >= Count)
            {
                SetHasError(true);
                return;
            }
            Mask[Field >> 3] |= static_cast<uint8>(1u << (Field & 7));
        }
    }

    void FNetArchive::SerializeEntity(uint32& EntityId)
    {
        if (IsWriting() && EntityToNetGUID)
        {
            WriteVarUInt(*this, EntityToNetGUID(EntityId));
            return;
        }
        if (IsReading() && NetGUIDToEntity)
        {
            EntityId = NetGUIDToEntity(ReadVarUInt(*this));
            return;
        }
        SerializeEntityId(EntityId);
    }

    void FNetArchive::SerializeName(FName& Name)
    {
        if (IsWriting() && NameToNetIndex)
        {
            WriteVarUInt(*this, Name.IsNone() ? 0u : NameToNetIndex(Name));
        }
        else if (IsReading() && NetIndexToName)
        {
            if (const uint32 Index = ReadVarUInt(*this); Index != 0)
            {
                NetIndexToName(Index, Name);
            }
            else
            {
                Name = FName();
            }
        }
        else
        {
            *this << Name;
        }
    }

    void FNetArchive::AlignToByte()
    {
        const int64 Rem = BitCursor & 7;
        if (Rem == 0)
        {
            return;
        }
        const int64 Pad = 8 - Rem;
        if (IsWriting())
        {
            WriteUpToByte(0u, static_cast<uint32>(Pad));
        }
        else
        {
            BitCursor += Pad;
            if (BitCursor > TotalBits)
            {
                SetHasError(true);
            }
        }
    }

    const uint8* FNetArchive::ReadBytesInPlace(int64 NumBytes)
    {
        if (!IsReading() || NumBytes < 0 || (BitCursor & 7) != 0)
        {
            return nullptr;
        }
        if (BitCursor + NumBytes * 8 > TotalBits)
        {
            return nullptr; // out of range
        }
        const uint8* Ptr = ReadBytes + (BitCursor >> 3);
        BitCursor += NumBytes * 8;
        return Ptr;
    }

    void WriteVarUInt(FNetArchive& Ar, uint32 Value)
    {
        while (Value >= 0x80)
        {
            uint8 Byte = static_cast<uint8>(Value) | 0x80;
            Ar << Byte;
            Value >>= 7;
        }
        uint8 Last = static_cast<uint8>(Value);
        Ar << Last;
    }

    uint32 ReadVarUInt(FNetArchive& Ar)
    {
        uint32 Value = 0;
        int    Shift = 0;
        uint8  Byte  = 0;
        do
        {
            Ar << Byte;
            if (Ar.HasError())
            {
                break;
            }
            Value |= static_cast<uint32>(Byte & 0x7F) << Shift;
            Shift += 7;
        }
        while ((Byte & 0x80) != 0 && Shift < 35);
        return Value;
    }
}
