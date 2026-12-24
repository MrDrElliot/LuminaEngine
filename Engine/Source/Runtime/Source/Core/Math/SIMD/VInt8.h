#pragma once
#include "VFloat8.h"

// 8-lane i32 AVX2 register where comparisons return an all-ones lane mask.

namespace Lumina::SIMD
{
    struct LUMINA_SIMD_ALIGN32 VInt8
    {
        static constexpr int Width = 8;

        __m256i V;

        VInt8() = default;
        FORCEINLINE VInt8(__m256i In) : V(In) {}
        FORCEINLINE explicit VInt8(int32 S) : V(_mm256_set1_epi32(S)) {}
        FORCEINLINE VInt8(int32 E0, int32 E1, int32 E2, int32 E3, int32 E4, int32 E5, int32 E6, int32 E7)
            : V(_mm256_setr_epi32(E0, E1, E2, E3, E4, E5, E6, E7)) {}

        FORCEINLINE operator __m256i() const { return V; }

        static FORCEINLINE VInt8 Zero()                      { return _mm256_setzero_si256(); }
        static FORCEINLINE VInt8 Broadcast(int32 S)          { return _mm256_set1_epi32(S); }
        static FORCEINLINE VInt8 Load(const int32* P)        { return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(P)); }
        static FORCEINLINE VInt8 LoadAligned(const int32* P) { return _mm256_load_si256(reinterpret_cast<const __m256i*>(P)); }
        // 0 through 7, the identity for Permute.
        static FORCEINLINE VInt8 LaneIndices()               { return _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7); }

        FORCEINLINE void Store(int32* P) const        { _mm256_storeu_si256(reinterpret_cast<__m256i*>(P), V); }
        FORCEINLINE void StoreAligned(int32* P) const { _mm256_store_si256(reinterpret_cast<__m256i*>(P), V); }

        // Each lane as 16 bits, clamped to what they hold.
        FORCEINLINE void StoreU16(uint16* P) const
        {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(P), _mm_packus_epi32(_mm256_castsi256_si128(V), _mm256_extracti128_si256(V, 1)));
        }

        FORCEINLINE int32 operator[](int Lane) const
        {
            LUMINA_SIMD_ALIGN32 int32 Tmp[8];
            _mm256_store_si256(reinterpret_cast<__m256i*>(Tmp), V);
            return Tmp[Lane];
        }
    };

    [[nodiscard]] FORCEINLINE VInt8 operator+(VInt8 A, VInt8 B) { return _mm256_add_epi32(A.V, B.V); }
    [[nodiscard]] FORCEINLINE VInt8 operator-(VInt8 A, VInt8 B) { return _mm256_sub_epi32(A.V, B.V); }
    // The low 32 bits of each product, which wraps like scalar int32 multiplication.
    [[nodiscard]] FORCEINLINE VInt8 operator*(VInt8 A, VInt8 B) { return _mm256_mullo_epi32(A.V, B.V); }
    [[nodiscard]] FORCEINLINE VInt8 operator-(VInt8 A)          { return _mm256_sub_epi32(_mm256_setzero_si256(), A.V); }

    FORCEINLINE VInt8& operator+=(VInt8& A, VInt8 B) { A = A + B; return A; }
    FORCEINLINE VInt8& operator-=(VInt8& A, VInt8 B) { A = A - B; return A; }
    FORCEINLINE VInt8& operator*=(VInt8& A, VInt8 B) { A = A * B; return A; }

    [[nodiscard]] FORCEINLINE VInt8 Min(VInt8 A, VInt8 B) { return _mm256_min_epi32(A.V, B.V); }
    [[nodiscard]] FORCEINLINE VInt8 Max(VInt8 A, VInt8 B) { return _mm256_max_epi32(A.V, B.V); }
    [[nodiscard]] FORCEINLINE VInt8 Abs(VInt8 A)          { return _mm256_abs_epi32(A.V); }
    // As unsigned numbers, where anything negative is larger than any index.
    [[nodiscard]] FORCEINLINE VInt8 MinUnsigned(VInt8 A, VInt8 B) { return _mm256_min_epu32(A.V, B.V); }
    [[nodiscard]] FORCEINLINE VInt8 MaxUnsigned(VInt8 A, VInt8 B) { return _mm256_max_epu32(A.V, B.V); }

    [[nodiscard]] FORCEINLINE VInt8 And(VInt8 A, VInt8 B)    { return _mm256_and_si256(A.V, B.V); }
    [[nodiscard]] FORCEINLINE VInt8 Or(VInt8 A, VInt8 B)     { return _mm256_or_si256(A.V, B.V); }
    [[nodiscard]] FORCEINLINE VInt8 Xor(VInt8 A, VInt8 B)    { return _mm256_xor_si256(A.V, B.V); }
    [[nodiscard]] FORCEINLINE VInt8 AndNot(VInt8 A, VInt8 B) { return _mm256_andnot_si256(A.V, B.V); } // ~A & B

    template<int Bits> [[nodiscard]] FORCEINLINE VInt8 ShiftLeft(VInt8 A)            { return _mm256_slli_epi32(A.V, Bits); }
    template<int Bits> [[nodiscard]] FORCEINLINE VInt8 ShiftRightLogical(VInt8 A)    { return _mm256_srli_epi32(A.V, Bits); }
    template<int Bits> [[nodiscard]] FORCEINLINE VInt8 ShiftRightArithmetic(VInt8 A) { return _mm256_srai_epi32(A.V, Bits); }
    // A per-lane count of 32 or more shifts every bit out.
    [[nodiscard]] FORCEINLINE VInt8 ShiftLeft(VInt8 A, VInt8 Bits)         { return _mm256_sllv_epi32(A.V, Bits.V); }
    [[nodiscard]] FORCEINLINE VInt8 ShiftRightLogical(VInt8 A, VInt8 Bits) { return _mm256_srlv_epi32(A.V, Bits.V); }

    [[nodiscard]] FORCEINLINE VInt8 CmpEq(VInt8 A, VInt8 B) { return _mm256_cmpeq_epi32(A.V, B.V); }
    [[nodiscard]] FORCEINLINE VInt8 CmpGt(VInt8 A, VInt8 B) { return _mm256_cmpgt_epi32(A.V, B.V); }
    [[nodiscard]] FORCEINLINE VInt8 CmpLt(VInt8 A, VInt8 B) { return _mm256_cmpgt_epi32(B.V, A.V); }

    // A where the lane's mask high bit is set, else B.
    [[nodiscard]] FORCEINLINE VInt8 Select(VInt8 Mask, VInt8 A, VInt8 B)
    {
        return _mm256_castps_si256(_mm256_blendv_ps(_mm256_castsi256_ps(B.V), _mm256_castsi256_ps(A.V), _mm256_castsi256_ps(Mask.V)));
    }

    [[nodiscard]] FORCEINLINE int MoveMask(VInt8 Mask) { return _mm256_movemask_ps(_mm256_castsi256_ps(Mask.V)); }

    [[nodiscard]] FORCEINLINE VFloat8 ToFloat(VInt8 A)    { return _mm256_cvtepi32_ps(A.V); }
    // Rounds toward zero, like a scalar cast.
    [[nodiscard]] FORCEINLINE VInt8 ToInt(VFloat8 A)      { return _mm256_cvttps_epi32(A.V); }
    [[nodiscard]] FORCEINLINE VInt8 RoundToInt(VFloat8 A) { return _mm256_cvtps_epi32(A.V); }

    // The same bits as the other type, for masks and exponent tricks.
    [[nodiscard]] FORCEINLINE VInt8 AsInt(VFloat8 A)   { return _mm256_castps_si256(A.V); }
    [[nodiscard]] FORCEINLINE VFloat8 AsFloat(VInt8 A) { return _mm256_castsi256_ps(A.V); }

    // Lane I of the result is lane Indices[I] of A, reading only the low 3 bits of each index.
    [[nodiscard]] FORCEINLINE VFloat8 Permute(VFloat8 A, VInt8 Indices) { return _mm256_permutevar8x32_ps(A.V, Indices.V); }
    [[nodiscard]] FORCEINLINE VInt8 Permute(VInt8 A, VInt8 Indices)     { return _mm256_permutevar8x32_epi32(A.V, Indices.V); }
}
