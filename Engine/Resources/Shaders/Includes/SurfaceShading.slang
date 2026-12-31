#pragma once
#include "Includes/SceneGlobals.slang"
#include "Includes/MeshletGeometry.slang"
#include "Includes/GBuffer.slang"
#include "Includes/IBLRuntime.slang"
#include "Includes/ShadowSampling.slang"
#include "Includes/ParallaxOcclusion.slang"
#include "Includes/HashedAlpha.slang"
#include "Includes/DistanceField.slang"

// SHADING_COMPUTE has no rasterizer, so nothing it reaches may use ddx or ddy.
#ifndef TRANSLUCENT
#include "Includes/DBuffer.slang"
#include "Includes/Weather.slang"
#endif

// Frame-uniform light loop features, so a frame without them specializes to 0 and sheds their registers.
[vk::constant_id(10)] const uint SPEC_LOCAL_SHADOWS      = 1;
[vk::constant_id(11)] const uint SPEC_LOCAL_CONTACT      = 1;

// Whether any material on screen uses the model, so the deferred lighting dispatch drops the branch and its registers otherwise.
[vk::constant_id(18)] const uint SPEC_SHADING_CLEARCOAT  = 1;
[vk::constant_id(19)] const uint SPEC_SHADING_FOLIAGE    = 1;
[vk::constant_id(20)] const uint SPEC_SHADING_EXTENDED   = 1;
[vk::constant_id(21)] const uint SPEC_SHADING_SUBSURFACE = 1;

float3 MeshletDebugColor(uint Index)
{
    uint H = Index * 2654435761u;
    H ^= H >> 16;
    H *= 2246822519u;
    H ^= H >> 13;
    H *= 3266489917u;
    H ^= H >> 16;

    return float3(
        float( H         & 0xFFu) / 255.0,
        float((H >>  8)  & 0xFFu) / 255.0,
        float((H >> 16)  & 0xFFu) / 255.0
    );
}

float3 FresnelSchlick(float CosTheta, float3 F0)
{
    float x  = saturate(1.0 - CosTheta);
    float x2 = x * x;
    return F0 + (1.0 - F0) * (x2 * x2 * x);
}

// The frame is built in ParallaxOcclusion.slang so POM and normal decode share it.
float3 GetWorldNormal(float3 FragNormal, float4 FragTangent, float3 TangentSpaceNormal)
{
    // The frame's third row is the normal itself, so a flat map lands on it; a constant flat map folds the frame away.
    if (all(TangentSpaceNormal == float3(0.0, 0.0, 1.0)))
    {
        return FragNormal;
    }

    bool bDegenerate;
    float3x3 TBN = BuildTangentFrame(FragNormal, FragTangent, bDegenerate);
    if (bDegenerate)
    {
        // Keep the geometric normal, since an arbitrary frame flips across the |N.z| ~ 1 pole and would seam.
        return FragNormal;
    }
    return normalize(mul(TangentSpaceNormal, TBN));
}

// Geometric specular antialiasing (Kaplanyan 2016), which the project's Rendering settings turn on.
float ApplyGeometricSpecularAA(float Roughness, float3 dNdx, float3 dNdy)
{
    if (Scene().SpecularAAVariance <= 0.0)
    {
        return Roughness;
    }

    const float Variance = Scene().SpecularAAVariance * (dot(dNdx, dNdx) + dot(dNdy, dNdy));
    const float Kernel   = min(2.0 * Variance, Scene().SpecularAAThreshold);

    // Roughness squared is the GGX alpha the variance adds into; the widening is not linear in roughness.
    const float Alpha = Roughness * Roughness;
    return sqrt(saturate(Alpha + Kernel));
}

// A light-relative vector in the face's own frame, z along the face axis, for positions and directions alike.
float3 CubeFaceLocal(float3 D, uint Face)
{
    switch (Face)
    {
    case 0u:  return float3( D.z,  D.y,  D.x);
    case 1u:  return float3(-D.z,  D.y, -D.x);
    case 2u:  return float3(-D.x, -D.z,  D.y);
    case 3u:  return float3(-D.x,  D.z, -D.y);
    case 4u:  return float3(-D.x,  D.y,  D.z);
    default:  return float3( D.x,  D.y, -D.z);
    }
}

// Matches the shadow face projection, whose near plane is 1% of the radius with a 10 cm floor.
float CubeFaceDepth(float AxisDepth, float Radius)
{
    const float Near     = max(Radius * 0.01, 0.1);
    const float InvRange = 1.0 / (Radius - Near);
    return Radius * InvRange - Radius * Near * InvRange / max(AxisDepth, 1e-6);
}

// The cube face's projection in closed form, the same numbers its view-projection matrix produces without loading it.
float3 ProjectToCubeFace(float3 D, uint Face, float Radius)
{
    const float3 P = CubeFaceLocal(D, Face);
    return float3(P.xy / max(P.z, 1e-6), CubeFaceDepth(P.z, Radius));
}

// Depth of the receiver's tangent plane along the face ray through FaceXY, so a wide kernel never shadows its own surface.
float ReceiverPlaneFaceDepth(float3 FacePos, float3 FaceNormal, float2 FaceXY, float Radius)
{
    const float PlaneDist = dot(FaceNormal, FacePos);
    const float Denom     = dot(FaceNormal, float3(FaceXY, 1.0));
    // A ray that misses the plane, or meets it far off at grazing incidence, falls back to the receiver's own depth.
    const float AxisDepth = PlaneDist * Denom > 1e-8 ? clamp(PlaneDist / Denom, FacePos.z * 0.5, FacePos.z * 2.0) : FacePos.z;
    return CubeFaceDepth(AxisDepth, Radius) - kLocalShadowConstantBias;
}

static const uint  kAreaShadowBlockerTaps = 8u;
static const uint  kAreaShadowFilterTaps  = 12u;
static const float kAreaShadowMaxTexels   = 24.0;

// Percentage-closer soft shadows, since a panel the size of a wall darkens a contact sharply and smears what lies far from its caster.
float AreaLightShadow(FLight Light, FShadowTex Atlas, float2 BaseUV, float2 TexelUV, float2 TileMin, float2 TileMax,
                      float3 FacePos, float3 FaceNormal, float TileTexels, float Rotation)
{
    const float Near          = max(Light.Radius * 0.01, 0.1);
    const float LightSize     = Light.Angles.x + Light.Angles.y;
    const float ReceiverDepth = FacePos.z;
    const float2 FaceXY       = FacePos.xy / max(FacePos.z, 1e-6);
    // A face spans two units of position over depth, so one texel is this much of the face's xy and one meter covers this many texels.
    const float TexelToFaceXY  = 2.0 / TileTexels;
    const float TexelsPerMeter = TileTexels / (2.0 * max(ReceiverDepth, Near));
    const float2 Step          = float2(cos(kVogelGoldenAngle), sin(kVogelGoldenAngle));

    const float SearchTexels = clamp(LightSize * 0.5 * TexelsPerMeter, 1.0, kAreaShadowMaxTexels);
    float  BlockerDepth = 0.0;
    float  Blockers     = 0.0;
    float2 Dir          = float2(cos(Rotation), sin(Rotation));
    for (uint Tap = 0u; Tap < kAreaShadowBlockerTaps; ++Tap)
    {
        const float2 Offset = Dir * sqrt((float(Tap) + 0.5) / float(kAreaShadowBlockerTaps)) * SearchTexels;
        const float  Stored = Atlas.SampleLevel(clamp(BaseUV + Offset * TexelUV, TileMin, TileMax), 0.0).r;
        if (Stored < ReceiverPlaneFaceDepth(FacePos, FaceNormal, FaceXY + Offset * TexelToFaceXY, Light.Radius))
        {
            // Inverts ProjectToCubeFace's depth back to the distance along the face axis.
            BlockerDepth += Light.Radius * Near / max(Light.Radius - Stored * (Light.Radius - Near), 1e-4);
            Blockers     += 1.0;
        }
        Dir = RotateVogel(Dir, Step);
    }
    // Every tap blocked or none blocked means the pixel sits deep in umbra or fully lit, and filtering would not change it.
    if (Blockers == 0.0)
    {
        return 1.0;
    }
    if (Blockers == float(kAreaShadowBlockerTaps))
    {
        return 0.0;
    }
    BlockerDepth /= Blockers;

    const float PenumbraTexels = clamp(LightSize * max(ReceiverDepth - BlockerDepth, 0.0) / max(BlockerDepth, Near) * TexelsPerMeter,
                                       1.0, kAreaShadowMaxTexels);
    float Lit = 0.0;
    Dir = float2(cos(Rotation), sin(Rotation));
    for (uint Tap = 0u; Tap < kAreaShadowFilterTaps; ++Tap)
    {
        const float2 Offset = Dir * sqrt((float(Tap) + 0.5) / float(kAreaShadowFilterTaps)) * PenumbraTexels;
        Lit += Atlas.SampleCmpLevelZero(clamp(BaseUV + Offset * TexelUV, TileMin, TileMax),
                                        ReceiverPlaneFaceDepth(FacePos, FaceNormal, FaceXY + Offset * TexelToFaceXY, Light.Radius));
        Dir = RotateVogel(Dir, Step);
    }
    return Lit / float(kAreaShadowFilterTaps);
}

float ComputeLocalShadow(FLight Light, float3 FragmentPos, float3 Normal)
{
    const bool   bSpot          = HasFlag(Light.Flags, ELightFlags::Spot);
    const float3 LightToFrag    = FragmentPos - Light.Position;
    const float3 LightDirToFrag = -normalize(LightToFrag);

    uint Face = 0u;
    if (!bSpot)
    {
        const float3 A = abs(LightToFrag);
        Face = (A.x >= A.y && A.x >= A.z) ? (LightToFrag.x >= 0.0 ? 0u : 1u)
             : (A.y >= A.z)               ? (LightToFrag.y >= 0.0 ? 2u : 3u)
             :                              (LightToFrag.z >= 0.0 ? 4u : 5u);
    }

    const FLightShadow ShadowTile = GetShadowTile(Light.ShadowDataIndex, Face);
    if (ShadowTile.ShadowMapIndex < 0)
    {
        return 1.0;
    }

    uint AtlasW, AtlasH;
    ShadowAtlas().GetDimensions(AtlasW, AtlasH);
    const float2 TexelUV = 1.0 / float2(AtlasW, AtlasH);

    // A texel's world footprint at this receiver, since a bias in projected depth grows with the square of the distance.
    const float  AtlasTileTexels = max(ShadowTile.AtlasUVScale.x * float(AtlasW), 1.0);
    const float  SpotCos         = clamp(Light.Angles.y, 1e-3, 1.0);
    const float  TanHalfFov      = bSpot ? sqrt(1.0 - SpotCos * SpotCos) / SpotCos : 1.0;
    const float3 AbsToFrag       = abs(LightToFrag);
    const float  AxisDepth       = bSpot ? -dot(LightToFrag, normalize(Light.Direction.xyz)) : max(AbsToFrag.x, max(AbsToFrag.y, AbsToFrag.z));
    const float  WorldTexel      = 2.0 * TanHalfFov * max(AxisDepth, 0.0) / AtlasTileTexels;

    const float  NdotL       = saturate(dot(Normal, LightDirToFrag));
    const float  SlopeFactor = sqrt(max(1.0 - NdotL * NdotL, 0.0));
    const float  DepthBias   = WorldTexel * (kLocalShadowDepthBiasTexels + kLocalShadowSlopeBiasTexels * SlopeFactor);
    const float3 OffsetPos   = FragmentPos + Normal * (WorldTexel * kLocalShadowNormalBiasTexels * saturate(1.0 - NdotL))
                             + LightDirToFrag * DepthBias;

    float3 ProjCoords;
    if (bSpot)
    {
        const float4 ShadowCoord = mul(GetShadowViewProjection(Light.ShadowDataIndex, 0u), float4(OffsetPos, 1.0));
        ProjCoords = ShadowCoord.xyz / max(ShadowCoord.w, 1e-6);
    }
    else
    {
        ProjCoords = ProjectToCubeFace(OffsetPos - Light.Position, Face, Light.Radius);
    }

    if (ProjCoords.z < 0.0 || ProjCoords.z > 1.0)
    {
        return 1.0;
    }

    const float  RefDepth = ProjCoords.z - kLocalShadowConstantBias;
    const float2 BaseUV   = ShadowTile.AtlasUVOffset + saturate(ProjCoords.xy * 0.5 + 0.5) * ShadowTile.AtlasUVScale;
    // Taps clamp half a texel inside the face rect so the comparison footprint never reads a neighboring tile.
    const float2 TileMin  = ShadowTile.AtlasUVOffset + TexelUV * 0.5;
    const float2 TileMax  = ShadowTile.AtlasUVOffset + ShadowTile.AtlasUVScale - TexelUV * 0.5;
    if (HasFlag(Light.Flags, ELightFlags::Area))
    {
        const float4 Clip = WorldToClip(FragmentPos);
        const float2 Pixel = (Clip.xy / max(Clip.w, 1e-6) * 0.5 + 0.5) * float2(GetScreenSize());
        return AreaLightShadow(Light, ShadowAtlas(), BaseUV, TexelUV, TileMin, TileMax, CubeFaceLocal(OffsetPos - Light.Position, Face),
                               CubeFaceLocal(Normal, Face), AtlasTileTexels, InterleavedGradientNoise(Pixel) * TWO_PI);
    }

    const FShadowPCF PCF = { ShadowAtlas(), BaseUV, TexelUV, RefDepth, float2(0.0, 0.0), TileMin, TileMax };
    // A half-integer radius is one exact tent, where a stretched smaller kernel showed each shadow texel as a stair.
    return PCF.FilterRadius(LightData().SunShadow.LocalFilterRadiusTexels, ShadowKernelSizeForTaps(16));
}

float ComputeShadowFactor(FLight Light, float3 FragmentPos, float3 Normal, float3 ViewPosition, bool ReceiveShadow)
{
    if (!ReceiveShadow)
    {
        return 1.0;
    }
    if (HasFlag(Light.Flags, ELightFlags::Directional))
    {
        return ComputeDirectionalShadow(Light, FragmentPos, Normal, ViewPosition);
    }
    return ComputeLocalShadow(Light, FragmentPos, Normal);
}

// Sun occlusion traced past the virtual shadow range from the opaque depth, so translucency never reads it.
float SunFarShadowMask(float2 ScreenPos)
{
// A forward masked surface writes its own depth after the trace, so its pixels describe whatever was behind it.
#if !defined(TRANSLUCENT) && !(defined(MASKED) && !defined(SHADING_COMPUTE))
    const FTexture2D Mask = Scene().GTAOSettings.SunShadowMask;
    if (Mask.IsValid())
    {
        return Mask.Load(int3(int2(ScreenPos), 0)).r;
    }
#endif
    return 1.0;
}

// Bounds the per-light cost, since every contact-shadowed light pays this march again at each pixel.
static const uint kLocalContactMaxSteps = 8u;

// Kept out of ComputeShadowFactor, which inlines at two sites; only local lights ever reach this one.
float LocalContactShadow(FLight Light, float3 FragmentPos, float3 Normal, float2 ScreenPos)
{
    const float Reach = float((Light.Flags >> LIGHT_CONTACT_LENGTH_SHIFT) & LIGHT_CONTACT_LENGTH_MASK) * 0.01;
    const float3 ViewP = mul(GetCameraView(), float4(FragmentPos, 1.0)).xyz;
    const float2 Size  = float2(GetScreenSize());

    // One step per two pixels of reach, so a distant or short trace costs less and one under two pixels costs nothing.
    const uint Steps = min(uint(ContactReachPixels(Reach, ViewP.z, Size.y) * 0.5), kLocalContactMaxSteps);
    if (Steps == 0u || !Scene().SceneDepth.IsValid())
    {
        return 1.0;
    }

    float3 PlaneN = NormalWorldToView(Normal);
    const float3 ViewL = normalize(NormalWorldToView(normalize(Light.Position - FragmentPos)));
    float Weight = ContactGrazingWeight(dot(PlaneN, ViewL));

    // A facet tilted off its smoothed normal would shadow itself. A forward surface is not in the scene depth and keeps its normal.
#ifdef SHADING_COMPUTE
    const int2 Pixel = int2(ScreenPos);
    PlaneN  = DepthPlaneNormal(Scene().SceneDepth, Pixel, Scene().SceneDepth.Load(int3(Pixel, 0)).r, ViewP, Size);
    PlaneN  = dot(PlaneN, ViewP) > 0.0 ? -PlaneN : PlaneN;
    Weight *= ContactGrazingWeight(dot(PlaneN, ViewL));
#endif
    if (Weight <= 0.0)
    {
        return 1.0;
    }

    // Unjittered, since nothing filters this per-light march afterward and noise would stay on screen.
    const float2 Contact = ContactShadow(ViewP, PlaneN, ViewL, 0.5, Reach, Steps);
    return lerp(1.0, Contact.x * Contact.y, Weight);
}

// Debug visualizers stay out of the compute lane; the deferred renderer resolves them in SceneDebugViewPixel.slang.
#ifndef SHADING_COMPUTE

// Pixel-shader cost is irrelevant here, only the shadow level debug view calls it.
int FindSunShadowDataIndex()
{
    if (LightData().bHasSun == 0u)
    {
        return INDEX_NONE;
    }
    // The sun always holds slot 0 of the sorted list.
    const FLight Sun = GetLightAt(0u);
    return GetNumLights() > 0u && HasFlag(Sun.Flags, ELightFlags::Directional) ? Sun.ShadowDataIndex : INDEX_NONE;
}

// Dark gray means no sun shadow, light gray past the shadowed range, a tint per level, and dim where the level holds no page.
float3 ShadowLevelDebugColor(float3 FragmentPos, float3 ShadedBase)
{
    if (FindSunShadowDataIndex() == INDEX_NONE)
    {
        return float3(0.08, 0.08, 0.08);
    }

    const int Wanted = VirtualShadowLevelForDistance(length(FragmentPos - GetCameraPosition()));
    if (Wanted > (int)LightData().SunShadow.LastLevel)
    {
        return float3(0.18, 0.18, 0.18);
    }
    const uint Level = ClampVirtualShadowLevel(Wanted);
    const FVirtualShadowLevel Lv = VirtualShadowLevel(Level);
    const float3 LevelTints[4] = { float3(1.00, 0.25, 0.25), float3(0.25, 1.00, 0.30), float3(0.30, 0.45, 1.00), float3(1.00, 0.85, 0.25) };
    const float3 Color = lerp(LevelTints[Level % 4u] * 0.4, LevelTints[Level % 4u], 0.5 + 0.5 * saturate(Luminance(ShadedBase)));
    float2 Texel;
    float  Depth;
    uint2  Origin;
    if (!ProjectToVirtualShadow(Lv, FragmentPos, Texel, Depth) || !FindVirtualShadowPage(Level, Lv, int2(Texel) >> int(VSM_PAGE_SHIFT), Origin))
    {
        return Color * 0.25;
    }
    // Thin dark lines on the page grid.
    const float2 InPage = fmod(Texel, float(VSM_PAGE_SIZE));
    return any(InPage < 1.5) ? Color * 0.5 : Color;
}

static const uint kShadowCauseColors[VSM_CAUSE_COUNT] = { VSM_CAUSE_COLORS };
static const float kMaxRedrawFadeStep = 1.0 / 30.0;

// Gray where the page under a surface has kept what it holds, and the cause's color where it just drew again.
float3 ShadowRedrawDebugColor(float3 FragmentPos, float3 ShadedBase)
{
    const float3 Kept = float3(0.35, 0.35, 0.35) * (0.25 + 0.75 * saturate(Luminance(ShadedBase)));
    const int Wanted  = VirtualShadowLevelForDistance(length(FragmentPos - GetCameraPosition()));
    if (FindSunShadowDataIndex() == INDEX_NONE || Wanted > (int)LightData().SunShadow.LastLevel)
    {
        return Kept * 0.4;
    }

    const uint Level = ClampVirtualShadowLevel(Wanted);
    const FVirtualShadowLevel Lv = VirtualShadowLevel(Level);
    float2 Texel;
    float  Depth;
    uint2  Origin;
    if (!ProjectToVirtualShadow(Lv, FragmentPos, Texel, Depth) || !FindVirtualShadowPage(Level, Lv, int2(Texel) >> int(VSM_PAGE_SHIFT), Origin))
    {
        return Kept * 0.4;
    }

    const int2 Global = Lv.PageOrigin + (int2(Texel) >> int(VSM_PAGE_SHIFT));
    const uint State  = GetSceneRoot().VirtualShadowPages.Get(VirtualShadowPageIndex(Level, Global)).State;
    const uint Cause  = min((State & VSM_STATE_CAUSE_MASK) >> VSM_STATE_CAUSE_SHIFT, VSM_CAUSE_COUNT - 1u);
    // Shifted up, so the subtraction wraps where the stored frame does.
    const uint Age    = ((LightData().SunShadow.Frame << VSM_STATE_FRAME_SHIFT) - (State & ~((1u << VSM_STATE_FRAME_SHIFT) - 1u))) >> VSM_STATE_FRAME_SHIFT;
    const float3 Tint = pow(UnpackColor(kShadowCauseColors[Cause]).rgb, 2.2);
    // A slow frame would otherwise fade every page at once.
    const float Heat  = saturate(1.0 - float(Age) * min(GetDeltaTime(), kMaxRedrawFadeStep));
    const float3 Color = lerp(Kept, Tint * (0.4 + 0.6 * saturate(Luminance(ShadedBase))), Heat);
    const float2 InPage = fmod(Texel, float(VSM_PAGE_SIZE));
    return any(InPage < 1.5) ? Color * 0.5 : Color;
}

#endif // !SHADING_COMPUTE

// The roughness-dependent half of the specular lobe, rebuilt per light so each can raise the floor.
struct FSpecLobe
{
    float A2;            // GGX alpha squared, float so low-roughness highlights don't underflow
    float VisA;          // Smith height-correlated visibility, NdotL coefficient
    float VisB;          // Smith height-correlated visibility, constant term
};

// Heitz 2014 joint approximation, its 1 / (4 NdotV NdotL) denominator already folded in.
FSpecLobe MakeSpecLobe(float Roughness, float NdotV)
{
    const float Alpha = Roughness * Roughness;

    // Expanding the denominator leaves NdotL as its only variable.
    FSpecLobe Lobe;
    Lobe.A2   = Alpha * Alpha;
    Lobe.VisA = 2.0 * NdotV * (1.0 - Alpha) + Alpha;
    Lobe.VisB = Alpha * NdotV;
    return Lobe;
}

float SpecVisibility(FSpecLobe Lobe, float NdotL)
{
    return 0.5 * rcp(NdotL * Lobe.VisA + Lobe.VisB);
}

// Terms that do not change across the light loop.
struct FShadingContext
{
    float3 N;
    float3 V;
    float  NdotV;        // max(dot(N,V), 1e-4)
    float  Roughness;    // surface value, before any per-light floor
    float3 F0;
    float3 DiffuseBase;  // Albedo * (1-Metallic) / PI
    float3 EnergyComp;   // multi-scatter compensation (Turquin 2019)
};

// Distance window times spot cone, zero wherever the light cannot reach, which lets callers skip its shadow and BRDF.
float LightAttenuation(FLight Light, float3 L, float Distance)
{
    if (HasFlag(Light.Flags, ELightFlags::Directional))
    {
        return 1.0;
    }

    // The rectangle integral already carries the distance, so an area light takes only its window and its front face.
    if (HasFlag(Light.Flags, ELightFlags::Area))
    {
        const float Window = 1.0 - smoothstep(clamp(Light.Falloff, 0.0, 1.0), 1.0, Distance / Light.Radius);
        return dot(Light.Direction.xyz, L) > 0.0 ? Window : 0.0;
    }

    float Attenuation = 1.0 / max(Distance * Distance, 1e-8);
    float DistRatio   = Distance / Light.Radius;
    Attenuation      *= 1.0 - smoothstep(clamp(Light.Falloff, 0.0, 1.0), 1.0, DistRatio);

    if (HasFlag(Light.Flags, ELightFlags::Spot))
    {
        float3 LightDir = normalize(Light.Direction.xyz);
        float  CosTheta = dot(LightDir, L);
        Attenuation    *= clamp((CosTheta - Light.Angles.y) / max(Light.Angles.x - Light.Angles.y, 0.001), 0.0, 1.0);
    }
    return Attenuation;
}

// Hill and Heitz's fit of theta over sin(theta), so a polygon edge integrates without acos.
float3 IntegrateRectEdge(float3 A, float3 B)
{
    const float CosTheta = dot(A, B);
    const float AbsCos   = abs(CosTheta);
    const float Fit      = (0.8543985 + (0.4965155 + 0.0145206 * AbsCos) * AbsCos)
                         / (3.4175940 + (4.1616724 + AbsCos) * AbsCos);
    const float ThetaOverSin = CosTheta > 0.0 ? Fit : 0.5 * rsqrt(max(1.0 - CosTheta * CosTheta, 1e-7)) - Fit;
    return cross(A, B) * ThetaOverSin;
}

// Corners relative to the shaded point, wound around the light's forward axis.
struct FAreaLightRect
{
    float3 C0;
    float3 C1;
    float3 C2;
    float3 C3;
    float  Area;
};

FAreaLightRect GetAreaLightRect(FLight Light, float3 P)
{
    const float3 Forward  = -normalize(Light.Direction.xyz);
    const float3 Right    = UnpackNormal(asuint(Light.VolumetricScatteringRadius));
    const float3 Up       = cross(Forward, Right);
    const float2 HalfSize = max(Light.Angles, float2(1e-3, 1e-3));
    const float3 ToCenter = Light.Position - P;
    const float3 X        = Right * HalfSize.x;
    const float3 Y        = Up * HalfSize.y;

    FAreaLightRect Rect;
    Rect.C0   = ToCenter - X - Y;
    Rect.C1   = ToCenter + X - Y;
    Rect.C2   = ToCenter + X + Y;
    Rect.C3   = ToCenter - X + Y;
    Rect.Area = 4.0 * HalfSize.x * HalfSize.y;
    return Rect;
}

// Takes unit vectors, so each corner is normalized once rather than once per edge it bounds.
float LTCEdge(float3 A, float3 B)
{
    return IntegrateRectEdge(A, B).z;
}

// A convex quad crosses the horizon at most once each way, so the clipped polygon is its upper edges plus one horizon edge.
float LTCClippedQuad(float3 L0, float3 L1, float3 L2, float3 L3)
{
    const float3 Points[4] = { L0, L1, L2, L3 };
    const float3 Units[4]  = { normalize(L0), normalize(L1), normalize(L2), normalize(L3) };
    float  Sum    = 0.0;
    float3 Exit   = float3(0.0);
    float3 Entry  = float3(0.0);
    bool   bExits = false;
    [ForceUnroll]
    for (uint Index = 0u; Index < 4u; ++Index)
    {
        const uint   Next    = (Index + 1u) & 3u;
        const float3 A       = Points[Index];
        const float3 B       = Points[Next];
        const bool   bAbove  = A.z >= 0.0;
        const bool   bBAbove = B.z >= 0.0;
        if (bAbove && bBAbove)
        {
            Sum += LTCEdge(Units[Index], Units[Next]);
        }
        else if (bAbove != bBAbove)
        {
            const float3 Cross = normalize(A + (B - A) * (A.z / (A.z - B.z)));
            if (bAbove)
            {
                Sum   += LTCEdge(Units[Index], Cross);
                Exit   = Cross;
                bExits = true;
            }
            else
            {
                Sum  += LTCEdge(Cross, Units[Next]);
                Entry = Cross;
            }
        }
    }
    if (bExits)
    {
        Sum += LTCEdge(Exit, Entry);
    }
    return abs(Sum);
}

static const float kLTCTableSize = 64.0;

// In half diagonals of the rectangle.
static const float kAreaLightPointDistance = 8.0;

// Heitz et al. 2016, the rectangle carried into the space where the GGX lobe is a clamped cosine and integrated there.
float3 AreaLightLTCSpecular(FAreaLightRect Rect, float3 N, float3 V, float NdotV, float Roughness, float3 F0)
{
    const float2 UV  = (float2(saturate(Roughness), sqrt(saturate(1.0 - NdotV))) * (kLTCTableSize - 1.0) + 0.5) / kLTCTableSize;
    const float4 T   = GetSceneRoot().LTCMatrix.SampleLevel(Samplers::LinearClamp, UV, 0.0);
    const float2 Amp = GetSceneRoot().LTCAmplitude.SampleLevel(Samplers::LinearClamp, UV, 0.0).rg;
    const float3x3 InvM = float3x3(float3(T.x, 0.0, T.z), float3(0.0, 1.0, 0.0), float3(T.y, 0.0, T.w));

    // Looking straight down the normal the fitted lobe is isotropic, so any tangent works there.
    float3 T1 = V - N * dot(V, N);
    T1 = dot(T1, T1) > 1e-8 ? normalize(T1) : normalize(cross(N, abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0)));
    const float3x3 ToLobe = mul(InvM, float3x3(T1, cross(N, T1), N));

    const float Integral = LTCClippedQuad(mul(ToLobe, Rect.C0), mul(ToLobe, Rect.C1), mul(ToLobe, Rect.C2), mul(ToLobe, Rect.C3));
    return Integral * (F0 * Amp.x + (1.0 - F0) * Amp.y);
}

// The form factor's direction and the radiance a point light there would need to deliver the rectangle's diffuse light.
void AreaLightDiffuse(FAreaLightRect Rect, float3 Emitted, float3 N, out float3 OutL, out float3 OutRadiance)
{
    const float3 C0 = normalize(Rect.C0);
    const float3 C1 = normalize(Rect.C1);
    const float3 C2 = normalize(Rect.C2);
    const float3 C3 = normalize(Rect.C3);
    // The edge fit already folds in one over two pi, so pi times the sum is irradiance per unit radiance.
    float3 FormFactor = PI * (IntegrateRectEdge(C0, C1) + IntegrateRectEdge(C1, C2) + IntegrateRectEdge(C2, C3) + IntegrateRectEdge(C3, C0));
    FormFactor = dot(FormFactor, Rect.C0 + Rect.C2) < 0.0 ? -FormFactor : FormFactor;

    OutL        = FormFactor * rsqrt(max(dot(FormFactor, FormFactor), 1e-12));
    OutRadiance = Emitted * (max(dot(FormFactor, N), 0.0) / max(dot(N, OutL), 1e-3));
}

// Extended lobes have no fitted tables, so the reflection ray's hit clamped into the rectangle stands in for the whole light.
void AreaLightRepresentativePoint(FLight Light, FAreaLightRect Rect, float3 Emitted, float3 N, float3 V, float Roughness,
                                  out float3 OutL, out float3 OutRadiance)
{
    const float3 Forward  = -normalize(Light.Direction.xyz);
    const float3 Right    = UnpackNormal(asuint(Light.VolumetricScatteringRadius));
    const float3 Up       = cross(Forward, Right);
    const float2 HalfSize = max(Light.Angles, float2(1e-3, 1e-3));
    const float3 ToCenter = (Rect.C0 + Rect.C2) * 0.5;

    const float3 Reflected = reflect(-V, N);
    const float  RdotF     = dot(Reflected, Forward);
    const float  RayT      = RdotF < -1e-4 ? dot(ToCenter, Forward) / RdotF : length(ToCenter);
    const float3 Local     = Reflected * RayT - ToCenter;
    const float3 ToRect    = ToCenter + Right * clamp(dot(Local, Right), -HalfSize.x, HalfSize.x)
                                      + Up * clamp(dot(Local, Up), -HalfSize.y, HalfSize.y);
    const float  DistSq    = max(dot(ToRect, ToRect), 1e-8);
    OutL = ToRect * rsqrt(DistSq);

    // Karis's widening, with the rectangle as the disk of equal area, keeps the lobe's energy as it spreads.
    const float Alpha     = max(Roughness * Roughness, 1e-3);
    const float WideAlpha = saturate(Alpha + sqrt(Rect.Area / PI) * 0.5 * rsqrt(DistSq));
    const float Energy    = (Alpha / WideAlpha) * (Alpha / WideAlpha);
    OutRadiance = Emitted * (Rect.Area * max(dot(-OutL, Forward), 0.0) / DistSq * Energy);
}

// Shared by the base BRDF and the clearcoat lobe so the two layers cannot disagree.
float3 ComputeLightRadiance(FLight Light, float3 L, float Distance)
{
    return GetLightColor(Light).rgb * Light.Intensity * LightAttenuation(Light, L, Distance);
}

// Kept out of FShadingContext, which is live for every pixel, so it only costs inside the clearcoat branch.
float EvaluateClearcoatLobe(float3 N, float3 V, float3 L, float ClearcoatRoughness, out float OutFresnel)
{
    const float3 H     = normalize(V + L);
    const float  NdotH = saturate(dot(N, H));
    const float  NdotV = saturate(dot(N, V));
    const float  NdotL = saturate(dot(N, L));
    const float  LdotH = saturate(dot(L, H));

    // A perfectly smooth coat is a delta the raster path cannot resolve.
    const float  Rough = max(ClearcoatRoughness, 0.045);
    const float  A     = Rough * Rough;
    const float  A2    = A * A;

    const float  D_Denom = NdotH * NdotH * (A2 - 1.0) + 1.0;
    const float  D       = A2 / max(PI * D_Denom * D_Denom, 1e-6);

    // Kelemen visibility, accurate enough for a thin smooth layer.
    const float  Vis = 0.25 / max(LdotH * LdotH, 1e-4);

    OutFresnel = 0.04 + 0.96 * pow(1.0 - LdotH, 5.0);
    return D * Vis * OutFresnel * NdotL;
}

// Thin-surface translucency (Barre-Brisebois and Bouchard, GDC 2011), the forward-scatter lobe that makes a backlit leaf glow.

// Depth of foliage the sun can still push light through, past which the lobe is fully extinguished.
static const float kFoliagePenetrationMeters = 0.5;

// A binary shadow test cannot feed this lobe, since a leaf's own front face is its occluder.
float SunTransmissionShadow(FLight Sun, float3 WorldPosition, bool bReceiveShadow)
{
    if (!bReceiveShadow)
    {
        return 1.0;
    }
    return 1.0 - saturate(SunOccluderDepthWS(Sun, WorldPosition) / kFoliagePenetrationMeters);
}

float3 EvaluateTransmission(FShadingContext S, float3 L, float3 Radiance, float3 Transmission, float Thickness)
{
    // Bending by the normal gives a curved leaf a soft gradient instead of one hot spot.
    const float Distortion = 0.2;
    const float Power      = 6.0;

    const float3 BackLight = normalize(L + S.N * Distortion);
    const float  Forward   = pow(saturate(dot(S.V, -BackLight)), Power);

    return Transmission * Thickness * Forward * Radiance;
}

// Frostbite's energy-renormalized Burley term, so rough surfaces brighten and smooth ones darken toward grazing.
float BurleyDiffuseScale(float NdotL, float NdotV, float LdotH, float Roughness)
{
    const float EnergyBias   = 0.5 * Roughness;
    const float EnergyFactor = lerp(1.0, 1.0 / 1.51, Roughness);
    const float Fd90         = EnergyBias + 2.0 * LdotH * LdotH * Roughness;
    const float L5           = 1.0 - NdotL;
    const float V5           = 1.0 - NdotV;
    const float LightScatter = 1.0 + (Fd90 - 1.0) * (L5 * L5) * (L5 * L5) * L5;
    const float ViewScatter  = 1.0 + (Fd90 - 1.0) * (V5 * V5) * (V5 * V5) * V5;
    return LightScatter * ViewScatter * EnergyFactor;
}

#include "Includes/SurfaceLobes.slang"
#include "Includes/MetallicFlakes.slang"

// Diffuse and specular return separately so translucency keeps reflections un-premultiplied.
void EvaluateRadianceContributionSplit(FLight Light, FShadingContext S, float3 L, float3 Radiance,
                                       out float3 OutDiffuse, out float3 OutSpecular)
{
    OutDiffuse  = float3(0.0);
    OutSpecular = float3(0.0);

    float NdotLf = max(dot(S.N, L), 0.0);
    if (NdotLf <= 0.0)
    {
        return;
    }

    float3 H        = normalize(S.V + L);

    // Rebuilt per light rather than cached, because branching on the floor cost 75 more instructions.
    const FSpecLobe Lobe = MakeSpecLobe(max(S.Roughness, GetLightMinRoughness(Light)), S.NdotV);

    // NDF stays full precision, NdotH near 1.0 needs the mantissa.
    float NdotH = max(dot(S.N, H), 0.0);
    float Denom = NdotH * NdotH * (Lobe.A2 - 1.0) + 1.0;
    float NDF   = Lobe.A2 / (PI * Denom * Denom);

    float  HdotV = max(dot(H, S.V), 0.0);
    float3 F     = FresnelSchlick(HdotV, S.F0);

    float3 SpecTint = F * S.EnergyComp;
    float3 Diffuse  = S.DiffuseBase * BurleyDiffuseScale(NdotLf, S.NdotV, HdotV, S.Roughness);

    float3 Spec = SpecTint * (NDF * SpecVisibility(Lobe, NdotLf));

    OutDiffuse  = Diffuse * Radiance * NdotLf;
    OutSpecular = Spec * Radiance * NdotLf;
}

void EvaluateLightContributionSplit(FLight Light, FShadingContext S, float3 L, float Distance,
                                    out float3 OutDiffuse, out float3 OutSpecular)
{
    EvaluateRadianceContributionSplit(Light, S, L, ComputeLightRadiance(Light, L, Distance), OutDiffuse, OutSpecular);
}

float3 EvaluateRadianceContribution(FLight Light, FShadingContext S, float3 L, float3 Radiance)
{
    float3 Diffuse, Specular;
    EvaluateRadianceContributionSplit(Light, S, L, Radiance, Diffuse, Specular);
    return Diffuse + Specular;
}

float3 EvaluateLightContribution(FLight Light, FShadingContext S, float3 L, float Distance)
{
    return EvaluateRadianceContribution(Light, S, L, ComputeLightRadiance(Light, L, Distance));
}

// One light through whichever lobes this pixel has, the extended ones only where the material asked for them.
void EvaluateSurfaceLight(FLight Light, FShadingContext S, FExtendedLobes X, bool bLobes, float3 L, float3 Radiance,
                          out float3 OutDiffuse, out float3 OutSpecular)
{
    if (bLobes)
    {
        EvaluateExtendedContributionSplit(X, S.N, S.V, S.NdotV, max(S.Roughness, GetLightMinRoughness(Light)), S.F0,
                                          S.DiffuseBase, S.EnergyComp, L, Radiance, OutDiffuse, OutSpecular);
        return;
    }
    EvaluateRadianceContributionSplit(Light, S, L, Radiance, OutDiffuse, OutSpecular);
}

struct FShadedSurface
{
    float3 Color;       // translucent holds only the transmission-modulated terms (diffuse, ambient diffuse, emissive)
    float3 Reflection;  // translucent specular, kept out of Color so alpha does not attenuate it
    float  Alpha;
    // Translucent reflectance added to coverage so stacked glass darkens instead of summing reflections toward white.
    float  ReflectionCoverage;
};

// DBuffer decals composite here so they receive lights and shadows like the surface under them.
FGBufferData BuildGBufferData(FBaseVertexOutput Input, FMaterialPixelInputs Material)
{
    FGBufferData G = DefaultGBufferData();
    G.BaseColor        = Material.Diffuse;
    G.AmbientOcclusion = Material.AmbientOcclusion;
    G.WorldNormal      = GetWorldNormal(normalize(Input.NormalWS.xyz), Input.TangentWS, Material.Normal);
    G.SelfShadow       = Material.SelfShadow;
    G.Roughness        = max(Material.Roughness, 0.045);
    G.Metallic         = Material.Metallic;
    G.Specular         = Material.Specular;
    G.Emissive         = Material.Emissive;
    G.bReceiveShadow   = (Input.InstanceFlags & (uint)EInstanceFlags::ReceiveShadow) != 0u;
    G.bContactShadows  = (Input.InstanceFlags & (uint)EInstanceFlags::NoContactShadows) == 0u;

    G.Clearcoat          = Material.Clearcoat;
    G.ClearcoatRoughness = Material.ClearcoatRoughness;
    G.BottomNormal       = G.WorldNormal;
    G.Transmission       = Material.Transmission;
    G.Thickness          = Material.Thickness;

    // Read from the material flags at runtime, since models that only reinterpret GBuffer channels do not justify a variant each.
    const uint MatFlags = GetMaterialFlags(Input.MaterialIndex);
    G.ShadingModel = GetMaterialShadingModel(MatFlags);

    if (G.ShadingModel == ShadingModel_Subsurface)
    {
        G.Transmission = Material.SubsurfaceColor;
        G.Thickness    = Material.SubsurfaceRadius;
    }

    // Only a graph that drives an extended input pays for building the lobes, and a thickness model has no room for them.
    if ((MatFlags & MatFlag_Extended) != 0u && !ShadingModelCarriesThickness(G.ShadingModel))
    {
        G.Anisotropy        = clamp(Material.Anisotropy, -1.0, 1.0);
        G.HazeWeight        = saturate(Material.SecondRoughnessWeight);
        G.HazeRoughness     = max(Material.SecondRoughness, 0.045);
        G.Fuzz              = saturate(Material.FuzzColor) * saturate(Material.FuzzAmount);
        G.FuzzRoughness     = saturate(Material.FuzzRoughness);
        G.ThinFilmThickness = clamp(Material.ThinFilmThickness, 0.0, kThinFilmMaxMicrons);
        G.ThinFilmIOR       = clamp(Material.ThinFilmIOR, kThinFilmMinIOR, kThinFilmMaxIOR);

        // The mesh tangent turned about the normal, so a brushed pattern can follow the UVs or spin to any angle.
        const float3 N     = G.WorldNormal;
        float3       T     = Input.TangentWS.xyz - N * dot(N, Input.TangentWS.xyz);
        if (dot(T, T) < 1e-8)
        {
            float3 B1;
            GBufferTangentBasis(N, T, B1);
        }
        T = normalize(T);
        const float Turn = Material.AnisotropyRotation * TWO_PI;
        G.Tangent   = T * cos(Turn) + cross(N, T) * sin(Turn);
        if (G.ShadingModel == ShadingModel_Clearcoat)
        {
            G.BottomNormal = GetWorldNormal(normalize(Input.NormalWS.xyz), Input.TangentWS, Material.BottomNormal);
        }
        G.bExtended = HasExtendedLobes(G);
    }

    // Unlit is a runtime test, so an instance that overrode its model is honored here too.
#ifndef TRANSLUCENT
    // The material or the instance can opt out, the latter for things that move through static decals.
    const bool bReceivesDecals = (MatFlags & MatFlag_NoDecals) == 0u && (Input.InstanceFlags & (uint)EInstanceFlags::NoDecals) == 0u;
    if (bReceivesDecals && !IsUnlit(G))
    {
        float2 DBufferUV = Input.Position.xy / float2(Scene().ScreenSize.xy);
        ApplyDBuffer(G.BaseColor, G.WorldNormal, G.Roughness, G.Metallic, G.AmbientOcclusion, G.Emissive, DBufferUV);
    }

    if ((MatFlags & MatFlag_NoWeather) == 0u)
    {
        ApplyWeatherSurface(G, mul(GetInverseCameraView(), float4(Input.FragPos.xyz, 1.0)).xyz, normalize(Input.NormalWS.xyz), Input.EntityID);
    }
#endif

#ifndef SHADING_COMPUTE
    // After the decals, which rewrite roughness and would otherwise blend the widening back out.
    G.Roughness = ApplyGeometricSpecularAA(G.Roughness, ddx(G.WorldNormal), ddy(G.WorldNormal));
    G.ClearcoatRoughness = ApplyGeometricSpecularAA(G.ClearcoatRoughness, ddx(G.WorldNormal), ddy(G.WorldNormal));
#endif

    return G;
}

FShadedSurface ShadeGBuffer(FGBufferData G, float3 WorldPosition, float3 ViewPosition, float2 ScreenPos)
{
    FShadedSurface Out;
    Out.Color              = float3(0.0);
    Out.Reflection         = float3(0.0);
    Out.ReflectionCoverage = 0.0;
    Out.Alpha              = 1.0;

    // The model is checked at runtime so an instance can override its way back to Lit.
    if (IsUnlit(G))
    {
        Out.Color = G.BaseColor + G.Emissive;
        return Out;
    }

    float3 N              = G.WorldNormal;
    float3 Albedo         = G.BaseColor;
    float  Roughness      = G.Roughness;
    float  Metallic       = G.Metallic;
    float  AO             = G.AmbientOcclusion;
    bool   bReceiveShadow = G.bReceiveShadow;
    bool   bContactShadows = G.bContactShadows;

    // Under ortho every ray is parallel, so the eye vector is constant.
    float3 V  = GetDirectionToCamera(WorldPosition);

    // The coat and screen AO keep the smooth normal, while the base beneath a coat lights with its own.
    const float3 SmoothN = N;
    if (SPEC_SHADING_CLEARCOAT != 0u && SPEC_SHADING_EXTENDED != 0u && G.ShadingModel == ShadingModel_Clearcoat && G.bExtended)
    {
        N = G.BottomNormal;
    }

    // Dielectric F0 = 0.08 * Specular (UE4 convention; default 0.5 -> 0.04). Metals override F0 with albedo.
    float3 F0_DIELECTRIC = float3(0.08 * G.Specular);
    float3 F0 = lerp(F0_DIELECTRIC, Albedo, Metallic);

    // Multi-scatter energy compensation (Turquin 2019), tinted by F0 so colored metals get colored multi-bounce.
    float  NdotV_EC    = saturate(dot(N, V));
    float2 DFG_EC      = SampleBRDFLUT(NdotV_EC, Roughness);

#ifdef TRANSLUCENT
    float3 FssEssCov          = FresnelSchlickRoughness(NdotV_EC, F0, Roughness) * DFG_EC.x + DFG_EC.y;
    float  ReflectionCoverage = saturate(Luminance(FssEssCov));
#endif
    // EnergyComp is computed later so this LUT fetch's latency overlaps the context ALU.

    FShadingContext Ctx;
    Ctx.N           = N;
    Ctx.V           = V;
    Ctx.NdotV       = max(NdotV_EC, 1e-4);
    Ctx.Roughness   = Roughness;
    Ctx.F0          = F0;
    Ctx.DiffuseBase = Albedo * (1.0 - Metallic) * INV_PI;
    float3 EnergyComp = 1.0 + F0 * (1.0 / max(DFG_EC.x + DFG_EC.y, 1e-4) - 1.0);
    Ctx.EnergyComp  = EnergyComp;

    // The pixel's tile and depth bin, so the walk below loads only mask words some light at this depth can reach.
    const FLightCell LightCell = GetLightCell(ViewPosition.z, ScreenPos);
    const uint2      CellWords = GetLightCellWords(LightCell);

    // A non-clearcoat pixel leaves Coat at 0 and skips every clearcoat block.
    const bool  bClearcoat = SPEC_SHADING_CLEARCOAT != 0u && (G.ShadingModel == ShadingModel_Clearcoat);
    const float Coat       = bClearcoat ? saturate(G.Clearcoat) : 0.0;
    float3      LoCoat     = float3(0.0);

    // Gates the back-facing light paths below; every other model keeps its early-out intact.
    const bool  bFoliage   = SPEC_SHADING_FOLIAGE != 0u && (G.ShadingModel == ShadingModel_Foliage) && (G.Thickness > 0.0);

    // Each is false for the whole frame when no material on screen uses it, which drops its lobes from the register budget.
    const bool  bSubsurface = SPEC_SHADING_SUBSURFACE != 0u && (G.ShadingModel == ShadingModel_Subsurface);
    const bool  bExtended   = SPEC_SHADING_EXTENDED != 0u && G.bExtended;
    const bool  bLobes      = bExtended || bSubsurface;
    const FExtendedLobes X  = MakeExtendedLobes(G, N, Ctx.NdotV, bExtended, bSubsurface);

    float3 Lo = float3(0.0);
#ifdef TRANSLUCENT
    // Translucent-only accumulator, so the opaque loop's register footprint is untouched.
    float3 LoSpec = float3(0.0);
#endif

    if (LightData().bHasSun != 0)
    {
        FLight Light = GetLightAt(0);
        // The parallax self-occlusion only ever traced against the sun, so it applies here and not to the whole loop.
        const float SunOcclusion = G.SelfShadow * (bReceiveShadow ? SunFarShadowMask(ScreenPos) : 1.0);

        // Pixels facing away from the sun are self-shadowed, so they skip the sun shadow lookup; SunL feeds the BRDF too.
        float3 SunL    = normalize(Light.Direction.xyz);
        float  SunNdotL = dot(N, SunL);
        const float3 SunMask = LightFunctionMask(Light, SunL, WorldPosition);

        // A backlit leaf glows, and one lit from the front still passes some light forward at grazing view angles.
        if (bFoliage)
        {
            const float TransmissionShadow = SunTransmissionShadow(Light, WorldPosition, bReceiveShadow) * SunOcclusion;
            Lo += EvaluateTransmission(Ctx, SunL, ComputeLightRadiance(Light, SunL, 0.0),
                                       G.Transmission, G.Thickness) * (TransmissionShadow * SunMask);
        }
        if (bSubsurface)
        {
            const float OccluderDepth = bReceiveShadow ? SunOccluderDepthWS(Light, WorldPosition) : 0.0;
            Lo += EvaluateSubsurfaceTransmission(X, N, V, SunL, ComputeLightRadiance(Light, SunL, 0.0), OccluderDepth)
                * (G.SelfShadow * SunMask);
        }

        if (SunNdotL > 0.0)
        {
            const float Shadow = ComputeShadowFactor(Light, WorldPosition, N, ViewPosition, bReceiveShadow) * SunOcclusion;

            if (Shadow > 0.0)
            {
#ifdef TRANSLUCENT
                float3 SunDiffuse, SunSpec;
                EvaluateSurfaceLight(Light, Ctx, X, bLobes, SunL, ComputeLightRadiance(Light, SunL, 0.0), SunDiffuse, SunSpec);
                Lo     += SunDiffuse * (Shadow * SunMask);
                LoSpec += SunSpec * (Shadow * SunMask);
#else
                float3 SunDiffuse, SunSpec;
                EvaluateSurfaceLight(Light, Ctx, X, bLobes, SunL, ComputeLightRadiance(Light, SunL, 0.0), SunDiffuse, SunSpec);
                float3 SunBase = SunDiffuse + SunSpec;

                if (Coat > 0.0)
                {
                    // The coat reflects some light before it reaches the base, so the base loses exactly what the coat took.
                    float CoatF;
                    const float CoatSpec = EvaluateClearcoatLobe(SmoothN, V, SunL, G.ClearcoatRoughness, CoatF);
                    SunBase *= (1.0 - Coat * CoatF);
                    LoCoat  += ComputeLightRadiance(Light, SunL, 0.0) * (CoatSpec * Coat) * (Shadow * SunMask);
                }

                Lo += SunBase * (Shadow * SunMask);
#endif
            }
        }
    }

    uint    NumLights   = GetNumLights();
    const GPUSpan<FLight> Lights = ViewLights();

#ifdef SHADING_COMPUTE
    // The wave walks the union of its lanes' masks, so each light index is uniform and its fetch scalar.
    const uint FirstWord = WaveActiveMin(CellWords.x);
    const uint EndWord   = WaveActiveMax(CellWords.y);
#else
    const uint FirstWord = CellWords.x;
    const uint EndWord   = CellWords.y;
#endif

    [loop]
    for (uint Word = FirstWord; Word < EndWord; ++Word)
    {
        const bool bLaneWord = Word >= CellWords.x && Word < CellWords.y;
        const uint LaneMask  = bLaneWord ? GetLightCellMaskWord(LightCell, Word) : 0u;
#ifdef SHADING_COMPUTE
        uint Pending = WaveActiveBitOr(LaneMask);
#else
        uint Pending = LaneMask;
#endif

        [loop]
        while (Pending != 0u)
        {
            const uint Bit = firstbitlow(Pending);
            Pending &= Pending - 1u;

            const uint LightIndex  = Word * 32u + Bit;
            const bool bLaneListed = ((LaneMask >> Bit) & 1u) != 0u;

            // Wave-uniform on the scalar path, so rejecting a stale index never splits the wave.
            if (LightIndex >= NumLights)
            {
                continue;
            }

            // Position and Radius alone decide the cull; the rest of the light is fetched only once some lane wants it.
            const float4 PositionRadius = loadAligned<16>(reinterpret<float4*>(Lights.At(LightIndex)));
            const float3 LightToFrag    = PositionRadius.xyz - WorldPosition;
            const float  DistSq         = dot(LightToFrag, LightToFrag);

            // A listed light may reach only this pixel's back face, which contributes nothing except through foliage.
            const bool bBackFacing = dot(N, LightToFrag) <= 0.0;
            const bool bLit        = bLaneListed
                                  && (DistSq < PositionRadius.w * PositionRadius.w)
                                  && (!bBackFacing || bFoliage || bSubsurface);

#ifdef SHADING_COMPUTE
            if (!WaveActiveAnyTrue(bLit))
#else
            if (!bLit)
#endif
            {
                continue;
            }

            const FLight Light       = loadAligned<16>(Lights.At(LightIndex));
            const float  InvDist     = rsqrt(max(DistSq, 1e-8));
            const float3 L           = LightToFrag * InvDist;
            const float  DistToLight = DistSq * InvDist;

            // A lane outside the falloff or the spot cone gets nothing from this light, so it takes neither a shadow nor a BRDF.
            const float Attenuation = LightAttenuation(Light, L, DistToLight);
            if (bLit && Attenuation > 0.0)
            {
                float3 Radiance = GetLightColor(Light).rgb * Light.Intensity * Attenuation
                                * LightFunctionMask(Light, L, WorldPosition);

                // Only an area light's emitted radiance stays live through the shadow, and its specular is integrated after it.
                float3     DiffuseL  = L;
                float3     Emitted   = Radiance;
                const bool bArea     = HasFlag(Light.Flags, ELightFlags::Area);
                if (bArea)
                {
                    const float2 HalfSize = max(Light.Angles, float2(1e-3, 1e-3));
                    Emitted = Radiance / (4.0 * HalfSize.x * HalfSize.y);
                    // Past this distance a rectangle's form factor is a point's to about a percent, so its edges are not integrated.
                    if (DistSq > kAreaLightPointDistance * kAreaLightPointDistance * dot(HalfSize, HalfSize))
                    {
                        Radiance *= max(dot(normalize(Light.Direction.xyz), L), 0.0) / max(DistSq, 1e-8);
                    }
                    else
                    {
                        AreaLightDiffuse(GetAreaLightRect(Light, WorldPosition), Emitted, N, DiffuseL, Radiance);
                    }
                }

                float Shadow = 1.0;
                if (SPEC_LOCAL_SHADOWS != 0 && Light.ShadowDataIndex != INDEX_NONE)
                {
                    Shadow = bReceiveShadow ? ComputeLocalShadow(Light, WorldPosition, bBackFacing ? -N : N) : 1.0;
                }

                // Independent of the shadow map, so a light with no atlas tile can still ground what sits under it.
                if (SPEC_LOCAL_CONTACT != 0 && bReceiveShadow && bContactShadows && HasFlag(Light.Flags, ELightFlags::ContactShadow))
                {
                    Shadow = min(Shadow, LocalContactShadow(Light, WorldPosition, bBackFacing ? -N : N, ScreenPos));
                }

                if (Shadow > 0.0)
                {
                    if (bFoliage)
                    {
                        Lo += EvaluateTransmission(Ctx, DiffuseL, Radiance, G.Transmission, G.Thickness) * Shadow;
                    }
                    // Without a shadow map nothing stops the light at the far side of a thick body, so only shadowed lights shine through.
                    if (bSubsurface && Light.ShadowDataIndex != INDEX_NONE)
                    {
                        Lo += EvaluateSubsurfaceTransmission(X, N, V, DiffuseL, Radiance, 0.0) * Shadow;
                    }

                    float3 LightDiffuse, LightSpec;
                    EvaluateSurfaceLight(Light, Ctx, X, bLobes, DiffuseL, Radiance, LightDiffuse, LightSpec);
                    if (bArea)
                    {
                        // Rebuilt rather than carried, since it is cheap and would otherwise hold thirteen registers through the shadow.
                        const FAreaLightRect Rect = GetAreaLightRect(Light, WorldPosition);
                        const float Rough = max(Ctx.Roughness, GetLightMinRoughness(Light));
                        if (bLobes)
                        {
                            float3 PointL, PointRadiance, Unused;
                            AreaLightRepresentativePoint(Light, Rect, Emitted, N, V, Rough, PointL, PointRadiance);
                            EvaluateSurfaceLight(Light, Ctx, X, bLobes, PointL, PointRadiance, Unused, LightSpec);
                        }
                        else
                        {
                            LightSpec = Emitted * AreaLightLTCSpecular(Rect, N, V, Ctx.NdotV, Rough, Ctx.F0) * Ctx.EnergyComp;
                        }
                    }

#ifdef TRANSLUCENT
                    Lo     += LightDiffuse * Shadow;
                    LoSpec += LightSpec * Shadow;
#else
                    float3 LightBase = LightDiffuse + LightSpec;

                    if (Coat > 0.0)
                    {
                        float  CoatF;
                        float3 CoatLight;
                        if (bArea)
                        {
                            const float CoatNdotV = max(dot(SmoothN, V), 1e-4);
                            CoatF     = 0.04 + 0.96 * pow(1.0 - CoatNdotV, 5.0);
                            CoatLight = Emitted * AreaLightLTCSpecular(GetAreaLightRect(Light, WorldPosition), SmoothN, V, CoatNdotV,
                                                                       max(G.ClearcoatRoughness, 0.045), float3(0.04));
                        }
                        else
                        {
                            CoatLight = Emitted * EvaluateClearcoatLobe(SmoothN, V, L, G.ClearcoatRoughness, CoatF);
                        }
                        LightBase *= (1.0 - Coat * CoatF);
                        LoCoat    += CoatLight * (Coat * Shadow);
                    }

                    Lo += LightBase * Shadow;
#endif
                }
            }
        }
    }

    // Translucent skips GTAO, which comes from opaque depth and holds what is behind the glass.
    FScreenAO ScreenAO;
    ScreenAO.Visibility = 1.0;
    ScreenAO.BentNormal = SmoothN;
    float4 IndirectDiffuse = float4(0.0, 0.0, 0.0, 0.0);
#ifndef TRANSLUCENT
    // Explicit LOD inside, since the deferred lighting lane is compute and has no implicit derivatives.
    const float2 ScreenUV = ScreenPos / float2(Scene().ScreenSize.xy);
    ScreenAO = SampleScreenAO(ScreenUV, SmoothN);

    // Only ever traced alongside GTAO, whose working depth it marches.
    if (Scene().GTAOSettings.IndirectDiffuse.IsValid())
    {
        IndirectDiffuse = Scene().GTAOSettings.IndirectDiffuse.SampleLevel(Samplers::LinearClamp, ScreenUV, 0.0);
    }
#endif

    // Specular takes this through its cone occlusion, and where the bounce stands in for the sky the IBL steps back.
    const float AmbientAO = AO * min(ScreenAO.Visibility, 1.0 - IndirectDiffuse.a);

    // Metals carry no diffuse.
    const float3 DiffuseColor = Albedo * (1.0 - Metallic);

    float3 Ambient;
    if (HasIBL())
    {
        // NdotV and DFG are recomputed here so the top-of-shader copies are not held across the light loop.
        float  NdotV_IBL  = saturate(dot(N, V));
        float2 DFG_IBL    = SampleBRDFLUT(NdotV_IBL, Roughness);
        float3 IBLDiffuse, IBLSpec;
        if (bLobes)
        {
            EvaluateIBLAmbientExtendedSplit(X, WorldPosition, N, ScreenAO.BentNormal, V, NdotV_IBL, DFG_IBL, Albedo, F0, Roughness, Metallic, AmbientAO, IBLDiffuse, IBLSpec);
        }
        else
        {
            EvaluateIBLAmbientSplit(WorldPosition, N, ScreenAO.BentNormal, V, NdotV_IBL, DFG_IBL, Albedo, F0, Roughness, Metallic, AmbientAO, IBLDiffuse, IBLSpec);
        }
#ifdef TRANSLUCENT
        Ambient = IBLDiffuse;
        LoSpec += IBLSpec;
#else
        Ambient = IBLDiffuse + IBLSpec;
#endif
    }
    else
    {
        // Without an environment a SkyLight alone fills a flat diffuse ambient.
        Ambient = GetAmbientLightColor() * GetAmbientLightIntensity() * DiffuseColor
                * AOMultiBounce(AmbientAO, DiffuseColor);
    }
    Ambient += DiffuseColor * IndirectDiffuse.rgb * AO;
    // The coat reflects the environment too, which is most of the read on car paint.
    if (Coat > 0.0 && HasIBL())
    {
        const float  CoatNdotV = saturate(dot(SmoothN, V));
        const float3 CoatR     = reflect(-V, SmoothN);
        const float  CoatRough = max(G.ClearcoatRoughness, 0.045);
        const float2 CoatDFG   = SampleBRDFLUT(CoatNdotV, CoatRough);

        // Probes first like the base lobe, or a coat indoors mirrors the open sky instead of the room.
        const float3 CoatPrefiltered = SampleSpecularRadiance(WorldPosition, CoatR, CoatRough);
        const float  CoatF           = 0.04 + 0.96 * pow(1.0 - CoatNdotV, 5.0);
        const float3 CoatIBL         = CoatPrefiltered * (0.04 * CoatDFG.x + CoatDFG.y);

        Ambient *= (1.0 - Coat * CoatF);
        Lo      *= (1.0 - Coat * CoatF);
        LoCoat  += CoatIBL * Coat
                 * ComputeBentSpecularOcclusion(ScreenAO.BentNormal, SmoothN, CoatR, CoatNdotV, AmbientAO, CoatRough);
    }

    Out.Color = Ambient + Lo + LoCoat + G.Emissive;
#ifdef TRANSLUCENT
    Out.Reflection         = LoSpec;
    Out.ReflectionCoverage = ReflectionCoverage;
#endif
    return Out;
}

#ifndef SHADING_COMPUTE

// Debug-only surface identity that never reaches the GBuffer; the deferred pass rebuilds it from the VisBuffer.
struct FDebugSurfaceInfo
{
    float2 UV;
    float3 GeometricNormalWS;   // interpolated vertex normal, before the normal map
    uint   MeshletIndex;
    uint   MaterialIndex;

    // Only the deferred lane fills this; the others pass kNoEdgeDistance and draw no wire.
    float  EdgeDistancePixels;
};

static const float kNoEdgeDistance = 1e30;

// Borrowed GBuffer channels paint violet where not stored for the model and dark teal where the surface is not clearcoat.
static const float3 kDebugNotStored = float3(0.35, 0.0, 0.5);
static const float3 kDebugNoCoat    = float3(0.0, 0.06, 0.08);

// Cyan is the hue least likely to sit in a lit scene already.
static const float3 kWireframeColor      = float3(0.15, 1.0, 1.0);
static const float  kWireframeWidthPixels = 1.25;

float3 ApplyDebugView(uint DebugMode, float3 Color, FGBufferData G, FDebugSurfaceInfo Info,
                      float3 WorldPosition, float3 ViewPosition, float2 ScreenPos)
{
    float3 N = G.WorldNormal;
    float3 V = GetDirectionToCamera(WorldPosition);

    switch (DebugMode)
    {
    case DEBUG_MODE_UNLIT:
        Color = G.BaseColor + G.Emissive;
        break;
    case DEBUG_MODE_MESHLETS:
        Color = MeshletDebugColor(Info.MeshletIndex);
        break;
    case DEBUG_MODE_WORLD_NORMAL:
        Color = normalize(Info.GeometricNormalWS) * 0.5 + 0.5;
        break;
    case DEBUG_MODE_SHADING_NORMAL:
        Color = N * 0.5 + 0.5;
        break;
    case DEBUG_MODE_BASE_COLOR:
        Color = G.BaseColor;
        break;
    case DEBUG_MODE_ROUGHNESS:
        Color = float3(G.Roughness, G.Roughness, G.Roughness);
        break;
    case DEBUG_MODE_METALLIC:
        Color = float3(G.Metallic, G.Metallic, G.Metallic);
        break;
    case DEBUG_MODE_AMBIENT_OCCLUSION:
        Color = float3(G.AmbientOcclusion, G.AmbientOcclusion, G.AmbientOcclusion);
        break;
    case DEBUG_MODE_EMISSIVE:
        Color = G.Emissive;
        break;
    case DEBUG_MODE_UV:
        Color = float3(frac(Info.UV), 0.0);
        break;
    case DEBUG_MODE_LIGHT_COMPLEXITY:
    {
        Color = LightComplexityColor(GetLightCellCount(GetLightCell(ViewPosition.z, ScreenPos)));
        break;
    }
    case DEBUG_MODE_CLUSTER_GRID:
    {
        const FLightCell Cell = GetLightCell(ViewPosition.z, ScreenPos);
        Color = LightCellDebugColor(Cell, GetLightCellCount(Cell));
        break;
    }
    case DEBUG_MODE_SHADOW_LEVELS:
        Color = ShadowLevelDebugColor(WorldPosition, Color);
        break;
    case DEBUG_MODE_SHADOW_REDRAWS:
        Color = ShadowRedrawDebugColor(WorldPosition, Color);
        break;
    case DEBUG_MODE_SUN_FAR_SHADOW:
    {
        // Terrain and distance-field occlusion past the virtual shadow range. White where nothing was traced.
        const float Far = SunFarShadowMask(ScreenPos);
        Color = float3(Far, Far, Far);
        break;
    }
    case DEBUG_MODE_GTAO:
    {
        // White where GTAO is off for this view.
        const float DbgAO = Scene().GTAOSettings.AOTexture.IsValid()
            ? Scene().GTAOSettings.AOTexture.SampleLevel(Samplers::LinearClamp, ScreenPos / float2(Scene().ScreenSize.xy), 0.0).r : 1.0;
        Color = float3(DbgAO, DbgAO, DbgAO);
        break;
    }
    case DEBUG_MODE_BENT_NORMAL:
        Color = SampleScreenAO(ScreenPos / float2(Scene().ScreenSize.xy), N).BentNormal * 0.5 + 0.5;
        break;
    case DEBUG_MODE_DISTANCE_FIELD_AO:
        Color = SampleDistanceFieldAO(ScreenPos / float2(Scene().ScreenSize.xy)).xxx;
        break;
    case DEBUG_MODE_SCREEN_SPACE_GI:
        // Black where the trace is off for this view.
        Color = Scene().GTAOSettings.IndirectDiffuse.IsValid()
                    ? Scene().GTAOSettings.IndirectDiffuse.SampleLevel(Samplers::LinearClamp, ScreenPos / float2(Scene().ScreenSize.xy), 0.0).rgb
                    : float3(0.0, 0.0, 0.0);
        break;
    case DEBUG_MODE_MATERIAL_ID:
        Color = MeshletDebugColor(Info.MaterialIndex);
        break;
    case DEBUG_MODE_SPECULAR:
        // Not stored for clearcoat, whose coat drives its own fixed F0.
        Color = (G.ShadingModel == ShadingModel_Clearcoat)
                    ? kDebugNotStored
                    : float3(G.Specular, G.Specular, G.Specular);
        break;
    case DEBUG_MODE_SHADING_MODEL:
        switch (G.ShadingModel)
        {
            case ShadingModel_Default:   Color = float3(0.25, 0.35, 0.55); break;
            case ShadingModel_Unlit:     Color = float3(0.95, 0.55, 0.10); break;
            case ShadingModel_Clearcoat: Color = float3(0.10, 0.85, 0.85); break;
            case ShadingModel_Foliage:   Color = float3(0.30, 0.80, 0.20); break;
            case ShadingModel_Subsurface: Color = float3(0.90, 0.35, 0.40); break;
            default:                     Color = float3(1.0, 0.0, 1.0);    break;   // unmapped model
        }
        break;
    case DEBUG_MODE_CLEARCOAT:
        // Uncoated surfaces get a hue so they cannot be mistaken for a coat dialed to zero.
        Color = (G.ShadingModel == ShadingModel_Clearcoat)
                    ? float3(G.Clearcoat, G.Clearcoat, G.Clearcoat)
                    : kDebugNoCoat;
        break;
    case DEBUG_MODE_CLEARCOAT_ROUGHNESS:
        Color = (G.ShadingModel == ShadingModel_Clearcoat)
                    ? float3(G.ClearcoatRoughness, G.ClearcoatRoughness, G.ClearcoatRoughness)
                    : kDebugNoCoat;
        break;
    case DEBUG_MODE_SELF_SHADOW:
        // The material's own shadow term, not the shadow map; borrowed away by clearcoat like Specular.
        Color = (G.ShadingModel == ShadingModel_Clearcoat)
                    ? kDebugNotStored
                    : float3(G.SelfShadow, G.SelfShadow, G.SelfShadow);
        break;
    case DEBUG_MODE_WIREFRAME_OVERLAY:
    {
        // The only compositing mode, so Color arrives lit and the wire draws over it.
        const float Half = 0.5 * kWireframeWidthPixels;
        const float Wire = 1.0 - smoothstep(Half, Half + 1.0, Info.EdgeDistancePixels);
        Color = lerp(Color, kWireframeColor, Wire);
        break;
    }
    case DEBUG_MODE_PROBE_INFLUENCE:
    {
        // Saturation separates status from coverage; red is no probes, blue no array, yellow none baked, magenta outside all.
        FProbeDebugInfo Dbg = DebugReflectionProbes(WorldPosition);
        switch (Dbg.Status)
        {
            case kProbeStatusNoProbes:   Color = float3(1.0, 0.0, 0.0); break;
            case kProbeStatusNoArray:    Color = float3(0.0, 0.3, 1.0); break;
            case kProbeStatusNoneBaked:  Color = float3(1.0, 0.85, 0.0); break;
            case kProbeStatusOutsideAll: Color = float3(1.0, 0.0, 1.0); break;
            default:
                // MeshletDebugColor would hash slice 0 to black, and the floor keeps a barely-reaching probe's hue.
                Color = ProbeDebugColor((uint)Dbg.DominantSlice) * (0.25 + 0.75 * Dbg.TotalWeight);
                break;
        }
        break;
    }
    case DEBUG_MODE_PROBE_RADIANCE:
    {
        // Divided by coverage so a half-covered pixel shows the capture at full brightness.
        FProbeSample DbgSample = SampleReflectionProbes(WorldPosition, reflect(-V, N), 0.0);
        Color = (DbgSample.Weight > 1e-3)
                    ? DbgSample.Radiance / DbgSample.Weight
                    : float3(0.0);
        break;
    }
    }

    return Color;
}

// Forward lane for translucency; opaque meshes and terrain run the two halves in separate deferred passes.
FShadedSurface ShadeSurface(FBaseVertexOutput Input, FMaterialPixelInputs Material)
{
    uint MatFlags = GetMaterialFlags(Input.MaterialIndex);
    if (HasFlag(MatFlags, MatFlag_Masked))
    {
        const float3 ClipAnchor = mul(GetInverseCameraView(), float4(Input.FragPos.xyz, 1.0)).xyz;
        if (!MaskedAlphaKeep(ClipAnchor, length(Input.FragPos.xyz), Material.Opacity, GetMaterialOpacityClip(Input.MaterialIndex)))
        {
            discard;
        }
    }

    FGBufferData G = BuildGBufferData(Input, Material);

    float3 ViewPosition  = Input.FragPos.xyz;
    float3 WorldPosition = mul(GetInverseCameraView(), float4(ViewPosition, 1.0)).xyz;

    FShadedSurface Out = ShadeGBuffer(G, WorldPosition, ViewPosition, Input.Position.xy);
    Out.Alpha = Material.Opacity;

    uint DebugMode = Scene().CullData.DebugMode;
    if (DebugMode != DEBUG_MODE_NONE)
    {
#ifdef TRANSLUCENT
        Out.Reflection = float3(0.0);
#endif
        FDebugSurfaceInfo Info;
        Info.UV                = Input.UV;
        Info.GeometricNormalWS = Input.NormalWS.xyz;
        Info.MeshletIndex      = Input.MeshletIndex;
        Info.MaterialIndex     = Input.MaterialIndex;
        // No VisBuffer triangle in the forward lane, so no wire.
        Info.EdgeDistancePixels = kNoEdgeDistance;

        Out.Color = ApplyDebugView(DebugMode, Out.Color, G, Info, WorldPosition, ViewPosition, Input.Position.xy);
    }

    return Out;
}

#endif // !SHADING_COMPUTE
