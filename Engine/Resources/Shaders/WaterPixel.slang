#include "Includes/Water.slang"
#include "Includes/Noise.slang"
#include "Includes/IBLRuntime.slang"
#include "Includes/ShadowSampling.slang"
#include "Includes/Fog.slang"
#include "Includes/AerialPerspective.slang"
#include "Includes/Weather.slang"

struct PSInput
{
    float4 Position : SV_Position;
    float3 WorldPos : WATER_WORLDPOS;
    float2 BaseXZ   : WATER_BASEXZ;
    float  BedDepth : WATER_BEDDEPTH;
    nointerpolation uint WaterIndex : WATER_INDEX;
};

// View space is +Z forward; visible geometry has positive view Z.
float SceneDistFromRaw(float2 UV, float RawDepth)
{
    return ReconstructViewPos(UV, RawDepth, GetInverseCameraProjection()).z;
}

float SampleSceneDepthRaw(float2 UV)
{
    return Pass().SceneDepth.SampleLevel(Samplers::PointClamp, UV, 0.0).r;
}

// Compared as linear distance, since a fixed raw reverse-Z tolerance grows with distance squared and lets far water swallow low land.
bool IsSceneInFrontOfWater(float2 UV, float SceneRaw, float WaterDist)
{
    return SceneRaw > 0.0 && SceneDistFromRaw(UV, SceneRaw) < WaterDist - (0.01 + WaterDist * 1e-4);
}

float3 SampleSceneColor(float2 UV)
{
    return Pass().SceneColor.SampleLevel(Samplers::LinearClamp, UV, 0.0).rgb;
}

float WaterFbm(float2 P)
{
    // Each octave turned against the last, since axis-aligned value noise shows its lattice as a grid of blobs.
    const float2x2 Turn = float2x2(0.8, -0.6, 0.6, 0.8);
    float Sum = 0.0;
    float Amp = 0.5;
    [unroll]
    for (int i = 0; i < 3; ++i)
    {
        Sum += Amp * ValueNoise2D(P);
        P    = mul(Turn, P) * 2.03 + 17.0;
        Amp *= 0.5;
    }
    return Sum;
}

// The summed swell peaks near four amplitudes above the plane, which is where a crest is thinnest and scatters most.
static const float kScatterLiftAmplitudes = 4.0;
static const float kScatterAmbient        = 0.6;

// Column depth over which water at a shoreline goes from clear to its full tint, so the waterline has no hard edge.
static const float kWetEdgeDepth = 0.6;

// Caustics blur out with depth, and past this many meters per pixel their filaments are too fine to draw without shimmer.
static const float kCausticFalloff      = 0.25;
static const float kCausticMaxFootprint = 0.5;
static const float kCausticGain         = 0.4;
static const uint  kCausticWaves        = 6u;

// Light density under a rippled surface, which is one over how much the ripples' curvature spreads or gathers neighboring rays.
float WaterCaustic(float2 P, float Time)
{
    float Hxx = 0.0;
    float Hzz = 0.0;
    float Hxz = 0.0;
    float K   = 2.0;
    [unroll]
    for (uint i = 0u; i < kCausticWaves; ++i)
    {
        float2 Dir;
        sincos(float(i) * 2.4, Dir.y, Dir.x);
        const float Curve = 0.5 * cos(dot(Dir, P) * K + Time * sqrt(K) * 1.5 + float(i) * 1.7);
        Hxx += Curve * Dir.x * Dir.x;
        Hzz += Curve * Dir.y * Dir.y;
        Hxz += Curve * Dir.x * Dir.y;
        K   *= 1.3;
    }
    const float Spread = abs((1.0 - Hxx) * (1.0 - Hzz) - Hxz * Hxz);
    return min(1.0 / max(Spread, 0.1), 6.0);
}

// Share of the wave slope a pixel keeps at the waterline, where the swell has died and only ripples remain.
static const float kShoreRippleShare = 0.3;

// How far a breaker's crest fills its foam lace, short of the solid white a folded whitecap reaches.
static const float kBreakerFoam = 0.7;

// Reflection share under which the screen-space trace is skipped for the sky alone.
static const float kSSRMinFresnel = 0.04;

// Share of an even stride the first step takes, the rest growing linearly out to the full distance.
static const float kSSRNearShare = 0.25;

[shader("fragment")]
float4 FragmentMain(PSInput Input) : SV_Target0
{
    FGPUWater W = GetWater(Input.WaterIndex);

    uint2  ScreenSize = Scene().ScreenSize.xy;
    float2 ScreenUV   = Input.Position.xy / float2(ScreenSize);

    float  Footprint = max(length(ddx(Input.BaseXZ)), length(ddy(Input.BaseXZ)));
    FWaterSurface Surface = EvaluateWaterSurface(Input.BaseXZ, Input.WaterIndex, GetTime(), Footprint, lerp(kShoreRippleShare, 1.0, ShoreSwell(W, Input.BedDepth)));

    // The bed depth is known per vertex, so its gradient across the surface comes from how it changes over the pixel.
    const FWaterBreaker Breaker = EvaluateWaterBreaker(W, Input.BaseXZ, Input.BedDepth, GetTime());
    if (Breaker.Crest > 0.0)
    {
        const float2 Px  = ddx(Input.BaseXZ);
        const float2 Py  = ddy(Input.BaseXZ);
        const float  Det = Px.x * Py.y - Px.y * Py.x;
        if (abs(Det) > 1e-8)
        {
            const float  Dx   = ddx(Input.BedDepth);
            const float  Dy   = ddy(Input.BedDepth);
            const float2 Grad = float2(Dx * Py.y - Dy * Px.y, Dy * Px.x - Dx * Py.x) / Det;
            const float2 Tilt = Grad * (Breaker.Slope / max(length(Grad), 1.0));
            Surface.Normal    = normalize(Surface.Normal + float3(-Tilt.x, 0.0, -Tilt.y));
        }
    }

    // Opaque geometry in front is rejected by the depth test, so the copy is read only for what lies behind.
    float SceneRawDepth = SampleSceneDepthRaw(ScreenUV);
    float WaterDist     = SceneDistFromRaw(ScreenUV, Input.Position.z);

    float3 N = Surface.Normal;
    if (W.DetailNormal.IsValid())
    {
        float  TileSize = max(W.DetailParams.x, 0.01);
        float  Speed    = W.DetailParams.y;
        float2 Wind     = normalize(W.WindAndWave.xy + float2(1e-5, 0.0));

        // Two scales at an angle to each other so the tiling never lines up, faded out once a tile shrinks below a few pixels.
        const float2 Origin       = GetRenderOrigin().xz;
        const float2 OriginTurned = float2(Origin.x * 0.8 - Origin.y * 0.6, Origin.x * 0.6 + Origin.y * 0.8);
        float2 UV0 = RenderToWorldTiles(Input.BaseXZ, 1.0 / TileSize) + Wind * (GetTime() * Speed);
        float2 UV1 = float2(Input.BaseXZ.x * 0.8 - Input.BaseXZ.y * 0.6, Input.BaseXZ.x * 0.6 + Input.BaseXZ.y * 0.8) / (TileSize * 0.37) + frac(OriginTurned / (TileSize * 0.37)) - Wind * (GetTime() * Speed * 1.3);
        float2 n0  = W.DetailNormal.Sample(Samplers::LinearWrap, UV0).rg * 2.0 - 1.0;
        float2 n1  = W.DetailNormal.Sample(Samplers::LinearWrap, UV1).rg * 2.0 - 1.0;
        float  DetailFade = smoothstep(4.0, 16.0, TileSize * 0.37 / max(Footprint, 1e-4));
        float2 dn  = (n0 + n1) * W.WaveParams.w * DetailFade;

        float3 T = normalize(float3(1.0, 0.0, 0.0) - N * N.x);
        float3 B = cross(N, T);
        N = normalize(N + (T * dn.x + B * dn.y));
    }

    float InteractionFoam = 0.0;
    float RainRoughness   = 0.0;
    if (HasWeather())
    {
        const FWeatherData Weather = GetWeather();

        // Wakes and rings from whatever moves through this water.
        const FWeatherFieldSample Field = SampleWeatherField(Weather, Input.BaseXZ);
        const float FieldGain = Weather.FieldShading.x * W.InteractionParams.x;
        if (Field.Weight > 0.0 && FieldGain > 0.0)
        {
            N = normalize(N + float3(-Field.Slope.x, 0.0, -Field.Slope.y) * FieldGain);
        }
        InteractionFoam = Field.Foam * Weather.FieldShading.y * W.InteractionParams.y;

        // Rain rings fade once a ring shrinks to a few pixels, so distant water roughens instead of shimmering.
        const float Rain = Weather.RainDrops.x;
        if (Rain > 0.0 && W.InteractionParams.z > 0.0)
        {
            const float Exposure = RainExposure(Weather, Input.WorldPos, true);
            const float Resolved = smoothstep(0.08, 0.02, Footprint);
            const float Weight   = Rain * Weather.Surface2.x * W.InteractionParams.z * Exposure;
            if (Weight * Resolved > 0.01)
            {
                const float2 Slope = RainRipples(Input.BaseXZ + GetRenderOrigin().xz, Weather.Surface2.z, Rain);
                N = normalize(N + float3(Slope.x, 0.0, Slope.y) * (Weight * Resolved));
            }
            RainRoughness = 0.08 * Weight;
        }
    }

    // Sub-pixel wave slope folded into roughness, which keeps the sun's glitter path coherent at distance.
    float3 dNdx = ddx(N);
    float3 dNdy = ddy(N);
    float  SlopeVariance   = 0.5 * (dot(dNdx, dNdx) + dot(dNdy, dNdy));
    float  KernelRoughness = min(2.0 * SlopeVariance, 0.25);

    float  Roughness  = W.RefractReflect.z;
    float  BaseAlpha  = max(Roughness * Roughness, 1e-4) + KernelRoughness;
    float  SpecAlpha  = saturate(sqrt(BaseAlpha * BaseAlpha + 2.0 * Surface.FilteredVariance) + RainRoughness);
    float  EffRough   = sqrt(SpecAlpha);

    float3 CameraPos = GetCameraPosition();
    float3 V     = normalize(CameraPos - Input.WorldPos);
    float  NdotV = saturate(dot(N, V));

    bool   HasScene      = (SceneRawDepth > 0.0);
    float3 SceneViewPos  = ReconstructViewPos(ScreenUV, HasScene ? SceneRawDepth : 1e-5, GetInverseCameraProjection());
    float3 SceneWorldPos = mul(GetInverseCameraView(), float4(SceneViewPos, 1.0)).xyz;
    float  WaterViewDist = WorldToView(Input.WorldPos).z;
    float  SceneViewDist = HasScene ? SceneViewPos.z : GetFarPlane();
    float  ColumnDepth   = max(SceneViewDist - WaterViewDist, 0.0);
    float  DepthFade     = saturate(ColumnDepth / max(W.FoamAbsorb.z, 0.01));

    // Submerged only if the scene behind is inside the water's XZ box and below its surface.
    float3 SceneLocal   = mul(W.WorldToWater, float4(SceneWorldPos, 1.0)).xyz;
    float  InsideXZ     = saturate((0.5 - max(abs(SceneLocal.x), abs(SceneLocal.z))) * 16.0);
    float  BelowSurface = saturate((Input.WorldPos.y - SceneWorldPos.y) * 4.0);
    float  SubmergeMask = HasScene ? (InsideXZ * BelowSurface) : 0.0;

    float2 RefractOffset = N.xz * W.RefractReflect.x * (0.25 + 0.75 * DepthFade);
    float2 RefractUV     = ScreenUV + RefractOffset;
    float  RefrRaw       = SampleSceneDepthRaw(RefractUV);
    if (IsSceneInFrontOfWater(RefractUV, RefrRaw, WaterDist) || any(saturate(RefractUV) != RefractUV))
    {
        RefractUV = ScreenUV;
    }
    float3 BehindColor = SampleSceneColor(RefractUV);

    // The water and foam colors are what the surface scatters back, so they take the light a flat diffuse surface would.
    float3 BodyLight = HasIBL() ? SampleDiffuseIrradiance(Input.WorldPos, float3(0.0, 1.0, 0.0))
                                : GetAmbientLightColor() * GetAmbientLightIntensity();
    float  SunShadow = 1.0;
    if (LightData().bHasSun != 0)
    {
        FLight Sun = GetLightAt(0);
        float3 L   = normalize(GetSunDirection());
        SunShadow  = ComputeDirectionalShadow(Sun, Input.WorldPos, N, WorldToView(Input.WorldPos));
        BodyLight += GetLightColor(Sun).rgb * Sun.Intensity * saturate(L.y) * SunShadow * INV_PI;
    }

    // WaterColor tints what is seen through the water, while the lit colors are light the volume itself sends back.
    float  WetEdge    = saturate(ColumnDepth / kWetEdgeDepth);
    float3 WaterColor = lerp(1.0, lerp(W.ShallowColor.rgb, W.DeepColor.rgb, DepthFade), WetEdge);
    float  Murk       = max(W.FoamAbsorb.w, 0.0);
    float  BedVis     = exp(-(2.0 * WetEdge + ColumnDepth) * Murk * (3.0 / max(W.FoamAbsorb.z, 0.1)));

    // Sunlight the waves focus onto a bed that is still visible, followed up the sun's ray to where it entered the surface.
    const float BedDepth = Input.WorldPos.y - SceneWorldPos.y;
    if (SubmergeMask * BedVis * W.InteractionParams.w > 0.01 && LightData().bHasSun != 0)
    {
        const float3 L       = normalize(GetSunDirection());
        const float2 Entry   = SceneWorldPos.xz + L.xz * (BedDepth / max(L.y, 0.2));
        const float  Focus   = saturate(BedDepth * 2.0) * exp(-BedDepth * kCausticFalloff) * smoothstep(kCausticMaxFootprint, kCausticMaxFootprint * 0.3, Footprint);
        BehindColor *= max(1.0 + (WaterCaustic(Entry, GetTime()) - 1.0) * (kCausticGain * W.InteractionParams.w * Focus * SunShadow * saturate(L.y * 4.0)), 0.0);
    }
    float3 Refracted  = lerp(W.DeepColor.rgb * BodyLight, BehindColor * WaterColor, BedVis);
    Refracted = lerp(lerp(W.ShallowColor.rgb, W.DeepColor.rgb, DepthFade) * BodyLight, Refracted, SubmergeMask);

    // Light scattered back out of the water, more of it where a crest stands thin above the plane and most looking through one toward the sun.
    float  WaterPlaneY = mul(W.WaterToWorld, float4(0.0, 0.0, 0.0, 1.0)).y;
    if (LightData().bHasSun != 0)
    {
        FLight Sun    = GetLightAt(0);
        float3 L      = normalize(GetSunDirection());
        float3 SunRad = GetLightColor(Sun).rgb * Sun.Intensity * SunShadow;

        const float Lift    = saturate((Input.WorldPos.y - WaterPlaneY) / max(W.WindAndWave.w * kScatterLiftAmplitudes, 0.1));
        const float Thin    = Lift * Lift;
        const float Grazing = 1.0 - saturate(V.y);
        const float BackLit = pow(saturate(dot(V, -normalize(L + N * 0.5))), 4.0);
        Refracted += W.ShallowColor.rgb * SunRad * (Thin * (kScatterAmbient * Grazing * Grazing * saturate(L.y) * INV_PI + BackLit * W.SSRSpecOpacity.z));
    }

    // Kept above the horizon, since a steep facet would otherwise reflect the dark lower sky as black streaks.
    float3 R         = reflect(-V, N);
    R = normalize(float3(R.x, max(R.y, 0.03), R.z));
    // Probes cover what they captured and the raw sky fills the rest, so open water reflects exactly as before.
    float3 EnvRefl = SamplePrefilter(R, EffRough);
    if (SPEC_REFLECTION_PROBES != 0)
    {
        FProbeSample Probes = SampleReflectionProbes(Input.WorldPos, R, EffRough);
        EnvRefl = Probes.Radiance + (1.0 - Probes.Weight) * EnvRefl;
    }
    const float F0 = 0.02;
    float Fresnel = saturate(F0 + (1.0 - F0) * pow(1.0 - NdotV, W.RefractReflect.w)) * W.RefractReflect.y;

    // Looking steeply down the surface reflects a few percent, which is too little for a traced hit to show over the sky.
    float3 Reflection = EnvRefl;
    float3 DirV       = mul((float3x3)GetCameraView(), R);
    if (Fresnel > kSSRMinFresnel && DirV.z > 0.001)   // view space is +Z forward
    {
        const uint  StepCount = uint(max(W.SSRSpecOpacity.y, 8.0));
        const float MaxDist   = W.SSRSpecOpacity.x;

        // Projection is linear in homogeneous space, so the clip position is a straight line in the distance.
        const float4 Clip0   = mul(GetCameraProjection(), float4(WorldToView(Input.WorldPos), 1.0));
        const float4 ClipDir = mul(GetCameraProjection(), float4(DirV, 0.0));

        // Strides widen with distance, so what stands in the water just ahead is found finely and the far reach costs few steps.
        float Near = 0.0;
        [loop]
        for (uint s = 1u; s <= StepCount; ++s)
        {
            const float U      = float(s) / float(StepCount);
            const float Far    = MaxDist * U * (kSSRNearShare + (1.0 - kSSRNearShare) * U);
            const float4 Clip  = Clip0 + ClipDir * Far;
            const float2 Suv   = (Clip.xy / Clip.w) * 0.5 + 0.5;
            if (any(saturate(Suv) != Suv))
            {
                break;
            }
            const float SampleRaw = SampleSceneDepthRaw(Suv);
            const float Behind    = WaterViewDist + DirV.z * Far - LinearizeSceneDepth(SampleRaw);
            if (SampleRaw > 0.0 && Behind > 0.0 && Behind < (Far - Near) * 3.0)
            {
                // Halved between the last clear step and this one, which lands the hit on the surface the stride stepped past.
                float Lo = Near;
                float Hi = Far;
                [unroll]
                for (int r = 0; r < 4; ++r)
                {
                    const float  Mid  = 0.5 * (Lo + Hi);
                    const float4 MidC = Clip0 + ClipDir * Mid;
                    const float  Raw  = SampleSceneDepthRaw((MidC.xy / MidC.w) * 0.5 + 0.5);
                    const bool   bIn  = Raw > 0.0 && WaterViewDist + DirV.z * Mid > LinearizeSceneDepth(Raw);
                    Lo = bIn ? Lo : Mid;
                    Hi = bIn ? Mid : Hi;
                }
                const float4 HitC   = Clip0 + ClipDir * Hi;
                const float2 HitUV  = (HitC.xy / HitC.w) * 0.5 + 0.5;
                const float  HitRaw = SampleSceneDepthRaw(HitUV);

                // Geometry under the surface is hidden from a reflection off it, so a hit down there is a miss.
                if (HitRaw > 0.0 && ReconstructWorldPos(HitUV, HitRaw).y >= WaterPlaneY - 0.25)
                {
                    const float2 E = abs(HitUV - 0.5) * 2.0;
                    Reflection = lerp(EnvRefl, SampleSceneColor(HitUV), smoothstep(0.0, 0.3, saturate(1.0 - max(E.x, E.y))));
                }
                break;
            }
            Near = Far;
        }
    }

    float3 Color = lerp(Refracted, Reflection, Fresnel);

    if (LightData().bHasSun != 0)
    {
        FLight Sun    = GetLightAt(0);
        float3 L      = normalize(GetSunDirection());
        float3 SunRad = GetLightColor(Sun).rgb * Sun.Intensity;

        float Shadow = SunShadow;

        // GGX against the variance-widened alpha, so distant water sparkles instead of going mirror flat.
        float3 H     = normalize(L + V);
        float  NdotL = saturate(dot(N, L));
        float  NdotH = saturate(dot(N, H));
        float  VdotH = saturate(dot(V, H));

        float A2    = SpecAlpha * SpecAlpha;
        float Denom = NdotH * NdotH * (A2 - 1.0) + 1.0;
        float NDF   = A2 / (PI * Denom * Denom);

        float Kg = SpecAlpha * 0.5;
        float G  = (NdotV / (NdotV * (1.0 - Kg) + Kg)) * (NdotL / (NdotL * (1.0 - Kg) + Kg));
        float Fs = F0 + (1.0 - F0) * pow(1.0 - VdotH, 5.0);

        float Spec = (NDF * G * Fs) / max(4.0 * NdotV * NdotL, 1e-4);
        Color += SunRad * Spec * NdotL * Shadow * W.SSRSpecOpacity.z;
    }

    // Whitecaps where the surface pinches, since a height band would put foam in horizontal stripes.
    const float kFoamGain      = 1.6;
    const float kCrestFoamGain = 1.4;
    const float FoamBias  = lerp(0.25, 0.8, saturate(W.FoamAbsorb.y));
    const float Crest     = saturate(max((FoamBias - Surface.Jacobian) * kFoamGain * 2.0, smoothstep(0.35, 0.95, Breaker.Crest) * kBreakerFoam));

    // Shoreline foam only over a real water column, out to the widest its noisy edge can reach.
    const float Shore  = max(W.FoamAbsorb.x, 0.0);
    const bool  bShore = SubmergeMask > 0.0 && ColumnDepth < min(Shore * 2.8, 10.0);

    // Open water away from any crest, shore or wake has no foam, which is most of a sea and skips every pattern below.
    float Foam = 0.0;
    const float2 PosDx = ddx(Input.WorldPos.xz) * 0.5;
    const float2 PosDy = ddy(Input.WorldPos.xz) * 0.5;
    if (bShore || Crest > 0.0 || InteractionFoam > 0.0)
    {
        float2 Wind = normalize(W.WindAndWave.xy + float2(1e-5, 0.0));
        float  Time = GetTime();
        float  Tile = max(W.DetailParams.z, 0.01);

        // Scroll layout follows tuxalin's foam, two layers at two tilings, with gradients taken out here where every pixel has them.
        float2 Pos = RenderToWorldTiles(Input.WorldPos.xz + V.xz * 0.1, 0.5);
        float2 UV3 = (Pos + Time * 0.01   * Wind) * Tile * 0.25;
        float2 UV4 = (Pos - Time * 0.0045 * Wind) * -0.5 * Tile;
        const bool bTexture = W.FoamTexture.IsValid();
        float f3 = bTexture ? W.FoamTexture.SampleGrad(Samplers::LinearWrap, UV3, PosDx * Tile * 0.25, PosDy * Tile * 0.25).r : WaterFbm(UV3);
        float f4 = bTexture ? W.FoamTexture.SampleGrad(Samplers::LinearWrap, UV4, PosDx * Tile * 0.5, PosDy * Tile * 0.5).r : WaterFbm(UV4);

        if (bShore)
        {
            float2 UV1 = (Pos + Time * 0.01  * Wind) * Tile;
            float2 UV2 = (Pos + Time * 0.015 * Wind) * -0.5 * Tile;
            float f1 = bTexture ? W.FoamTexture.SampleGrad(Samplers::LinearWrap, UV1, PosDx * Tile, PosDy * Tile).r : WaterFbm(UV1);
            float f2 = bTexture ? W.FoamTexture.SampleGrad(Samplers::LinearWrap, UV2, PosDx * Tile * 0.5, PosDy * Tile * 0.5).r : WaterFbm(UV2);

            // Noise-perturbed depth ranges, as tuxalin does, so the foam edge looks natural.
            float2 Ranges = float2(Shore, Shore * 2.5);
            Ranges.x += (WaterFbm(RenderToWorld(Input.WorldPos).xz * 0.1 + Wind * Time * 0.1) - 0.5) * Shore * 0.6;
            Ranges.y += (WaterFbm(RenderToWorld(Input.WorldPos).xz * 0.1 - Wind * Time * 0.1) - 0.5) * Shore * 0.6;
            Ranges = clamp(Ranges, 0.0, 10.0);
            float FoamEdge = max(Ranges.x, Ranges.y);

            // Solid at the waterline and thinning to a lace outward, the pattern cut at a threshold that rises with depth.
            const float Cover = 1.0 - smoothstep(0.0, FoamEdge, ColumnDepth);
            const float Cut   = lerp(0.66, 0.25, Cover);
            const float Wash  = smoothstep(Cut, Cut + 0.25, (f1 + f2) * 0.3 + (f3 + f4) * 0.2);
            Foam = max(Wash, smoothstep(Ranges.x * 0.25, 0.0, ColumnDepth)) * saturate(Cover * 4.0) * SubmergeMask;
        }

        // The pattern is cut at a threshold that falls as the crest pinches, so a whitecap is a lace that fills in, never a gray wash.
        const float Lace = f3 * 0.6 + f4 * 0.4;
        Foam += smoothstep(0.0, 0.25, Crest) * smoothstep(lerp(0.62, 0.22, Crest), lerp(0.62, 0.22, Crest) + 0.14, Lace) * kCrestFoamGain;

        // Wake foam is broken up by the same pattern, so it reads as churned water rather than a painted trail.
        Foam = saturate(Foam * W.DetailParams.w + InteractionFoam * (0.4 + f3 + 0.5 * f4));
    }
    Color = lerp(Color, W.FoamColor.rgb * BodyLight, Foam);

    // Drawn after the atmosphere composite, so the haze and fog the ground already carries are applied here.
    if (Pass().AerialInScatter.IsValid())
    {
        Color = AerialPerspective_Apply(Color, ScreenUV, Input.WorldPos, Pass().AerialInScatter, Pass().AerialTransmittance,
                                        Pass().AerialRange, Pass().AerialIntensity);
    }
    float4 FogTerm = Fog_EvaluateForTranslucent(WorldToView(Input.WorldPos), Input.Position.xy);
    Color = Color * FogTerm.a + FogTerm.rgb;

    float Alpha = saturate(W.SSRSpecOpacity.w);
    return float4(Color, Alpha);
}
