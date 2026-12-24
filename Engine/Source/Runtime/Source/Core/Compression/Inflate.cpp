#include "Inflate.h"

#include <immintrin.h>

#include "Memory/Memcpy.h"

namespace Lumina::Compression
{
    namespace
    {
        constexpr int32 kMaxCodeLength     = 15;
        constexpr int32 kLiteralSymbols    = 288;
        constexpr int32 kDistanceSymbols   = 32;
        constexpr int32 kLengthSymbols     = 19;

        constexpr int32 kLiteralBits       = 11;
        constexpr int32 kDistanceBits      = 8;
        constexpr int32 kLengthBits        = 7;

        // The most entries any valid code can need at these table widths, subtables included.
        constexpr int32 kLiteralTableSize  = 2342;
        constexpr int32 kDistanceTableSize = 402;
        constexpr int32 kLengthTableSize   = 1 << kLengthBits;

        constexpr int32 kLongestMatch      = 258;
        constexpr int32 kCopyWidth         = 32;
        constexpr int32 kLiteralsPerRefill = 3;
        constexpr int64 kOutputMargin      = kLiteralsPerRefill + kLongestMatch + kCopyWidth;
        constexpr int64 kInputMargin       = 2 * sizeof(uint64);

        // An entry holds the bits it consumes in its low byte, the length of its code above that, and its value from bit 16 up.
        constexpr uint32 kCodeLengthShift  = 8;
        constexpr uint32 kCodeLengthMask   = 15;
        constexpr uint32 kInvalid          = 1u << 13;
        constexpr uint32 kSubtable         = 1u << 14;
        constexpr uint32 kSpecial          = 1u << 15;
        constexpr uint32 kValueShift       = 16;
        constexpr uint32 kLiteral          = 1u << 31;

        struct FSymbolEntries
        {
            uint32 Literal[kLiteralSymbols]   = {};
            uint32 Distance[kDistanceSymbols] = {};
            uint32 Length[kLengthSymbols]     = {};

            constexpr FSymbolEntries()
            {
                for (uint32 Symbol = 0; Symbol < 256; ++Symbol)
                {
                    Literal[Symbol] = kLiteral | Symbol << kValueShift;
                }
                Literal[256] = kSpecial;
                uint32 Base = 3;
                for (uint32 Symbol = 257; Symbol < 285; ++Symbol)
                {
                    const uint32 Extra = Symbol < 265 ? 0 : (Symbol - 261) / 4;
                    Literal[Symbol] = Base << kValueShift | Extra;
                    Base += 1u << Extra;
                }
                Literal[285] = static_cast<uint32>(kLongestMatch) << kValueShift;
                Literal[286] = Literal[287] = kSpecial | kInvalid;

                Base = 1;
                for (uint32 Symbol = 0; Symbol < 30; ++Symbol)
                {
                    const uint32 Extra = Symbol < 4 ? 0 : Symbol / 2 - 1;
                    Distance[Symbol] = Base << kValueShift | Extra;
                    Base += 1u << Extra;
                }
                Distance[30] = Distance[31] = kSpecial | kInvalid;

                for (uint32 Symbol = 0; Symbol < static_cast<uint32>(kLengthSymbols); ++Symbol)
                {
                    Length[Symbol] = Symbol << kValueShift;
                }
            }
        };
        constexpr FSymbolEntries kSymbols;

        uint32 ReverseBits(uint32 Code, int32 Length)
        {
            uint32 Reversed = 0;
            for (int32 Bit = 0; Bit < Length; ++Bit, Code >>= 1)
            {
                Reversed = Reversed << 1 | (Code & 1);
            }
            return Reversed;
        }

        // Fails for a code that is over-subscribed, or that leaves gaps without being a single one-bit code.
        bool BuildTable(const uint8* Lengths, int32 SymbolCount, const uint32* Entries, int32 TableBits, uint32* Table)
        {
            int32 Counts[kMaxCodeLength + 1] = {};
            for (int32 Symbol = 0; Symbol < SymbolCount; ++Symbol)
            {
                ++Counts[Lengths[Symbol]];
            }
            const int32 Used = SymbolCount - Counts[0];
            Counts[0] = 0;

            int32  Space = 1;
            uint32 NextCode[kMaxCodeLength + 1] = {};
            int32  NextSlot[kMaxCodeLength + 1] = {};
            int32  Longest = 0;
            for (int32 Length = 1; Length <= kMaxCodeLength; ++Length)
            {
                Space = Space * 2 - Counts[Length];
                if (Space < 0)
                {
                    return false;
                }
                NextCode[Length] = (NextCode[Length - 1] + static_cast<uint32>(Counts[Length - 1])) << 1;
                NextSlot[Length] = NextSlot[Length - 1] + Counts[Length - 1];
                Longest = Counts[Length] > 0 ? Length : Longest;
            }
            if (Space > 0 && (Used > 1 || Longest > 1))
            {
                return false;
            }

            uint16 Sorted[kLiteralSymbols];
            for (int32 Symbol = 0; Symbol < SymbolCount; ++Symbol)
            {
                if (Lengths[Symbol] != 0)
                {
                    Sorted[NextSlot[Lengths[Symbol]]++] = static_cast<uint16>(Symbol);
                }
            }

            const uint32 TableSize = 1u << TableBits;
            if (Space > 0)
            {
                for (uint32 i = 0; i < TableSize; ++i)
                {
                    Table[i] = kSpecial | kInvalid;
                }
            }

            uint32 SubtableEnd    = TableSize;
            uint32 SubtableStart  = 0;
            int32  SubtableBits   = 0;
            uint32 SubtablePrefix = ~0u;
            for (int32 i = 0; i < Used; ++i)
            {
                const int32  Symbol   = Sorted[i];
                const int32  Length   = Lengths[Symbol];
                const uint32 Reversed = ReverseBits(NextCode[Length]++, Length);
                if (Length <= TableBits)
                {
                    const uint32 Entry = Entries[Symbol] + (static_cast<uint32>(Length) | static_cast<uint32>(Length) << kCodeLengthShift);
                    for (uint32 Slot = Reversed; Slot < TableSize; Slot += 1u << Length)
                    {
                        Table[Slot] = Entry;
                    }
                    --Counts[Length];
                    continue;
                }

                const uint32 Prefix = Reversed & (TableSize - 1);
                if (Prefix != SubtablePrefix)
                {
                    SubtablePrefix = Prefix;
                    SubtableStart  = SubtableEnd;
                    SubtableBits   = Length - TableBits;
                    for (int32 Left = 1 << SubtableBits; SubtableBits + TableBits < Longest; ++SubtableBits, Left <<= 1)
                    {
                        Left -= Counts[SubtableBits + TableBits];
                        if (Left <= 0)
                        {
                            break;
                        }
                    }
                    SubtableEnd += 1u << SubtableBits;
                    Table[Prefix] = SubtableStart << kValueShift | kSpecial | kSubtable | static_cast<uint32>(SubtableBits) << kCodeLengthShift | static_cast<uint32>(TableBits);
                }
                const uint32 Rest  = static_cast<uint32>(Length - TableBits);
                const uint32 Entry = Entries[Symbol] + (Rest | Rest << kCodeLengthShift);
                for (uint32 Slot = Reversed >> TableBits; Slot < 1u << SubtableBits; Slot += 1u << Rest)
                {
                    Table[SubtableStart + Slot] = Entry;
                }
                --Counts[Length];
            }
            return true;
        }

        uint64 LoadWord(const uint8* Bytes)
        {
            uint64 Word;
            Memory::Memcpy(&Word, Bytes, sizeof(Word));
            return Word;
        }

        FORCEINLINE uint32 EntryBits(uint32 Entry)   { return Entry & 0xFF; }
        FORCEINLINE uint32 EntryValue(uint32 Entry)  { return Entry >> kValueShift; }
        FORCEINLINE uint32 EntryLength(uint32 Entry) { return Entry >> kCodeLengthShift & kCodeLengthMask; }

        // The value of a length or distance entry with the extra bits that follow its code.
        FORCEINLINE uint32 WithExtraBits(uint32 Entry, uint64 Bits)
        {
            return EntryValue(Entry) + static_cast<uint32>((Bits & ((1ull << EntryBits(Entry)) - 1)) >> EntryLength(Entry));
        }

        // Shuffles that repeat the first Distance bytes of a vector across all of it, for distances below 16.
        struct FRepeatTable
        {
            alignas(16) uint8 Shuffle[16][16] = {};

            constexpr FRepeatTable()
            {
                for (int32 Distance = 1; Distance < 16; ++Distance)
                {
                    for (int32 i = 0; i < 16; ++i)
                    {
                        Shuffle[Distance][i] = static_cast<uint8>(i % Distance);
                    }
                }
            }
        };
        constexpr FRepeatTable kRepeat;

        // Copies in whole vectors, so it may write up to kCopyWidth bytes past the match.
        FORCEINLINE void CopyMatch(uint8* Out, uint32 Distance, uint32 Length)
        {
            const uint8* Source = Out - Distance;
            uint8* const End    = Out + Length;
            if (Distance >= 32)
            {
                do
                {
                    _mm256_storeu_si256(reinterpret_cast<__m256i*>(Out), _mm256_loadu_si256(reinterpret_cast<const __m256i*>(Source)));
                    Source += 32;
                    Out    += 32;
                }
                while (Out < End);
                return;
            }
            if (Distance >= 16)
            {
                do
                {
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(Out), _mm_loadu_si128(reinterpret_cast<const __m128i*>(Source)));
                    Source += 16;
                    Out    += 16;
                }
                while (Out < End);
                return;
            }
            const __m128i Shuffle = _mm_load_si128(reinterpret_cast<const __m128i*>(kRepeat.Shuffle[Distance]));
            const __m128i Pattern = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(Source)), Shuffle);
            const uint32  Advance = 16 - 16 % Distance;
            do
            {
                _mm_storeu_si128(reinterpret_cast<__m128i*>(Out), Pattern);
                Out += Advance;
            }
            while (Out < End);
        }

        uint32 HorizontalSum(__m256i Value)
        {
            const __m128i Half = _mm_add_epi32(_mm256_castsi256_si128(Value), _mm256_extracti128_si256(Value, 1));
            const __m128i Pair = _mm_add_epi32(Half, _mm_shuffle_epi32(Half, _MM_SHUFFLE(1, 0, 3, 2)));
            return static_cast<uint32>(_mm_cvtsi128_si32(_mm_add_epi32(Pair, _mm_shuffle_epi32(Pair, _MM_SHUFFLE(2, 3, 0, 1)))));
        }

        uint32 Adler32(TSpan64<const uint8> Data)
        {
            constexpr uint32 kPrime = 65521;
            // The most 32-byte steps before the second sum could overflow 32 bits.
            constexpr int64  kStepsPerReduce = 173;

            const uint8* Bytes = Data.GetData();
            int64  Left = Data.Num();
            uint32 A    = 1;
            uint32 B    = 0;

            const __m256i Weights = _mm256_setr_epi8(32, 31, 30, 29, 28, 27, 26, 25, 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1);
            const __m256i Ones    = _mm256_set1_epi16(1);
            const __m256i Zero    = _mm256_setzero_si256();
            while (Left >= 32)
            {
                const int64 Steps = Left / 32 < kStepsPerReduce ? Left / 32 : kStepsPerReduce;
                __m256i SumA   = Zero;
                __m256i Prefix = Zero;
                __m256i SumB   = Zero;
                for (int64 Step = 0; Step < Steps; ++Step, Bytes += 32)
                {
                    const __m256i Chunk = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(Bytes));
                    Prefix = _mm256_add_epi32(Prefix, SumA);
                    SumA   = _mm256_add_epi32(SumA, _mm256_sad_epu8(Chunk, Zero));
                    SumB   = _mm256_add_epi32(SumB, _mm256_madd_epi16(_mm256_maddubs_epi16(Chunk, Weights), Ones));
                }
                Left -= Steps * 32;
                B = static_cast<uint32>((B + static_cast<uint64>(A) * static_cast<uint64>(Steps) * 32 + static_cast<uint64>(HorizontalSum(Prefix)) * 32 + HorizontalSum(SumB)) % kPrime);
                A = (A + HorizontalSum(SumA)) % kPrime;
            }
            for (; Left > 0; --Left)
            {
                A += *Bytes++;
                B += A;
            }
            return (B % kPrime) << 16 | A % kPrime;
        }

        class FInflater
        {
        public:

            FInflater(const uint8* Begin, const uint8* End, TSpan64<uint8> InOut)
                : In(Begin)
                , InEnd(End)
                , Out(InOut.GetData())
                , OutBegin(InOut.GetData())
                , OutEnd(InOut.GetData() + InOut.Num())
            {
            }

            // Runs every block, leaving the input at the first whole byte after the last one.
            bool Run()
            {
                for (bool bLast = false; !bLast;)
                {
                    uint32 Header = 0;
                    if (!Take(3, Header))
                    {
                        return false;
                    }
                    bLast = (Header & 1) != 0;
                    switch (Header >> 1)
                    {
                    case 0:
                        if (!CopyStored())
                        {
                            return false;
                        }
                        break;
                    case 1:
                        if (!BuildFixedTables() || !DecodeBlock())
                        {
                            return false;
                        }
                        break;
                    case 2:
                        if (!ReadTables() || !DecodeBlock())
                        {
                            return false;
                        }
                        break;
                    default:
                        return false;
                    }
                }
                DropToByte();
                return Out == OutEnd;
            }

            NODISCARD const uint8* InputPosition() const { return In; }

        private:

            void Refill()
            {
                if (InEnd - In >= static_cast<int64>(sizeof(uint64)))
                {
                    Bits |= LoadWord(In) << Count;
                    In    += (63 - Count) >> 3;
                    Count |= 56;
                    return;
                }
                while (Count <= 56 && In < InEnd)
                {
                    Bits |= static_cast<uint64>(*In++) << Count;
                    Count += 8;
                }
            }

            bool Consume(uint32 Amount)
            {
                if (Amount > Count)
                {
                    return false;
                }
                Bits  >>= Amount;
                Count -= Amount;
                return true;
            }

            bool Take(uint32 Amount, uint32& OutValue)
            {
                Refill();
                OutValue = static_cast<uint32>(Bits & ((1ull << Amount) - 1));
                return Consume(Amount);
            }

            // Hands whole unread bytes back to the input and forgets the rest of the current one.
            void DropToByte()
            {
                In   -= Count >> 3;
                Bits  = 0;
                Count = 0;
            }

            bool CopyStored()
            {
                DropToByte();
                if (InEnd - In < 4)
                {
                    return false;
                }
                const uint32 Size       = In[0] | static_cast<uint32>(In[1]) << 8;
                const uint32 Complement = In[2] | static_cast<uint32>(In[3]) << 8;
                In += 4;
                if (Size != (~Complement & 0xFFFF) || InEnd - In < static_cast<int64>(Size) || OutEnd - Out < static_cast<int64>(Size))
                {
                    return false;
                }
                Memory::Memcpy(Out, In, Size);
                In  += Size;
                Out += Size;
                return true;
            }

            bool BuildFixedTables()
            {
                uint8 Lengths[kLiteralSymbols];
                for (int32 Symbol = 0; Symbol < kLiteralSymbols; ++Symbol)
                {
                    Lengths[Symbol] = Symbol < 144 ? 8 : Symbol < 256 ? 9 : Symbol < 280 ? 7 : 8;
                }
                uint8 DistanceLengths[kDistanceSymbols];
                for (uint8& Length : DistanceLengths)
                {
                    Length = 5;
                }
                return BuildTable(Lengths, kLiteralSymbols, kSymbols.Literal, kLiteralBits, Literals)
                    && BuildTable(DistanceLengths, kDistanceSymbols, kSymbols.Distance, kDistanceBits, Distances);
            }

            bool ReadTables()
            {
                static constexpr uint8 kLengthOrder[kLengthSymbols] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

                uint32 Header = 0;
                if (!Take(14, Header))
                {
                    return false;
                }
                const int32 LiteralCount  = static_cast<int32>(Header & 31) + 257;
                const int32 DistanceCount = static_cast<int32>(Header >> 5 & 31) + 1;
                const int32 LengthCount   = static_cast<int32>(Header >> 10) + 4;
                if (LiteralCount > 286 || DistanceCount > 30)
                {
                    return false;
                }

                uint8 CodeLengths[kLengthSymbols] = {};
                for (int32 i = 0; i < LengthCount; ++i)
                {
                    uint32 Length = 0;
                    if (!Take(3, Length))
                    {
                        return false;
                    }
                    CodeLengths[kLengthOrder[i]] = static_cast<uint8>(Length);
                }
                uint32 LengthTable[kLengthTableSize];
                if (!BuildTable(CodeLengths, kLengthSymbols, kSymbols.Length, kLengthBits, LengthTable))
                {
                    return false;
                }

                uint8 Lengths[kLiteralSymbols + kDistanceSymbols] = {};
                const int32 Total = LiteralCount + DistanceCount;
                for (int32 i = 0; i < Total;)
                {
                    Refill();
                    const uint32 Entry = LengthTable[Bits & (kLengthTableSize - 1)];
                    if ((Entry & kSpecial) != 0 || !Consume(EntryBits(Entry)))
                    {
                        return false;
                    }
                    const uint32 Symbol = EntryValue(Entry);
                    if (Symbol < 16)
                    {
                        Lengths[i++] = static_cast<uint8>(Symbol);
                        continue;
                    }
                    if (Symbol == 16 && i == 0)
                    {
                        return false;
                    }
                    const uint32 ExtraBits = Symbol == 16 ? 2 : Symbol == 17 ? 3 : 7;
                    uint32 Repeat = 0;
                    if (!Take(ExtraBits, Repeat))
                    {
                        return false;
                    }
                    Repeat += Symbol == 18 ? 11 : 3;
                    if (i + static_cast<int32>(Repeat) > Total)
                    {
                        return false;
                    }
                    const uint8 Value = Symbol == 16 ? Lengths[i - 1] : 0;
                    while (Repeat-- > 0)
                    {
                        Lengths[i++] = Value;
                    }
                }
                return Lengths[256] != 0
                    && BuildTable(Lengths, LiteralCount, kSymbols.Literal, kLiteralBits, Literals)
                    && BuildTable(Lengths + LiteralCount, DistanceCount, kSymbols.Distance, kDistanceBits, Distances);
            }

            // Decodes with unchecked reads and vector copies while both ends are far away, then hands the rest to DecodeTail.
            bool DecodeBlock()
            {
                constexpr uint64 kLiteralMask  = (1ull << kLiteralBits) - 1;
                constexpr uint64 kDistanceMask = (1ull << kDistanceBits) - 1;

                if (InEnd - In > kInputMargin && OutEnd - Out > kOutputMargin)
                {
                    const uint8* const InFastEnd  = InEnd - kInputMargin;
                    uint8* const       OutFastEnd = OutEnd - kOutputMargin;

                    const uint8* Source = In;
                    uint8*       Target = Out;
                    uint64       Word   = Bits;
                    uint32       Held   = Count;

                    const auto RefillFast = [&]
                    {
                        Word   |= LoadWord(Source) << Held;
                        Source += (63 - Held) >> 3;
                        Held   |= 56;
                    };
                    const auto Skip = [&](uint32 Entry)
                    {
                        Word >>= EntryBits(Entry);
                        Held -= EntryBits(Entry);
                    };
                    const auto Store = [&]
                    {
                        In    = Source;
                        Out   = Target;
                        Bits  = Word;
                        Count = Held;
                    };

                    while (Source < InFastEnd && Target < OutFastEnd)
                    {
                        RefillFast();
                        uint32 Entry = Literals[Word & kLiteralMask];
                        if ((Entry & kLiteral) != 0)
                        {
                            *Target++ = static_cast<uint8>(EntryValue(Entry));
                            Skip(Entry);
                            Entry = Literals[Word & kLiteralMask];
                            if ((Entry & kLiteral) != 0)
                            {
                                *Target++ = static_cast<uint8>(EntryValue(Entry));
                                Skip(Entry);
                                Entry = Literals[Word & kLiteralMask];
                                if ((Entry & kLiteral) != 0)
                                {
                                    *Target++ = static_cast<uint8>(EntryValue(Entry));
                                    Skip(Entry);
                                    continue;
                                }
                            }
                        }
                        if ((Entry & kSpecial) != 0)
                        {
                            if ((Entry & kSubtable) != 0)
                            {
                                Skip(Entry);
                                Entry = Literals[EntryValue(Entry) + (Word & ((1ull << EntryLength(Entry)) - 1))];
                                if ((Entry & kLiteral) != 0)
                                {
                                    *Target++ = static_cast<uint8>(EntryValue(Entry));
                                    Skip(Entry);
                                    continue;
                                }
                            }
                            if ((Entry & kSpecial) != 0)
                            {
                                Skip(Entry);
                                Store();
                                return (Entry & kInvalid) == 0;
                            }
                        }
                        const uint32 Length = WithExtraBits(Entry, Word);
                        Skip(Entry);

                        RefillFast();
                        Entry = Distances[Word & kDistanceMask];
                        if ((Entry & kSpecial) != 0)
                        {
                            if ((Entry & kSubtable) == 0)
                            {
                                return false;
                            }
                            Skip(Entry);
                            Entry = Distances[EntryValue(Entry) + (Word & ((1ull << EntryLength(Entry)) - 1))];
                            if ((Entry & kSpecial) != 0)
                            {
                                return false;
                            }
                        }
                        const uint32 Distance = WithExtraBits(Entry, Word);
                        Skip(Entry);
                        if (static_cast<int64>(Distance) > Target - OutBegin)
                        {
                            return false;
                        }
                        CopyMatch(Target, Distance, Length);
                        Target += Length;
                    }
                    Store();
                }
                return DecodeTail();
            }

            bool DecodeSymbol(const uint32* Table, int32 TableBits, uint32& OutEntry, uint32& OutValue)
            {
                Refill();
                uint32 Entry = Table[Bits & ((1ull << TableBits) - 1)];
                if ((Entry & kSubtable) != 0)
                {
                    if (!Consume(EntryBits(Entry)))
                    {
                        return false;
                    }
                    Entry = Table[EntryValue(Entry) + (Bits & ((1ull << EntryLength(Entry)) - 1))];
                }
                OutEntry = Entry;
                OutValue = (Entry & (kLiteral | kSpecial)) != 0 ? EntryValue(Entry) & 0xFF : WithExtraBits(Entry, Bits);
                return (Entry & kInvalid) == 0 && Consume(EntryBits(Entry));
            }

            bool DecodeTail()
            {
                while (true)
                {
                    uint32 Entry = 0;
                    uint32 Value = 0;
                    if (!DecodeSymbol(Literals, kLiteralBits, Entry, Value))
                    {
                        return false;
                    }
                    if ((Entry & kLiteral) != 0)
                    {
                        if (Out == OutEnd)
                        {
                            return false;
                        }
                        *Out++ = static_cast<uint8>(Value);
                        continue;
                    }
                    if ((Entry & kSpecial) != 0)
                    {
                        return true;
                    }
                    uint32 Distance = 0;
                    if (!DecodeSymbol(Distances, kDistanceBits, Entry, Distance)
                        || static_cast<int64>(Distance) > Out - OutBegin
                        || static_cast<int64>(Value) > OutEnd - Out)
                    {
                        return false;
                    }
                    for (; Value > 0; --Value, ++Out)
                    {
                        *Out = *(Out - Distance);
                    }
                }
            }

            const uint8* In;
            const uint8* InEnd;
            uint8*       Out;
            uint8*       OutBegin;
            uint8*       OutEnd;
            uint64       Bits  = 0;
            uint32       Count = 0;
            uint32       Literals[kLiteralTableSize];
            uint32       Distances[kDistanceTableSize];
        };
    }

    bool InflateZlib(TSpan64<const uint8> Source, TSpan64<uint8> Out)
    {
        constexpr int64 kHeaderSize   = 2;
        constexpr int64 kChecksumSize = 4;
        if (Source.Num() < kHeaderSize + kChecksumSize)
        {
            return false;
        }
        const uint8* Begin = Source.GetData();
        const uint8* End   = Begin + Source.Num();
        const uint32 Method = Begin[0];
        const uint32 Flags  = Begin[1];
        const bool bDeflate    = (Method & 15) == 8 && Method >> 4 <= 7;
        const bool bDictionary = (Flags & 32) != 0;
        if (!bDeflate || bDictionary || (Method << 8 | Flags) % 31 != 0)
        {
            return false;
        }

        FInflater Inflater(Begin + kHeaderSize, End, Out);
        if (!Inflater.Run())
        {
            return false;
        }
        const uint8* Checksum = Inflater.InputPosition();
        if (End - Checksum < kChecksumSize)
        {
            return false;
        }
        const uint32 Expected = static_cast<uint32>(Checksum[0]) << 24 | static_cast<uint32>(Checksum[1]) << 16 | static_cast<uint32>(Checksum[2]) << 8 | Checksum[3];
        return Adler32(TSpan64<const uint8>(Out.GetData(), Out.Num())) == Expected;
    }
}
