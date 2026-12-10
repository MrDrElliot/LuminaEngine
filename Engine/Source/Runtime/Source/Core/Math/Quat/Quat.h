#pragma once

#include "Core/Math/Vector/Vector.h"
#include "Core/LuminaMacros.h"
#include "Core/Math/Scalar.h"
#include "Core/Reflection/ReflectionMacros.h"
#include <cmath>
#include <concepts>

// The 4-scalar ctor takes real first as TQuat(w,x,y,z) though layout is x,y,z,w. Plain members keep offsetof well-defined for reflection.

#if defined(_MSC_VER)
    #pragma warning(push)
    #pragma warning(disable: 4201)
#endif

namespace Lumina
{
    template<std::floating_point T>
    struct TQuat
    {
        using ScalarType = T;

        PROPERTY(Editable)
        T x;

        PROPERTY(Editable)
        T y;

        PROPERTY(Editable)
        T z;

        /** Real component. */
        PROPERTY(Editable)
        T w;

        // Uninitialized to keep the type trivial for unions and bulk serialization.
        TQuat() = default;

        // Real part first: TQuat(w, x, y, z).
        constexpr TQuat(T InW, T InX, T InY, T InZ) : x(InX), y(InY), z(InZ), w(InW) {}

        // Scalar (real) + imaginary vector.
        constexpr TQuat(T InW, const TVec<T, 3>& V) : x(V.x), y(V.y), z(V.z), w(InW) {}

        // From euler angles in radians.
        constexpr explicit TQuat(const TVec<T, 3>& EulerRadians)
        {
            const TVec<T, 3> C(Math::Cos(EulerRadians.x * T(0.5)), Math::Cos(EulerRadians.y * T(0.5)), Math::Cos(EulerRadians.z * T(0.5)));
            const TVec<T, 3> S(Math::Sin(EulerRadians.x * T(0.5)), Math::Sin(EulerRadians.y * T(0.5)), Math::Sin(EulerRadians.z * T(0.5)));

            w = C.x * C.y * C.z + S.x * S.y * S.z;
            x = S.x * C.y * C.z - C.x * S.y * S.z;
            y = C.x * S.y * C.z + S.x * C.y * S.z;
            z = C.x * C.y * S.z - S.x * S.y * C.z;
        }

        template<std::floating_point U>
        explicit constexpr TQuat(const TQuat<U>& Q) : x(T(Q.x)), y(T(Q.y)), z(T(Q.z)), w(T(Q.w)) {}

        static constexpr TQuat Identity() { return TQuat(T(1), T(0), T(0), T(0)); }

        // Imaginary part.
        constexpr TVec<T, 3> Vector() const { return TVec<T, 3>(x, y, z); }
    };

    // Hamilton product (left-to-right composition: applies B then A).
    template<std::floating_point T>
    constexpr TQuat<T> operator*(const TQuat<T>& A, const TQuat<T>& B)
    {
        return TQuat<T>(
            A.w * B.w - A.x * B.x - A.y * B.y - A.z * B.z,
            A.w * B.x + A.x * B.w + A.y * B.z - A.z * B.y,
            A.w * B.y - A.x * B.z + A.y * B.w + A.z * B.x,
            A.w * B.z + A.x * B.y - A.y * B.x + A.z * B.w);
    }

    // Rotate a vector by a (unit) quaternion: v + 2w(q x v) + 2 q x (q x v).
    template<std::floating_point T>
    constexpr TVec<T, 3> operator*(const TQuat<T>& Q, const TVec<T, 3>& V)
    {
        const TVec<T, 3> U(Q.x, Q.y, Q.z);
        const TVec<T, 3> T1 = Math::Cross(U, V) * T(2);
        return V + T1 * Q.w + Math::Cross(U, T1);
    }

    template<std::floating_point T>
    constexpr TQuat<T> operator*(const TQuat<T>& Q, T S)
    {
        return TQuat<T>(Q.w * S, Q.x * S, Q.y * S, Q.z * S);
    }

    template<std::floating_point T>
    constexpr TQuat<T> operator+(const TQuat<T>& A, const TQuat<T>& B)
    {
        return TQuat<T>(A.w + B.w, A.x + B.x, A.y + B.y, A.z + B.z);
    }

    template<std::floating_point T>
    constexpr TQuat<T> operator-(const TQuat<T>& A, const TQuat<T>& B)
    {
        return TQuat<T>(A.w - B.w, A.x - B.x, A.y - B.y, A.z - B.z);
    }

    template<std::floating_point T>
    constexpr TQuat<T> operator-(const TQuat<T>& Q)
    {
        return TQuat<T>(-Q.w, -Q.x, -Q.y, -Q.z);
    }

    template<std::floating_point T>
    constexpr bool operator==(const TQuat<T>& A, const TQuat<T>& B)
    {
        return A.x == B.x && A.y == B.y && A.z == B.z && A.w == B.w;
    }

    template<std::floating_point T>
    constexpr bool operator!=(const TQuat<T>& A, const TQuat<T>& B)
    {
        return !(A == B);
    }

    REFLECT(NoCSharp, CSharpValueMirror)
    using FQuat = TQuat<float>;

    // Not reflected, always defined.
    using FDoubleQuat = TQuat<double>;
}

namespace Lumina::Math
{
    template<std::floating_point T>
    [[nodiscard]] constexpr T Dot(const TQuat<T>& A, const TQuat<T>& B)
    {
        return A.x * B.x + A.y * B.y + A.z * B.z + A.w * B.w;
    }

    template<std::floating_point T>
    [[nodiscard]] constexpr T LengthSquared(const TQuat<T>& Q)
    {
        return Dot(Q, Q);
    }

    template<std::floating_point T>
    [[nodiscard]] constexpr T Length(const TQuat<T>& Q)
    {
        return Sqrt(LengthSquared(Q));
    }

    template<std::floating_point T>
    [[nodiscard]] constexpr TQuat<T> Normalize(const TQuat<T>& Q)
    {
        const T Len = Length(Q);
        return Len > T(0) ? Q * (T(1) / Len) : TQuat<T>::Identity();
    }

    template<std::floating_point T>
    [[nodiscard]] constexpr TQuat<T> Conjugate(const TQuat<T>& Q)
    {
        return TQuat<T>(Q.w, -Q.x, -Q.y, -Q.z);
    }

    template<std::floating_point T>
    [[nodiscard]] constexpr TQuat<T> Inverse(const TQuat<T>& Q)
    {
        const T LenSq = LengthSquared(Q);
        const TQuat<T> Conj = Conjugate(Q);
        return LenSq > T(0) ? Conj * (T(1) / LenSq) : TQuat<T>::Identity();
    }

    template<std::floating_point T>
    [[nodiscard]] constexpr TQuat<T> FromAxisAngle(const TVec<T, 3>& Axis, T AngleRadians)
    {
        const T Half = AngleRadians * T(0.5);
        const T S = Sin(Half);
        const TVec<T, 3> A = Normalize(Axis) * S;
        return TQuat<T>(Cos(Half), A.x, A.y, A.z);
    }

    // Euler angles (radians) as (pitch=x, yaw=y, roll=z).
    template<std::floating_point T>
    [[nodiscard]] constexpr TVec<T, 3> EulerAngles(const TQuat<T>& Q)
    {
        const T Pitch = Atan2(T(2) * (Q.y * Q.z + Q.w * Q.x), Q.w * Q.w - Q.x * Q.x - Q.y * Q.y + Q.z * Q.z);
        const T SinYaw = static_cast<T>(-2) * (Q.x * Q.z - Q.w * Q.y);
        const T Yaw = Asin(SinYaw < T(-1) ? T(-1) : (SinYaw > T(1) ? T(1) : SinYaw));
        const T Roll = Atan2(T(2) * (Q.x * Q.y + Q.w * Q.z), Q.w * Q.w + Q.x * Q.x - Q.y * Q.y - Q.z * Q.z);
        return TVec<T, 3>(Pitch, Yaw, Roll);
    }

    // Yaw about world up, then pitch, then roll, as (pitch=x, yaw=y, roll=z) radians, so a heading spans the full circle.
    template<std::floating_point T>
    [[nodiscard]] constexpr TQuat<T> FromYawFirstEuler(const TVec<T, 3>& EulerRadians)
    {
        return FromAxisAngle(TVec<T, 3>(T(0), T(1), T(0)), EulerRadians.y)
             * FromAxisAngle(TVec<T, 3>(T(1), T(0), T(0)), EulerRadians.x)
             * FromAxisAngle(TVec<T, 3>(T(0), T(0), T(1)), EulerRadians.z);
    }

    // The inverse of FromYawFirstEuler, singular only looking straight up or down rather than along a world axis.
    template<std::floating_point T>
    [[nodiscard]] constexpr TVec<T, 3> YawFirstEulerAngles(const TQuat<T>& Q)
    {
        const T SinPitch = T(2) * (Q.w * Q.x - Q.y * Q.z);
        const T Pitch = Asin(SinPitch < T(-1) ? T(-1) : (SinPitch > T(1) ? T(1) : SinPitch));
        const T Yaw   = Atan2(T(2) * (Q.x * Q.z + Q.w * Q.y), T(1) - T(2) * (Q.x * Q.x + Q.y * Q.y));
        const T Roll  = Atan2(T(2) * (Q.x * Q.y + Q.w * Q.z), T(1) - T(2) * (Q.x * Q.x + Q.z * Q.z));
        return TVec<T, 3>(Pitch, Yaw, Roll);
    }

    // Double cover means -Q is the same orientation, so the sign of the dot carries no information.
    template<std::floating_point T>
    [[nodiscard]] constexpr bool IsSameRotation(const TQuat<T>& A, const TQuat<T>& B, T Epsilon = T(1e-6))
    {
        return Abs(Dot(A, B)) >= T(1) - Epsilon;
    }

    template<std::floating_point T>
    [[nodiscard]] constexpr TQuat<T> Slerp(const TQuat<T>& A, const TQuat<T>& B, T Alpha)
    {
        T CosTheta = Dot(A, B);
        TQuat<T> End = B;

        // Take the shorter arc.
        if (CosTheta < T(0))
        {
            End = -B;
            CosTheta = -CosTheta;
        }

        // Nearly parallel: fall back to normalized lerp to avoid div-by-zero.
        if (CosTheta > T(1) - T(Math::kKindaSmallNumber))
        {
            return Normalize(A + (End + (-A)) * Alpha);
        }

        const T Theta = Acos(CosTheta);
        const T SinTheta = Sin(Theta);
        const T WA = Sin((T(1) - Alpha) * Theta) / SinTheta;
        const T WB = Sin(Alpha * Theta) / SinTheta;
        return A * WA + End * WB;
    }

    template<std::floating_point T>
    [[nodiscard]] constexpr TVec<T, 3> Rotate(const TQuat<T>& Q, const TVec<T, 3>& V)
    {
        return Q * V;
    }

    // Pointer to contiguous x,y,z,w (GPU upload / interop).
    template<std::floating_point T> [[nodiscard]] const T* ValuePtr(const TQuat<T>& Q) { return &Q.x; }
    template<std::floating_point T> [[nodiscard]] T*       ValuePtr(TQuat<T>& Q)       { return &Q.x; }
}

#if defined(_MSC_VER)
    #pragma warning(pop)
#endif
