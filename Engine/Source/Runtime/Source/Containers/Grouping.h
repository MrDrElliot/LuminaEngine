#pragma once

#include "Vector.h"

namespace Lumina::Algo
{
    // Lists the values under each key, those of key K running from OutStart[K] to OutStart[K + 1] in OutValues.
    void GroupByKey(uint32 NumKeys, uint32 NumValues, auto&& KeyOf, TVector<uint32>& OutStart, TVector<uint32>& OutValues)
    {
        OutStart.Init(0u, static_cast<int32>(NumKeys) + 1);
        for (uint32 Value = 0; Value < NumValues; ++Value)
        {
            ++OutStart[KeyOf(Value) + 1u];
        }
        for (uint32 Key = 0; Key < NumKeys; ++Key)
        {
            OutStart[Key + 1u] += OutStart[Key];
        }

        TVector<uint32> Cursor = OutStart;
        OutValues.SetNum(static_cast<int32>(NumValues));
        for (uint32 Value = 0; Value < NumValues; ++Value)
        {
            OutValues[Cursor[KeyOf(Value)]++] = Value;
        }
    }

    // The same for pairs of a key and what it owns.
    inline void GroupPairs(uint32 NumKeys, const TVector<FUIntVector2>& Pairs, TVector<uint32>& OutStart, TVector<uint32>& OutItems)
    {
        GroupByKey(NumKeys, static_cast<uint32>(Pairs.Num()), [&](uint32 Pair) { return Pairs[Pair].x; }, OutStart, OutItems);
        for (uint32& Item : OutItems)
        {
            Item = Pairs[Item].y;
        }
    }
}
