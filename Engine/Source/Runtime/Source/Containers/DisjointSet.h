#pragma once

#include "Algorithm.h"
#include "Vector.h"
#include "Core/Math/Math.h"

namespace Lumina
{
    // Union-find over [0, Count), where a set answers with its lowest member.
    class FDisjointSet
    {
    public:

        explicit FDisjointSet(int32 Count)
        {
            Parent.SetNum(Count);
            Algo::Iota(Parent, 0);
        }

        int32 Find(int32 Index)
        {
            while (Parent[Index] != Index)
            {
                Parent[Index] = Parent[Parent[Index]];
                Index = Parent[Index];
            }
            return Index;
        }

        void Join(int32 A, int32 B)
        {
            A = Find(A);
            B = Find(B);
            Parent[Math::Max(A, B)] = Math::Min(A, B);
        }

    private:

        TVector<int32> Parent;
    };
}
