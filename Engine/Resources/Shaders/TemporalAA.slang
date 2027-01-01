#include "Includes/SceneGlobals.slang"
#include "Includes/CatmullRom.slang"

// Temporal anti-aliasing and upscaling, which rebuilds this frame's jittered samples under each display pixel and blends them into the reprojected, clipped history.

struct FData
{
    FTexture2D   Color;
    FTexture2D   Depth;
    FTexture2D   Velocity;
    FTexture2D   History;
    // Also next frame's history, which is why one write serves both. Alpha counts the samples gathered under the pixel.
    FRWTexture2D Output;
    uint2        RenderSize;
    uint2        DisplaySize;
    float2       JitterUV;
    uint         bReset;
    float        ClipGamma;
    float        MinCurrentWeight;
    uint         _Pad0;
    uint         _Pad1;
};
FData* Pass() { return GetPassArgs<FData>(); }

// The current share a fast mover climbs to, since a history resampled every frame softens.
static const float kMovingCurrentWeight = 0.4;
// Pixels of motion over which the current share climbs to it.
static const float kMovingPixels = 16.0;
// The clip gamma a fast mover tightens to, since noisy ground moving under the camera makes a wide box that lets stale history through.
static const float kMovingClipGamma = 0.75;
// Blackman-Harris fitted by a Gaussian, per squared pixel of distance.
static const float kSampleFalloff = 2.29;
// Samples over which the filter closes from a render pixel's width to a display pixel's, since until then it has too few to fill every pixel.
static const float kSamplesToSharpen = 4.0;
// How far apart the history and the new samples may lie on average, in standard deviations, before the surface counts as changed.
static const float kUnchangedDrift = 0.3;
static const float kChangedDrift   = 0.8;

float3 RGBToYCoCg(float3 C)
{
    return float3(dot(C, float3(0.25, 0.5, 0.25)), dot(C, float3(0.5, 0.0, -0.5)), dot(C, float3(-0.25, 0.5, -0.25)));
}

float3 YCoCgToRGB(float3 C)
{
    return float3(C.x + C.y - C.z, C.x + C.z, C.x - C.y - C.z);
}

// Blended under a reversible tonemap, so one bright sample cannot dominate its neighbors and flicker.
float3 ToneWeight(float3 C)
{
    return C / (1.0 + max(C.r, max(C.g, C.b)));
}

float3 InverseToneWeight(float3 C)
{
    return C / max(1.0 - max(C.r, max(C.g, C.b)), 1.0 / 65504.0);
}

float3 Sanitize(float3 C)
{
    return any(isnan(C)) || any(isinf(C)) ? float3(0.0, 0.0, 0.0) : max(C, float3(0.0, 0.0, 0.0));
}

// Pulled toward the box center until inside it, which keeps the history's hue where a clamp per channel would shift it.
float3 ClipToBox(float3 History, float3 Center, float3 Extent)
{
    const float3 Offset  = History - Center;
    const float3 Units   = abs(Offset / max(Extent, float3(1e-5, 1e-5, 1e-5)));
    const float  MaxUnit = max(Units.x, max(Units.y, Units.z));
    return MaxUnit > 1.0 ? Center + Offset / MaxUnit : History;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ComputeMain(uint3 Tid : SV_DispatchThreadID)
{
    FData* P = Pass();
    if (any(Tid.xy >= P.DisplaySize))
    {
        return;
    }

    const float2 RenderSize = float2(P.RenderSize);
    const float2 DisplayUV  = (float2(Tid.xy) + 0.5) / float2(P.DisplaySize);
    const float2 RenderPos  = DisplayUV * RenderSize;

    // Render texel k saw the scene at k + 0.5 minus the jitter, so the nearest sample sits under RenderPos plus the jitter.
    const float2 JitterPixels = P.JitterUV * RenderSize;
    const int2   Base         = int2(floor(RenderPos + JitterPixels));
    const int2   MaxTexel     = int2(P.RenderSize) - int2(1, 1);

    // Reverse-Z, so the largest depth is the nearest surface, whose motion the silhouette should follow.
    float ClosestDepth = -1.0;
    int2  ClosestTexel = clamp(Base, int2(0, 0), MaxTexel);
    [ForceUnroll]
    for (int i = 0; i < 9; ++i)
    {
        const int2  Texel = clamp(Base + int2(i % 3, i / 3) - 1, int2(0, 0), MaxTexel);
        const float Depth = P.Depth.Load(Texel).r;
        if (Depth > ClosestDepth)
        {
            ClosestDepth = Depth;
            ClosestTexel = Texel;
        }
    }

    const float2 Motion       = P.Velocity.Load(ClosestTexel).rg;
    const float2 HistoryUV    = DisplayUV + Motion;
    const float  MotionPixels = length(Motion * float2(P.DisplaySize));
    const float  MotionShare  = saturate(MotionPixels / kMovingPixels);
    const bool   bHasHistory  = P.bReset == 0u && all(saturate(HistoryUV) == HistoryUV);

    // A pixel stops counting once one more sample would weigh what the settings give a new frame.
    const float MaxSamples = 1.0 / lerp(P.MinCurrentWeight, kMovingCurrentWeight, MotionShare);
    float       Samples    = bHasHistory ? min(P.History.SampleLevel(Samplers::LinearClamp, HistoryUV, 0.0).a, MaxSamples) : 0.0;

    const float2 Ratio   = float2(P.DisplaySize) / RenderSize;
    const float2 Falloff = kSampleFalloff * lerp(float2(1.0, 1.0), Ratio * Ratio, saturate(Samples / kSamplesToSharpen));

    // The Gaussian separates by axis, so six exponentials weigh all nine samples.
    int2   Texels[3];
    float2 AxisWeights[3];
    [ForceUnroll]
    for (int i = 0; i < 3; ++i)
    {
        Texels[i]           = clamp(Base + (i - 1), int2(0, 0), MaxTexel);
        const float2 Offset = float2(Texels[i]) + 0.5 - JitterPixels - RenderPos;
        AxisWeights[i]      = exp(-Falloff * Offset * Offset);
    }

    float3 Filtered  = float3(0.0, 0.0, 0.0);
    float  WeightSum = 0.0;
    float  Coverage  = 0.0;
    float3 Moment1   = float3(0.0, 0.0, 0.0);
    float3 Moment2   = float3(0.0, 0.0, 0.0);
    float3 BoxMin    = float3(1e9, 1e9, 1e9);
    float3 BoxMax    = float3(-1e9, -1e9, -1e9);
    float  Lumas[9];
    [ForceUnroll]
    for (int i = 0; i < 9; ++i)
    {
        const float3 Sample = ToneWeight(Sanitize(P.Color.Load(int2(Texels[i % 3].x, Texels[i / 3].y)).rgb));
        const float  Weight = AxisWeights[i % 3].x * AxisWeights[i / 3].y;

        Filtered  += Sample * Weight;
        WeightSum += Weight;
        Coverage   = max(Coverage, Weight);

        const float3 YCoCg = RGBToYCoCg(Sample);
        Lumas[i] = YCoCg.x;
        Moment1 += YCoCg;
        Moment2 += YCoCg * YCoCg;
        BoxMin   = min(BoxMin, YCoCg);
        BoxMax   = max(BoxMax, YCoCg);
    }

    const float3 Current = RGBToYCoCg(Filtered / max(WeightSum, 1e-8));

    float3 Result = Current;
    if (Samples > 0.0)
    {
        // The variance box is cut to the neighborhood's own range, since a gamma above one would reach colors none of its samples hold.
        const float3 Mean    = Moment1 / 9.0;
        const float3 Sigma   = sqrt(max(Moment2 / 9.0 - Mean * Mean, float3(0.0, 0.0, 0.0)));
        const float3 Extent  = Sigma * lerp(P.ClipGamma, kMovingClipGamma, MotionShare);
        const float3 ClipMin = max(Mean - Extent, BoxMin);
        const float3 ClipMax = min(Mean + Extent, BoxMax);
        const float3 Stored  = RGBToYCoCg(ToneWeight(Sanitize(SampleCatmullRom(P.History, Samplers::LinearClamp, HistoryUV, float2(P.DisplaySize)))));
        float3       History = ClipToBox(Stored, (ClipMin + ClipMax) * 0.5, (ClipMax - ClipMin) * 0.5);

        // Detail finer than the render pixels falls outside what this frame's few samples saw without being stale. Where the history agrees with them on average, it stays.
        if (any(History != Stored))
        {
            // The center and its four sides, which say as much as all nine.
            static const int kCross[5] = { 1, 3, 4, 5, 7 };
            float HistoryMean   = 0.0;
            float HistorySquare = 0.0;
            float CurrentMean   = 0.0;
            [ForceUnroll]
            for (int i = 0; i < 5; ++i)
            {
                const int    At       = kCross[i];
                const float2 SampleUV = (float2(Texels[At % 3].x, Texels[At / 3].y) + 0.5 - JitterPixels) / RenderSize + Motion;
                const float  Luma     = RGBToYCoCg(ToneWeight(Sanitize(P.History.SampleLevel(Samplers::LinearClamp, SampleUV, 0.0).rgb))).x;
                HistoryMean   += Luma * 0.2;
                HistorySquare += Luma * Luma * 0.2;
                CurrentMean   += Lumas[At] * 0.2;
            }
            const float Spread = max(Sigma.x, sqrt(max(HistorySquare - HistoryMean * HistoryMean, 0.0)));
            const float Drift  = abs(HistoryMean - CurrentMean) / max(Spread, 1e-4);
            const float Unchanged = (1.0 - smoothstep(kUnchangedDrift, kChangedDrift, Drift)) * (1.0 - MotionShare);
            History = lerp(History, Stored, Unchanged);
        }

        Result = lerp(History, Current, Coverage / max(Samples + Coverage, 1e-8));
    }
    Samples = min(Samples + Coverage, MaxSamples);

    const float4 Final = float4(InverseToneWeight(YCoCgToRGB(Result)), Samples);
    P.Output[Tid.xy] = Final;
}
