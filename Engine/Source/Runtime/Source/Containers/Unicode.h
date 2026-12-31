#pragma once

#include "Containers/String.h"

namespace Lumina::Unicode
{
    // Lowercase letters whose capitals are a fixed distance away, or every second one of a range where the two take turns.
    struct FCaseRange
    {
        uint32 First;
        uint32 Last;
        int32  ToUpper;
        bool   bTakeTurns = false;
    };

    // Latin, Greek, Cyrillic, Armenian and the Vietnamese additions.
    inline constexpr FCaseRange kCaseRanges[] =
    {
        { 0x61, 0x7A, -32 }, { 0xE0, 0xF6, -32 }, { 0xF8, 0xFE, -32 }, { 0xFF, 0xFF, 121 },
        { 0x101, 0x12F, -1, true }, { 0x133, 0x137, -1, true }, { 0x13A, 0x148, -1, true }, { 0x14B, 0x177, -1, true }, { 0x17A, 0x17E, -1, true },
        { 0x1CE, 0x1DC, -1, true }, { 0x1DF, 0x1EF, -1, true }, { 0x1F9, 0x21F, -1, true }, { 0x223, 0x233, -1, true },
        { 0x3AC, 0x3AC, -38 }, { 0x3AD, 0x3AF, -37 }, { 0x3B1, 0x3C1, -32 }, { 0x3C3, 0x3CB, -32 }, { 0x3CC, 0x3CC, -64 }, { 0x3CD, 0x3CE, -63 },
        { 0x430, 0x44F, -32 }, { 0x450, 0x45F, -80 }, { 0x461, 0x481, -1, true }, { 0x48B, 0x4BF, -1, true }, { 0x4C2, 0x4CE, -1, true }, { 0x4CF, 0x4CF, -15 }, { 0x4D1, 0x52F, -1, true },
        { 0x561, 0x586, -48 }, { 0x1E01, 0x1E95, -1, true }, { 0x1EA1, 0x1EFF, -1, true },
    };

    inline constexpr uint32 kSharpS = 0xDF;
    inline constexpr uint32 kFinalSigma = 0x3C2;
    inline constexpr uint32 kDotlessI = 0x131;

    NODISCARD constexpr uint32 ToUpper(uint32 Letter)
    {
        if (Letter == kFinalSigma || Letter == kDotlessI)
        {
            return Letter == kFinalSigma ? 0x3A3 : 'I';
        }
        for (const FCaseRange& Range : kCaseRanges)
        {
            if (Letter < Range.First)
            {
                break;
            }
            if (Letter <= Range.Last)
            {
                return !Range.bTakeTurns || (Letter - Range.First) % 2 == 0 ? uint32(int32(Letter) + Range.ToUpper) : Letter;
            }
        }
        return Letter;
    }

    NODISCARD constexpr uint32 ToLower(uint32 Letter)
    {
        if (Letter < 0x80)
        {
            return Letter >= 'A' && Letter <= 'Z' ? Letter + 32 : Letter;
        }
        for (const FCaseRange& Range : kCaseRanges)
        {
            const uint32 Lower = uint32(int32(Letter) - Range.ToUpper);
            if (Lower >= Range.First && Lower <= Range.Last && (!Range.bTakeTurns || (Lower - Range.First) % 2 == 0))
            {
                return Lower;
            }
        }
        return Letter;
    }

    NODISCARD constexpr bool IsLetterOrDigit(uint32 Letter)
    {
        return Letter < 0x80 ? (Letter >= '0' && Letter <= '9') || (ToLower(Letter) >= 'a' && ToLower(Letter) <= 'z') : Letter > 0xBF && Letter != 0xD7 && Letter != 0xF7 && (Letter < 0x2000 || Letter > 0x206F);
    }

    // Joiners, direction marks and the like, which say something about their neighbors and leave no mark.
    NODISCARD constexpr bool IsInvisible(uint32 Letter)
    {
        return Letter == 0xAD || (Letter >= 0x200B && Letter <= 0x200F) || (Letter >= 0x202A && Letter <= 0x202E) || (Letter >= 0x2060 && Letter <= 0x206F)
            || (Letter >= 0xFE00 && Letter <= 0xFE0F) || Letter == 0xFEFF || (Letter >= 0xE0000 && Letter <= 0xE0FFF);
    }

    // Characters of scripts that put no blanks between words, so a line may end next to any of them.
    NODISCARD constexpr bool IsIdeographic(uint32 Letter)
    {
        return (Letter >= 0x2E80 && Letter <= 0xA4CF) || (Letter >= 0xAC00 && Letter <= 0xD7AF) || (Letter >= 0xF900 && Letter <= 0xFAFF) || (Letter >= 0xFE30 && Letter <= 0xFE4F)
            || (Letter >= 0xFF00 && Letter <= 0xFFEF) || (Letter >= 0x20000 && Letter <= 0x3FFFF);
    }

    inline void AppendUpper(FString& Out, uint32 Letter)
    {
        if (Letter == kSharpS)
        {
            Out.Append("SS");
            return;
        }
        StringUtils::AppendUtf8(Out, ToUpper(Letter));
    }

    NODISCARD inline FString ToUpper(FStringView Text)
    {
        FString Out;
        for (int32 At = 0; At < Text.Len();)
        {
            AppendUpper(Out, DecodeUTF8Codepoint(Text, At));
        }
        return Out;
    }

    NODISCARD inline FString ToLower(FStringView Text)
    {
        FString Out;
        for (int32 At = 0; At < Text.Len();)
        {
            StringUtils::AppendUtf8(Out, ToLower(DecodeUTF8Codepoint(Text, At)));
        }
        return Out;
    }
}
