#include "ArrayOps.h"

#include "SIMDConfig.h"
#include "VFloat8.h"
#include "VInt8.h"
#include "Memory/Memcpy.h"

namespace Lumina::SIMD
{
    namespace
    {
        // For each 8-bit keep mask, the kept lanes in order as 4-bit fields, so one broadcast and shift yields the permute.
        struct FCompactTable
        {
            uint32 Lanes[256];

            constexpr FCompactTable() : Lanes{}
            {
                for (uint32 Mask = 0; Mask < 256; ++Mask)
                {
                    uint32 Packed = 0;
                    uint32 Slot = 0;
                    for (uint32 Lane = 0; Lane < 8; ++Lane)
                    {
                        if ((Mask >> Lane) & 1u)
                        {
                            Packed |= Lane << (4u * Slot++);
                        }
                    }
                    Lanes[Mask] = Packed;
                }
            }
        };
        constexpr FCompactTable kCompactTable;
    }

    int32 CompactKept32(void* Data, const uint8* KeepMask, int32 Count)
    {
        // Moved as float bits and never read as numbers, so any 4-byte element passes through unchanged.
        float* Elements = static_cast<float*>(Data);
        const VInt8 FieldShifts(0, 4, 8, 12, 16, 20, 24, 28);
        const VInt8 FieldMask = VInt8::Broadcast(0xF);

        int32 Kept = 0;
        int32 i = 0;
        for (; i + 8 <= Count; i += 8)
        {
            uint64 Bytes;
            Memory::Memcpy(&Bytes, KeepMask + i, sizeof(Bytes));
            const __m128i Dropped = _mm_cmpeq_epi8(_mm_cvtsi64_si128((int64)Bytes), _mm_setzero_si128());
            const uint32 Mask = ~(uint32)_mm_movemask_epi8(Dropped) & 0xFFu;

            // The store can run up to 8 lanes past Kept, which never passes i + 8 since Kept <= i.
            const VInt8 Lanes = And(ShiftRightLogical(VInt8::Broadcast((int32)kCompactTable.Lanes[Mask]), FieldShifts), FieldMask);
            Permute(VFloat8::Load(Elements + i), Lanes).Store(Elements + Kept);
            Kept += (int32)_mm_popcnt_u32(Mask);
        }

        uint32* Words = static_cast<uint32*>(Data);
        for (; i < Count; ++i)
        {
            if (KeepMask[i] != 0)
            {
                Words[Kept++] = Words[i];
            }
        }
        return Kept;
    }

    void LerpArray(float* Out, const float* A, const float* B, int32 Count, float Alpha)
    {
        const VFloat8 VAlpha    = VFloat8::Broadcast(Alpha);
        const VFloat8 VOneMinus = VFloat8::Broadcast(1.0f - Alpha);

        int32 i = 0;
        for (; i + 8 <= Count; i += 8)
        {
            MulAdd(VFloat8::Load(A + i), VOneMinus, VFloat8::Load(B + i) * VAlpha).Store(Out + i);
        }

        const float OneMinus = 1.0f - Alpha;
        for (; i < Count; ++i)
        {
            Out[i] = A[i] * OneMinus + B[i] * Alpha;
        }
    }

    void LerpArrayVarAlpha(float* Out, const float* A, const float* B, const float* Alphas, int32 Count)
    {
        const VFloat8 One = VFloat8::Broadcast(1.0f);

        int32 i = 0;
        for (; i + 8 <= Count; i += 8)
        {
            const VFloat8 Vt = VFloat8::Load(Alphas + i);
            MulAdd(VFloat8::Load(A + i), One - Vt, VFloat8::Load(B + i) * Vt).Store(Out + i);
        }

        for (; i < Count; ++i)
        {
            Out[i] = A[i] * (1.0f - Alphas[i]) + B[i] * Alphas[i];
        }
    }

    void AddScaledArray(float* Out, const float* A, const float* B, float S, int32 Count)
    {
        const VFloat8 Vs = VFloat8::Broadcast(S);

        int32 i = 0;
        for (; i + 8 <= Count; i += 8)
        {
            MulAdd(VFloat8::Load(B + i), Vs, VFloat8::Load(A + i)).Store(Out + i);
        }

        for (; i < Count; ++i)
        {
            Out[i] = A[i] + B[i] * S;
        }
    }

    void MulAddArray(float* Out, const float* Base, const float* Dir, const float* Scale, int32 Count)
    {
        int32 i = 0;
        for (; i + 8 <= Count; i += 8)
        {
            MulAdd(VFloat8::Load(Dir + i), VFloat8::Load(Scale + i), VFloat8::Load(Base + i)).Store(Out + i);
        }

        for (; i < Count; ++i)
        {
            Out[i] = Base[i] + Dir[i] * Scale[i];
        }
    }

    void MulLerpOneArray(float* Out, const float* A, const float* B, float S, int32 Count)
    {
        const VFloat8 Vs  = VFloat8::Broadcast(S);
        const VFloat8 One = VFloat8::Broadcast(1.0f);

        int32 i = 0;
        for (; i + 8 <= Count; i += 8)
        {
            const VFloat8 Factor = MulAdd(VFloat8::Load(B + i) - One, Vs, One);
            (VFloat8::Load(A + i) * Factor).Store(Out + i);
        }

        for (; i < Count; ++i)
        {
            Out[i] = A[i] * (1.0f + S * (B[i] - 1.0f));
        }
    }
}
