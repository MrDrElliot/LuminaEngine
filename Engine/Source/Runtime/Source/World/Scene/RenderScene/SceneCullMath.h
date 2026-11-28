#pragma once

#include "SceneRenderTypes.h"
#include "Core/Math/SIMD/SIMD.h"

#include <limits>

namespace Lumina::SceneCull
{
    // PackImpostorRotation for 8 quaternions, bit-identical, with the same multiply then add order so nothing fuses differently.
    inline SIMD::VInt8 PackImpostorRotation8(const SIMD::VQuat8& Q)
    {
        using namespace SIMD;
        VInt8 Largest = VInt8::Zero();
        VFloat8 Best = Abs(Q.X);
        const VFloat8 Components[3] = { Q.Y, Q.Z, Q.W };
        for (int32 i = 0; i < 3; ++i)
        {
            const VFloat8 Bigger = CmpGt(Abs(Components[i]), Best);
            Largest = Select(AsInt(Bigger), VInt8::Broadcast(i + 1), Largest);
            Best = Select(Bigger, Abs(Components[i]), Best);
        }

        const VInt8 One = VInt8::Broadcast(1);
        const VInt8 Two = VInt8::Broadcast(2);
        const VFloat8 IsX = AsFloat(CmpEq(Largest, VInt8::Zero()));
        const VFloat8 IsY = AsFloat(CmpEq(Largest, One));
        const VFloat8 IsZ = AsFloat(CmpEq(Largest, Two));
        const VFloat8 LargestValue = Select(IsX, Q.X, Select(IsY, Q.Y, Select(IsZ, Q.Z, Q.W)));
        const VFloat8 Sign = Select(CmpLt(LargestValue, VFloat8::Zero()), VFloat8::Broadcast(-1.0f), VFloat8::Broadcast(1.0f));

        // The kept components in index order, skipping the largest.
        const VFloat8 First  = Select(IsX, Q.Y, Q.X);
        const VFloat8 Second = Select(Or(IsX, IsY), Q.Z, Q.Y);
        const VFloat8 Third  = Select(AsFloat(CmpGt(Largest, Two)), Q.Z, Q.W);

        const auto Quantize = [&](VFloat8 C)
        {
            const VFloat8 Unit = Min(Max((C * Sign) * VFloat8::Broadcast(0.70710678f) + VFloat8::Broadcast(0.5f), VFloat8::Zero()), VFloat8::Broadcast(1.0f));
            return ToInt(Unit * VFloat8::Broadcast(1023.0f) + VFloat8::Broadcast(0.5f));
        };
        return Or(Or(ShiftLeft<30>(Largest), ShiftLeft<20>(Quantize(First))), Or(ShiftLeft<10>(Quantize(Second)), Quantize(Third)));
    }

    // Conservative distance bounds of the active slots in [First, End), which the instance cull tests a whole block against.
    inline FInstanceBlockBounds ComputeInstanceBlockBounds(const FInstanceCullEntry* Entries, uint32 First, uint32 End, bool bAlwaysScan)
    {
        constexpr uint32 ActiveBit   = (uint32)EInstanceFlags::Active << 16;
        constexpr uint32 NoCullBit   = (uint32)EInstanceFlags::IgnoreOcclusionCulling << 16;
        constexpr float  Unreachable = -1.0f;

        FVector3 Lo(std::numeric_limits<float>::max());
        FVector3 Hi(-std::numeric_limits<float>::max());
        float Reach      = Unreachable;
        bool  bUnbounded = bAlwaysScan;
        for (uint32 Slot = First; Slot < End; ++Slot)
        {
            const FInstanceCullEntry& Entry = Entries[Slot];
            if ((Entry.DrawIDAndFlags & ActiveBit) == 0u)
            {
                continue;
            }

            // Matches the instance test, which skips the distance cut for these.
            bUnbounded = bUnbounded || (Entry.DrawIDAndFlags & NoCullBit) != 0u || Entry.MaxDrawDistance <= 0.0f;

            const FVector3 Center(Entry.SphereBounds);
            const FVector3 Radius(Entry.SphereBounds.w);
            Lo    = Math::Min(Lo, Center - Radius);
            Hi    = Math::Max(Hi, Center + Radius);
            Reach = Math::Max(Reach, Entry.MaxDrawDistance);
        }

        FInstanceBlockBounds Out;
        Out.bAlwaysScan = bUnbounded ? 1u : 0u;
        Out.Reach       = Reach;
        Out.Min         = Reach < 0.0f ? FVector3(0.0f) : Lo;
        Out.Max         = Reach < 0.0f ? FVector3(0.0f) : Hi;
        return Out;
    }

    // True when an active caster in [First, End) has a distance field, which is all the sun's distance-field cull looks at.
    inline bool BlockHasDistanceFieldCaster(const FInstanceCullEntry* Entries, uint32 First, uint32 End)
    {
        constexpr uint32 Required = ((uint32)EInstanceFlags::Active | (uint32)EInstanceFlags::CastShadow |
                                     (uint32)EInstanceFlags::HasDistanceField) << 16;
        for (uint32 Slot = First; Slot < End; ++Slot)
        {
            if ((Entries[Slot].DrawIDAndFlags & Required) == Required)
            {
                return true;
            }
        }
        return false;
    }

    // The local sphere carried through Transform, its radius grown by the largest axis scale.
    FORCEINLINE FVector4 TransformSphere(const FMatrix4& Transform, const FVector3& LocalCenter, float LocalRadius)
    {
        const FVector3 X(Transform[0]);
        const FVector3 Y(Transform[1]);
        const FVector3 Z(Transform[2]);
        const FVector3 Center = X * LocalCenter.x + Y * LocalCenter.y + Z * LocalCenter.z + FVector3(Transform[3]);
        const float ScaleSq = Math::Max(Math::Max(Math::Dot(X, X), Math::Dot(Y, Y)), Math::Dot(Z, Z));
        return FVector4(Center, LocalRadius * Math::Sqrt(ScaleSq));
    }

    // A jump in position or a sharp turn between two frames of one view, either of which leaves its history showing another view.
    inline bool IsCameraCut(const FCullView& Previous, const FCullView& Current)
    {
        constexpr float CutDistance = 10.0f;
        // cos 60 degrees, twice the per-frame turn of a 1800 degree per second flick at 60 Hz.
        constexpr float CutMinFacingDot = 0.5f;
        const FVector3 PreviousFacing(Previous.FrustumPlanes[FFrustum::FRONT]);
        const FVector3 CurrentFacing(Current.FrustumPlanes[FFrustum::FRONT]);
        return Math::Length(FVector3(Current.ViewOriginAndFlags) - FVector3(Previous.ViewOriginAndFlags)) > CutDistance
            || Math::Dot(CurrentFacing, PreviousFacing) < CutMinFacingDot;
    }
}
