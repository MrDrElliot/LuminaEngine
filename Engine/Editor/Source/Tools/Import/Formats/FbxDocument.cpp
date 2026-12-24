#include "EditorPCH.h"
#include "FbxDocument.h"

#include <charconv>
#include <cmath>
#include <immintrin.h>

#include "Base64.h"
#include "Core/Compression/Inflate.h"
#include "Memory/Memcpy.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina::Import
{
    namespace
    {
        constexpr FStringView kNotFbx    = "it is not an FBX file.";
        constexpr FStringView kDamaged   = "its data is damaged.";
        constexpr FStringView kCutShort  = "it ends before its data does.";
        constexpr FStringView kBigEndian = "it was saved by a big-endian machine, which is not supported.";
        constexpr FStringView kTooDeep   = "its data is nested too deeply.";

        constexpr int32       kDeepestNode      = 64;

        constexpr FStringView kBinaryMagic      = FStringView("Kaydara FBX Binary  \0\x1a", 22);
        constexpr int64       kBinaryHeaderSize = 27;
        constexpr int32       kWideRecords      = 7500;
        constexpr int64       kArrayHeaderSize  = 12;
        constexpr uint32      kRawArray         = 0;
        constexpr uint32      kZlibArray        = 1;
        // The most deflate can shrink anything, which bounds what a damaged count may ask for.
        constexpr int64       kDeflateLimit     = 1032;

        template <typename T>
        T Load(const char* Bytes)
        {
            T Value;
            Memory::Memcpy(&Value, Bytes, sizeof(T));
            return Value;
        }

        int64 ToInteger(double Value)
        {
            constexpr double kLimit = 9223372036854775808.0;
            return Value >= -kLimit && Value < kLimit ? static_cast<int64>(Value) : Value >= kLimit ? TNumericLimits<int64>::Max() : TNumericLimits<int64>::Lowest();
        }

        template <typename T, typename TSource>
        T ConvertNumber(TSource Value)
        {
            if constexpr (std::is_integral_v<T> && std::is_floating_point_v<TSource>)
            {
                return static_cast<T>(ToInteger(Value));
            }
            else
            {
                return static_cast<T>(Value);
            }
        }

        bool IsDigit(char C)  { return C >= '0' && C <= '9'; }
        bool IsLetter(char C) { return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z'); }
        bool IsWordStart(char C) { return IsLetter(C) || C == '_'; }
        bool IsWordPart(char C)  { return IsWordStart(C) || IsDigit(C) || C == '-' || C == '(' || C == ')'; }
        bool IsNumberStart(char C) { return IsDigit(C) || C == '-' || C == '+' || C == '.'; }

        struct FNumber
        {
            double Real     = 0.0;
            int64  Integer  = 0;
            bool   bInteger = false;

            template <typename T>
            T As() const { return bInteger ? ConvertNumber<T>(Integer) : ConvertNumber<T>(Real); }
        };

        // Words such as inf and nan, and the older 1.#INF and 1.#QNAN.
        double NotFinite(FStringView Word, bool bNegative)
        {
            const FStringView Kind = Word.StartsWith("1.#") ? Word.Mid(3) : Word;
            const double Value = Kind.StartsWith("inf") || Kind.StartsWith("Inf") || Kind.StartsWith("INF") ? static_cast<double>(INFINITY) : static_cast<double>(NAN);
            return bNegative ? -Value : Value;
        }

        FNumber ReadNumber(const char*& At, const char* End)
        {
            constexpr double kPowersOfTen[] = { 1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22 };
            constexpr int32  kLargestPower  = 22;
            constexpr uint64 kExactMantissa = 1ull << 53;
            constexpr int32  kMostDigits    = 18;
            constexpr int32  kFarExponent   = 9999;

            const bool bNegative = *At == '-';
            At += bNegative || *At == '+' ? 1 : 0;
            const char* const Begin = At;

            uint64 Mantissa = 0;
            int32  Digits   = 0;
            int32  Exponent = 0;
            bool   bExact   = true;
            const auto TakeDigits = [&](int32 PerDigit)
            {
                for (; At < End && IsDigit(*At); ++At)
                {
                    if (Digits < kMostDigits)
                    {
                        Mantissa  = Mantissa * 10 + static_cast<uint64>(*At - '0');
                        Digits   += Mantissa != 0 ? 1 : 0;
                        Exponent += PerDigit;
                        continue;
                    }
                    bExact = false;
                }
            };

            TakeDigits(0);
            FNumber Number;
            Number.bInteger = true;
            if (At < End && *At == '.')
            {
                Number.bInteger = false;
                ++At;
                TakeDigits(-1);
            }
            if (At < End && (*At == 'e' || *At == 'E'))
            {
                Number.bInteger = false;
                ++At;
                const bool bDown = At < End && *At == '-';
                At += At < End && (*At == '-' || *At == '+') ? 1 : 0;
                int32 Written = 0;
                for (; At < End && IsDigit(*At); ++At)
                {
                    Written = Written < kFarExponent ? Written * 10 + (*At - '0') : Written;
                }
                Exponent += bDown ? -Written : Written;
            }
            if (At < End && (*At == '#' || IsLetter(*At)))
            {
                while (At < End && (*At == '#' || *At == '(' || *At == ')' || IsLetter(*At) || IsDigit(*At)))
                {
                    ++At;
                }
                Number.bInteger = false;
                Number.Real     = NotFinite(FStringView(Begin, static_cast<int32>(At - Begin)), bNegative);
                return Number;
            }

            if (Number.bInteger && bExact && (Mantissa != 0 || !bNegative))
            {
                Number.Integer = bNegative ? -static_cast<int64>(Mantissa) : static_cast<int64>(Mantissa);
                return Number;
            }
            Number.bInteger = false;
            if (bExact && Mantissa <= kExactMantissa && Exponent >= -kLargestPower && Exponent <= kLargestPower)
            {
                Number.Real = Exponent < 0 ? static_cast<double>(Mantissa) / kPowersOfTen[-Exponent] : static_cast<double>(Mantissa) * kPowersOfTen[Exponent];
            }
            else
            {
                const std::from_chars_result Result = std::from_chars(Begin, At, Number.Real);
                if (Result.ec == std::errc::result_out_of_range)
                {
                    Number.Real = Exponent < 0 ? 0.0 : static_cast<double>(INFINITY);
                }
            }
            Number.Real = bNegative ? -Number.Real : Number.Real;
            return Number;
        }

        // A bare word stands for its first letter, as in the key lists of old files, unless it spells a number.
        FNumber WordAsNumber(FStringView Word)
        {
            FNumber Number;
            Number.bInteger = !(Word == "inf" || Word == "nan" || Word == "Inf" || Word == "NaN" || Word == "INF" || Word == "NAN" || Word.StartsWith("nan("));
            Number.Integer  = Word[0];
            Number.Real     = Number.bInteger ? 0.0 : NotFinite(Word, false);
            return Number;
        }

        const char* FindByte(const char* At, const char* End, char Wanted)
        {
            const __m256i Pattern = _mm256_set1_epi8(Wanted);
            for (; End - At >= 32; At += 32)
            {
                const uint32 Matches = static_cast<uint32>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(At)), Pattern)));
                if (Matches != 0)
                {
                    return At + _tzcnt_u32(Matches);
                }
            }
            while (At < End && *At != Wanted)
            {
                ++At;
            }
            return At;
        }

        template <typename T>
        void ReadWrittenArray(FStringView Text, TVector<T>& Out)
        {
            const char*       At  = Text.GetData();
            const char* const End = At + Text.Len();
            while (At < End)
            {
                const char C = *At;
                if (IsNumberStart(C))
                {
                    Out.Add(ReadNumber(At, End).As<T>());
                }
                else if (IsWordStart(C))
                {
                    const char* Begin = At;
                    while (At < End && IsWordPart(*At))
                    {
                        ++At;
                    }
                    Out.Add(WordAsNumber(FStringView(Begin, static_cast<int32>(At - Begin))).As<T>());
                }
                else if (C == '"')
                {
                    At = FindByte(At + 1, End, '"') + 1;
                }
                else if (C == ';')
                {
                    At = FindByte(At, End, '\n');
                }
                else
                {
                    ++At;
                }
            }
        }

        // Calls Visit with a value of the type an array element is stored as, and returns false for a type the format does not have.
        template <typename TVisitor>
        bool WithElementType(char Element, TVisitor&& Visit)
        {
            switch (Element)
            {
            case 'b':
            case 'c': return Visit(uint8());
            case 'i': return Visit(int32());
            case 'l': return Visit(int64());
            case 'f': return Visit(float());
            case 'd': return Visit(double());
            default:  return false;
            }
        }

        int64 ElementSize(char Element)
        {
            int64 Size = 0;
            WithElementType(Element, [&]<typename T>(T) { Size = sizeof(T); return true; });
            return Size;
        }

        bool DecodeArray(const char* Header, void* Out, int64 Size)
        {
            const uint32 Encoding = Load<uint32>(Header + 4);
            const int64  Encoded  = Load<uint32>(Header + 8);
            const char*  Payload  = Header + kArrayHeaderSize;
            if (Encoding == kZlibArray)
            {
                return Compression::InflateZlib(TSpan64<const uint8>(reinterpret_cast<const uint8*>(Payload), Encoded), TSpan64<uint8>(static_cast<uint8*>(Out), Size));
            }
            Memory::Memcpy(Out, Payload, static_cast<size_t>(Size));
            return true;
        }

        template <typename T>
        bool ReadStoredArray(const FFbxDocument::FValue& Value, TVector<T>& Out)
        {
            return WithElementType(Value.Element, [&]<typename TElement>(TElement)
            {
                const int32 Count = static_cast<int32>(Value.Size);
                const int64 Size  = static_cast<int64>(Count) * static_cast<int64>(sizeof(TElement));
                Out.AddUninitialized(Count);
                if constexpr (std::is_same_v<T, TElement>)
                {
                    return DecodeArray(Value.Bytes, Out.GetData(), Size);
                }
                else
                {
                    TVector<TElement> Stored;
                    Stored.AddUninitialized(Count);
                    if (!DecodeArray(Value.Bytes, Stored.GetData(), Size))
                    {
                        return false;
                    }
                    const TElement* Source = Stored.GetData();
                    T*              Target = Out.GetData();
                    for (int32 i = 0; i < Count; ++i)
                    {
                        Target[i] = ConvertNumber<T>(Source[i]);
                    }
                    return true;
                }
            });
        }
    }

    class FFbxDocument::FBinaryParser
    {
    public:

        FBinaryParser(FFbxDocument& InDocument, FString& InReason)
            : Document(InDocument)
            , Reason(InReason)
            , Begin(reinterpret_cast<const char*>(InDocument.File.GetData()))
            , Size(InDocument.File.Num())
        {
        }

        bool Run()
        {
            if (Size < kBinaryHeaderSize)
            {
                return Fail(kCutShort);
            }
            constexpr int64 kEndianness = 22;
            if (Begin[kEndianness] != 0)
            {
                return Fail(kBigEndian);
            }
            Document.FileVersion = static_cast<int32>(Load<uint32>(Begin + kEndianness + 1));
            bWide      = Document.FileVersion >= kWideRecords;
            RecordSize = (bWide ? 3 * sizeof(uint64) : 3 * sizeof(uint32)) + 1;

            constexpr int64 kWorthSharing = 1024 * 1024;
            TVector<FPiece> Pieces;
            if (Size < kWorthSharing)
            {
                Pieces.Add({ kBinaryHeaderSize, Size, 0 });
            }
            else if (const FStringView Why = FindPieces(Pieces); !Why.IsEmpty())
            {
                return Fail(Why);
            }

            Jobs::ParallelFor(static_cast<uint32>(Pieces.Num()), [&](uint32 i) { Pieces[i].Why = ReadPiece(Pieces[i]); }, 1);
            for (const FPiece& Piece : Pieces)
            {
                if (!Piece.Why.IsEmpty())
                {
                    return Fail(Piece.Why);
                }
            }
            Join(Pieces);
            return true;
        }

    private:

        // Brothers in the file with everything below them, which any thread can read without the rest.
        struct FPiece
        {
            int64           At;
            int64           End;
            // How deep the brothers are, zero for those the whole file is made of.
            int32           Depth;
            // The piece that holds the parent of the brothers as its last node, or kIndexNone below the root.
            int32           Parent = Constants::kIndexNone;
            TVector<FNode>  Nodes;
            TVector<FValue> Values;
            FStringView     Why;
        };

        struct FRecord
        {
            const char* Name;
            int32       NameLength;
            int32       ValueCount;
            int64       Values;
            int64       Children;
            int64       End;
            // Marks the end of a list, and has nothing else.
            bool        bEmpty;
        };

        bool Fail(FStringView Why)
        {
            Reason = Why;
            return false;
        }

        // Returns what is wrong with it, or nothing.
        FStringView ReadRecord(int64 At, int64 Limit, FRecord& Out) const
        {
            if (Limit - At < RecordSize)
            {
                return kCutShort;
            }
            const char* Record = Begin + At;
            const uint64 End        = bWide ? Load<uint64>(Record) : Load<uint32>(Record);
            const uint64 ValueCount = bWide ? Load<uint64>(Record + 8) : Load<uint32>(Record + 4);
            const uint64 ValueBytes = bWide ? Load<uint64>(Record + 16) : Load<uint32>(Record + 8);
            const int64  NameLength = static_cast<uint8>(Record[RecordSize - 1]);
            Out.bEmpty = End == 0 && NameLength == 0;
            if (Out.bEmpty)
            {
                return {};
            }
            Out.Values = At + RecordSize + NameLength;
            if (End > static_cast<uint64>(Limit) || static_cast<int64>(End) < Out.Values || ValueBytes > End - static_cast<uint64>(Out.Values) || ValueCount > ValueBytes)
            {
                return End > static_cast<uint64>(Size) ? kCutShort : kDamaged;
            }
            Out.Name       = Record + RecordSize;
            Out.NameLength = static_cast<int32>(NameLength);
            Out.ValueCount = static_cast<int32>(ValueCount);
            Out.Children   = Out.Values + static_cast<int64>(ValueBytes);
            Out.End        = static_cast<int64>(End);
            return {};
        }

        // Splits what is below each of the outermost nodes, skipping from one brother to the next.
        FStringView FindPieces(TVector<FPiece>& Pieces) const
        {
            constexpr int64 kPieceSize = 256 * 1024;
            FRecord Outer;
            for (int64 At = kBinaryHeaderSize; ; At = Outer.End)
            {
                FStringView Why = ReadRecord(At, Size, Outer);
                if (!Why.IsEmpty() || Outer.bEmpty)
                {
                    return Why;
                }
                const int32 Parent = Pieces.Num();
                Pieces.Add({ At, Outer.Children, 0 });

                int64 First = Outer.Children;
                for (int64 Child = First; Child < Outer.End; )
                {
                    FRecord Inner;
                    Why = ReadRecord(Child, Outer.End, Inner);
                    if (!Why.IsEmpty())
                    {
                        return Why;
                    }
                    Child = Inner.bEmpty ? Outer.End : Inner.End;
                    if (Child - First >= kPieceSize || Child == Outer.End)
                    {
                        Pieces.Add({ First, Child, 1, Parent });
                        First = Child;
                    }
                }
            }
        }

        FStringView ReadPiece(FPiece& Piece) const
        {
            struct FOpen
            {
                int32 Node;
                int64 End;
            };
            FOpen Open[kDeepestNode];
            int32 Depth = Piece.Depth;
            Open[Depth] = { Constants::kIndexNone, Piece.End };

            int64 At = Piece.At;
            while (true)
            {
                const int64 Limit = Open[Depth].End;
                FRecord Record = {};
                // Only the list the whole file is has to end with an empty record.
                Record.bEmpty = At == Limit && (Depth > 0 || Limit < Size);
                if (!Record.bEmpty)
                {
                    if (const FStringView Why = ReadRecord(At, Depth > 0 ? Limit : Size, Record); !Why.IsEmpty())
                    {
                        return Why;
                    }
                }
                if (Record.bEmpty)
                {
                    if (Depth == Piece.Depth)
                    {
                        return {};
                    }
                    Piece.Nodes[Open[Depth].Node].End = Piece.Nodes.Num();
                    At = Open[Depth--].End;
                    continue;
                }

                const int32 Node = Piece.Nodes.Num();
                Piece.Nodes.Add({ Record.Name, Record.NameLength, Piece.Values.Num(), Record.ValueCount, Node + 1 });
                if (!ReadValues(Record.Values, Record.Children, Record.ValueCount, Piece.Values))
                {
                    return kDamaged;
                }
                At = Record.Children;
                if (At < Record.End && At != Piece.End)
                {
                    if (++Depth == kDeepestNode)
                    {
                        return kTooDeep;
                    }
                    Open[Depth] = { Node, Record.End };
                }
            }
        }

        void Join(TVector<FPiece>& Pieces)
        {
            struct FPlace
            {
                int32 Node;
                int32 Value;
            };
            TVector<FPlace> Places(Pieces.Num());
            FPlace Next = { 1, 0 };
            for (int32 i = 0; i < Pieces.Num(); ++i)
            {
                Places[i] = Next;
                Next = { Next.Node + Pieces[i].Nodes.Num(), Next.Value + Pieces[i].Values.Num() };
            }

            Document.Nodes.SetNumUninitialized(Next.Node);
            Document.ValueList.SetNumUninitialized(Next.Value);
            Document.Nodes[kRoot] = { nullptr, 0, 0, 0, Next.Node };
            Jobs::ParallelFor(static_cast<uint32>(Pieces.Num()), [&](uint32 i)
            {
                FNode* Out = Document.Nodes.GetData() + Places[i].Node;
                for (const FNode& Node : Pieces[i].Nodes)
                {
                    *Out++ = { Node.Name, Node.NameLength, Node.FirstValue + Places[i].Value, Node.ValueCount, Node.End + Places[i].Node };
                }
                Memory::Memcpy(Document.ValueList.GetData() + Places[i].Value, Pieces[i].Values.GetData(), sizeof(FValue) * static_cast<size_t>(Pieces[i].Values.Num()));
            }, 1);

            for (int32 i = 0; i < Pieces.Num(); ++i)
            {
                if (const int32 Parent = Pieces[i].Parent; Parent != Constants::kIndexNone)
                {
                    Document.Nodes[Places[Parent].Node].End = Places[i].Node + Pieces[i].Nodes.Num();
                }
            }
        }

        bool ReadValues(int64 At, int64 End, int32 Count, TVector<FValue>& Out) const
        {
            for (int32 i = 0; i < Count; ++i)
            {
                if (At >= End)
                {
                    return false;
                }
                const char  Type    = Begin[At++];
                const char* Bytes   = Begin + At;
                const int64 Left    = End - At;
                FValue&     Value   = Out.AddGetRef(FValue{});
                const auto  Integer = [&]<typename T>(T)
                {
                    Value.Integer = Left >= static_cast<int64>(sizeof(T)) ? static_cast<int64>(Load<T>(Bytes)) : 0;
                    At += sizeof(T);
                };
                const auto  Real = [&]<typename T>(T)
                {
                    Value.Kind = EValue::Real;
                    Value.Real = Left >= static_cast<int64>(sizeof(T)) ? static_cast<double>(Load<T>(Bytes)) : 0.0;
                    At += sizeof(T);
                };
                switch (Type)
                {
                case 'B':
                case 'C':
                case 'Z': Integer(int8());  break;
                case 'Y': Integer(int16()); break;
                case 'I': Integer(int32()); break;
                case 'L': Integer(int64()); break;
                case 'F': Real(float());    break;
                case 'D': Real(double());   break;
                case 'S':
                case 'R':
                    if (Left < static_cast<int64>(sizeof(uint32)))
                    {
                        return false;
                    }
                    Value.Kind  = EValue::Text;
                    Value.Size  = Load<uint32>(Bytes);
                    Value.Bytes = Bytes + sizeof(uint32);
                    At += static_cast<int64>(sizeof(uint32)) + Value.Size;
                    break;
                default:
                    if (Left < kArrayHeaderSize || !ReadArrayHeader(Type, Bytes, Left - kArrayHeaderSize, Value))
                    {
                        return false;
                    }
                    At += kArrayHeaderSize + Load<uint32>(Bytes + 8);
                    break;
                }
                if (At > End)
                {
                    return false;
                }
            }
            return true;
        }

        static bool ReadArrayHeader(char Element, const char* Header, int64 Left, FValue& OutValue)
        {
            const int64  Count    = Load<uint32>(Header);
            const uint32 Encoding = Load<uint32>(Header + 4);
            const int64  Encoded  = Load<uint32>(Header + 8);
            const int64  Decoded  = Count * ElementSize(Element);
            const bool   bFits    = Encoding == kRawArray ? Encoded == Decoded : Encoding == kZlibArray && Decoded <= Encoded * kDeflateLimit;
            if (ElementSize(Element) == 0 || Encoded > Left || !bFits || Decoded > TNumericLimits<int32>::Max())
            {
                return false;
            }
            OutValue.Kind    = EValue::Array;
            OutValue.Element = Element;
            OutValue.Bytes   = Header;
            OutValue.Size    = static_cast<uint32>(Count);
            return true;
        }

        FFbxDocument& Document;
        FString&      Reason;
        const char*   Begin;
        int64         Size;
        int64         RecordSize = 0;
        bool          bWide      = false;
    };

    class FFbxDocument::FTextParser
    {
    public:

        FTextParser(FFbxDocument& InDocument, FString& InReason)
            : Document(InDocument)
            , Reason(InReason)
            , At(reinterpret_cast<char*>(InDocument.File.GetData()))
            , End(At + InDocument.File.Num())
        {
        }

        bool Run()
        {
            constexpr FStringView kByteOrderMark = "\xEF\xBB\xBF";
            if (Rest().StartsWith(kByteOrderMark))
            {
                At += kByteOrderMark.Len();
            }
            ReadVersionComment();

            int32 Open[kDeepestNode] = { kRoot };
            int32 Depth = 0;
            while (true)
            {
                SkipSpace();
                if (At == End || *At == '}')
                {
                    if ((At == End) != (Depth == 0))
                    {
                        return Fail(At == End ? kCutShort : kDamaged);
                    }
                    Document.Nodes[Open[Depth]].End = Document.Nodes.Num();
                    if (Depth-- == 0)
                    {
                        break;
                    }
                    ++At;
                    continue;
                }

                FStringView Name;
                if (!ReadName(Name))
                {
                    return Fail(Document.Nodes.Num() == 1 ? kNotFbx : kDamaged);
                }
                const int32 Node = Document.Nodes.Num();
                Document.Nodes.Add({ Name.GetData(), Name.Len(), Document.ValueList.Num(), 0, Node + 1 });
                if (!ReadValues())
                {
                    return Fail(kDamaged);
                }
                Document.Nodes[Node].ValueCount = Document.ValueList.Num() - Document.Nodes[Node].FirstValue;

                SkipSpace();
                if (At < End && *At == '{')
                {
                    ++At;
                    if (++Depth == kDeepestNode)
                    {
                        return Fail(kTooDeep);
                    }
                    Open[Depth] = Node;
                }
            }

            if (Document.FileVersion == 0)
            {
                Document.FileVersion = static_cast<int32>(Document.Integer(Document.Find(Document.Find(kRoot, "FBXHeaderExtension"), "FBXVersion")));
            }
            return true;
        }

    private:

        bool Fail(FStringView Why)
        {
            Reason = Why;
            return false;
        }

        NODISCARD FStringView Rest() const { return FStringView(At, static_cast<int32>(End - At)); }

        // The first line, such as "; FBX 7.4.0 project file".
        void ReadVersionComment()
        {
            constexpr FStringView kPrefix = "; FBX ";
            const FStringView Text = Rest();
            if (!Text.StartsWith(kPrefix) || Text.Len() < kPrefix.Len() + 5)
            {
                return;
            }
            const FStringView Digits = Text.Mid(kPrefix.Len(), 5);
            if (IsDigit(Digits[0]) && Digits[1] == '.' && IsDigit(Digits[2]) && Digits[3] == '.' && IsDigit(Digits[4]))
            {
                Document.FileVersion = (Digits[0] - '0') * 1000 + (Digits[2] - '0') * 100 + (Digits[4] - '0') * 10;
            }
        }

        void SkipSpace()
        {
            while (At < End)
            {
                if (*At == ';')
                {
                    At = const_cast<char*>(FindByte(At, End, '\n'));
                }
                else if (*At == ' ' || *At == '\t' || *At == '\r' || *At == '\n')
                {
                    ++At;
                }
                else
                {
                    return;
                }
            }
        }

        FStringView ReadWord()
        {
            const char* Begin = At;
            while (At < End && IsWordPart(*At))
            {
                ++At;
            }
            return FStringView(Begin, static_cast<int32>(At - Begin));
        }

        // A word or a quoted text with a colon after it. Leaves the position alone when there is none.
        bool ReadName(FStringView& OutName)
        {
            char* const Begin = At;
            if (*At == '"')
            {
                const char* Close = FindByte(At + 1, End, '"');
                if (End - Close > 1 && Close[1] == ':')
                {
                    OutName = FStringView(At + 1, static_cast<int32>(Close - At - 1));
                    At += Close - At + 2;
                    return true;
                }
                return false;
            }
            if (IsWordStart(*At))
            {
                OutName = ReadWord();
                SkipSpace();
                if (At < End && *At == ':')
                {
                    ++At;
                    return true;
                }
            }
            At = Begin;
            return false;
        }

        bool ReadValues()
        {
            SkipSpace();
            if (At < End && *At == ',')
            {
                ++At;
            }
            while (true)
            {
                SkipSpace();
                if (At == End)
                {
                    return true;
                }
                FStringView NextNode;
                char* const Begin = At;
                if (ReadName(NextNode))
                {
                    At = Begin;
                    return true;
                }

                if (*At == '"')
                {
                    if (!ReadText())
                    {
                        return false;
                    }
                }
                else if (*At == '*')
                {
                    if (!ReadArray())
                    {
                        return false;
                    }
                }
                else if (IsNumberStart(*At))
                {
                    const char* Number = At;
                    AddNumber(ReadNumber(Number, End));
                    At += Number - At;
                }
                else if (IsWordStart(*At))
                {
                    AddNumber(WordAsNumber(ReadWord()));
                }
                else
                {
                    return true;
                }

                SkipSpace();
                if (At == End || *At != ',')
                {
                    return true;
                }
                ++At;
            }
        }

        void AddNumber(const FNumber& Number)
        {
            FValue& Value = Document.ValueList.AddGetRef(FValue{});
            if (Number.bInteger)
            {
                Value.Integer = Number.Integer;
                return;
            }
            Value.Kind = EValue::Real;
            Value.Real = Number.Real;
        }

        bool ReadText()
        {
            char* const Begin = At + 1;
            char* const Close = Begin + (FindByte(Begin, End, '"') - Begin);
            if (Close == End)
            {
                return false;
            }
            FValue& Value = Document.ValueList.AddGetRef(FValue{});
            Value.Kind  = EValue::Text;
            Value.Bytes = Begin;
            Value.Size  = static_cast<uint32>(Unescape(Begin, Close) - Begin);
            At = Close + 1;
            return true;
        }

        // Undoes the few escapes the format has in place, and returns the new end.
        static char* Unescape(char* Begin, char* Close)
        {
            struct FEscape
            {
                FStringView Name;
                char        Character;
            };
            constexpr FEscape kEscapes[] = { { "&quot;", '"' }, { "&cr;", '\r' }, { "&lf;", '\n' } };

            char* Read = Begin + (FindByte(Begin, Close, '&') - Begin);
            char* Write = Read;
            while (Read < Close)
            {
                char  C      = *Read;
                int32 Length = 1;
                if (C == '&')
                {
                    const FStringView Text(Read, static_cast<int32>(Close - Read));
                    for (const FEscape& Escape : kEscapes)
                    {
                        if (Text.StartsWith(Escape.Name))
                        {
                            C      = Escape.Character;
                            Length = Escape.Name.Len();
                        }
                    }
                }
                *Write++ = C;
                Read += Length;
            }
            return Write;
        }

        // A count and then its numbers in braces, kept as text until something reads it.
        bool ReadArray()
        {
            ++At;
            const char* Count = At;
            if (At == End || !IsDigit(*At))
            {
                return false;
            }
            ReadNumber(Count, End);
            At += Count - At;
            SkipSpace();
            FStringView Label;
            if (At == End || *At != '{')
            {
                return false;
            }
            ++At;
            SkipSpace();
            if (At == End || (*At != '}' && !ReadName(Label)))
            {
                return false;
            }

            const char* Close = FindByte(At, End, '}');
            if (Close == End)
            {
                return false;
            }
            FValue& Value = Document.ValueList.AddGetRef(FValue{});
            Value.Kind  = EValue::Array;
            Value.Bytes = At;
            Value.Size  = static_cast<uint32>(Close - At);
            At += Close - At + 1;
            return true;
        }

        FFbxDocument& Document;
        FString&      Reason;
        char*         At;
        char*         End;
    };

    bool FFbxDocument::Parse(TVector<uint8>&& Bytes, FString& OutReason)
    {
        File = Move(Bytes);
        Nodes.Reset();
        ValueList.Reset();
        Nodes.Add({ nullptr, 0, 0, 0, 1 });
        FileVersion = 0;

        bBinary = FStringView(reinterpret_cast<const char*>(File.GetData()), File.Num()).StartsWith(kBinaryMagic);
        return bBinary ? FBinaryParser(*this, OutReason).Run() : FTextParser(*this, OutReason).Run();
    }

    TVector<int32> FFbxDocument::ListChildren(int32 Parent) const
    {
        TVector<int32> List;
        if (Parent != Constants::kIndexNone)
        {
            for (const int32 Child : Children(Parent))
            {
                List.Add(Child);
            }
        }
        return List;
    }

    int32 FFbxDocument::Find(int32 Parent, FStringView ChildName) const
    {
        if (Parent == Constants::kIndexNone)
        {
            return Constants::kIndexNone;
        }
        for (const int32 Child : Children(Parent))
        {
            if (Name(Child) == ChildName)
            {
                return Child;
            }
        }
        return Constants::kIndexNone;
    }

    TSpan<const FFbxDocument::FValue> FFbxDocument::Values(int32 Node) const
    {
        return Node != Constants::kIndexNone ? TSpan<const FValue>(ValueList.GetData() + Nodes[Node].FirstValue, Nodes[Node].ValueCount) : TSpan<const FValue>();
    }

    FStringView FFbxDocument::Text(int32 Node, int32 Index) const
    {
        const TSpan<const FValue> List = Values(Node);
        return Index < List.Num() && List[Index].Kind == EValue::Text ? FStringView(List[Index].Bytes, static_cast<int32>(List[Index].Size)) : FStringView();
    }

    int64 FFbxDocument::Integer(int32 Node, int32 Index, int64 Default) const
    {
        const TSpan<const FValue> List = Values(Node);
        return !IsNumber(Node, Index) ? Default : List[Index].Kind == EValue::Integer ? List[Index].Integer : ToInteger(List[Index].Real);
    }

    double FFbxDocument::Real(int32 Node, int32 Index, double Default) const
    {
        const TSpan<const FValue> List = Values(Node);
        return !IsNumber(Node, Index) ? Default : List[Index].Kind == EValue::Real ? List[Index].Real : static_cast<double>(List[Index].Integer);
    }

    bool FFbxDocument::IsNumber(int32 Node, int32 Index) const
    {
        const TSpan<const FValue> List = Values(Node);
        return Index < List.Num() && (List[Index].Kind == EValue::Integer || List[Index].Kind == EValue::Real);
    }

    template <typename T>
    bool FFbxDocument::Read(int32 Node, TVector<T>& Out) const
    {
        Out.Reset();
        const TSpan<const FValue> List = Values(Node);
        const bool bArray = !List.IsEmpty() && List[0].Kind == EValue::Array;
        if constexpr (requires { T::Dimensions; })
        {
            constexpr int32 kParts = T::Dimensions;
            static_assert(sizeof(T) == kParts * sizeof(double));
            const bool bAsStored = bArray && bBinary && List[0].Element == 'd';
            TVector<double> Numbers;
            if (!bAsStored && !Read(Node, Numbers))
            {
                return false;
            }
            const int32 Count = bAsStored ? static_cast<int32>(List[0].Size) : Numbers.Num();
            const int64 Size  = static_cast<int64>(Count) * static_cast<int64>(sizeof(double));
            if (Count % kParts != 0)
            {
                return false;
            }
            Out.AddUninitialized(Count / kParts);
            if (bAsStored)
            {
                return DecodeArray(List[0].Bytes, Out.GetData(), Size);
            }
            Memory::Memcpy(Out.GetData(), Numbers.GetData(), static_cast<size_t>(Size));
            return true;
        }
        else
        {
            if (bArray && bBinary)
            {
                return ReadStoredArray(List[0], Out);
            }
            if (bArray)
            {
                ReadWrittenArray(FStringView(List[0].Bytes, static_cast<int32>(List[0].Size)), Out);
                return true;
            }

            Out.Reserve(List.Num());
            for (const FValue& Value : List)
            {
                if (Value.Kind == EValue::Integer)
                {
                    Out.Add(ConvertNumber<T>(Value.Integer));
                }
                else if (Value.Kind == EValue::Real)
                {
                    Out.Add(ConvertNumber<T>(Value.Real));
                }
            }
            return true;
        }
    }

    template EDITOR_API bool FFbxDocument::Read(int32, TVector<uint8>&) const;
    template EDITOR_API bool FFbxDocument::Read(int32, TVector<int32>&) const;
    template EDITOR_API bool FFbxDocument::Read(int32, TVector<int64>&) const;
    template EDITOR_API bool FFbxDocument::Read(int32, TVector<float>&) const;
    template EDITOR_API bool FFbxDocument::Read(int32, TVector<double>&) const;
    template EDITOR_API bool FFbxDocument::Read(int32, TVector<FDVector2>&) const;
    template EDITOR_API bool FFbxDocument::Read(int32, TVector<FDVector3>&) const;
    template EDITOR_API bool FFbxDocument::Read(int32, TVector<FDVector4>&) const;

    int64 FFbxDocument::ReadCost(int32 Node) const
    {
        const TSpan<const FValue> List = Values(Node);
        const bool bArray = !List.IsEmpty() && List[0].Kind == EValue::Array;
        return bArray ? static_cast<int64>(List[0].Size) * (bBinary ? ElementSize(List[0].Element) : 1) : List.Num() * static_cast<int64>(sizeof(FValue));
    }

    TSpan<const uint8> FFbxDocument::ReadBytes(int32 Node, TVector<uint8>& Scratch) const
    {
        if (bBinary)
        {
            const FStringView Stored = Text(Node);
            return TSpan<const uint8>(reinterpret_cast<const uint8*>(Stored.GetData()), Stored.Len());
        }
        Scratch.Reset();
        for (int32 i = 0; i < Values(Node).Num(); ++i)
        {
            if (!AppendBase64(Text(Node, i), Scratch))
            {
                Scratch.Reset();
                break;
            }
        }
        return Scratch;
    }
}
