#pragma once
#include "VFloat4.h"
#include "VQuat8.h"
#include "Core/Math/Transform.h"

// 8 transforms as one VFloat8 per component, gathered from rows that may sit anywhere in memory.

namespace Lumina::SIMD
{
    struct VVector8
    {
        VFloat8 X, Y, Z;
    };

    [[nodiscard]] FORCEINLINE VVector8 operator+(const VVector8& A, const VVector8& B) { return { A.X + B.X, A.Y + B.Y, A.Z + B.Z }; }
    [[nodiscard]] FORCEINLINE VVector8 operator-(const VVector8& A, const VVector8& B) { return { A.X - B.X, A.Y - B.Y, A.Z - B.Z }; }
    [[nodiscard]] FORCEINLINE VVector8 operator*(const VVector8& A, const VVector8& B) { return { A.X * B.X, A.Y * B.Y, A.Z * B.Z }; }
    [[nodiscard]] FORCEINLINE VVector8 operator*(const VVector8& A, VFloat8 S)         { return { A.X * S, A.Y * S, A.Z * S }; }

    [[nodiscard]] FORCEINLINE VVector8 Min(const VVector8& A, const VVector8& B) { return { Min(A.X, B.X), Min(A.Y, B.Y), Min(A.Z, B.Z) }; }
    [[nodiscard]] FORCEINLINE VVector8 Max(const VVector8& A, const VVector8& B) { return { Max(A.X, B.X), Max(A.Y, B.Y), Max(A.Z, B.Z) }; }

    [[nodiscard]] FORCEINLINE VFloat8 Dot(const VVector8& A, const VVector8& B) { return A.X * B.X + A.Y * B.Y + A.Z * B.Z; }
    [[nodiscard]] FORCEINLINE VVector8 Cross(const VVector8& A, const VVector8& B)
    {
        return { A.Y * B.Z - B.Y * A.Z, A.Z * B.X - B.Z * A.X, A.X * B.Y - B.X * A.Y };
    }

    // One vector in every lane.
    [[nodiscard]] FORCEINLINE VVector8 BroadcastVector8(const FVector3& V) { return { VFloat8::Broadcast(V.x), VFloat8::Broadcast(V.y), VFloat8::Broadcast(V.z) }; }

    [[nodiscard]] FORCEINLINE VVector8 Lerp(const VVector8& A, const VVector8& B, VFloat8 Alpha)
    {
        const VFloat8 OneMinus = VFloat8::Broadcast(1.0f) - Alpha;
        return { MulAdd(A.X, OneMinus, B.X * Alpha), MulAdd(A.Y, OneMinus, B.Y * Alpha), MulAdd(A.Z, OneMinus, B.Z * Alpha) };
    }

    // One quaternion in every lane.
    [[nodiscard]] FORCEINLINE VQuat8 BroadcastQuat8(const FQuat& Q)
    {
        return { VFloat8::Broadcast(Q.x), VFloat8::Broadcast(Q.y), VFloat8::Broadcast(Q.z), VFloat8::Broadcast(Q.w) };
    }

    // FQuat's own operator* on eight lanes, for unit quaternions.
    [[nodiscard]] FORCEINLINE VVector8 Rotate(const VQuat8& Q, const VVector8& V)
    {
        const VVector8 Imaginary = { Q.X, Q.Y, Q.Z };
        const VVector8 Twice = Cross(Imaginary, V) * VFloat8::Broadcast(2.0f);
        return V + Twice * Q.W + Cross(Imaginary, Twice);
    }

    [[nodiscard]] FORCEINLINE VFloat8 CmpEq(const VVector8& A, const VVector8& B) { return And(CmpEq(A.X, B.X), And(CmpEq(A.Y, B.Y), CmpEq(A.Z, B.Z))); }
    [[nodiscard]] FORCEINLINE VFloat8 CmpEq(const VQuat8& A, const VQuat8& B)     { return And(And(CmpEq(A.X, B.X), CmpEq(A.Y, B.Y)), And(CmpEq(A.Z, B.Z), CmpEq(A.W, B.W))); }

    [[nodiscard]] FORCEINLINE VVector8 Select(VFloat8 Mask, const VVector8& A, const VVector8& B)
    {
        return { Select(Mask, A.X, B.X), Select(Mask, A.Y, B.Y), Select(Mask, A.Z, B.Z) };
    }

    [[nodiscard]] FORCEINLINE VQuat8 Select(VFloat8 Mask, const VQuat8& A, const VQuat8& B)
    {
        return { Select(Mask, A.X, B.X), Select(Mask, A.Y, B.Y), Select(Mask, A.Z, B.Z), Select(Mask, A.W, B.W) };
    }

    // Rows K and K + 4 share a register, so each half transposes on its own and the lanes come out in order.
    template<typename TRowAt>
    [[nodiscard]] FORCEINLINE VQuat8 LoadRows8(const TRowAt& RowAt)
    {
        const __m256 R04 = _mm256_insertf128_ps(_mm256_castps128_ps256(RowAt(0).V), RowAt(4).V, 1);
        const __m256 R15 = _mm256_insertf128_ps(_mm256_castps128_ps256(RowAt(1).V), RowAt(5).V, 1);
        const __m256 R26 = _mm256_insertf128_ps(_mm256_castps128_ps256(RowAt(2).V), RowAt(6).V, 1);
        const __m256 R37 = _mm256_insertf128_ps(_mm256_castps128_ps256(RowAt(3).V), RowAt(7).V, 1);

        const __m256 XY0 = _mm256_unpacklo_ps(R04, R15);
        const __m256 ZW0 = _mm256_unpackhi_ps(R04, R15);
        const __m256 XY1 = _mm256_unpacklo_ps(R26, R37);
        const __m256 ZW1 = _mm256_unpackhi_ps(R26, R37);
        return {
            _mm256_shuffle_ps(XY0, XY1, _MM_SHUFFLE(1, 0, 1, 0)),
            _mm256_shuffle_ps(XY0, XY1, _MM_SHUFFLE(3, 2, 3, 2)),
            _mm256_shuffle_ps(ZW0, ZW1, _MM_SHUFFLE(1, 0, 1, 0)),
            _mm256_shuffle_ps(ZW0, ZW1, _MM_SHUFFLE(3, 2, 3, 2)),
        };
    }

    template<typename TRowAt>
    FORCEINLINE void StoreRows8(const TRowAt& RowAt, const VQuat8& Columns)
    {
        const __m256 XY0 = _mm256_unpacklo_ps(Columns.X.V, Columns.Y.V);
        const __m256 XY1 = _mm256_unpackhi_ps(Columns.X.V, Columns.Y.V);
        const __m256 ZW0 = _mm256_unpacklo_ps(Columns.Z.V, Columns.W.V);
        const __m256 ZW1 = _mm256_unpackhi_ps(Columns.Z.V, Columns.W.V);

        const __m256 R04 = _mm256_shuffle_ps(XY0, ZW0, _MM_SHUFFLE(1, 0, 1, 0));
        const __m256 R15 = _mm256_shuffle_ps(XY0, ZW0, _MM_SHUFFLE(3, 2, 3, 2));
        const __m256 R26 = _mm256_shuffle_ps(XY1, ZW1, _MM_SHUFFLE(1, 0, 1, 0));
        const __m256 R37 = _mm256_shuffle_ps(XY1, ZW1, _MM_SHUFFLE(3, 2, 3, 2));
        RowAt(0).V = _mm256_castps256_ps128(R04);
        RowAt(1).V = _mm256_castps256_ps128(R15);
        RowAt(2).V = _mm256_castps256_ps128(R26);
        RowAt(3).V = _mm256_castps256_ps128(R37);
        RowAt(4).V = _mm256_extractf128_ps(R04, 1);
        RowAt(5).V = _mm256_extractf128_ps(R15, 1);
        RowAt(6).V = _mm256_extractf128_ps(R26, 1);
        RowAt(7).V = _mm256_extractf128_ps(R37, 1);
    }

    [[nodiscard]] FORCEINLINE VVector8 XYZ(const VQuat8& Columns) { return { Columns.X, Columns.Y, Columns.Z }; }

    // Location and rotation, for a kernel that never touches scale and so streams a third less memory.
    struct VPose8
    {
        VVector8 Location;
        VQuat8 Rotation;

        FORCEINLINE void Load(FTransform* const* Rows)
        {
            Location = XYZ(LoadRows8([Rows](int Lane) -> const VFloat4& { return Rows[Lane]->Location; }));
            Rotation = LoadRows8([Rows](int Lane) -> const VFloat4& { return Rows[Lane]->Rotation; });
        }

        // The pad lanes are written as FTransform's own constructors leave them, since its equality compares them too.
        FORCEINLINE void Store(FTransform* const* Rows) const
        {
            StoreRows8([Rows](int Lane) -> VFloat4& { return Rows[Lane]->Location; }, { Location.X, Location.Y, Location.Z, VFloat8::Zero() });
            StoreRows8([Rows](int Lane) -> VFloat4& { return Rows[Lane]->Rotation; }, Rotation);
        }

        FORCEINLINE void StoreLane(FTransform& Row, int Lane) const
        {
            Row.Location = VFloat4(Location.X[Lane], Location.Y[Lane], Location.Z[Lane], 0.0f);
            Row.Rotation = VFloat4(Rotation.X[Lane], Rotation.Y[Lane], Rotation.Z[Lane], Rotation.W[Lane]);
        }

        // One bit per lane whose value is not the other's.
        [[nodiscard]] FORCEINLINE uint32 ChangedFrom(const VPose8& Other) const
        {
            return ~(uint32)MoveMask(And(CmpEq(Location, Other.Location), CmpEq(Rotation, Other.Rotation))) & 0xFFu;
        }
    };

    struct VTransform8 : VPose8
    {
        VVector8 Scale;

        FORCEINLINE void Load(FTransform* const* Rows)
        {
            VPose8::Load(Rows);
            Scale = XYZ(LoadRows8([Rows](int Lane) -> const VFloat4& { return Rows[Lane]->Scale; }));
        }

        FORCEINLINE void Store(FTransform* const* Rows) const
        {
            VPose8::Store(Rows);
            StoreRows8([Rows](int Lane) -> VFloat4& { return Rows[Lane]->Scale; }, { Scale.X, Scale.Y, Scale.Z, VFloat8::Broadcast(1.0f) });
        }

        FORCEINLINE void StoreLane(FTransform& Row, int Lane) const
        {
            VPose8::StoreLane(Row, Lane);
            Row.Scale = VFloat4(Scale.X[Lane], Scale.Y[Lane], Scale.Z[Lane], 1.0f);
        }

        [[nodiscard]] FORCEINLINE uint32 ChangedFrom(const VTransform8& Other) const
        {
            return VPose8::ChangedFrom(Other) | (~(uint32)MoveMask(CmpEq(Scale, Other.Scale)) & 0xFFu);
        }
    };
}
