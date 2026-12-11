#pragma once
#include "SceneGlobals.slang"

// Slang port of Intel's XeGTAO (https://github.com/GameTechDev/XeGTAO), MIT, see XeGTAO.LICENSE.txt.

#define XE_GTAO_PI                      3.1415926535897932384626433832795
#define XE_GTAO_PI_HALF                 1.5707963267948966192313216916398

#define XE_GTAO_DEPTH_MIP_LEVELS        5
#define XE_GTAO_NUMTHREADS_X            8
#define XE_GTAO_NUMTHREADS_Y            8

// Pre-denoise visibility overshoots 1, so the working term is stored scaled down and restored on final apply.
#define XE_GTAO_OCCLUSION_TERM_SCALE    1.5

// A slice narrower than this many pixels resolves nothing, and the minimum step would span the screen.
#define XE_GTAO_PIXEL_TOO_CLOSE         1.3

// Relative depth difference at which a filter tap's weight halves; wide enough for slopes, narrow enough to stop halos at silhouettes.
#define XE_GTAO_DEPTH_SIGMA             0.05

// Weight of a tap DepthDelta away from a center whose depth gave InvSigmaZ = 1 / (XE_GTAO_DEPTH_SIGMA * Z).
float XeGTAO_DepthWeight(float DepthDelta, float InvSigmaZ)
{
    return 1.0 / (1.0 + DepthDelta * InvSigmaZ);
}

// Probed from the engine's own inverse projection rather than assumed from a matrix layout.
struct FGTAOView
{
    float2 NDCToViewMul;
    float2 NDCToViewAdd;
    float2 ViewportPixelSize;
    float2 NDCToViewMulPixelSize;
    float4 DepthUnpack;
};

// ViewXY/Z is affine in UV under a pinhole camera, at any depth, so two corner probes pin the map.
FGTAOView MakeGTAOView(uint2 ViewportSize)
{
    const float4x4 InvProj = GetInverseCameraProjection();

    const float3 P00 = ReconstructViewPos(float2(0.0, 0.0), 0.5, InvProj);
    const float3 P11 = ReconstructViewPos(float2(1.0, 1.0), 0.5, InvProj);
    const float2 Q00 = P00.xy / P00.z;
    const float2 Q11 = P11.xy / P11.z;

    FGTAOView V;
    V.NDCToViewMul          = Q11 - Q00;
    V.NDCToViewAdd          = Q00;
    V.ViewportPixelSize     = 1.0 / float2(ViewportSize);
    V.NDCToViewMulPixelSize = V.NDCToViewMul * V.ViewportPixelSize;
    // Rows 2 and 3 hold the entire depth map, and a jittered projection leaves both untouched.
    V.DepthUnpack           = float4(InvProj[2].z, InvProj[2].w, InvProj[3].z, InvProj[3].w);
    return V;
}

float3 XeGTAO_ComputeViewspacePosition(FGTAOView V, float2 ScreenPos, float ViewspaceDepth)
{
    float3 Result;
    Result.xy = (V.NDCToViewMul * ScreenPos + V.NDCToViewAdd) * ViewspaceDepth;
    Result.z  = ViewspaceDepth;
    return Result;
}

float XeGTAO_ScreenSpaceToViewSpaceDepth(FGTAOView V, float ScreenDepth)
{
    return (V.DepthUnpack.x * ScreenDepth + V.DepthUnpack.y)
         / (V.DepthUnpack.z * ScreenDepth + V.DepthUnpack.w);
}

float XeGTAO_ClampDepth(float Depth)
{
    return clamp(Depth, 0.0, 3.402823466e+38);
}

float4 XeGTAO_CalculateEdges(float CenterZ, float LeftZ, float RightZ, float TopZ, float BottomZ)
{
    float4 EdgesLRTB = float4(LeftZ, RightZ, TopZ, BottomZ) - CenterZ;

    const float  SlopeLR       = (EdgesLRTB.y - EdgesLRTB.x) * 0.5;
    const float  SlopeTB       = (EdgesLRTB.w - EdgesLRTB.z) * 0.5;
    const float4 SlopeAdjusted = EdgesLRTB + float4(SlopeLR, -SlopeLR, SlopeTB, -SlopeTB);

    EdgesLRTB = min(abs(EdgesLRTB), abs(SlopeAdjusted));
    return saturate(1.25 - EdgesLRTB / (CenterZ * 0.011));
}

// Two bits per edge, so the denoiser reads four gradient steps instead of a hard in or out.
float XeGTAO_PackEdges(float4 EdgesLRTB)
{
    EdgesLRTB = round(saturate(EdgesLRTB) * 2.9);
    return dot(EdgesLRTB, float4(64.0 / 255.0, 16.0 / 255.0, 4.0 / 255.0, 1.0 / 255.0));
}

float4 XeGTAO_UnpackEdges(float PackedValue)
{
    const uint Packed = (uint)(PackedValue * 255.5);

    float4 EdgesLRTB;
    EdgesLRTB.x = float((Packed >> 6) & 0x03) / 3.0;
    EdgesLRTB.y = float((Packed >> 4) & 0x03) / 3.0;
    EdgesLRTB.z = float((Packed >> 2) & 0x03) / 3.0;
    EdgesLRTB.w = float((Packed >> 0) & 0x03) / 3.0;
    return saturate(EdgesLRTB);
}

// The quadrant weights keep every cross product on one surface, so no normal spans a silhouette.
float3 XeGTAO_CalculateNormal(float4 EdgesLRTB, float3 Center, float3 PosL, float3 PosR, float3 PosT, float3 PosB)
{
    const float4 Accepted = saturate(float4(EdgesLRTB.x * EdgesLRTB.z,
                                            EdgesLRTB.z * EdgesLRTB.y,
                                            EdgesLRTB.y * EdgesLRTB.w,
                                            EdgesLRTB.w * EdgesLRTB.x) + 0.01);

    PosL = normalize(PosL - Center);
    PosR = normalize(PosR - Center);
    PosT = normalize(PosT - Center);
    PosB = normalize(PosB - Center);

    const float3 N = Accepted.x * cross(PosL, PosT)
                   + Accepted.y * cross(PosT, PosR)
                   + Accepted.z * cross(PosR, PosB)
                   + Accepted.w * cross(PosB, PosL);
    return normalize(N);
}

// http://h14s.p5r.org/2012/09/0x5f3759df.html
float XeGTAO_FastSqrt(float X)
{
    return asfloat(0x1fbd1df5 + (asint(X) >> 1));
}

// https://seblagarde.wordpress.com/2014/12/01/inverse-trigonometric-functions-gpu-optimization-for-amd-gcn-architecture
float XeGTAO_FastACos(float InX)
{
    const float X   = abs(InX);
    float       Res = -0.156583 * X + XE_GTAO_PI_HALF;
    Res *= XeGTAO_FastSqrt(1.0 - X);
    return (InX >= 0.0) ? Res : XE_GTAO_PI - Res;
}

#define XE_HILBERT_LEVEL 6u
#define XE_HILBERT_WIDTH (1u << XE_HILBERT_LEVEL)

uint XeGTAO_HilbertIndex(uint PosX, uint PosY)
{
    uint Index = 0u;
    for (uint CurLevel = XE_HILBERT_WIDTH / 2u; CurLevel > 0u; CurLevel /= 2u)
    {
        const uint RegionX = ((PosX & CurLevel) > 0u) ? 1u : 0u;
        const uint RegionY = ((PosY & CurLevel) > 0u) ? 1u : 0u;

        Index += CurLevel * CurLevel * ((3u * RegionX) ^ RegionY);

        if (RegionY == 0u)
        {
            if (RegionX == 1u)
            {
                PosX = (XE_HILBERT_WIDTH - 1u) - PosX;
                PosY = (XE_HILBERT_WIDTH - 1u) - PosY;
            }

            const uint Temp = PosX;
            PosX = PosY;
            PosY = Temp;
        }
    }
    return Index;
}

// Hilbert-curve-driven R2 sequence; 288 is the reference's empirical temporal stride.
float2 XeGTAO_SpatioTemporalNoise(uint2 PixCoord, uint TemporalIndex)
{
    uint Index = XeGTAO_HilbertIndex(PixCoord.x % 64u, PixCoord.y % 64u);
    Index += 288u * (TemporalIndex % 64u);
    return frac(0.5 + float(Index) * float2(0.75487766624669276005, 0.5698402909980532659114));
}

// Weighted max, not average, or a mip texel drifts behind the silhouette and thin objects halo.
float XeGTAO_DepthMIPFilter(float Depth0, float Depth1, float Depth2, float Depth3,
                            float EffectRadius, float EffectFalloffRange)
{
    const float MaxDepth = max(max(Depth0, Depth1), max(Depth2, Depth3));

    const float DepthRangeScaleFactor = 0.75;
    const float Radius       = DepthRangeScaleFactor * EffectRadius;
    const float FalloffRange = max(EffectFalloffRange * Radius, 1e-6);
    const float FalloffFrom  = Radius * (1.0 - EffectFalloffRange);
    const float FalloffMul   = -1.0 / FalloffRange;
    const float FalloffAdd   = FalloffFrom / FalloffRange + 1.0;

    const float W0 = saturate((MaxDepth - Depth0) * FalloffMul + FalloffAdd);
    const float W1 = saturate((MaxDepth - Depth1) * FalloffMul + FalloffAdd);
    const float W2 = saturate((MaxDepth - Depth2) * FalloffMul + FalloffAdd);
    const float W3 = saturate((MaxDepth - Depth3) * FalloffMul + FalloffAdd);

    const float WSum = W0 + W1 + W2 + W3;
    return (W0 * Depth0 + W1 * Depth1 + W2 * Depth2 + W3 * Depth3) / max(WSum, 1e-6);
}

// The working-depth texel a horizon search starts from, with its edges and depth-derived normal.
struct FGTAOCenter
{
    float  ViewspaceZ;
    float4 EdgesLRTB;
    float3 Normal;
};

FGTAOCenter XeGTAO_MakeCenter(FGTAOView V, uint2 PixCoord, float CenterZ, float PixLZ, float PixRZ, float PixTZ, float PixBZ)
{
    const float2 ScreenUV = (float2(PixCoord) + 0.5) * V.ViewportPixelSize;

    FGTAOCenter C;
    C.ViewspaceZ = CenterZ;
    C.EdgesLRTB  = XeGTAO_CalculateEdges(CenterZ, PixLZ, PixRZ, PixTZ, PixBZ);

    const float3 CenterPos = XeGTAO_ComputeViewspacePosition(V, ScreenUV, CenterZ);
    const float3 LeftPos   = XeGTAO_ComputeViewspacePosition(V, ScreenUV + float2(-1.0,  0.0) * V.ViewportPixelSize, PixLZ);
    const float3 RightPos  = XeGTAO_ComputeViewspacePosition(V, ScreenUV + float2( 1.0,  0.0) * V.ViewportPixelSize, PixRZ);
    const float3 TopPos    = XeGTAO_ComputeViewspacePosition(V, ScreenUV + float2( 0.0, -1.0) * V.ViewportPixelSize, PixTZ);
    const float3 BottomPos = XeGTAO_ComputeViewspacePosition(V, ScreenUV + float2( 0.0,  1.0) * V.ViewportPixelSize, PixBZ);

    C.Normal = XeGTAO_CalculateNormal(C.EdgesLRTB, CenterPos, LeftPos, RightPos, TopPos, BottomPos);

    // The cross-product winding depends on the projection's handedness, so resolve it against the view.
    if (dot(C.Normal, -CenterPos) < 0.0)
    {
        C.Normal = -C.Normal;
    }
    return C;
}

FGTAOCenter XeGTAO_LoadCenter(FGTAOView V, FTexture2D WorkingDepth, uint2 PixCoord)
{
    // Mip 0 of the working pyramid is the unfiltered linearized depth, so the cross reads it directly.
    const float2 GatherUV = float2(PixCoord) * V.ViewportPixelSize;
    const float4 ValuesUL = WorkingDepth.GatherRed(Samplers::PointClamp, GatherUV);
    const float4 ValuesBR = WorkingDepth.GatherRed(Samplers::PointClamp, GatherUV, int2(1, 1));

    return XeGTAO_MakeCenter(V, PixCoord, ValuesUL.y, ValuesUL.x, ValuesBR.z, ValuesUL.z, ValuesBR.x);
}

// One slice of the horizon search, the screen direction it marches and the normal projected into its plane.
struct FGTAOSlice
{
    float2 Direction;
    float2 Omega;
    float  SliceN;
    float  SinSliceN;
    float  CosSliceN;
    float  CosNorm;
    float  ProjNLen;
    float  LowHorizonCos0;
    float  LowHorizonCos1;
};

FGTAOSlice XeGTAO_MakeSlice(FGTAOView V, float Phi, float ScreenspaceRadius, float3 ViewVec, float3 Normal)
{
    float SinPhi, CosPhi;
    sincos(Phi, SinPhi, CosPhi);

    // The reference bakes the Y flip into its screen march; derive it so either handedness works.
    const float SignX = (V.NDCToViewMulPixelSize.x < 0.0) ? -1.0 : 1.0;
    const float SignY = (V.NDCToViewMulPixelSize.y < 0.0) ? -1.0 : 1.0;

    const float3 DirectionVec       = float3(CosPhi, SinPhi, 0.0);
    const float3 OrthoDirectionVec  = DirectionVec - (dot(DirectionVec, ViewVec) * ViewVec);
    const float3 AxisVec            = normalize(cross(OrthoDirectionVec, ViewVec));
    const float3 ProjectedNormalVec = Normal - AxisVec * dot(Normal, AxisVec);

    FGTAOSlice S;
    S.Direction = float2(CosPhi, SinPhi);
    S.Omega     = float2(CosPhi * SignX, SinPhi * SignY) * ScreenspaceRadius;
    S.ProjNLen  = length(ProjectedNormalVec);
    S.CosNorm   = saturate(dot(ProjectedNormalVec, ViewVec) / max(S.ProjNLen, 1e-6));
    S.SliceN    = sign(dot(OrthoDirectionVec, ProjectedNormalVec)) * XeGTAO_FastACos(S.CosNorm);
    sincos(S.SliceN, S.SinSliceN, S.CosSliceN);

    // Below the horizon a sample is not "unoccluded", so the reference seeds from the tangent plane, cos(N + pi/2) and cos(N - pi/2).
    S.LowHorizonCos0 = -S.SinSliceN;
    S.LowHorizonCos1 =  S.SinSliceN;
    return S;
}

// Cosine-weighted visible arc from the projected normal out to a horizon at signed angle H.
float XeGTAO_SliceArc(FGTAOSlice S, float H)
{
    return (S.CosNorm + 2.0 * H * S.SinSliceN - cos(2.0 * H - S.SliceN)) / 4.0;
}

// The same arc from H's sine and cosine, sharing them with the bent normal instead of evaluating cos(2H - N).
float XeGTAO_SliceArc(FGTAOSlice S, float H, float SinH, float CosH)
{
    const float Cos2H = CosH * CosH - SinH * SinH;
    const float Sin2H = 2.0 * SinH * CosH;
    return (S.CosNorm + 2.0 * H * S.SinSliceN - (Cos2H * S.CosSliceN + Sin2H * S.SinSliceN)) / 4.0;
}

// Rotates X by the turn taking the view axis (0, 0, -1) onto ViewVec, which faces the camera so 1 + E stays positive.
float3 XeGTAO_RotateFromViewAxis(float3 X, float3 ViewVec)
{
    const float3 Axis = float3(ViewVec.y, -ViewVec.x, 0.0);
    const float  E    = -ViewVec.z;
    return E * X + cross(Axis, X) + Axis * (dot(Axis, X) / (1.0 + E));
}

// Cosine-weighted mean open direction of a slice between horizons H0 and H1, the reference's Algorithm 2 extension.
float3 XeGTAO_SliceBentNormal(FGTAOSlice S, float SinH0, float CosH0, float SinH1, float CosH1, float3 ViewVec)
{
    // Angle sums expanded from the horizons' sines and cosines and the triple angle forms, so a slice costs no trig of its own.
    const float SinN  = S.SinSliceN;
    const float CosN  = S.CosSliceN;
    const float Sin3H0 = SinH0 * (3.0 - 4.0 * SinH0 * SinH0);
    const float Cos3H0 = CosH0 * (4.0 * CosH0 * CosH0 - 3.0);
    const float Sin3H1 = SinH1 * (3.0 - 4.0 * SinH1 * SinH1);
    const float Cos3H1 = CosH1 * (4.0 * CosH1 * CosH1 - 3.0);

    const float SinH0MinusN  = SinH0 * CosN - CosH0 * SinN;
    const float SinH1MinusN  = SinH1 * CosN - CosH1 * SinN;
    const float Sin3H0MinusN = Sin3H0 * CosN - Cos3H0 * SinN;
    const float Sin3H1MinusN = Sin3H1 * CosN - Cos3H1 * SinN;
    const float SinH0PlusN   = SinH0 * CosN + CosH0 * SinN;
    const float SinH1PlusN   = SinH1 * CosN + CosH1 * SinN;
    const float Cos3H0MinusN = Cos3H0 * CosN + Sin3H0 * SinN;
    const float Cos3H1MinusN = Cos3H1 * CosN + Sin3H1 * SinN;
    const float CosH0PlusN   = CosH0 * CosN - SinH0 * SinN;
    const float CosH1PlusN   = CosH1 * CosN - SinH1 * SinN;

    const float T0 = (6.0 * SinH0MinusN - Sin3H0MinusN + 6.0 * SinH1MinusN - Sin3H1MinusN
                    + 16.0 * SinN - 3.0 * (SinH0PlusN + SinH1PlusN)) / 12.0;
    const float T1 = (-Cos3H0MinusN - Cos3H1MinusN + 8.0 * CosN - 3.0 * (CosH0PlusN + CosH1PlusN)) / 12.0;
    return XeGTAO_RotateFromViewAxis(float3(S.Direction * T0, -T1), ViewVec) * S.ProjNLen;
}

// Fraction of the radius a step reaches, jittered per slice and step by the golden ratio.
float XeGTAO_StepDistance(uint Slice, uint Step, uint StepsPerSlice, float NoiseSample, float SampleDistributionPower, float MinS)
{
    const float StepBaseNoise = float(Slice + Step * StepsPerSlice) * 0.6180339887498948482;
    const float StepNoise     = frac(NoiseSample + StepBaseNoise);
    const float Fraction      = (float(Step) + StepNoise) / float(StepsPerSlice);
    // The default power of two is a square, which spares the transcendental pipe an exp2 and a log2 per step.
    [branch]
    if (SampleDistributionPower == 2.0)
    {
        return Fraction * Fraction + MinS;
    }
    return pow(Fraction, SampleDistributionPower) + MinS;
}

// Stepping the mip with the offset is what keeps a wide radius off the full-res cache.
float2 XeGTAO_StepOffsetUV(FGTAOView V, FGTAOSlice Slice, float S, float DepthMIPSamplingOffset, out float MipLevel)
{
    const float2 SampleOffset = S * Slice.Omega;
    // Half the log of the squared length, which skips the square root.
    MipLevel = clamp(0.5 * log2(dot(SampleOffset, SampleOffset)) - DepthMIPSamplingOffset, 0.0, float(XE_GTAO_DEPTH_MIP_LEVELS));
    return round(SampleOffset) * V.ViewportPixelSize;
}

struct FGTAOFalloff
{
    float Mul;
    float Add;
    float ThinOccluderCompensation;
};

FGTAOFalloff XeGTAO_MakeFalloff(float EffectRadius, float EffectFalloffRange, float ThinOccluderCompensation)
{
    const float FalloffRange = max(EffectFalloffRange * EffectRadius, 1e-6);
    const float FalloffFrom  = EffectRadius * (1.0 - EffectFalloffRange);

    FGTAOFalloff F;
    F.Mul                      = -1.0 / FalloffRange;
    F.Add                      = FalloffFrom / FalloffRange + 1.0;
    F.ThinOccluderCompensation = ThinOccluderCompensation;
    return F;
}

// Horizon cosine of a sample Delta from the center, faded back to the tangent plane toward the radius.
float XeGTAO_SampleHorizonCos(FGTAOFalloff F, float3 Delta, float3 ViewVec, float LowHorizonCos)
{
    const float DistSq  = max(dot(Delta, Delta), 1e-12);
    const float InvDist = rsqrt(DistSq);

    // Stretching the depth axis discards samples behind the center sooner, which is the thickness heuristic, and without it the base is the distance.
    float FalloffBase;
    [branch]
    if (F.ThinOccluderCompensation == 0.0)
    {
        FalloffBase = DistSq * InvDist;
    }
    else
    {
        FalloffBase = length(float3(Delta.x, Delta.y, Delta.z * (1.0 + F.ThinOccluderCompensation)));
    }
    const float Weight      = saturate(FalloffBase * F.Mul + F.Add);
    return lerp(LowHorizonCos, dot(Delta, ViewVec) * InvDist, Weight);
}
