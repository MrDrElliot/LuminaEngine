#pragma once

#include <cstring>
#include <utility>

#include "Containers/ContainerTraits.h"

namespace Lumina::Memory
{
    // A trivially relocatable type swaps as bytes instead of running its move members three times.
    template <typename T>
    FORCEINLINE void Swap(T& A, T& B)
    {
        if constexpr (TIsTriviallyRelocatable_V<T>)
        {
            alignas(T) unsigned char Staged[sizeof(T)];
            std::memcpy(Staged, static_cast<void*>(&A), sizeof(T));
            std::memcpy(static_cast<void*>(&A), static_cast<const void*>(&B), sizeof(T));
            std::memcpy(static_cast<void*>(&B), Staged, sizeof(T));
        }
        else
        {
            T Staged(std::move(A));
            A = std::move(B);
            B = std::move(Staged);
        }
    }
}
