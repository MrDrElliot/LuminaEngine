#pragma once

#include "Format.h"
#include <iterator>
#include <string_view>

#include "BasicString.h"
#include "Core/DisableAllWarnings.h"
#include "Platform/PlatformString.h"

PRAGMA_DISABLE_ALL_WARNINGS
#include <iosfwd>
PRAGMA_ENABLE_ALL_WARNINGS


namespace Lumina
{
    using FString                                   = Containers::TBasicString<char>;
    using FStringView                               = Containers::TStringView<char>;
    using FCStringView                              = Containers::TCStringView<char>;
    using FFixedString                              = Containers::TBasicString<char, 255>;

    using FPathString                               = Containers::TBasicString<char, 512>;
    template<size_t S> using TFixedString           = Containers::TBasicString<char, S>;

    using Containers::CompareIgnoreCase;
    using Containers::CompareNatural;
    using Containers::EqualsIgnoreCase;
    using Containers::StartsWithIgnoreCase;
    using Containers::ContainsIgnoreCase;
    using Containers::EndsWithIgnoreCase;
    using Containers::MatchesWildcard;

    using FWString                                  = Containers::TBasicString<wchar_t>;
    using FFixedWString                             = Containers::TBasicString<wchar_t, 255>;
    using FWStringView                              = Containers::TStringView<wchar_t>;
    using FCWStringView                             = Containers::TCStringView<wchar_t>;


    namespace StringUtils
    {
        inline FWString ToWideString(FStringView str)
        {
            const auto Conv = StringCast<WIDECHAR>(str.GetData(), str.Len());
            return FWString(Conv.Get(), Conv.Length());
        }
        inline FWString ToWideString(const char* pStr)
        {
            const auto Conv = StringCast<WIDECHAR>(pStr);
            return FWString(Conv.Get(), Conv.Length());
        }
        inline FString FromWideString(const FWString& Str)
        {
            const auto Conv = StringCast<ANSICHAR>(*Str, Str.Len());
            return FString(Conv.Get(), Conv.Length());
        }
        inline FString FromWideString(const WIDECHAR* Str)
        {
            const auto Conv = StringCast<ANSICHAR>(Str);
            return FString(Conv.Get(), Conv.Length());
        }

        inline void AppendUtf8(FString& Out, uint32 Codepoint)
        {
            if (Codepoint < 0x80)
            {
                Out.AppendChar(static_cast<char>(Codepoint));
                return;
            }
            const int32 NumTrailing = Codepoint < 0x800 ? 1 : Codepoint < 0x10000 ? 2 : 3;
            const uint32 LeadMark   = NumTrailing == 1 ? 0xC0 : NumTrailing == 2 ? 0xE0 : 0xF0;
            Out.AppendChar(static_cast<char>(LeadMark | (Codepoint >> (6 * NumTrailing))));
            for (int32 Index = NumTrailing - 1; Index >= 0; --Index)
            {
                Out.AppendChar(static_cast<char>(0x80 | ((Codepoint >> (6 * Index)) & 0x3F)));
            }
        }

        constexpr bool IsIdentifierStart(char C) { return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || C == '_'; }
        constexpr bool IsIdentifierChar(char C)  { return IsIdentifierStart(C) || (C >= '0' && C <= '9'); }

        constexpr bool IsIdentifier(FStringView Text)
        {
            if (Text.IsEmpty() || !IsIdentifierStart(Text[0]))
            {
                return false;
            }
            for (char C : Text)
            {
                if (!IsIdentifierChar(C))
                {
                    return false;
                }
            }
            return true;
        }

        inline FString FormatSize(size_t Bytes)
        {
            const char* Suffixes[] = { "B", "KB", "MB", "GB" };
            double Size = static_cast<double>(Bytes);
            int Suffix = 0;

            while (Size >= 1024.0 && Suffix < 3)
            {
                Size /= 1024.0;
                ++Suffix;
            }
            Fmt::TInlineFormatBuffer<64> Buffer;
            Fmt::WriteFloat(Buffer, Size, Fmt::FFormatSpec{ -1, 2, ' ', 'f' });
            Buffer.AppendChar(' ');
            Buffer.Append(Suffixes[Suffix], Suffix == 0 ? 1 : 2);
            return FString(Buffer.GetData(), Buffer.Len());
        }

        // Visits each part between Separators, empty ones included, until Func returns false, and returns whether it reached the end.
        template<std::predicate<FStringView> TFunc>
        bool ForEachPart(FStringView Text, char Separator, TFunc&& Func)
        {
            const char* Data = Text.GetData();
            int32 Start = 0;
            for (int32 Index = 0; Index <= (int32)Text.Len(); ++Index)
            {
                if (Index == (int32)Text.Len() || Data[Index] == Separator)
                {
                    if (!Func(FStringView(Data + Start, Index - Start)))
                    {
                        return false;
                    }
                    Start = Index + 1;
                }
            }
            return true;
        }
    }
}

#define TCHAR_TO_UTF8(X) (::Lumina::StringCast<ANSICHAR>(X).Get())
#define UTF8_TO_TCHAR(X) (::Lumina::StringCast<TCHAR>(X).Get())

namespace Lumina::Containers
{
    // Templated on the traits so the stream stays dependent, which lets this header forward declare it.
    template <typename TTraits, size_t N, typename TAllocator>
    inline std::basic_ostream<char, TTraits>& operator<<(std::basic_ostream<char, TTraits>& Out, const TBasicString<char, N, TAllocator>& Str)
    {
        Out.write(Str.GetData(), static_cast<std::streamsize>(Str.Len()));
        return Out;
    }
}
