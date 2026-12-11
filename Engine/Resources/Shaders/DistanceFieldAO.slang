#pragma once
#include "Includes/SceneGlobals.slang"
#include "Includes/GlobalRHI.slang"
#include "Includes/WorldDistanceField.slang"
#include "Includes/DistanceFieldGrid.slang"
#include "Includes/GBuffer.slang"
#include "Includes/TerrainHeightfield.slang"

// Sky visibility from cones traced through the world distance field and the moving casters it leaves out, at half resolution, with the bent normal's lean.

// Mirror of Lumina::FDistanceFieldAOArgs.
struct FPushConstants
{
    uint2         OutputSize;
    uint2         DepthSize;
    FTexture2D     Depth;
    FTexture2D     GBufferB;
    FTexture2DUInt SlotImage;   // slot + 1 per pixel from the classify count, 0 where nothing deferred shades it
    FRWTexture2D   Output;
    float         MaxDistance;
    float         ViewDistance;
    FWorldDistanceField Field;
    uint          bMovers;
    uint          _Pad0;
    // The moving casters, binned over columns around the camera, each at this frame's transform.
    FDFObjectGrid Movers;
};
FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

// One cone along the normal and a ring of eight, every one clear of the tangent plane so open ground stays fully lit.
static const uint  kNumCones        = 9u;
static const float kConeTanHalf     = 0.55;
static const float kRingCosPolar    = 0.6427876;
static const float kRingSinPolar    = 0.7660444;
// Occlusion fades in from this share of the reach, so the reach has no hard edge.
static const float kFadeStartFraction = 0.25;
// The environment below the horizon already stands for the ground, so a cone this far down counts no occluder it finds.
static const float kGroundConeY = -0.3;
static const float kSkyConeY    = 0.1;
// The ring is cosine weighted against the center cone, and both share one solid angle.
static const float kRingWeight      = kRingCosPolar;
static const float kTotalConeWeight = 1.0 + 8.0 * kRingWeight;

float3 ConeDirection(uint Cone, float3 N, float3 T, float3 B)
{
    if (Cone == 0u)
    {
        return N;
    }
    // N, T and B are orthonormal and the polar cosine and sine square to one, so the sum is already unit length.
    const float Phi = float(Cone - 1u) * (2.0 * 3.14159265 / 8.0);
    return N * kRingCosPolar + (T * cos(Phi) + B * sin(Phi)) * kRingSinPolar;
}

// Fixed sample distances rather than sphere tracing, so the nearest approach a cone finds moves smoothly with the receiver.
static const uint kSkyConeSteps = 10u;

// Every cone of a pixel shares its start and reach, so the march schedule is built once for all of them.
struct FSkyConeSchedule
{
    float Start;
    float StepRatio;
    float FadeStart;
    float InvFade;
};

FSkyConeSchedule MakeSkyConeSchedule(float Start, float MaxDistance, float FadeStart)
{
    FSkyConeSchedule Schedule;
    Schedule.Start     = Start;
    Schedule.StepRatio = pow(MaxDistance / Start, 1.0 / float(kSkyConeSteps - 1u));
    Schedule.FadeStart = FadeStart;
    Schedule.InvFade   = 1.0 / max(MaxDistance - FadeStart, 1e-4);
    return Schedule;
}

// A pixel traces at most this many moving casters, the first it finds in its cell.
static const uint kMaxPixelMovers = 16u;

static const uint kGroupThreads = 64u;

// Kept in groupshared rather than a per-thread array, which the cone loop otherwise copies through local memory for every cone.
groupshared uint gPixelMovers[kMaxPixelMovers * kGroupThreads];

// The moving casters a pixel's cones can reach, gathered once from the receiver's cell since every cone stays within its reach of the receiver.
struct FPixelMovers
{
    uint Thread;
    uint Count;

    uint Object(uint Index) { return gPixelMovers[Index * kGroupThreads + Thread]; }
};

FPixelMovers GatherPixelMovers(FDFObjectGrid* Movers, float3 Receiver, float Reach, uint Thread)
{
    FPixelMovers Out;
    Out.Thread = Thread;
    Out.Count  = 0u;
    const int2 Cell = Movers.CellAt(Receiver);
    if (any(Cell < 0) || any(Cell >= int(Movers.Dimension)))
    {
        return Out;
    }
    const uint CellIndex = uint(Cell.y) * Movers.Dimension + uint(Cell.x);
    const uint End       = min(Movers.CellCounts.Get(CellIndex + 1u), Movers.CellItems.Count);
    [loop]
    for (uint Item = Movers.CellCounts.Get(CellIndex); Item < End && Out.Count < kMaxPixelMovers; ++Item)
    {
        const uint   ObjectIndex = Movers.CellItems.Get(Item);
        const float4 Sphere      = Movers.Objects.Get(ObjectIndex).Sphere;
        if (length(Receiver - Sphere.xyz) - Sphere.w < Reach)
        {
            gPixelMovers[Out.Count * kGroupThreads + Thread] = ObjectIndex;
            ++Out.Count;
        }
    }
    return Out;
}

// Which of the pixel's movers come within a cone's widest radius of its axis, so the march samples only those.
uint ConeMoverMask(FDFObjectGrid* Movers, FPixelMovers Candidates, float3 Origin, float3 Dir, float MaxDistance)
{
    uint Mask = 0u;
    [loop]
    for (uint Index = 0u; Index < Candidates.Count; ++Index)
    {
        const float4 Sphere = Movers.Objects.Get(Candidates.Object(Index)).Sphere;
        const float  Along  = clamp(dot(Sphere.xyz - Origin, Dir), 0.0, MaxDistance);
        if (length(Origin + Dir * Along - Sphere.xyz) - Sphere.w < Along * kConeTanHalf + 0.25)
        {
            Mask |= 1u << Index;
        }
    }
    return Mask;
}

// Distance to the nearest of the cone's movers within Reach of P, past which the cone cannot see it.
float MoverDistance(FDFObjectGrid* Movers, FPixelMovers Candidates, uint Mask, float3 P, float Reach)
{
    float Distance = 1.0e6;
    [loop]
    while (Mask != 0u)
    {
        const uint Index = firstbitlow(Mask);
        Mask &= Mask - 1u;
        FDFObject* Object = Movers.Objects.At(Candidates.Object(Index));
        const float4 Sphere = Object.Sphere;
        const float  Gap    = length(P - Sphere.xyz) - Sphere.w;
        if (Gap >= Reach)
        {
            continue;
        }
        // A cone twice a mover's width cannot resolve its shape, so its bounding sphere stands in for the field and its fetches.
        if (Sphere.w * 2.0 <= Reach)
        {
            Distance = min(Distance, Gap);
            continue;
        }
        // Held a voxel off its own surface, so a mover shading itself does not read its bake's error as an occluder.
        const FDFObject Full = *Object;
        Distance = min(Distance, CasterDistance(Full, P) + Full.VoxelSize);
    }
    return Distance;
}

float TraceSkyCone(FWorldDistanceField* Field, FDFObjectGrid* Movers, FPixelMovers Candidates, float3 Origin, float3 Dir, FSkyConeSchedule Schedule, float MaxDistance, uint ReceiverLevel)
{
    const float Start     = Schedule.Start;
    const float StepRatio = Schedule.StepRatio;
    const float FadeStart = Schedule.FadeStart;
    const float InvFade   = Schedule.InvFade;

    // A level stores distances clamped to its band, so a cone wider than the band less the voxel a trilinear read blends reads a coarser level, each doubling the voxel.
    const float LevelScale = kConeTanHalf / ((kWorldDFBandVoxels - 1.0) * WorldDFVoxelSize(Field, 0u));

    const uint MoverMask = Candidates.Count > 0u ? ConeMoverMask(Movers, Candidates, Origin, Dir, MaxDistance) : 0u;

    float Visibility = 1.0;
    float t          = Start;
    uint  Level      = ReceiverLevel;
    [loop]
    for (uint Step = 0; Step < kSkyConeSteps && Visibility > 0.0; ++Step, t *= StepRatio)
    {
        Level = max(Level, uint(max(ceil(log2(t * LevelScale)), 0.0)));
        const float3 P = Origin + Dir * t;
        float Distance = WorldDFSample(Field, P, Level);
        if (Level >= kWorldDFLevels)
        {
            break;
        }
        if (MoverMask != 0u)
        {
            Distance = min(Distance, MoverDistance(Movers, Candidates, MoverMask, P, t * kConeTanHalf));
        }
        const float Cone = saturate(Distance / (t * kConeTanHalf));
        Visibility = min(Visibility, lerp(Cone, 1.0, saturate((t - FadeStart) * InvFade)));
    }
    return Visibility;
}

void StoreOpen(uint2 Pixel)
{
    Pass().Output[Pixel] = float4(1.0, EncodeBentNormalOffset(float3(0.0, 0.0, 0.0)));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ComputeMain(uint3 DTid : SV_DispatchThreadID, uint GroupIndex : SV_GroupIndex)
{
    const uint2 Pixel = DTid.xy;
    if (any(Pixel >= Pass().OutputSize))
    {
        return;
    }

    // The upsample compares against the same full resolution texel, so the trace stands on it too.
    const int2  Texel = int2(min(Pixel * 2u, Pass().DepthSize - 1u));
    const float Raw   = Pass().Depth.Load(int3(Texel, 0)).r;
    if (Raw <= 0.0)
    {
        StoreOpen(Pixel);
        return;
    }

    const float2 DepthSize = float2(Pass().DepthSize);
    const float2 UV        = (float2(Texel) + 0.5) / DepthSize;
    const float3 ViewPos   = ReconstructViewPos(UV, Raw, GetInverseCameraProjection());
    const float3 P         = LiftOntoTerrains(mul(GetInverseCameraView(), float4(ViewPos, 1.0)).xyz);
    const float  Distance  = length(P - GetCameraPosition());

    FWorldDistanceField* Field = &Pass().Field;
    FDFObjectGrid* Movers = &Pass().Movers;
    const uint ReceiverLevel = WorldDFLevelAt(Field, P);
    if (Distance >= Pass().ViewDistance || ReceiverLevel >= kWorldDFLevels)
    {
        StoreOpen(Pixel);
        return;
    }

    // The stored normal for deferred pixels, since depth's own normal follows a low poly mesh's facets.
    const float3 N = Pass().SlotImage.Load(Texel) != 0u
        ? normalize(OctDecode01(Pass().GBufferB.Load(int3(Texel, 0)).rg))
        : normalize(mul((float3x3)GetInverseCameraView(), GeometricViewNormal(Pass().Depth, Texel, Raw, ViewPos, DepthSize)));
    const float3 Ref = abs(N.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 T   = normalize(cross(Ref, N));
    const float3 B   = cross(N, T);

    // Trilinear reads of a flat receiver's own distance are exact, so its cones clear it from half a voxel out without leaving the surface.
    const float3 Origin      = P + N * (0.02 + Distance * 0.001);
    const float  MaxDistance = Pass().MaxDistance;
    const float  FadeStart   = MaxDistance * kFadeStartFraction;
    const float  Start       = min(0.5 * WorldDFVoxelSize(Field, ReceiverLevel), MaxDistance * 0.5);

    const FSkyConeSchedule Schedule = MakeSkyConeSchedule(Start, MaxDistance, FadeStart);
    FPixelMovers Candidates;
    Candidates.Thread = GroupIndex;
    Candidates.Count  = 0u;
    if (Pass().bMovers != 0u)
    {
        Candidates = GatherPixelMovers(Movers, Origin, MaxDistance * (1.0 + kConeTanHalf), GroupIndex);
    }
    // Rolled, since unrolling inlines the whole march once per cone and the register count then caps occupancy.
    float  Visibility = 0.0;
    float3 Bent       = float3(0.0, 0.0, 0.0);
    [loop]
    for (uint Cone = 0u; Cone < kNumCones; ++Cone)
    {
        // A cone this far down counts as open whatever it finds, so it is not traced.
        const float3 Dir    = ConeDirection(Cone, N, T, B);
        const float  Traced = Dir.y > kGroundConeY ? TraceSkyCone(Field, Movers, Candidates, Origin, Dir, Schedule, MaxDistance, ReceiverLevel) : 1.0;
        const float  Open   = lerp(1.0, Traced, smoothstep(kGroundConeY, kSkyConeY, Dir.y));
        const float  Weight = (Cone == 0u ? 1.0 : kRingWeight) * Open;
        Visibility += Weight;
        Bent       += Dir * Weight;
    }
    Visibility /= kTotalConeWeight;

    // An open ring sums back to N, so the lean is only what the occluders took away.
    const float  BentLength = length(Bent);
    const float3 Lean       = BentLength > 1e-4 ? Bent / BentLength - N : float3(0.0, 0.0, 0.0);
    const float  Fade       = saturate((Distance - Pass().ViewDistance * 0.9) / (Pass().ViewDistance * 0.1));
    Pass().Output[Pixel] = float4(lerp(Visibility, 1.0, Fade), EncodeBentNormalOffset(Lean * (1.0 - Fade)));
}
