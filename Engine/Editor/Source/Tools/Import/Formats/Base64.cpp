#include "EditorPCH.h"
#include "Base64.h"

namespace Lumina::Import
{
    bool AppendBase64(FStringView Encoded, TVector<uint8>& OutBytes)
    {
        OutBytes.Reserve(OutBytes.Num() + Encoded.Len() / 4 * 3);

        uint32 Pending = 0;
        int32  PendingBits = 0;
        for (const char C : Encoded)
        {
            if (C == '=')
            {
                break;
            }

            constexpr FStringView kAlphabetTail = "+/";
            const int32 Sextet = C >= 'A' && C <= 'Z' ? C - 'A'
                               : C >= 'a' && C <= 'z' ? C - 'a' + 26
                               : C >= '0' && C <= '9' ? C - '0' + 52
                               : kAlphabetTail.Contains(C) ? 62 + kAlphabetTail.Find(C) : Constants::kIndexNone;
            if (Sextet == Constants::kIndexNone)
            {
                return false;
            }

            Pending = (Pending << 6) | static_cast<uint32>(Sextet);
            PendingBits += 6;
            if (PendingBits >= 8)
            {
                PendingBits -= 8;
                OutBytes.Add(static_cast<uint8>(Pending >> PendingBits));
            }
        }
        return true;
    }
}
