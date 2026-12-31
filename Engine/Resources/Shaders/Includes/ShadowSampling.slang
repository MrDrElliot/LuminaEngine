#pragma once
#include "SceneGlobals.slang"
#include "CloudCommon.slang"
#include "VirtualShadow.slang"

// A shadow map read through the comparison sampler, or point sampled for its raw depth.
struct FShadowTex
{
    FTexture2D Tex;

    float  SampleCmp(float2 UV, float Ref)          { return Tex.SampleCmp(Samplers::Shadow, UV, Ref); }
    float  SampleCmpLevelZero(float2 UV, float Ref) { return Tex.SampleCmpLevelZero(Samplers::Shadow, UV, Ref); }
    float4 SampleLevel(float2 UV, float Lod)        { return Tex.SampleLevel(Samplers::PointClamp, UV, Lod); }
    void   GetDimensions(out uint W, out uint H)    { Tex.GetDimensions(W, H); }
};

FShadowTex ShadowAtlas()   { return { GetSceneRoot().ShadowAtlasTexture }; }

struct FCubemapCoord
{
    int Face;
    float2 UV;
};

// Face of the point-light shadow cube a direction falls in, and its UV within that face.
FCubemapCoord DirectionToCubemapCoord(float3 Dir)
{
    FCubemapCoord Result;

    float3 AbsDir = abs(Dir);

    // Exclusive picks, so a two-axis tie selects exactly one face.
    float IsXMax = (AbsDir.x >= AbsDir.y && AbsDir.x >= AbsDir.z) ? 1.0 : 0.0;
    float IsYMax = (IsXMax == 0.0 && AbsDir.y >= AbsDir.z) ? 1.0 : 0.0;
    float IsZMax = 1.0 - IsXMax - IsYMax;

    if (IsXMax > 0.0)
    {
        Result.Face = Dir.x >= 0.0 ? 0 : 1;
    }
    else if (IsYMax > 0.0)
    {
        Result.Face = Dir.y >= 0.0 ? 2 : 3;
    }
    else
    {
        Result.Face = Dir.z >= 0.0 ? 4 : 5;
    }

    float2 UVX = float2( sign(Dir.x) * Dir.z,  Dir.y)                / AbsDir.x;
    float2 UVY = float2(-Dir.x,                -sign(Dir.y) * Dir.z) / AbsDir.y;
    float2 UVZ = float2(-sign(Dir.z) * Dir.x,   Dir.y)                / AbsDir.z;

    Result.UV = IsXMax * UVX + IsYMax * UVY + IsZMax * UVZ;
    Result.UV = Result.UV * 0.5 + 0.5;

    return Result;
}

// Only the shadowed directional light exists, and the cloud map is built along its direction.
float SampleDirectionalCloudShadow(float3 FragmentPos)
{
    return CloudShadow_Sample(Scene().FogCloudShadow, FragmentPos, Scene().FogCloudShadowCenter, Scene().FogCloudShadowExtent);
}

// One compare in a local light's own map, where a spot light has one atlas tile and a point light six picked by the ray from it.
float SampleLocalShadowPoint(FLight Light, float3 WorldPos)
{
    if (Light.ShadowDataIndex == INDEX_NONE)
    {
        return 1.0;
    }
    uint Face = HasFlag(Light.Flags, ELightFlags::Spot)
              ? 0u
              : uint(DirectionToCubemapCoord(WorldPos - Light.Position).Face);

    FLightShadow Tile = GetShadowTile(Light.ShadowDataIndex, Face);
    if (Tile.ShadowMapIndex < 0)
    {
        return 1.0;
    }
    float4x4 VP = GetShadowViewProjection(Light.ShadowDataIndex, Face);
    float4   SC = mul(VP, float4(WorldPos, 1.0));
    float3   P  = SC.xyz / max(SC.w, 1e-6);
    if (P.z < 0.0 || P.z > 1.0)
    {
        return 1.0;
    }
    float2 UV  = saturate(P.xy * 0.5 + 0.5);
    float2 AUV = Tile.AtlasUVOffset + UV * Tile.AtlasUVScale;
    return ShadowAtlas().SampleCmpLevelZero(AUV, P.z - 0.0005);
}

// One compare at the finest resident shadow level, for fog, particles and other points with no surface to filter across.
float SampleSunShadowPoint(FLight Light, float3 WorldPos)
{
    return Light.ShadowDataIndex == INDEX_NONE ? 1.0 : SampleVirtualShadowPoint(WorldPos);
}

// Screen pixels a view-space length spans at this depth.
float ContactReachPixels(float Reach, float ViewZ, float ScreenHeight)
{
    return Reach * abs(GetCameraProjection()[1][1]) * 0.5 * ScreenHeight / max(abs(ViewZ), 1e-4);
}

static const uint kContactBayer[16] = { 0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u };

// Every 4x4 block holds each of these start offsets once, so a 4x4 box over the result averages all sixteen.
float OrderedContactJitter(int2 Pixel)
{
    return (float(kContactBayer[(Pixel.y & 3) * 4 + (Pixel.x & 3)]) + 0.5) / 16.0;
}

// Light this close to the surface's own plane finds the neighboring facets of a faceted mesh, which read as thin false shadow lines.
static const float kContactGrazingNdotL = 0.2;

// The surface's own lighting is already dark at grazing angles, so the contact term fades out there rather than etching its facets.
float ContactGrazingWeight(float NdotL)
{
    return smoothstep(0.0, kContactGrazingNdotL, NdotL);
}

// The receiver's true plane from the nearer neighbor on each axis, which is the one less likely to lie across an edge.
float3 DepthPlaneNormal(FTexture2D Depth, int2 Pixel, float Raw, float3 ViewP, float2 Size)
{
    const int2   Last = int2(Size) - 1;
    const float2 H    = float2(Depth.Load(int3(max(Pixel.x - 1, 0), Pixel.y, 0)).r, Depth.Load(int3(min(Pixel.x + 1, Last.x), Pixel.y, 0)).r);
    const float2 V    = float2(Depth.Load(int3(Pixel.x, max(Pixel.y - 1, 0), 0)).r, Depth.Load(int3(Pixel.x, min(Pixel.y + 1, Last.y), 0)).r);

    // A clamped tap at the screen edge is the pixel itself, so that side never wins.
    const int HSign = Pixel.x >= Last.x || (Pixel.x > 0 && abs(H.x - Raw) < abs(H.y - Raw)) ? -1 : 1;
    const int VSign = Pixel.y >= Last.y || (Pixel.y > 0 && abs(V.x - Raw) < abs(V.y - Raw)) ? -1 : 1;

    const float4x4 InvProj = GetInverseCameraProjection();
    const float3 ViewH = ReconstructViewPos((float2(Pixel + int2(HSign, 0)) + 0.5) / Size, HSign < 0 ? H.x : H.y, InvProj);
    const float3 ViewV = ReconstructViewPos((float2(Pixel + int2(0, VSign)) + 0.5) / Size, VSign < 0 ? V.x : V.y, InvProj);
    return normalize(cross(float(VSign) * (ViewV - ViewP), float(HSign) * (ViewH - ViewP)));
}

// Depth an occluder may extend behind its front face, as a fraction of view depth, never under the pixels a depth edge smears across.
static const float kContactThicknessPerMeter = 0.005;
static const float kContactThicknessPixels   = 2.0;

// Extra occluder depth allowed per meter the ray has traveled, which is how far a solid's face stands in front of a ray passing behind it.
static const float kContactThicknessSlope = 1.0;

// Share of the reach over which a hit fades out, so the far end of the march draws no line.
static const float kContactFadeStart = 0.5;

// Strides up to this many pixels still land on every pixel the ray crosses, so they take no jitter and need no filter.
static const float kContactUnitStride = 1.5;

// The least occlusion a march with jittered strides reports, one step of an 8-bit mask.
static const float kContactJitteredMark = 1.0 / 255.0;

// Marches the depth buffer a pixel at a time near the receiver, whose plane PlaneN the ray may leave on either side so a card never shadows itself.
float2 ContactShadow(float3 ViewPos, float3 PlaneN, float3 ViewL, float Jitter, float Reach, uint Steps)
{
    const FTexture2D SceneDepth = Scene().SceneDepth;
    if (Reach <= 0.0 || Steps == 0u || !SceneDepth.IsValid())
    {
        return float2(1.0);
    }

    const float4x4 Proj    = GetCameraProjection();
    const float4x4 InvProj = GetInverseCameraProjection();
    const float2   Size    = float2(GetScreenSize());

    // Both ends in clip space, the far one pulled in front of the eye when the ray comes toward the camera.
    const float4 Clip0    = mul(Proj, float4(ViewPos, 1.0));
    const float4 ClipStep = mul(Proj, float4(ViewL, 0.0));
    const float  MinW     = 0.25 * Clip0.w;
    const float  Length   = ClipStep.w < 0.0 ? min(Reach, (Clip0.w - MinW) / -ClipStep.w) : Reach;
    const float4 Clip1    = Clip0 + ClipStep * Length;
    if (Clip0.w <= 0.0)
    {
        return float2(1.0);
    }

    const float3 Ndc0   = Clip0.xyz / Clip0.w;
    const float3 Ndc1   = Clip1.xyz / Clip1.w;
    const float2 Pixel0 = (Ndc0.xy * 0.5 + 0.5) * Size;
    const float2 Span   = (Ndc1.xy - Ndc0.xy) * 0.5 * Size;

    // Counted along the longer screen axis, so unit steps visit every pixel column or row the ray crosses.
    const float Major = max(abs(Span.x), abs(Span.y));
    if (Major < 1.0)
    {
        return float2(1.0);
    }
    const float2 PixelStep = Span / Major;
    const float  RawStep   = (Ndc1.z - Ndc0.z) / Major;

    // Sample i sits i * (1 + Growth * i) pixels out, which is every pixel when the ray is short and a widening stride when it is long.
    const uint  Count  = min(Steps, uint(Major));
    const float Growth = (Major - float(Count)) / float(Count * Count);

    const float3 N         = dot(PlaneN, ViewL) < 0.0 ? -PlaneN : PlaneN;
    const float  NdotL     = dot(N, ViewL);
    const float  PixelSize = 2.0 * Clip0.w / (abs(Proj[1][1]) * Size.y);
    const float  Thickness = max(Clip0.w * kContactThicknessPerMeter, PixelSize * kContactThicknessPixels);

    // Hits on the unit strides go in x and hits on the jittered ones in y, which starts just short of open to tell a filter it has noise to average.
    float2 Occlusion = float2(0.0, 1.0 + 2.0 * Growth * float(Count) > kContactUnitStride ? kContactJitteredMark : 0.0);
    [loop]
    for (uint i = 1u; i <= Count; ++i)
    {
        // Jitter only spreads a stride that skips pixels, so the unit steps beside the receiver stay free of noise.
        const bool  bWide = 1.0 + 2.0 * Growth * float(i) > kContactUnitStride;
        const float Index = float(i) - (bWide ? Jitter : 0.0);
        const float T     = Index * (1.0 + Growth * Index);

        const float2 At = Pixel0 + PixelStep * T;
        if (any(At < 0.0) || any(At >= Size))
        {
            break;   // left the depth buffer, and off-screen occluders are not knowable here
        }

        const int2  Texel = int2(At);
        const float Raw   = SceneDepth.Load(int3(Texel, 0)).r;

        // Reversed Z, and raw depth is linear across the screen, so most samples end at this one compare.
        if (Raw <= max(Ndc0.z + RawStep * T, 0.0))
        {
            continue;
        }

        // Screen distance to distance along the ray, corrected for perspective.
        const float Screen = T / Major;
        const float Along  = Length * Screen * Clip0.w / (Clip1.w + Screen * (Clip0.w - Clip1.w));

        // Rebuilt where the depth was measured, since the ray's own position would lift a grazing receiver off its plane.
        const float3 RayP   = ViewPos + ViewL * Along;
        const float3 SceneP = ReconstructViewPos((float2(Texel) + 0.5) / Size, Raw, InvProj);
        const float  Delta  = abs(RayP.z) - abs(SceneP.z);
        const float  Limit  = Thickness + kContactThicknessSlope * Along;

        // A real occluder stands off the receiver's plane about as far as the ray does, and the receiver's own surface does not.
        const float SceneHeight = dot(SceneP - ViewPos, N);
        if (Delta < Limit && SceneHeight > 0.5 * (Along * NdotL + PixelSize))
        {
            const float Fade = 1.0 - smoothstep(kContactFadeStart, 1.0, Along / Reach);
            const float Hit  = saturate(2.0 * (1.0 - Delta / Limit)) * Fade;
            Occlusion = max(Occlusion, bWide ? float2(0.0, Hit) : float2(Hit, 0.0));
            if (Delta * 2.0 <= Limit)
            {
                break;   // a full-strength hit, and later steps only fade weaker
            }
        }
    }

    return 1.0 - Occlusion;
}

// World-space gap between this point and the nearest occluder toward the sun, 0 where nothing is recorded.
float SunOccluderDepthWS(FLight Light, float3 WorldPos)
{
    // A surface that is its own nearest occluder reads 0, which is the backlit-leaf case.
    return Light.ShadowDataIndex == INDEX_NONE ? 0.0 : VirtualShadowOccluderDistance(WorldPos);
}

// Point and spot RefDepth is NDC z from the face VP, which clusters near 1.0 and needs a tiny bias.
static const float kLocalShadowConstantBias = 0.00005;

// Point and spot receivers move toward the light and off the surface by these many texels of their own footprint.
static const float kLocalShadowDepthBiasTexels  = 1.0;
static const float kLocalShadowSlopeBiasTexels  = 1.0;
static const float kLocalShadowNormalBiasTexels = 1.4;

// tan(80 degrees). Past it the plane estimate is untrustworthy, and a normal-mapped shading normal can swing it.
static const float kMaxReceiverSlope = 5.67;

// Depth change per atlas UV across the receiver's plane, so a tap off the kernel center compares against the surface under it.
float2 ReceiverPlaneDepthSlope(float4x4 ViewProjection, float3 Normal, float3 ToLight, float2 UVScale)
{
    const float3 Tangent   = normalize(cross(Normal, abs(Normal.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
    const float3 Bitangent = cross(Normal, Tangent);

    // Directions with w at 0, so the orthographic projection's translation drops out.
    const float3 D1 = mul(ViewProjection, float4(Tangent, 0.0)).xyz;
    const float3 D2 = mul(ViewProjection, float4(Bitangent, 0.0)).xyz;
    const float2 U1 = D1.xy * 0.5 * UVScale;
    const float2 U2 = D2.xy * 0.5 * UVScale;

    const float Det = U1.x * U2.y - U2.x * U1.y;
    if (abs(Det) < 1e-12)
    {
        return float2(0.0, 0.0);
    }
    float2 Slope = float2(U2.y * D1.z - U1.y * D2.z, U1.x * D2.z - U2.x * D1.z) / Det;

    const float CosTheta = saturate(abs(dot(Normal, ToLight)));
    const float TanTheta = sqrt(max(1.0 - CosTheta * CosTheta, 0.0)) / max(CosTheta, 1e-4);
    Slope *= min(1.0, kMaxReceiverSlope / max(TanTheta, 1e-4));
    return Slope;
}

// Castano's optimized PCF (2013), bilinear compares placed and weighted so their sum is a tent over whole texels with no noise.
struct FShadowPCF
{
    FShadowTex Tex;
    float2     UV;
    float2     TexelUV;
    float      RefDepth;
    float2     DepthSlope;
    float2     TileMin;
    float2     TileMax;

    // Spread above one widens the kernel past its size about UV, at the cost of exactness between taps.
    float Tap(float2 Corner, float2 OffsetTexels, float Spread)
    {
        const float2 P = UV + (Corner + OffsetTexels * TexelUV - UV) * Spread;
        return Tex.SampleCmpLevelZero(clamp(P, TileMin, TileMax), RefDepth + dot(DepthSlope, P - UV));
    }

    static void TentTaps(int Size, float S, out float4 W, out float4 O)
    {
        if (Size == 3)
        {
            W = float4(3.0 - 2.0 * S, 1.0 + 2.0 * S, 0.0, 0.0);
            O = float4((2.0 - S) / W.x - 1.0, S / W.y + 1.0, 0.0, 0.0);
        }
        else if (Size == 5)
        {
            W = float4(4.0 - 3.0 * S, 7.0, 1.0 + 3.0 * S, 0.0);
            O = float4((3.0 - 2.0 * S) / W.x - 2.0, (3.0 + S) / W.y, S / W.z + 2.0, 0.0);
        }
        else
        {
            W = float4(5.0 * S - 6.0, 11.0 * S - 28.0, -(11.0 * S + 17.0), -(5.0 * S + 1.0));
            O = float4((4.0 * S - 5.0) / W.x - 3.0, (4.0 * S - 16.0) / W.y - 1.0, -(7.0 * S + 5.0) / W.z + 1.0, -S / W.w + 3.0);
        }
    }

    // Size is the kernel's width in texels, 1, 3, 5 or 7.
    float Filter(int Size, float Spread)
    {
        if (Size <= 1)
        {
            return Tex.SampleCmpLevelZero(UV, RefDepth);
        }

        const float2 T      = UV / TexelUV;
        const float2 Snap   = floor(T + 0.5);
        const float2 Frac   = T + 0.5 - Snap;
        const float2 Corner = (Snap - 0.5) * TexelUV;

        float4 WU, OU, WV, OV;
        TentTaps(Size, Frac.x, WU, OU);
        TentTaps(Size, Frac.y, WV, OV);

        const int N = (Size + 1) / 2;
        float Sum = 0.0;
        [unroll]
        for (int j = 0; j < 4; ++j)
        {
            [unroll]
            for (int i = 0; i < 4; ++i)
            {
                if (i < N && j < N)
                {
                    Sum += WU[i] * WV[j] * Tap(Corner, float2(OU[i], OV[j]), Spread);
                }
            }
        }
        return Sum / (dot(WU, float4(1.0, 1.0, 1.0, 1.0)) * dot(WV, float4(1.0, 1.0, 1.0, 1.0)));
    }

    // Blends the two kernel sizes around RadiusTexels, so contact hardening changes the width without a visible step.
    float FilterRadius(float RadiusTexels, int MaxSize)
    {
        const float MaxRadius = float(MaxSize) * 0.5;
        if (RadiusTexels >= MaxRadius)
        {
            return Filter(MaxSize, RadiusTexels / MaxRadius);
        }
        if (RadiusTexels <= 0.5)
        {
            return Filter(1, 1.0);
        }

        const float LowerRadius = floor(RadiusTexels - 0.5) + 0.5;
        const int   LowerSize   = int(LowerRadius * 2.0 + 0.5);
        const float Blend       = RadiusTexels - LowerRadius;
        const float Lower       = Filter(LowerSize, 1.0);
        return Blend > 0.0 ? lerp(Lower, Filter(LowerSize + 2, 1.0), Blend) : Lower;
    }
};

// The widest Castano kernel a tap budget affords, 16 taps for 7 texels, 9 for 5 and 4 for 3.
int ShadowKernelSizeForTaps(int Taps)
{
    return Taps >= 16 ? 7 : (Taps >= 8 ? 5 : 3);
}

// The 2x2 page table is read through selects, since a runtime index would keep it in local memory for every tap.
uint2 PickShadowPageOrigin(uint2 Origins[4], int2 Slot)
{
    return Slot.y != 0 ? (Slot.x != 0 ? Origins[3] : Origins[2]) : (Slot.x != 0 ? Origins[1] : Origins[0]);
}

bool PickShadowPageValid(bool bValid[4], int2 Slot)
{
    return Slot.y != 0 ? (Slot.x != 0 ? bValid[3] : bValid[2]) : (Slot.x != 0 ? bValid[1] : bValid[0]);
}

static const int kVirtualShadowMaxRadius = 1;
// Taps per axis at the widest radius, the kernel's bilinear footprint being two wider than the radius.
static const int kVirtualShadowMaxTaps = 2 * kVirtualShadowMaxRadius + 2;

// A bilinear box filter 2R+1 texels wide in one level, false when the page under the kernel's center is not resident.
bool SampleVirtualShadowPCF(uint Level, float3 WorldPos, float3 Normal, float3 ToLight, out float Shadow)
{
    Shadow = 1.0;
    const FVirtualShadowLevel Lv = VirtualShadowLevel(Level);

    // About one diagonal texel along the normal at grazing angles, as the deferred sun lookup offsets.
    const float  OffsetScale = saturate(1.0 - saturate(dot(Normal, ToLight)));
    const float3 Receiver    = WorldPos + Normal * (Lv.TexelWorld * 1.4 * OffsetScale * LightData().SunShadow.NormalBias);
    float2 Texel;
    float  Depth;
    if (!ProjectToVirtualShadow(Lv, Receiver, Texel, Depth))
    {
        return false;
    }

    // Depth per virtual texel across the receiver's plane, so off-center taps compare against the surface under them.
    const float2 Slope    = ReceiverPlaneDepthSlope(Lv.ViewProjection, Normal, ToLight, float2(1.0, 1.0)) / float(VSM_VIRTUAL_SIZE);
    const float  BiasTexel = (Lv.TexelWorld + LightData().SunShadow.DepthBias) / max(Lv.DepthRange, 1.0e-4);
    const float  RefDepth = Depth - BiasTexel - dot(abs(Slope), float2(1.0, 1.0));

    // A virtual texel is already about a pixel, so one texel either side softens the edge enough.
    const int    Radius = clamp(int(LightData().SunShadow.FilterRadiusTexels + 0.5), 0, kVirtualShadowMaxRadius);
    const int2   Base   = int2(floor(Texel - 0.5));
    const float2 Frac   = Texel - 0.5 - float2(Base);

    // The kernel spans at most two pages a side, so their four lookups cover every tap.
    const int2 PageLo = (Base - Radius) >> int(VSM_PAGE_SHIFT);
    uint2 Origins[4];
    bool  bValid[4];
    [ForceUnroll]
    for (uint p = 0u; p < 4u; ++p)
    {
        bValid[p] = FindVirtualShadowPage(Level, Lv, PageLo + int2(p & 1u, p >> 1u), Origins[p]);
    }
    const int2 CenterPage = int2(Texel) >> int(VSM_PAGE_SHIFT);
    if (!PickShadowPageValid(bValid, CenterPage - PageLo))
    {
        return false;
    }

    float Sum    = 0.0;
    float Weight = 0.0;
    // Unrolled to the widest kernel, so every tap's depth fetch is in flight before the first compare.
    [ForceUnroll]
    for (int Row = 0; Row < kVirtualShadowMaxTaps; ++Row)
    {
        const int j = Row - Radius;
        if (j > Radius + 1)
        {
            continue;
        }
        const float WY = j == -Radius ? 1.0 - Frac.y : (j == Radius + 1 ? Frac.y : 1.0);
        [ForceUnroll]
        for (int Col = 0; Col < kVirtualShadowMaxTaps; ++Col)
        {
            const int i = Col - Radius;
            if (i > Radius + 1)
            {
                continue;
            }
            const float WX = i == -Radius ? 1.0 - Frac.x : (i == Radius + 1 ? Frac.x : 1.0);
            const int2  T    = Base + int2(i, j);
            const int2  Slot = (T >> int(VSM_PAGE_SHIFT)) - PageLo;
            // A tap in a page no pixel asked for has no depth, and counting it lit drew a bright line along the page edge inside shadows.
            if (!PickShadowPageValid(bValid, Slot))
            {
                continue;
            }
            const float Occluder = LoadVirtualShadowDepth(PickShadowPageOrigin(Origins, Slot) + (uint2(T) & (VSM_PAGE_SIZE - 1u)));
            const float Lit      = Occluder >= RefDepth + dot(Slope, float2(T) + 0.5 - Texel) ? 1.0 : 0.0;
            Sum    += WX * WY * Lit;
            Weight += WX * WY;
        }
    }
    Shadow = Sum / max(Weight, 1.0e-6);
    return true;
}

// The level a pixel's footprint picks, falling back to coarser ones where its own holds no page, and fading out by the shadowed range's end.
float ComputeDirectionalVirtualShadow(float3 FragmentPos, float3 Normal, float3 ToLight, float3 ViewPosition)
{
    const float Distance = length(FragmentPos - GetCameraPosition());
    const int   Wanted   = VirtualShadowLevelForDistance(Distance);
    const uint  Last     = LightData().SunShadow.LastLevel;
    if (Wanted > (int)Last)
    {
        return 1.0;
    }

    float Shadow = 1.0;
    const uint First = ClampVirtualShadowLevel(Wanted);
    uint Found = Last + 1u;
    [loop]
    for (uint Level = First; Level <= min(First + kVirtualShadowFallbackLevels, Last); ++Level)
    {
        if (SampleVirtualShadowPCF(Level, FragmentPos, Normal, ToLight, Shadow))
        {
            Found = Level;
            break;
        }
    }

    // Near a level's outer edge the next level fades in, so the step in texel size and caster detail never shows as a ring.
    const float Blend = Found == (uint)Wanted && Found < Last ? VirtualShadowLevelBlend(Distance) : 0.0;
    float Coarser;
    if (Blend > 0.0 && SampleVirtualShadowPCF(Found + 1u, FragmentPos, Normal, ToLight, Coarser))
    {
        Shadow = lerp(Shadow, Coarser, Blend);
    }

    const float ShadowFar = LightData().SunShadow.ShadowFar;
    const float FadeStart = ShadowFar * saturate(1.0 - LightData().SunShadow.DistanceFade);
    return lerp(Shadow, 1.0, saturate((ViewPosition.z - FadeStart) / max(ShadowFar - FadeStart, 1.0e-4)));
}

// No derivatives, so the compute lighting pass and the forward passes share this one path.
float ComputeDirectionalShadow(FLight Light, float3 FragmentPos, float3 Normal, float3 ViewPosition)
{
    // A sun with bCastShadows off leaves ShadowDataIndex at INDEX_NONE.
    if (Light.ShadowDataIndex == INDEX_NONE)
    {
        return 1.0;
    }
    return ComputeDirectionalVirtualShadow(FragmentPos, Normal, normalize(Light.Direction), ViewPosition)
         * SampleDirectionalCloudShadow(FragmentPos);
}
