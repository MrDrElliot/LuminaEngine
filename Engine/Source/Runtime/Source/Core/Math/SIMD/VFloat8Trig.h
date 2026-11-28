#pragma once
#include <limits>
#include "VInt8.h"

// Inverse trig on 8 lanes, within 4 float ulps of libm so vector and scalar paths agree.

namespace Lumina::SIMD
{
    namespace TrigDetail8
    {
        inline constexpr float kPi       = 3.14159265358979323846f;
        inline constexpr float kHalfPi   = 1.57079632679489661923f;
        inline constexpr float kQuarterPi = 0.78539816339744830962f;

        FORCEINLINE VFloat8 SignBit(VFloat8 A) { return And(A, VFloat8::Broadcast(-0.0f)); }

        // All ones where the sign bit is set, so -0 counts as negative the way libm's quadrant rules need.
        FORCEINLINE VFloat8 SignMask(VFloat8 A) { return AsFloat(ShiftRightArithmetic<31>(AsInt(A))); }

        // Cephes atanf for X >= 0, reduced so the polynomial only sees [0, tan(pi / 8)].
        FORCEINLINE VFloat8 AtanNonNegative(VFloat8 X)
        {
            const VFloat8 One = VFloat8::Broadcast(1.0f);
            const VFloat8 Big = CmpGt(X, VFloat8::Broadcast(2.414213562373095f));
            const VFloat8 Mid = AndNot(Big, CmpGt(X, VFloat8::Broadcast(0.4142135623730950f)));

            const VFloat8 Offset = Select(Big, VFloat8::Broadcast(kHalfPi), And(Mid, VFloat8::Broadcast(kQuarterPi)));
            const VFloat8 Reduced = Select(Big, -One / X, Select(Mid, (X - One) / (X + One), X));

            const VFloat8 Z = Reduced * Reduced;
            VFloat8 P = MulAdd(VFloat8::Broadcast(8.05374449538e-2f), Z, VFloat8::Broadcast(-1.38776856032e-1f));
            P = MulAdd(P, Z, VFloat8::Broadcast(1.99777106478e-1f));
            P = MulAdd(P, Z, VFloat8::Broadcast(-3.33329491539e-1f));
            return Offset + MulAdd(P * Z, Reduced, Reduced);
        }
    }

    [[nodiscard]] FORCEINLINE VFloat8 Atan(VFloat8 T)
    {
        return Xor(TrigDetail8::AtanNonNegative(Abs(T)), TrigDetail8::SignBit(T));
    }

    // Matches libm's quadrants, signed zeros and infinities included.
    [[nodiscard]] FORCEINLINE VFloat8 Atan2(VFloat8 Y, VFloat8 X)
    {
        using namespace TrigDetail8;
        const VFloat8 Zero = VFloat8::Zero();
        const VFloat8 Infinity = VFloat8::Broadcast(std::numeric_limits<float>::infinity());
        const VFloat8 YSign = SignBit(Y);
        const VFloat8 XNegative = SignMask(X);

        // Two infinities divide to NaN, while libm reads them as a diagonal, so the ratio becomes a signed 1.
        const VFloat8 BothInfinite = And(CmpEq(Abs(Y), Infinity), CmpEq(Abs(X), Infinity));
        const VFloat8 Ratio = Select(BothInfinite, Or(VFloat8::Broadcast(1.0f), Xor(YSign, SignBit(X))), Y / X);

        const VFloat8 Angle = Atan(Ratio);
        const VFloat8 Result = Select(XNegative, Angle + Or(VFloat8::Broadcast(kPi), YSign), Angle);

        // 0 / 0 is NaN, but libm gives a signed 0 or pi by the sign of X.
        const VFloat8 BothZero = And(CmpEq(Y, Zero), CmpEq(X, Zero));
        const VFloat8 ZeroResult = Or(And(XNegative, VFloat8::Broadcast(kPi)), YSign);
        return Select(BothZero, ZeroResult, Result);
    }

    // NaN outside [-1, 1], like libm.
    [[nodiscard]] FORCEINLINE VFloat8 Asin(VFloat8 S)
    {
        const VFloat8 One = VFloat8::Broadcast(1.0f);
        return Atan2(S, Sqrt((One - S) * (One + S)));
    }

    // The half-angle form keeps full precision near 1, where 1 - C * C cancels.
    [[nodiscard]] FORCEINLINE VFloat8 Acos(VFloat8 C)
    {
        const VFloat8 One = VFloat8::Broadcast(1.0f);
        return VFloat8::Broadcast(2.0f) * Atan2(Sqrt(One - C), Sqrt(One + C));
    }
}
