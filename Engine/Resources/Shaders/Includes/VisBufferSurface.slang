#pragma once
#include "SceneGlobals.slang"
#include "MeshletGeometry.slang"
#include "Culling.slang"
#include "TerrainData.slang"

// Every VisID decode lives here, since the five shaders that read it must agree bit for bit.

struct FVisTriangle
{
    FMeshletRef Ref;
    uint3       Tri;
    uint        TriIndex;
    bool        bValid;
};

// One triangle per quad scores 1.0, and only depth survivors count, so occluded overdraw is not measured.
float QuadLaneEfficiency(FTexture2DUInt VisBuffer, int2 Texel)
{
    const int2 Base = Texel & ~1;

    uint Raw[4];
    Raw[0] = VisBuffer.Load(Base + int2(0, 0));
    Raw[1] = VisBuffer.Load(Base + int2(1, 0));
    Raw[2] = VisBuffer.Load(Base + int2(0, 1));
    Raw[3] = VisBuffer.Load(Base + int2(1, 1));

    uint Covered  = 0u;
    uint Distinct = 0u;

    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        if (Raw[i] == 0u)
        {
            continue;
        }
        Covered += 1u;

        // Equality means same triangle of the same draw, so each distinct value is one shading invocation.
        bool bSeen = false;
        [unroll]
        for (uint j = 0u; j < 4u; ++j)
        {
            bSeen = bSeen || (j < i && Raw[j] == Raw[i]);
        }
        if (!bSeen)
        {
            Distinct += 1u;
        }
    }

    if (Distinct == 0u)
    {
        return 1.0;
    }
    return float(Covered) / (4.0 * float(Distinct));
}

// A far proxy stamps its draw index rather than a meshlet slot, so everything below reads it off the retained arrays.
bool IsVisProxy(uint VisRaw)
{
    return (VisRaw & VISBUFFER_FLAG_MASK) == VISBUFFER_PROXY_BIT;
}

struct FVisProxy
{
    uint           Slot;
    FInstanceProxy Proxy;
    FInstanceStatic Static;
    float4x4       Model;
    bool           bValid;
};

// What one proxy list entry draws, read off a retained slot or an impostor point and its type, with every index clamped.
FVisProxy LoadProxyEntry(uint Entry)
{
    FVisProxy Out;
    Out.Slot   = Entry;
    Out.Proxy  = (FInstanceProxy)0;
    Out.Static = (FInstanceStatic)0;
    Out.Model  = float4x4(1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0);
    Out.bValid = false;

    if ((Entry & PROXY_ENTRY_POINT_BIT) != 0u)
    {
        const uint Index = Entry & ~PROXY_ENTRY_POINT_BIT;
        if (!ImpostorPoints().Contains(Index))
        {
            return Out;
        }
        const FImpostorPoint Point = RetainedToRender(ImpostorPoints().GetAligned(Index));
        if (!ImpostorTypes().Contains(Point.Type))
        {
            return Out;
        }
        const FImpostorType Type = ImpostorTypes().GetAligned(Point.Type);
        Out.Proxy                    = Type.Proxy;
        Out.Static.MeshletHeaderSlot = Type.MeshletHeaderSlot;
        Out.Static.MaterialIndex     = Type.MaterialIndex;
        Out.Static.EntityID          = Type.EntityID;
        Out.Model                    = ImpostorPointModel(Point);
        Out.bValid                   = true;
        return Out;
    }

    if (!RetainedProxies().Contains(Entry) || !RetainedStatic().Contains(Entry) || !RetainedTransforms().Contains(Entry))
    {
        return Out;
    }
    Out.Proxy  = RetainedProxies().GetAligned(Entry);
    Out.Static = RetainedStatic().GetAligned(Entry);
    Out.Model  = RetainedToRender(RetainedTransforms().Get(Entry - Out.Static.TransformOffset)).ToMatrix();
    Out.bValid = true;
    return Out;
}

// Every index is clamped like the triangle resolve, since a stale list entry must not walk off the retained arrays.
FVisProxy ResolveVisProxy(uint VisRaw)
{
    const uint Index   = (VisRaw & ~VISBUFFER_FLAG_MASK) - 1u;
    const bool bListed = IsVisProxy(VisRaw) && ProxyList().Contains(Index);
    // An unlisted pixel asks for a slot no retained array holds, which resolves invalid.
    return LoadProxyEntry(bListed ? ProxyList().Get(Index) : ~PROXY_ENTRY_POINT_BIT);
}

// Widened and faded exactly as the cull scales a thinned instance's meshlets, so the drawn quad and its shading agree.
float3 ProxyWidenedCenter(float4x4 Model, FInstanceProxy Proxy, out float3 GroundWiden)
{
    const float3 Center = mul(Model, float4(Proxy.LocalCenter, 1.0)).xyz;
    const float3 Pivot  = float3(Model[0].w, Model[1].w, Model[2].w);
    const float3 ToCam  = Center - GetCullCameraPosition();
    GroundWiden = ThinningScale(ThinningKeep(dot(ToCam, ToCam), Proxy.ThinningStartDistance), Pivot);
    return Pivot + (Center - Pivot) * GroundWiden;
}

// The model matrix the cull drew a thinned instance with, its axes scaled by the same widening.
float4x4 ProxyWidenedModel(float4x4 Model, float3 GroundWiden)
{
    Model[0].xyz *= GroundWiden.x;
    Model[1].xyz *= GroundWiden.y;
    Model[2].xyz *= GroundWiden.z;
    return Model;
}

// Returns ~0u for background, for a far proxy, and for any entry this frame did not write.
uint ResolveVisInstance(uint VisRaw, uint DrawListCount)
{
    if (VisRaw == 0u || DrawListCount == 0u || IsVisProxy(VisRaw) || IsVisTerrain(VisRaw))
    {
        return ~0u;
    }

    const uint MeshletSlot = ((VisRaw - 1u) >> VISBUFFER_TRI_BITS) + VisDrawBase();
    if (MeshletSlot >= DrawListCount)
    {
        return ~0u;
    }

    const FMeshletDraw Draw = MeshletDrawList().Get(MeshletSlot);
    // The tag turns a slot never written this frame into background instead of a stale instance.
    if (!Draw.IsFromFrame(Scene().CullData.MeshletDrawTag) || Draw.InstanceID >= Scene().CullData.InstanceNum)
    {
        return ~0u;
    }
    return Draw.InstanceID;
}

// The entity under a pixel, 0 for background, read off the retained slot for a proxy and the compacted instance otherwise.
uint ResolveVisEntityID(uint VisRaw, uint DrawListCount)
{
    if (IsVisProxy(VisRaw))
    {
        const FVisProxy P = ResolveVisProxy(VisRaw);
        return P.bValid ? P.Static.EntityID : 0u;
    }
    if (IsVisTerrain(VisRaw))
    {
        return ResolveTerrainVisTriangle(VisRaw).bValid ? GetTerrainParams().EntityID : 0u;
    }
    const uint InstanceID = ResolveVisInstance(VisRaw, DrawListCount);
    return InstanceID == ~0u ? 0u : GetInstanceEntityID(InstanceID);
}

// Dense deferred slot for the pixel, or ~0u for background and unbinned materials.
uint ResolveVisMaterialSlot(uint VisRaw, uint DrawListCount, GPUSpan<uint> SlotByMaterial)
{
    uint MaterialIndex;
    if (IsVisProxy(VisRaw))
    {
        const FVisProxy P = ResolveVisProxy(VisRaw);
        if (!P.bValid)
        {
            return ~0u;
        }
        MaterialIndex = P.Static.MaterialIndex;
    }
    else if (IsVisTerrain(VisRaw))
    {
        if (!ResolveTerrainVisTriangle(VisRaw).bValid)
        {
            return ~0u;
        }
        MaterialIndex = GetTerrainParams().MaterialIndex;
    }
    else
    {
        const uint InstanceID = ResolveVisInstance(VisRaw, DrawListCount);
        if (InstanceID == ~0u)
        {
            return ~0u;
        }
        MaterialIndex = GetInstanceMaterialIndex(InstanceID);
    }
    if (!SlotByMaterial.Contains(MaterialIndex))
    {
        return ~0u;
    }

    // Material instances share their master's slot and dispatch, and callers bound the ~0u of unbinned materials.
    return SlotByMaterial.Get(MaterialIndex);
}

// Every index is clamped because a speculated BDA load off a stale draw-list gap faults the device.
FVisTriangle ResolveVisTriangle(uint VisRaw, uint DrawListCount)
{
    FVisTriangle Out = {};

    const uint InstCount   = Scene().CullData.InstanceNum;
    const uint VisID       = VisRaw - 1u;
    const uint MeshletSlot = (VisID >> VISBUFFER_TRI_BITS) + VisDrawBase();
    const uint TriId       = VisID & VISBUFFER_TRI_MASK;

    // A proxy or terrain pixel or an empty draw list has no meshlet draw array to index, so bail before any BDA load touches it.
    if (VisRaw == 0u || DrawListCount == 0u || IsVisProxy(VisRaw) || IsVisTerrain(VisRaw) || MeshletSlot >= DrawListCount)
    {
        return Out;
    }

    const FMeshletDraw Draw = MeshletDrawList().Get(MeshletSlot);
    if (!Draw.IsFromFrame(Scene().CullData.MeshletDrawTag) || Draw.InstanceID >= InstCount)
    {
        return Out;
    }

    FMeshletRef Ref;
    Ref.InstanceID        = Draw.InstanceID;
    Ref.SkinnedVertexBase = ResolvePreSkinBase(Ref.Inst.SkinnedVertexBase);
    // Clamping by both counts sends a stale instance on the null header to slot 0 rather than into a live mesh's array.
    const uint MeshletCount = max(min(Ref.Inst.MeshletTotalCount, Ref.Header.MeshletCount), 1u);
    Ref.GlobalMeshletIdx  = min(Draw.MeshletIndex, MeshletCount - 1u);
    Ref.M                 = loadAligned<16>(Ref.Header.Meshlets + Ref.GlobalMeshletIdx);

    Out.Ref      = Ref;
    Out.TriIndex = min(TriId, max(Ref.M.TriangleCount, 1u) - 1u);
    Out.Tri      = UnpackMeshletTriangle(Ref, Out.TriIndex);
    Out.bValid   = true;
    return Out;
}

// Perspective-correct barycentrics (Schied/Stachowiak), with DDX/DDY as d(lambda)/d(pixel).
struct FBaryDeriv
{
    float3 Lambda;
    float3 DDX;
    float3 DDY;
};

// Analytic because neighboring quad lanes in this full-screen pass can belong to different triangles.
float TriangleEdgeDistancePixels(FBaryDeriv Bary)
{
    const float3 Rate = float3(length(float2(Bary.DDX.x, Bary.DDY.x)),
                               length(float2(Bary.DDX.y, Bary.DDY.y)),
                               length(float2(Bary.DDX.z, Bary.DDY.z)));

    const float3 Dist = abs(Bary.Lambda) / max(Rate, float3(1e-8, 1e-8, 1e-8));
    return min(Dist.x, min(Dist.y, Dist.z));
}

FBaryDeriv CalcFullBary(float4 Pt0, float4 Pt1, float4 Pt2, float2 PixelNdc, float2 WinSize)
{
    FBaryDeriv Ret;
    float3 InvW = rcp(float3(Pt0.w, Pt1.w, Pt2.w));

    float2 Ndc0 = Pt0.xy * InvW.x;
    float2 Ndc1 = Pt1.xy * InvW.y;
    float2 Ndc2 = Pt2.xy * InvW.z;

    float InvDet = rcp(determinant(float2x2(Ndc2 - Ndc1, Ndc0 - Ndc1)));
    Ret.DDX = float3(Ndc1.y - Ndc2.y, Ndc2.y - Ndc0.y, Ndc0.y - Ndc1.y) * InvDet * InvW;
    Ret.DDY = float3(Ndc2.x - Ndc1.x, Ndc0.x - Ndc2.x, Ndc1.x - Ndc0.x) * InvDet * InvW;
    float DDXSum = dot(Ret.DDX, float3(1.0, 1.0, 1.0));
    float DDYSum = dot(Ret.DDY, float3(1.0, 1.0, 1.0));

    float2 DeltaVec  = PixelNdc - Ndc0;
    float InterpInvW = InvW.x + DeltaVec.x * DDXSum + DeltaVec.y * DDYSum;
    float InterpW    = rcp(InterpInvW);

    Ret.Lambda.x = InterpW * (InvW.x + DeltaVec.x * Ret.DDX.x + DeltaVec.y * Ret.DDY.x);
    Ret.Lambda.y = InterpW * (0.0    + DeltaVec.x * Ret.DDX.y + DeltaVec.y * Ret.DDY.y);
    Ret.Lambda.z = InterpW * (0.0    + DeltaVec.x * Ret.DDX.z + DeltaVec.y * Ret.DDY.z);

    Ret.DDX *= (2.0 / WinSize.x);
    Ret.DDY *= (2.0 / WinSize.y);
    DDXSum  *= (2.0 / WinSize.x);
    DDYSum  *= (2.0 / WinSize.y);

    // NDC y points opposite screen y.
    Ret.DDY *= -1.0;
    DDYSum  *= -1.0;

    float InterpWDDX = 1.0 / (InterpInvW + DDXSum);
    float InterpWDDY = 1.0 / (InterpInvW + DDYSum);

    Ret.DDX = InterpWDDX * (Ret.Lambda * InterpInvW + Ret.DDX) - Ret.Lambda;
    Ret.DDY = InterpWDDY * (Ret.Lambda * InterpInvW + Ret.DDY) - Ret.Lambda;

    return Ret;
}

// Passing DDX/DDY as the weights yields the attribute's exact screen derivative.
float3 InterpWeights(float3 Weights, float3 V0, float3 V1, float3 V2)
{
    return V0 * Weights.x + V1 * Weights.y + V2 * Weights.z;
}

float4 InterpWeights4(float3 Weights, float4 V0, float4 V1, float4 V2)
{
    return V0 * Weights.x + V1 * Weights.y + V2 * Weights.z;
}

float3 InterpBary(FBaryDeriv D, float3 V0, float3 V1, float3 V2)
{
    return InterpWeights(D.Lambda, V0, V1, V2);
}

float4 InterpBary4(FBaryDeriv D, float4 V0, float4 V1, float4 V2)
{
    return InterpWeights4(D.Lambda, V0, V1, V2);
}

// FinalWorldPos is post-WPO, so the caller must have run the material vertex graph on all three corners.
struct FVisSurface
{
    FBaryDeriv Bary;
    float3     WorldPosition;
    // The same point before the material graph displaced it; equal to WorldPosition without WPO.
    float3     WorldPositionNoOffset;
    float3     NormalWS;
    float4     TangentWS;
    float4     VertexColor;
    float2     UV;
    float2     UVDDX;
    float2     UVDDY;
    float2     UV1;
    float2     UV1DDX;
    float2     UV1DDY;
};

FVisSurface InterpolateVisSurface(FMeshletWorldVertex W[3], float3 FinalWorldPos[3],
                                  float2 PixelNdc, float2 ScreenSize)
{
    const float4 C0 = CameraClipPosition(CameraViewPosition(FinalWorldPos[0]));
    const float4 C1 = CameraClipPosition(CameraViewPosition(FinalWorldPos[1]));
    const float4 C2 = CameraClipPosition(CameraViewPosition(FinalWorldPos[2]));

    FVisSurface S;
    S.Bary          = CalcFullBary(C0, C1, C2, PixelNdc, ScreenSize);
    S.WorldPosition = InterpBary(S.Bary, FinalWorldPos[0], FinalWorldPos[1], FinalWorldPos[2]);
    S.WorldPositionNoOffset = InterpBary(S.Bary, W[0].WorldPos, W[1].WorldPos, W[2].WorldPos);
    S.NormalWS      = InterpBary(S.Bary, W[0].NormalWS, W[1].NormalWS, W[2].NormalWS);
    S.TangentWS     = float4(InterpBary(S.Bary, W[0].TangentWS.xyz, W[1].TangentWS.xyz, W[2].TangentWS.xyz),
                             W[0].TangentWS.w);
    S.VertexColor   = InterpBary4(S.Bary, W[0].Color, W[1].Color, W[2].Color);

    const float3 UVx = float3(W[0].UV.x, W[1].UV.x, W[2].UV.x);
    const float3 UVy = float3(W[0].UV.y, W[1].UV.y, W[2].UV.y);
    S.UV    = float2(dot(UVx, S.Bary.Lambda), dot(UVy, S.Bary.Lambda));
    S.UVDDX = float2(dot(UVx, S.Bary.DDX),    dot(UVy, S.Bary.DDX));
    S.UVDDY = float2(dot(UVx, S.Bary.DDY),    dot(UVy, S.Bary.DDY));

    // Set 1 needs its own derivatives since its texel density is independent of set 0's.
    const float3 UV1x = float3(W[0].UV1.x, W[1].UV1.x, W[2].UV1.x);
    const float3 UV1y = float3(W[0].UV1.y, W[1].UV1.y, W[2].UV1.y);
    S.UV1    = float2(dot(UV1x, S.Bary.Lambda), dot(UV1y, S.Bary.Lambda));
    S.UV1DDX = float2(dot(UV1x, S.Bary.DDX),    dot(UV1y, S.Bary.DDX));
    S.UV1DDY = float2(dot(UV1x, S.Bary.DDY),    dot(UV1y, S.Bary.DDY));
    return S;
}

// Pixel centers, matching where the rasterizer sampled coverage.
float2 VisPixelNdc(uint2 Texel, float2 ScreenSize)
{
    return ((float2(Texel) + 0.5) / ScreenSize) * 2.0 - 1.0;
}

// Ignores the material's vertex graph, so a WPO-driven triangle reconstructs slightly off.
FVisSurface ReconstructVisSurfaceNoWPO(FVisTriangle T, uint2 Texel, float2 ScreenSize)
{
    const float4x4 ModelMatrix    = T.Ref.ModelMatrix;
    const float3x3 NormalMatrixWS = CalculateNormalMatrix(ModelMatrix);

    FMeshletWorldVertex W[3];
    float3 WorldPos[3];
    [ForceUnroll]
    for (int k = 0; k < 3; ++k)
    {
        W[k]        = TransformMeshletVertex(LoadMeshletVertexData(T.Ref, T.Tri[k], true), ModelMatrix, NormalMatrixWS);
        WorldPos[k] = W[k].WorldPos;
    }

    return InterpolateVisSurface(W, WorldPos, VisPixelNdc(Texel, ScreenSize), ScreenSize);
}

// The terrain triangle's corners before any material offset, rebuilt from the heightmap the way TerrainVisBuffer rastered them.
void TerrainVisWorldVertices(FTerrainVisTriangle T, out FMeshletWorldVertex W[3])
{
    const FTerrainRenderParams Params  = GetTerrainParams();
    const uint3                Corners = TerrainTriangleCorners(T.Tri);
    FTerrainPage Cache = (FTerrainPage)0;
    [ForceUnroll]
    for (int k = 0; k < 3; ++k)
    {
        const FTerrainVertex V = TerrainNodeVertex(Params, T.Node, Corners[k], Cache);
        W[k].WorldPos  = V.WorldPos;
        W[k].NormalWS  = V.NormalWS;
        W[k].TangentWS = float4(TerrainTangent(V.NormalWS), 1.0);
        // UV is world XZ, and set 1 carries the heightmap UV so it gets exact gradients too.
        W[k].UV        = V.WorldPos.xz;
        W[k].UV1       = V.HeightUV;
        W[k].Color     = float4(1.0, 1.0, 1.0, 1.0);
    }
}

// There is no SV_IsFrontFace outside the rasterizer, so the triangle's own face, turned to its authored side, decides which side the camera sees.
float3 OrientVisNormal(FMeshletRef Ref, float3 NormalWS, float3 WorldPosition, float3 Corners[3], float3 CornerNormals[3])
{
    if (!Ref.InstHasFlag(EInstanceFlags::TwoSided) || (GetMaterialFlags(Ref.Inst.MaterialIndex) & MatFlag_AuthoredNormals) != 0u)
    {
        return NormalWS;
    }

    // The shading normal leans off the face, so testing it would flip every pixel of a grass blade above the eye.
    float3 Face = cross(Corners[1] - Corners[0], Corners[2] - Corners[0]);
    if (dot(Face, CornerNormals[0] + CornerNormals[1] + CornerNormals[2]) < 0.0)
    {
        Face = -Face;
    }

    const float3 ViewDir = IsCameraOrthographic() ? -GetCameraForward() : normalize(GetCameraPosition() - WorldPosition);
    return (dot(Face, ViewDir) < 0.0) ? -NormalWS : NormalWS;
}

// Decodes the terrain normal, distance blend and root darkening GrassScatter.slang packs; painted foliage carries zero and keeps its surface.
void ApplyGrassShading(FMeshletRef Ref, float4x4 Model, float3 WorldPositionNoOffset, inout float3 Normal, inout float Roughness, inout float AmbientOcclusion)
{
    if (!Ref.InstHasFlag(EInstanceFlags::Foliage))
    {
        return;
    }

    const float4 Shading       = Ref.Inst.CustomData.AsColor;
    const float2 TerrainXZ     = Shading.xy * 2.0 - 1.0;
    const float3 TerrainNormal = float3(TerrainXZ.x, sqrt(saturate(1.0 - dot(TerrainXZ, TerrainXZ))), TerrainXZ.y);
    const float3 Blended       = lerp(Normal, TerrainNormal, Shading.z);
    Normal = dot(Blended, Blended) > 1e-8 ? normalize(Blended) : TerrainNormal;
    // One ground normal stands in for blades facing every way, so their spread moves into roughness instead of a sheen.
    Roughness = lerp(Roughness, 1.0, Shading.z);

    // Blades scatter with uniform scale, so projecting onto the up column recovers the mesh-local height.
    const float3 Up     = float3(Model[0].y, Model[1].y, Model[2].y);
    const float3 Root   = float3(Model[0].w, Model[1].w, Model[2].w);
    const float  LocalY = dot(WorldPositionNoOffset - Root, Up) / max(dot(Up, Up), 1e-12);
    FMeshletHeader* Header = Ref.Header;
    const float  Span   = Header.LocalMaxY - Header.LocalMinY;
    const float  Height = Span > 0.0 ? saturate((LocalY - Header.LocalMinY) / Span) : 1.0;
    AmbientOcclusion *= 1.0 - Shading.w * (1.0 - Height);
}

// 16 bits per axis, so a target wider than 65535 would alias two pixels onto one entry.
uint PackVisPixel(uint2 Texel)   { return (Texel.y << 16) | (Texel.x & 0xFFFFu); }
uint2 UnpackVisPixel(uint Packed) { return uint2(Packed & 0xFFFFu, Packed >> 16); }
