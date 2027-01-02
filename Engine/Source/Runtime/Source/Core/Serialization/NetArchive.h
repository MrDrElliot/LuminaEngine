#pragma once

#include <concepts>
#include <type_traits>

#include "Archiver.h"
#include "Containers/Vector.h"
#include "Containers/Function.h"
#include "Containers/Span.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    class CObject;
    class FName;
    struct SUIDocumentRef;

    // Compact bit-oriented archive for replication.
    class RUNTIME_API FNetArchive : public FArchive
    {
    public:

        // Writer: appends bits onto OutBytes (which it does not own).
        explicit FNetArchive(TVector<uint8>& OutBytes);

        // Reader: consumes up to Size bytes from Data (which it does not own).
        FNetArchive(const uint8* Data, SIZE_T Size);

        // FArchive byte path -> whole-byte bit writes, so operator<< keeps working.
        void  Serialize(void* V, int64 Length) override;

        // Tight bit path. Reads/writes NumBits of Value (LSB-first), per the archive's mode.
        void  SerializeBits(void* Value, uint32 NumBits);
        void  SerializeBit(bool& bValue);

        // No more bits than Value has, found by scanning for its highest and told first. TypeBits is the width of the type it came from.
        void  SerializePacked(uint64& Value, uint32 TypeBits);

        // Which of Count fields follow, as a bit for each or as the numbers of the few that do, whichever is shorter.
        void  SerializeFieldMask(TSpan<uint8> Mask, uint32 Count);

        // An entity crosses as its NetGUID when this archive translates them, otherwise as its raw id.
        void  SerializeEntity(uint32& EntityId);

        // A name crosses as the net index it was exported under when this archive has them, otherwise as its text.
        void  SerializeName(FName& Name);

        // Advances to the next byte boundary. Writing pads with zero bits.
        void  AlignToByte();

        // Zero-copy reader path that returns nullptr when writing, unaligned or out of range, so the caller must fall back to Serialize.
        const uint8* ReadBytesInPlace(int64 NumBytes);

        int64 Tell() override      { return BitCursor / 8; }
        int64 TellBits() const     { return BitCursor; }
        int64 TotalSize() override { return (TotalBits + 7) / 8; }
        void  Seek(int64 BytePos) override
        {
            if (BytePos < 0 || BytePos > (TotalBits + 7) / 8)
            {
                SetHasError(true);
                BitCursor = TotalBits;
                return;
            }
            BitCursor = BytePos * 8;
        }

        // References cross here the way they do on From, for a scratch archive whose bytes join its stream.
        void CopyReferenceHooks(const FNetArchive& From);

        // Optional NetGUID translation for entity-ref fields. Null passes the raw value through.
        TFunction<uint32(uint32 /*LocalEntity*/)> EntityToNetGUID;
        TFunction<uint32(uint32 /*NetGUID*/)>     NetGUIDToEntity;

        // When set, object refs serialize as a varint index exported once via ObjectExport, otherwise as a full GUID.
        TFunction<uint32(CObject*)> ObjectToNetIndex;
        TFunction<CObject*(uint32)> NetIndexToObject;

        // Same scheme for UI document fields, exported once via AssetExport. The reader takes an out-param so the type can stay incomplete.
        TFunction<uint32(const SUIDocumentRef&)>    DocumentRefToNetIndex;
        TFunction<void(uint32, SUIDocumentRef&)>    NetIndexToDocumentRef;

        // Same scheme for FName fields via NameExport, otherwise the full string.
        TFunction<uint32(const FName&)>         NameToNetIndex;
        TFunction<void(uint32, FName&)>         NetIndexToName;

        // Fails the archive rather than the stack, since a type that can hold itself lets a sender nest as deep as it likes. Each success needs its LeaveStruct.
        NODISCARD bool EnterStruct()
        {
            constexpr int32 MaxDepth = 64;
            if (StructDepth == MaxDepth)
            {
                SetHasError(true);
                return false;
            }
            ++StructDepth;
            return true;
        }
        void LeaveStruct() { --StructDepth; }

        // A reader of what a client sent fails on NaN and infinity, which a check of a distance or a range would let through.
        bool bFiniteOnly = false;

        // Set by a reader that met an index whose export has not arrived yet, so the sender can be asked to send it again.
        bool bUnresolvedReference = false;

    private:

        void   WriteBits(uint64 Bits, uint32 NumBits);
        uint64 ReadBits(uint32 NumBits);

        TVector<uint8>* WriteBytes = nullptr; // writer target (null when reading)
        const uint8*    ReadBytes  = nullptr; // reader source (null when writing)
        int64           BitCursor  = 0;
        int64           TotalBits  = 0;
        int32           StructDepth = 0;
    };

    // LEB128 varint over the archive byte path; 1 byte for values < 128.
    RUNTIME_API void   WriteVarUInt(FNetArchive& Ar, uint32 Value);
    RUNTIME_API uint32 ReadVarUInt(FNetArchive& Ar);

    // Folds the sign into the lowest bit, so a small negative takes as few bits as a small positive.
    template<std::signed_integral T>
    constexpr std::make_unsigned_t<T> ZigZag(T Value)
    {
        using U = std::make_unsigned_t<T>;
        return static_cast<U>(static_cast<U>(static_cast<U>(Value) << 1) ^ static_cast<U>(Value >> (sizeof(T) * 8 - 1)));
    }

    template<std::unsigned_integral U>
    constexpr std::make_signed_t<U> UnZigZag(U Value)
    {
        return static_cast<std::make_signed_t<U>>(static_cast<U>(Value >> 1) ^ static_cast<U>(U(0) - static_cast<U>(Value & 1)));
    }
}
