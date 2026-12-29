#pragma once
#include "Common.slang"
#include "GlobalRHI.slang"
#include "TerrainTypes.slang"
#include "VirtualShadowTypes.slang"

// The mip count rides in the top byte, so a roughness LOD range needs no per-pixel GetDimensions.
struct FMippedTextureCube
{
    uint Packed;

    FTextureCube Texture() { return FTextureCube(Packed & 0x00FFFFFFu); }
    uint MipCount()        { return Packed >> 24; }
};

struct FMippedTextureCubeArray
{
    uint Packed;

    FTextureCubeArray Texture() { return FTextureCubeArray(Packed & 0x00FFFFFFu); }
    uint MipCount()             { return Packed >> 24; }
};

// Must match FSceneRoot in SceneRenderTypes.h (656 B, scalar layout).
struct FSceneRoot
{
    GPUSpan<FBoneTransform>      Bones;
    // Last frame's copies, which can be shorter than the live arrays.
    GPUSpan<FBoneTransform>      PrevBones;
    GPUSpan<FTransform3x4>       PrevRetainedTransforms;
    // Every local light the scene holds, one stable slot each, with free slots at zero radius.
    GPUSpan<FLight>              RetainedLights;
    // Each slot's cull sphere, packed apart from its record so the cull reads 16 contiguous bytes a light.
    GPUSpan<float4>              RetainedLightBounds;
    GPUSpan<uint>                RetainedLightLayers;
    // This view's visible lights sorted near to far, behind the sun or an empty record in slot 0.
    GPUSpan<FLight>              ViewLights;
    // One bit per ViewLights entry for each screen tile, LIGHT_GRID_MASK_WORDS words a tile.
    GPUSpan<uint>                LightTileMasks;
    // The header, depth bins and visible list the light cull writes, at the LIGHT_GRID offsets.
    GPUSpan<uint>                LightGrid;
    FMaterialTable               Materials;
    GPUSpan<FMaterialCollection> Collections;
    GPUSpan<FCullView>           CullViews;
    GPUSpan<FMeshletDraw>        MeshletDrawList;
    GPUSpan<FPreSkinnedVertex>   PreSkinnedVertices;
    GPUSpan<FWidgetInstance>     Widgets;
    GPUSpan<FGPUReflectionProbe> ReflectionProbes;
    GPUSpan<FGPUSpline>          Splines;
    GPUSpan<FGPUSplinePoint>     SplinePoints;   // each header carries its slice
    GPUSpan<FGPUSplineSample>    SplineSamples;
    // Instances hold a slot into this, never an address, so the slab can grow and be republished each frame.
    GPUSpan<FMeshletHeader>      MeshletHeaders;
    // One uint per material slot, see RequestMaterialResolution.
    GPUSpan<uint>                StreamingFeedback;
    // Object-space meshlet spheres for this frame's poses, written by SkinnedMeshletBounds.slang.
    GPUSpan<FMeshletSphere>      SkinnedMeshletBounds;
    // Same index space as SkinnedMeshletBounds, so one base addresses both.
    GPUSpan<FMeshletCone>        SkinnedMeshletCones;
    // Parallel to PreSkinnedVertices, and empty when no view wants motion vectors.
    GPUSpan<FPrevSkinnedPosition> PreSkinnedPrevPositions;
    // Read by the draw path to resolve an instance that shares another's pre-skin slice.
    GPUSpan<FSkinnedFrameData>    SkinnedFrameData;

    // The retained slot arrays, read by the far proxy pass since a proxy has no compacted instance.
    GPUSpan<FTransform3x4>       RetainedTransforms;
    GPUSpan<FInstanceStatic>     RetainedStatic;
    GPUSpan<FInstanceProxy>      RetainedProxies;
    // Retained slots CullInstances turned into proxies this frame, in proxy draw order, with PROXY_ENTRY_POINT_BIT on impostor points.
    GPUSpan<uint>                ProxyList;
    // Far plants held as bare impostor points, and the per-type data they share.
    GPUSpan<FImpostorPoint>      ImpostorPoints;
    GPUSpan<FImpostorType>       ImpostorTypes;
    // One bit per retained slot the sun's shadow cache holds, empty while the cache is off.
    GPUSpan<uint>                ShadowCacheBits;
    // Every terrain the frame draws, in the order their VisID slot ranges follow.
    GPUSpan<FTerrainRecord>      Terrains;
    // The sun's virtual shadow pages, level by level, each level's mask mips, and the levels themselves.
    GPUSpan<FVirtualShadowPage>  VirtualShadowPages;
    GPUSpan<uint>                VirtualShadowMasks;
    GPUSpan<FVirtualShadowLevel> VirtualShadowLevels;

    FTexture2D         BRDFLut;
    FTextureCube       SkyIrradiance;
    FMippedTextureCube SkyPrefilter;
    FTexture2D         ShadowAtlasTexture;
    // Full resolution, for sharp near-mirror reflections.
    FTextureCube            SkyCube;
    FMippedTextureCubeArray ProbeCubeArray;
    FTexture2DUInt          VirtualShadowPool;
    FRWTexture2DUInt        VirtualShadowPoolRW;
    // Page rows per layer of the pool, with the dynamic layer below the static one.
    uint                    VirtualShadowPoolRows;
    // The cull view whose visibility buffer this root's passes write and decode.
    uint                    VisCullView;
    // Rect light LTC tables, the inverse transforms and their magnitude and Fresnel terms.
    FTexture2D              LTCMatrix;
    FTexture2D              LTCAmplitude;
    // Where each cull view's region of the draw list starts, written by BuildDrawPrefix.
    GPUSpan<uint>           ViewDrawBases;
    // Every simulated instance's particles, this frame's and last frame's, written by ClothSimulate.slang.
    GPUSpan<FClothVertex>   ClothVertices;
};

FSceneRoot* GetSceneRoot() { return GetSceneRootPointer<FSceneRoot>(); }

// Each pass declares its args struct and wraps this in a file-local Pass().
Ptr<T> GetPassArgs<T>()
{
    return GetArgs<T>();
}

FSceneGlobalData*   Scene()                 { return GetSceneDataPointer<FSceneGlobalData>(); }

// A post-process material samples at display resolution, so it opts out with MATERIAL_NO_MIP_BIAS.
float GetMaterialMipBias()
{
#if defined(MATERIAL_NO_MIP_BIAS)
    return 0.0;
#else
    return Scene().TextureMipBias;
#endif
}
FLightData*         LightData()             { return GetLightsPointer<FLightData>(); }
FGPUInstance*       Instances()             { return GetInstancesPointer<FGPUInstance>(); }

GPUSpan<FBoneTransform>      Bones()                 { return GetSceneRoot().Bones; }
GPUSpan<FBoneTransform>      PrevBones()             { return GetSceneRoot().PrevBones; }
GPUSpan<FClothVertex>        ClothVertices()         { return GetSceneRoot().ClothVertices; }
GPUSpan<FTransform3x4>       PrevRetainedTransforms(){ return GetSceneRoot().PrevRetainedTransforms; }
GPUSpan<FLight>              RetainedLights()        { return GetSceneRoot().RetainedLights; }
GPUSpan<float4>              RetainedLightBounds()   { return GetSceneRoot().RetainedLightBounds; }
GPUSpan<uint>                RetainedLightLayers()   { return GetSceneRoot().RetainedLightLayers; }
GPUSpan<FLight>              ViewLights()            { return GetSceneRoot().ViewLights; }
GPUSpan<uint>                LightTileMasks()        { return GetSceneRoot().LightTileMasks; }
GPUSpan<uint>                LightGrid()             { return GetSceneRoot().LightGrid; }
FMaterialTable               Materials()             { return GetSceneRoot().Materials; }
GPUSpan<FMaterialCollection> Collections()           { return GetSceneRoot().Collections; }
GPUSpan<FCullView>           CullViews()             { return GetSceneRoot().CullViews; }

// One word, where Get would fetch all 128 bytes of the view to test a flag.
bool CullViewHasFlag(uint ViewIndex, uint Flag)
{
    return (asuint(CullViews().At(ViewIndex).ViewOriginAndFlags.w) & Flag) == Flag;
}

// A shadow level's view, whose blocks and meshlets wait for this frame's depth to say which pages need them.
bool IsDeferredShadowView(uint ViewIndex)
{
    return CullViewHasFlag(ViewIndex, CULL_VIEW_FLAG_VIRTUAL_SHADOW);
}
GPUSpan<FMeshletHeader>      MeshletHeaders()        { return GetSceneRoot().MeshletHeaders; }

// Slot 0 is the null header and the slot is clamped, so this always returns something readable even off a garbage instance.
FMeshletHeader* MeshletHeaderAt(uint Slot)
{
    return MeshletHeaders().At(min(Slot, MeshletHeaders().Count - 1u));
}

extension FGPUInstance
{
    property FMeshletHeader* MeshletHeader { get { return MeshletHeaderAt(MeshletHeaderSlot); } }
}

extension FInstanceStatic
{
    property FMeshletHeader* MeshletHeader { get { return MeshletHeaderAt(MeshletHeaderSlot); } }
}
GPUSpan<FMeshletDraw>        MeshletDrawList()       { return GetSceneRoot().MeshletDrawList; }

// Visibility IDs count from the view's own region of the draw list, so each view has the whole ID range to itself.
uint VisDrawBase()
{
    const uint View = GetSceneRoot().VisCullView;
    return GetSceneRoot().ViewDrawBases.Contains(View) ? GetSceneRoot().ViewDrawBases.Get(View) : 0u;
}
GPUSpan<FPreSkinnedVertex>   PreSkinnedVertices()    { return GetSceneRoot().PreSkinnedVertices; }
GPUSpan<FPrevSkinnedPosition> PreSkinnedPrevPositions() { return GetSceneRoot().PreSkinnedPrevPositions; }

// A sharer's base names the skinned index whose entry holds the slice the cull granted its group.
uint ResolvePreSkinBase(uint Base)
{
    if (!IsPreSkinShare(Base))
    {
        return Base;
    }
    const GPUSpan<FSkinnedFrameData> Data = GetSceneRoot().SkinnedFrameData;
    const uint Owner = Base & ~kPreSkinShareBit;
    if (!Data.Contains(Owner))
    {
        return kNoPreSkinBase;
    }
    const uint Resolved = Data.Get(Owner).SkinnedVertexBase;
    return HasPreSkinSlice(Resolved) ? Resolved : kNoPreSkinBase;
}
GPUSpan<FTransform3x4>       RetainedTransforms()    { return GetSceneRoot().RetainedTransforms; }
GPUSpan<FInstanceStatic>     RetainedStatic()        { return GetSceneRoot().RetainedStatic; }
GPUSpan<FInstanceProxy>      RetainedProxies()       { return GetSceneRoot().RetainedProxies; }
GPUSpan<uint>                ProxyList()             { return GetSceneRoot().ProxyList; }
GPUSpan<FImpostorPoint>      ImpostorPoints()        { return GetSceneRoot().ImpostorPoints; }
GPUSpan<FImpostorType>       ImpostorTypes()         { return GetSceneRoot().ImpostorTypes; }

bool IsShadowCached(uint RetainedSlot)
{
    const GPUSpan<uint> Bits = GetSceneRoot().ShadowCacheBits;
    const uint Word = RetainedSlot >> 5u;
    return Bits.Contains(Word) && ((Bits.Get(Word) >> (RetainedSlot & 31u)) & 1u) != 0u;
}
GPUSpan<FMeshletSphere>      SkinnedMeshletBounds()  { return GetSceneRoot().SkinnedMeshletBounds; }
GPUSpan<FMeshletCone>        SkinnedMeshletCones()   { return GetSceneRoot().SkinnedMeshletCones; }
GPUSpan<FWidgetInstance>     Widgets()               { return GetSceneRoot().Widgets; }
GPUSpan<FGPUSpline>          Splines()               { return GetSceneRoot().Splines; }
GPUSpan<FGPUSplinePoint>     SplinePoints()          { return GetSceneRoot().SplinePoints; }
GPUSpan<FGPUSplineSample>    SplineSamples()         { return GetSceneRoot().SplineSamples; }
GPUSpan<FGPUReflectionProbe> ReflectionProbes()      { return GetSceneRoot().ReflectionProbes; }
uint                NumSplines()            { return GetSceneRoot().Splines.Count; }

// Streaming feedback bit N means some pixel needs this material's textures at 2^N or more texels across.

// Zero gradients mean a constant UV attribute (no second UV set), so they report nothing rather than pin mip 0.
uint StreamingResolutionBit(float2 Ddx, float2 Ddy)
{
    // Kept squared and read from the float exponent, sparing two sqrts and a log2 in an SFU-bound shader.
    const float RhoSq = max(dot(Ddx, Ddx), dot(Ddy, Ddy));
    if (RhoSq <= 0.0f)
    {
        return 0u;
    }

    // With E the unbiased exponent of RhoSq, ceil(-0.5 * log2(RhoSq)) is exactly -floor(E/2).
    const int Exponent = (int)((asuint(RhoSq) >> 23) & 0xFFu) - 127;
    return 1u << (uint)clamp(-(Exponent >> 1), 0, 31);
}

// Call once per pixel per material lane, not once per sample.
void RequestMaterialResolution(uint MaterialSlot, float2 UV0Ddx, float2 UV0Ddy, float2 UV1Ddx, float2 UV1Ddy)
{
    // A stale or corrupt slot faults the MMU, so range-check rather than test only the ~0u sentinel.
    if (!GetSceneRoot().StreamingFeedback.Contains(MaterialSlot))
    {
        return;
    }

#ifndef SHADING_COMPUTE
    // A helper lane's atomic is discarded, so one must never be the lane elected to publish the mask.
    if (IsHelperLane())
    {
        return;
    }
#endif

    // Scaled like the samples, so streaming loads the sharper mips a negative bias reaches for.
    const float GradScale = exp2(GetMaterialMipBias());
    const uint Mask = StreamingResolutionBit(UV0Ddx * GradScale, UV0Ddy * GradScale) | StreamingResolutionBit(UV1Ddx * GradScale, UV1Ddy * GradScale);

    // One pass per distinct slot, with a wave-wide exit since a per-lane exit lets AMD's compiler merge every slot into one.
    bool bPending = true;
    [loop]
    while (WaveActiveAnyTrue(bPending))
    {
        if (bPending)
        {
            const uint Candidate = WaveReadLaneFirst(MaterialSlot);
            if (Candidate == MaterialSlot)
            {
                const uint WaveMask = WaveActiveBitOr(Mask);
                if (WaveIsFirstLane())
                {
                    InterlockedOr(GetSceneRoot().StreamingFeedback.At(Candidate)[0], WaveMask);
                }
                bPending = false;
            }
        }
    }
}

// Strips the +Inf/NaN texels of HDR panoramas, branchless since bloom calls it 15x.
float SanitizeRadianceChannel(float X)
{
    const bool bFinite = !isinf(X) & !isnan(X);
    return bFinite ? clamp(X, 0.0, 64000.0) : 0.0;
}

float3 SanitizeRadiance(float3 C)
{
    return float3(SanitizeRadianceChannel(C.r),
                  SanitizeRadianceChannel(C.g),
                  SanitizeRadianceChannel(C.b));
}

// Karis firefly suppression, the identity for a single sample so mirror reflections are untouched.
float3 FireflyTonemap(float3 C)   { return C / (1.0 + Luminance(C)); }
float3 FireflyUntonemap(float3 C) { return C / max(1.0 - Luminance(C), 1e-4); }

// Where a static meshlet's local vertex sits in the mesh's shared streams; mirrors Lumina::GetStaticVertexIndex.
uint StaticVertexIndex(FMeshletHeader* Header, FMeshlet M, uint VertexLocalIdx)
{
    if (M.bShortVertexRefs)
    {
        const uint Word = Header.VertexRefs[M.VertexOffset + (VertexLocalIdx >> 1u)];
        return M.BaseVertex + ((VertexLocalIdx & 1u) != 0u ? (Word >> 16u) : (Word & 0xFFFFu));
    }
    return M.BaseVertex + Header.VertexRefs[M.VertexOffset + VertexLocalIdx];
}

float3 LoadStaticPositionAt(FMeshletHeader* Header, uint VertexIndex)
{
    return DecodeMeshPosition(Header.PositionGrid, loadAligned<8>(Header.Positions + VertexIndex));
}

float3 LoadStaticPosition(FMeshletHeader* Header, FMeshlet M, uint VertexLocalIdx)
{
    return LoadStaticPositionAt(Header, StaticVertexIndex(Header, M, VertexLocalIdx));
}

// An absent UV1 reads as UV0 and an absent color as white, which is what the importer would have written.
void LoadOptionalStaticStreams(FMeshletHeader* Header, uint VertexIndex, inout FVertexData Data)
{
    const uint Flags = Header.VertexStreamFlags;
    Data.UV1   = (Flags & MESH_VERTEX_STREAM_UV1) != 0u ? UnpackUV(Header.VertexUV1s[VertexIndex]) : Data.UV;
    Data.Color = (Flags & MESH_VERTEX_STREAM_COLOR) != 0u ? UnpackColor(Header.VertexColors[VertexIndex]) : float4(1.0, 1.0, 1.0, 1.0);
}

// Matches GenerateFallbackTangents, crossing with whichever axis is least parallel to the normal.
float4 DeriveFallbackTangent(float3 Normal)
{
    const float3 Axis = abs(Normal.z) < 0.9 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    return float4(normalize(cross(Axis, Normal)), 1.0);
}

// A VERTEX_FORMAT_* value, set per pipeline from the batches it draws, and ANY for unspecialized passes.
[vk::constant_id(5)] const uint SPEC_VERTEX_FORMAT = VERTEX_FORMAT_ANY;

bool UsesSkinnedVertices(bool bInstanceSkinned)
{
    return SPEC_VERTEX_FORMAT == VERTEX_FORMAT_ANY ? bInstanceSkinned : SPEC_VERTEX_FORMAT == VERTEX_FORMAT_SKINNED;
}

bool HasDerivedTangents(FMeshletHeader* Header)
{
    if (SPEC_VERTEX_FORMAT != VERTEX_FORMAT_ANY)
    {
        return SPEC_VERTEX_FORMAT == VERTEX_FORMAT_DERIVED_TANGENT;
    }
    return (Header.VertexStreamFlags & MESH_VERTEX_STREAM_DERIVED_TANGENT) != 0u;
}

// Field by field through the pointer, so whatever a pass leaves unused is never fetched at all.
FVertexData LoadStaticVertex(FMeshletHeader* Header, FMeshlet M, uint VertexLocalIdx)
{
    const uint VertexIndex = StaticVertexIndex(Header, M, VertexLocalIdx);

    FVertexData Data;
    Data.Position = LoadStaticPositionAt(Header, VertexIndex);
    if (HasDerivedTangents(Header))
    {
        FMeshVertexNormalUV* V = reinterpret<FMeshVertexNormalUV*>(Header.Vertices) + VertexIndex;
        Data.Normal  = UnpackNormal(V.Normal);
        Data.Tangent = DeriveFallbackTangent(Data.Normal);
        Data.UV      = UnpackUV(V.UV);
    }
    else
    {
        FMeshVertexAttributes* V = reinterpret<FMeshVertexAttributes*>(Header.Vertices) + VertexIndex;
        Data.Normal  = UnpackNormal(V.Normal);
        Data.Tangent = UnpackTangent(V.Tangent);
        Data.UV      = UnpackUV(V.UV);
    }
    LoadOptionalStaticStreams(Header, VertexIndex, Data);
    return Data;
}

// One load of the attributes, for a pass that consumes every one and would otherwise issue many narrow loads.
FVertexData LoadStaticVertexWhole(FMeshletHeader* Header, FMeshlet M, uint VertexLocalIdx)
{
    const uint VertexIndex = StaticVertexIndex(Header, M, VertexLocalIdx);

    FVertexData Data;
    Data.Position = LoadStaticPositionAt(Header, VertexIndex);
    if (HasDerivedTangents(Header))
    {
        const FMeshVertexNormalUV V = reinterpret<FMeshVertexNormalUV*>(Header.Vertices)[VertexIndex];
        Data.Normal  = UnpackNormal(V.Normal);
        Data.Tangent = DeriveFallbackTangent(Data.Normal);
        Data.UV      = UnpackUV(V.UV);
    }
    else
    {
        const FMeshVertexAttributes V = reinterpret<FMeshVertexAttributes*>(Header.Vertices)[VertexIndex];
        Data.Normal  = UnpackNormal(V.Normal);
        Data.Tangent = UnpackTangent(V.Tangent);
        Data.UV      = UnpackUV(V.UV);
    }
    LoadOptionalStaticStreams(Header, VertexIndex, Data);
    return Data;
}

// Bind-pose position for a mesh that may be skinned, whose vertices are copied per meshlet instead of shared.
float3 LoadBindPosePosition(FMeshletHeader* Header, FMeshlet M, uint VertexLocalIdx)
{
    if (Header.BonePaletteCount != 0u)
    {
        FMeshletSkinnedVertex* V = reinterpret<FMeshletSkinnedVertex*>(Header.Vertices) + (M.VertexOffset + VertexLocalIdx);
        return DecodeMeshPosition(Header.PositionGrid, V.Position);
    }
    return LoadStaticPosition(Header, M, VertexLocalIdx);
}

FVertexData DecodePreSkinnedVertex(FPreSkinnedVertex S)
{
    FVertexData Data;
    Data.Position = float3(S.Px, S.Py, S.Pz);
    Data.Normal   = UnpackNormal(S.Normal);
    Data.Tangent  = UnpackTangent(S.Tangent);
    Data.UV       = UnpackUV(S.UV);
    Data.UV1      = UnpackUV(S.UV1);
    Data.Color    = UnpackColor(S.Color);
    return Data;
}

// Reads the pre-skinned buffer that Skinning.slang wrote this frame.
FVertexData LoadSkinnedVertex(FMeshlet M, uint VertexLocalIdx, uint SkinnedVertexBase)
{
    return DecodePreSkinnedVertex(PreSkinnedVertices().GetAligned(SkinnedVertexBase + M.VertexOffset + VertexLocalIdx));
}

float3 LoadSkinnedPosition(FMeshletHeader* Header, FMeshlet M, uint VertexLocalIdx, uint SkinnedVertexBase)
{
    FPreSkinnedVertex S = PreSkinnedVertices().GetAligned(SkinnedVertexBase + M.VertexOffset + VertexLocalIdx);
    return float3(S.Px, S.Py, S.Pz);
}

// The blended affine rows of one vertex's skinning matrix, stored as the same 3x4 as FBoneTransform.
struct FSkinRows
{
    float4 R0;
    float4 R1;
    float4 R2;
};

// Leaves a vertex in bind pose, the correct answer whenever no usable influence exists.
FSkinRows IdentitySkinRows()
{
    FSkinRows Rows;
    Rows.R0 = float4(1.0, 0.0, 0.0, 0.0);
    Rows.R1 = float4(0.0, 1.0, 0.0, 0.0);
    Rows.R2 = float4(0.0, 0.0, 1.0, 0.0);
    return Rows;
}

FSkinRows UnpackBoneRows(FBoneTransform B)
{
    const float2 A = UnpackHalf2(B.Rot[0]);
    const float2 C = UnpackHalf2(B.Rot[1]);
    const float2 D = UnpackHalf2(B.Rot[2]);
    const float2 E = UnpackHalf2(B.Rot[3]);
    const float  F = UnpackHalf(B.Rot[4]);

    FSkinRows Rows;
    Rows.R0 = float4(A.x, A.y, C.x, B.Tx);
    Rows.R1 = float4(C.y, D.x, D.y, B.Ty);
    Rows.R2 = float4(E.x, E.y, F,   B.Tz);
    return Rows;
}

// Renormalizes, since an unnormalized set drags the vertex toward the model origin by (1 - sum).
FSkinRows BlendSkinRows(FBoneTransform B0, FBoneTransform B1, FBoneTransform B2, FBoneTransform B3,
                        float4 Weights)
{
    const float WeightSum = dot(Weights, float4(1.0, 1.0, 1.0, 1.0));
    if (WeightSum <= 1e-5f)
    {
        return IdentitySkinRows();
    }

    const float4 W = Weights / WeightSum;

    const FSkinRows U0 = UnpackBoneRows(B0);
    const FSkinRows U1 = UnpackBoneRows(B1);
    const FSkinRows U2 = UnpackBoneRows(B2);
    const FSkinRows U3 = UnpackBoneRows(B3);

    // Rigid per bone, so these same rows rotate Tangent and its handedness sign is preserved.
    FSkinRows Rows;
    Rows.R0 = U0.R0 * W.x + U1.R0 * W.y + U2.R0 * W.z + U3.R0 * W.w;
    Rows.R1 = U0.R1 * W.x + U1.R1 * W.y + U2.R1 * W.z + U3.R1 * W.w;
    Rows.R2 = U0.R2 * W.x + U1.R2 * W.y + U2.R2 * W.z + U3.R2 * W.w;
    return Rows;
}

// Slots address the owning meshlet's bone palette, not the skeleton.
struct FSkinSource
{
    float3 Position;
    float3 Normal;
    float4 Tangent;
    uint4  Slots;
    float4 Weights;
    uint   UV;
    uint   UV1;
    uint   Color;
};

FSkinSource LoadSkinSource(FMeshletHeader* Header, FMeshlet M, uint VertexLocalIdx)
{
    FMeshletSkinnedVertex V = reinterpret<FMeshletSkinnedVertex*>(Header.Vertices)[M.VertexOffset + VertexLocalIdx];

    FSkinSource S;

    S.Position = DecodeMeshPosition(Header.PositionGrid, V.Position);
    S.Normal   = UnpackNormal(V.Normal);
    S.Tangent  = UnpackTangent(V.Tangent);
    S.Slots    = UnpackUIntToUVec4(V.JointIndices);
    S.Weights  = unpack_u8u32(V.JointWeights) / float4(255.0);
    S.UV       = V.UV;
    S.UV1      = V.UV1;
    S.Color    = V.Color;
    return S;
}

// Count 0 means the mesh carries no palette, and every caller reads that as "skin to bind pose".
FMeshletBonePalette GetBonePalette(FMeshletHeader* Header, uint MeshletIndex)
{
    FMeshletBonePalette Palette;
    Palette.Offset = 0u;
    Palette.Count  = 0u;

    if (MeshletIndex < Header.BonePaletteCount)
    {
        Palette = Header.BonePalettes[MeshletIndex];
    }
    return Palette;
}

// Slot and bone index are unbounded imported data, so both clamp. Requires Palette.Count > 0.
uint ResolvePaletteBone(FMeshletHeader* Header, FMeshletBonePalette Palette, uint Slot, uint BoneOffset)
{
    const uint Local  = min(Slot, Palette.Count - 1u);
    const uint Global = BoneOffset + Header.BoneIndices[Palette.Offset + Local];
    return min(Global, Scene().CullData.BoneNum - 1u);
}

// The caller's arena does not matter here since PrevBones is gated by its own, shorter, count.
bool CanSkinMeshlet(FMeshletBonePalette Palette, uint BoneOffset)
{
    return (Scene().CullData.BoneNum != 0u) && (Palette.Count != 0u)
        && (BoneOffset != kNoBoneSlice);
}

// A vertex the bones have moved, still loose enough for cloth to carry on.
struct FPosedVertex
{
    float3 Position;
    float3 Normal;
    float3 Tangent;
};

float3 TransformPoint(FSkinRows Rows, float3 Point)
{
    const float4 P = float4(Point, 1.0);
    return float3(dot(Rows.R0, P), dot(Rows.R1, P), dot(Rows.R2, P));
}

float3 TransformDirection(FSkinRows Rows, float3 Direction)
{
    return float3(dot(Rows.R0.xyz, Direction), dot(Rows.R1.xyz, Direction), dot(Rows.R2.xyz, Direction));
}

FPosedVertex PoseVertex(FSkinSource S, FSkinRows Rows)
{
    FPosedVertex V;
    V.Position = TransformPoint(Rows, S.Position);
    V.Normal   = normalize(TransformDirection(Rows, S.Normal));
    V.Tangent  = normalize(TransformDirection(Rows, S.Tangent.xyz));
    return V;
}

FPreSkinnedVertex PackPosedVertex(FSkinSource S, FPosedVertex V)
{
    FPreSkinnedVertex Out;
    Out.Px      = V.Position.x;
    Out.Py      = V.Position.y;
    Out.Pz      = V.Position.z;
    Out.Normal  = PackNormal(V.Normal);
    Out.Tangent = PackTangent(float4(V.Tangent, S.Tangent.w));
    Out.UV      = S.UV;     // carried so the draw VS never reads the source
    Out.UV1     = S.UV1;
    Out.Color   = S.Color;
    return Out;
}

#include "MorphTargets.slang"
#include "Cloth.slang"

// The per-pass overflow path, where there is no workgroup to share a staged palette across.
FPreSkinnedVertex SkinVertexWith(GPUSpan<FBoneTransform> BoneArray, FMeshletHeader* Header, FMeshlet M,
                                 uint MeshletIndex, uint VertexLocalIdx, uint BoneOffset)
{
    FSkinSource S = LoadSkinSource(Header, M, VertexLocalIdx);
    const FMeshletBonePalette Palette = GetBonePalette(Header, MeshletIndex);

    const FMorphRange MorphRange = GetMorphRange(Header, MeshletIndex);
    if (MorphRange.NumBlocks != 0u && HasMorphWeights(BoneArray, Header, BoneOffset))
    {
        ApplyMorphOffset(S, SumMorphOffsets(BoneArray, Header, MorphRange, VertexLocalIdx, BoneOffset));
    }

    FSkinRows Rows = IdentitySkinRows();
    if (CanSkinMeshlet(Palette, BoneOffset))
    {
        Rows = BlendSkinRows(
            BoneArray.GetAligned(ResolvePaletteBone(Header, Palette, S.Slots.x, BoneOffset)),
            BoneArray.GetAligned(ResolvePaletteBone(Header, Palette, S.Slots.y, BoneOffset)),
            BoneArray.GetAligned(ResolvePaletteBone(Header, Palette, S.Slots.z, BoneOffset)),
            BoneArray.GetAligned(ResolvePaletteBone(Header, Palette, S.Slots.w, BoneOffset)),
            S.Weights);
    }

    FPosedVertex Posed = PoseVertex(S, Rows);
    const FClothRange Cloth = GetClothRange(Header, MeshletIndex);
    if (Cloth.bAny)
    {
        const FClothLink Link = GetClothLink(BoneArray, Header, BoneOffset);
        if (Link.bActive)
        {
            ApplyCloth(Header, Cloth, Link, VertexLocalIdx, Posed);
        }
    }
    return PackPosedVertex(S, Posed);
}

FPreSkinnedVertex SkinVertex(FMeshletHeader* Header, FMeshlet M, uint MeshletIndex, uint VertexLocalIdx,
                             uint BoneOffset)
{
    return SkinVertexWith(Bones(), Header, M, MeshletIndex, VertexLocalIdx, BoneOffset);
}

float  GetMaterialScalar(uint MatIndex, uint Index)  { return Materials().Scalar(MatIndex, Index); }
float4 GetMaterialVec4(uint MatIndex, uint Index)    { return Materials().Vec4(MatIndex, Index); }
uint   GetMaterialTexture(uint MatIndex, uint Index) { return Materials().Texture(MatIndex, Index); }
uint   GetMaterialFlags(uint MatIndex)               { return Materials().GetHeader(MatIndex).Flags; }
float  GetMaterialOpacityClip(uint MatIndex)         { return Materials().GetHeader(MatIndex).OpacityClipValue; }

// Slot is which of the material's own bindings (0 or 1), not the collection's index in the table.
uint GetMaterialCollectionIndex(uint MatIndex, uint Slot) { return Materials().GetHeader(MatIndex).CollectionIndex(Slot); }

float GetCollectionScalar(uint MatIndex, uint Slot, uint Index)
{
    const uint CollectionIndex = GetMaterialCollectionIndex(MatIndex, Slot);
    if (!Collections().Contains(CollectionIndex))
    {
        return 0.0;
    }
    return Collections().At(CollectionIndex).Scalars[Index];
}

float4 GetCollectionVec4(uint MatIndex, uint Slot, uint Index)
{
    const uint CollectionIndex = GetMaterialCollectionIndex(MatIndex, Slot);
    if (!Collections().Contains(CollectionIndex))
    {
        return float4(0.0);
    }
    return loadAligned<16>(&Collections().At(CollectionIndex).Vectors[Index]);
}

FGPUInstance GetInstance(uint InstanceID) { return Instances()[InstanceID]; }

// FGPUInstance is 128 B. A caller after one word reads it through these, not off a by-value GetInstance.
uint GetInstanceMaterialIndex(uint InstanceID) { return Instances()[InstanceID].MaterialIndex; }
uint GetInstanceEntityID(uint InstanceID)      { return Instances()[InstanceID].EntityID; }

// Zero for a word past the buffer, which reads as an empty grid on a view the cull never ran for.
uint LightGridWord(uint Index)      { return LightGrid().Contains(Index) ? LightGrid().At(Index)[0] : 0u; }

FLight GetLightAt(uint Index)       { return ViewLights().GetAligned(Index); }
uint   GetNumLights()               { return min(LightGridWord(LIGHT_GRID_NUM_LIGHTS), ViewLights().Count); }

// Where a direction or world position lands in a light function's tile, in that tile's own 0-1 space.
float2 LightFunctionTileUV(FLight Light, FLightFunction Function, float3 L, float3 WorldPos)
{
    if (HasFlag(Light.Flags, ELightFlags::Directional))
    {
        const float3 Absolute = WorldPos + Scene().RenderOrigin.xyz;
        return frac(float2(dot(Absolute, Function.Right.xyz), dot(Absolute, Function.Up.xyz)) * Function.Right.w);
    }

    // L points at the light, so the light sees the surface along -L.
    const float3 FromLight = -L;
    if (HasFlag(Light.Flags, ELightFlags::Spot))
    {
        const float  Depth = max(dot(FromLight, -Light.Direction), 1e-4);
        const float2 Plane = float2(dot(FromLight, Function.Right.xyz), dot(FromLight, Function.Up.xyz)) / Depth;
        return Plane * (Function.Right.w * 0.5) + 0.5;
    }
    return OctEncode01(FromLight);
}

// The light function's color mask for this light at WorldPos, or white for a light without one.
float3 LightFunctionMask(FLight Light, float3 L, float3 WorldPos)
{
    if (!HasFlag(Light.Flags, ELightFlags::LightFunction))
    {
        return float3(1.0);
    }

    const uint Slot = (Light.Flags >> LIGHT_FUNCTION_SLOT_SHIFT) & LIGHT_FUNCTION_SLOT_MASK;
    if (!LightData().LightFunctions.Contains(Slot))
    {
        return float3(1.0);
    }

    // Inset by half a texel, so bilinear filtering never reads the neighboring tile.
    const float  HalfTexel = 0.5 / float(LIGHT_FUNCTION_TILE_SIZE);
    const float2 TileUV    = clamp(LightFunctionTileUV(Light, LightData().LightFunctions.Get(Slot), L, WorldPos), HalfTexel, 1.0 - HalfTexel);
    const float2 Tile      = float2(Slot % LIGHT_FUNCTION_ATLAS_TILES, Slot / LIGHT_FUNCTION_ATLAS_TILES);
    const float2 AtlasUV   = (Tile + TileUV) / float(LIGHT_FUNCTION_ATLAS_TILES);
    return LightData().LightFunctionAtlas.SampleLevel(Samplers::LinearClamp, AtlasUV, 0.0).rgb;
}
float3 GetSunDirection()            { return LightData().SunDirection;  }
float3 GetSkySunDirection()         { return LightData().SkySunDirection; }
float3 GetAmbientLightColor()       { return LightData().AmbientLight.xyz; }
float  GetAmbientLightIntensity()   { return LightData().AmbientLight.w;   }
bool   HasIBL()                     { return LightData().bHasIBL != 0u;     }
// Slot 0 holds the sun when there is one, and a view capture whose layers leave the sun out clears bHasSun for itself alone.
bool   HasSunLight()                { return LightData().bHasSun != 0u && GetNumLights() > 0u && HasFlag(GetLightAt(0).Flags, ELightFlags::Directional); }

// AmbientLight.xyz is only a sun-height lerp, so prefer the baked skylight cube.
float3 GetVolumetricAmbientRadiance()
{
    float3 Ambient = GetAmbientLightColor();
    if (HasIBL())
    {
        // The convolution is cosine-importance-sampled and mean-averaged, so this is already radiance.
        FTextureCube Irradiance = GetSceneRoot().SkyIrradiance;
        float3       Up    = Irradiance.SampleLevel(Samplers::LinearClamp, float3(0.0,  1.0, 0.0), 0.0).rgb;
        float3       Down  = Irradiance.SampleLevel(Samplers::LinearClamp, float3(0.0, -1.0, 0.0), 0.0).rgb;

        // Averaging the two hemisphere means approximates the full-sphere mean a medium scatters.
        Ambient = (Up + Down) * 0.5;
    }
    return Ambient * GetAmbientLightIntensity();
}

// An INDEX_NONE or stale ShadowDataIndex is rejected by the span's count rather than special-cased.
float4x4 GetShadowViewProjection(int ShadowDataIndex, uint ViewIndex)
{
    if (!LightData().Shadows.Contains((uint)ShadowDataIndex))
    {
        return (float4x4)0.0;
    }
    return loadAligned<16>(&LightData().Shadows.At((uint)ShadowDataIndex).ViewProjection[min(ViewIndex, 5u)]);
}

FLightShadow GetShadowTile(int ShadowDataIndex, uint Face)
{
    if (!LightData().Shadows.Contains((uint)ShadowDataIndex))
    {
        FLightShadow Empty = {};
        return Empty;
    }
    return loadAligned<16>(&LightData().Shadows.At((uint)ShadowDataIndex).Shadow[min(Face, 5u)]);
}

float    GetTime()                  { return Scene().Time;       }
float    GetPrevTime()              { return Scene().PrevTime;   }

// Negative means "use this frame's clock"; the motion-vector lane sets it to re-evaluate WPO at t-1.
static float MaterialTimeOverride = -1.0;
float MaterialTime() { return MaterialTimeOverride >= 0.0 ? MaterialTimeOverride : Scene().Time; }
float    GetDeltaTime()             { return Scene().DeltaTime;  }
float    GetNearPlane()             { return Scene().NearPlane;  }
float    GetFarPlane()              { return Scene().FarPlane;   }

// The one reverse-Z depth linearization, which the SceneDepth node emits so every material template needs it.
float LinearizeSceneDepth(float RawDepth)
{
    float ZNear = GetNearPlane();
    float ZFar  = GetFarPlane();
    // Parallel rays store depth evenly from the near plane to the far one.
    if (IsCameraOrthographic())
    {
        return ZNear + (1.0 - RawDepth) * (ZFar - ZNear);
    }
    return ZNear * ZFar / max(ZNear + RawDepth * (ZFar - ZNear), 1e-6);
}

// Clip w is the view depth only in perspective, and stays one under an orthographic camera.
float ClipToViewDepth(float4 Clip) { return IsCameraOrthographic() ? LinearizeSceneDepth(Clip.z) : Clip.w; }
uint2    GetScreenSize()            { return Scene().ScreenSize.xy; }
// What the view is shown at, which is larger than GetScreenSize while an upscaler restores the difference.
uint2    GetDisplaySize()           { return Scene().ScreenSize.zw; }

float3   GetCameraPosition()        { return Scene().CameraView.CameraPosition.xyz; }
// Every position a shader works with is in render space, which is world space minus this.
float3   GetRenderOrigin()          { return Scene().RenderOrigin.xyz; }
float3   WorldToRender(float3 World)   { return World - GetRenderOrigin(); }
float3   RenderToWorld(float3 Render)  { return Render + GetRenderOrigin(); }
// World XZ in tiles, where the origin adds only its fraction of a tile so a far position keeps its precision.
float2   RenderToWorldTiles(float2 RenderXZ, float InvTile) { return RenderXZ * InvTile + frac(GetRenderOrigin().xz * InvTile); }

// The retained scene stays in world space on the GPU, so a moving origin never rewrites it, and each reader brings what it loads across.
FTransform3x4 RetainedToRender(FTransform3x4 Transform)
{
    const float3 Origin = GetRenderOrigin();
    Transform.Row0.w -= Origin.x;
    Transform.Row1.w -= Origin.y;
    Transform.Row2.w -= Origin.z;
    return Transform;
}

float4 RetainedToRender(float4 Sphere)
{
    return float4(WorldToRender(Sphere.xyz), Sphere.w);
}

FInstanceBlockBounds RetainedToRender(FInstanceBlockBounds Block)
{
    Block.Min = WorldToRender(Block.Min);
    Block.Max = WorldToRender(Block.Max);
    return Block;
}

FImpostorPoint RetainedToRender(FImpostorPoint Point)
{
    Point.Position = WorldToRender(Point.Position);
    return Point;
}
float3   GetCameraUp()              { return Scene().CameraView.CameraUp.xyz;       }
float3   GetCameraRight()           { return Scene().CameraView.CameraRight.xyz;    }
float3   GetCameraForward()         { return Scene().CameraView.CameraForward.xyz;  }
float4x4 GetCameraView()            { return Scene().CameraView.CameraView;         }
// The cull's camera. Identical to the render camera unless culling is frozen; see FCullData.
float3   GetCullCameraPosition()    { return Scene().CullData.CullCameraPosition.xyz;  }
float4x4 GetCullCameraView()        { return Scene().CullData.CullCameraView;          }
float4x4 GetCullCameraProjection()  { return Scene().CullData.CullCameraProjection;    }
float4x4 GetInverseCameraView()     { return Scene().CameraView.InverseCameraView;  }
float4x4 GetCameraProjection()      { return Scene().CameraView.CameraProjection;   }
float4x4 GetInverseCameraProjection(){ return Scene().CameraView.InverseCameraProjection; }
float4x4 GetPrevViewProjection()    { return Scene().CameraView.PrevViewProjection;    }
// A jittered pixel center minus this is the surface's unjittered UV, which is what the unjittered previous matrix pairs with.
float2   GetTemporalJitterUV()      { return float2(Scene().TemporalJitterU, Scene().TemporalJitterV); }

// [3][3] is 0 for perspective and 1 for orthographic, and being diagonal it reads the same in either convention.
bool IsCameraOrthographic() { return Scene().CameraView.CameraProjection[3][3] != 0.0; }

// The unit direction from a surface back to whoever is looking at it.
float3 GetDirectionToCamera(float3 WorldPosition)
{
    return IsCameraOrthographic() ? -GetCameraForward() : normalize(GetCameraPosition() - WorldPosition);
}

float3 WorldToView(float3 WorldPos)
{
    return mul(GetCameraView(), float4(WorldPos, 1.0)).xyz;
}

float3 NormalWorldToView(float3 Normal)
{
    return mul((float3x3)GetCameraView(), Normal);
}

float4 ViewToClip(float3 ViewPos)
{
    return mul(GetCameraProjection(), float4(ViewPos, 1.0));
}

float4 WorldToClip(float3 WorldPos)
{
    return mul(GetCameraProjection(), mul(GetCameraView(), float4(WorldPos, 1.0)));
}

float SineWave(float Speed, float Amplitude)
{
    return Amplitude * sin(MaterialTime() * Speed);
}

// Shifted per frame so two subsamples see decorrelated patterns; zero phase is the fixed pattern.
float InterleavedGradientNoise(float2 PixelPos)
{
    return FixedInterleavedGradientNoise(PixelPos + 5.588238 * float(Scene().TemporalPhase));
}

float3 ReconstructViewPos(float2 UV, float Depth, float4x4 InvProj)
{
    float4 Clip = float4(UV * 2.0 - 1.0, Depth, 1.0);
    float4 View = mul(InvProj, Clip);
    return View.xyz / View.w;
}

float3 ReconstructWorldPos(float2 UV, float Depth)
{
    return mul(GetInverseCameraView(), float4(ReconstructViewPos(UV, Depth, GetInverseCameraProjection()), 1.0)).xyz;
}

// GTAO keeps how far its bent normal leans from the depth normal, in world space, biased so an unbent pixel stores exactly zero.
float3 EncodeBentNormalOffset(float3 Offset)
{
    return saturate(Offset * (127.0 / 255.0) + (128.0 / 255.0));
}

float3 DecodeBentNormalOffset(float3 Encoded)
{
    return Encoded * (255.0 / 127.0) - (128.0 / 127.0);
}

struct FScreenAO
{
    float  Visibility;
    float3 BentNormal;
};

// Distance field sky visibility alone, open where it is not traced.
float SampleDistanceFieldAO(float2 ScreenUV)
{
    return Scene().GTAOSettings.SkyOcclusion.IsValid() ? Scene().GTAOSettings.SkyOcclusion.SampleLevel(Samplers::LinearClamp, ScreenUV, 0.0).r : 1.0;
}

// GTAO's small scale and the distance fields' large scale visibility, their leans applied to shading normal N so a normal map keeps its detail.
FScreenAO SampleScreenAO(float2 ScreenUV, float3 N)
{
    float  Visibility = 1.0;
    float3 Lean       = float3(0.0, 0.0, 0.0);
    if (Scene().GTAOSettings.AOTexture.IsValid())
    {
        const float4 Packed = Scene().GTAOSettings.AOTexture.SampleLevel(Samplers::LinearClamp, ScreenUV, 0.0);
        Visibility *= Packed.r;
        Lean       += DecodeBentNormalOffset(Packed.gba);
    }
    if (Scene().GTAOSettings.SkyOcclusion.IsValid())
    {
        const float4 Packed = Scene().GTAOSettings.SkyOcclusion.SampleLevel(Samplers::LinearClamp, ScreenUV, 0.0);
        Visibility *= Packed.r;
        Lean       += DecodeBentNormalOffset(Packed.gba);
    }

    const float3 Bent = N + Lean;
    FScreenAO AO;
    AO.Visibility = Visibility;
    AO.BentNormal = dot(Bent, N) > 1e-3 ? normalize(Bent) : N;
    return AO;
}

// The surface's true orientation from its depth neighbors, which a normal map cannot tilt into the surface.
float3 GeometricViewNormal(FTexture2D Depth, int2 Texel, float DepthC, float3 ViewC, float2 Size)
{
    const int2 MaxTexel = int2(Size) - 1;
    const float4 H = float4(
        Depth.Load(int3(clamp(Texel + int2(-1, 0), int2(0, 0), MaxTexel), 0)).r,
        Depth.Load(int3(clamp(Texel + int2(-2, 0), int2(0, 0), MaxTexel), 0)).r,
        Depth.Load(int3(clamp(Texel + int2( 1, 0), int2(0, 0), MaxTexel), 0)).r,
        Depth.Load(int3(clamp(Texel + int2( 2, 0), int2(0, 0), MaxTexel), 0)).r);
    const float4 V = float4(
        Depth.Load(int3(clamp(Texel + int2(0, -1), int2(0, 0), MaxTexel), 0)).r,
        Depth.Load(int3(clamp(Texel + int2(0, -2), int2(0, 0), MaxTexel), 0)).r,
        Depth.Load(int3(clamp(Texel + int2(0,  1), int2(0, 0), MaxTexel), 0)).r,
        Depth.Load(int3(clamp(Texel + int2(0,  2), int2(0, 0), MaxTexel), 0)).r);

    // Each side extrapolates its far neighbor through the near one, and the side that predicts the center better is not across an edge.
    const float2 HErr = abs((2.0 * H.xz - H.yw) - DepthC);
    const float2 VErr = abs((2.0 * V.xz - V.yw) - DepthC);
    const int    HSign = HErr.x < HErr.y ? -1 : 1;
    const int    VSign = VErr.x < VErr.y ? -1 : 1;

    const float4x4 InvProj = GetInverseCameraProjection();
    const float3 ViewH = ReconstructViewPos((float2(Texel + int2(HSign, 0)) + 0.5) / Size, HSign < 0 ? H.x : H.z, InvProj);
    const float3 ViewV = ReconstructViewPos((float2(Texel + int2(0, VSign)) + 0.5) / Size, VSign < 0 ? V.x : V.z, InvProj);

    float3 N = normalize(cross(float(VSign) * (ViewV - ViewC), float(HSign) * (ViewH - ViewC)));

    // The cross product's handedness depends on the projection, and a visible surface always faces the eye.
    if (dot(N, -ViewC) < 0.0)
    {
        N = -N;
    }
    return N;
}

// A direction scaled to an arbitrary length, not a surface position, and the same one everywhere under an orthographic camera.
float3 GetCameraViewRay(float2 UV)
{
    return IsCameraOrthographic() ? float3(0.0, 0.0, 1.0) : ReconstructViewPos(UV, 1.0, GetInverseCameraProjection());
}

// Where the pixel's ray leaves from, the eye in perspective and the pixel's own point beside it under an orthographic camera.
float3 GetCameraRayOrigin(float2 UV)
{
    if (IsCameraOrthographic())
    {
        const float2 Beside = ReconstructViewPos(UV, 1.0, GetInverseCameraProjection()).xy;
        return mul(GetInverseCameraView(), float4(Beside, 0.0, 1.0)).xyz;
    }
    return GetCameraPosition();
}

// How far along the pixel's ray a depth lies.
float GetCameraRayDistance(float2 UV, float Depth)
{
    return dot(ReconstructViewPos(UV, Depth, GetInverseCameraProjection()), normalize(GetCameraViewRay(UV)));
}

float3 GetCameraWorldRayDir(float2 UV)
{
    return normalize(mul(GetInverseCameraView(), float4(GetCameraViewRay(UV), 0.0)).xyz);
}

// The smallest sphere around what a light can reach, which for a spot is its cone out to the range rather than the whole range around the apex.
float4 LightBoundingSphere(FLight Light)
{
    const float CosOuter = Light.Angles.y;
    if (!HasFlag(Light.Flags, ELightFlags::Spot) || CosOuter <= 0.0)
    {
        return float4(Light.Position, Light.Radius);
    }

    // A cone wider than 45 degrees is bounded by its rim circle, a narrower one by the sphere through its apex and rim.
    const bool  bWide  = CosOuter < 0.70710678;
    const float Offset = bWide ? Light.Radius * CosOuter : Light.Radius / (2.0 * CosOuter);
    const float Radius = bWide ? Light.Radius * sqrt(1.0 - CosOuter * CosOuter) : Offset;
    return float4(Light.Position - normalize(Light.Direction) * Offset, Radius);
}

// Log-spaced over the camera's range, so a light's depth extent and a pixel's depth land in bins the same way.
uint LightZBin(float Depth)
{
    const float ZNear = max(GetNearPlane(), LIGHT_ZBIN_START);
    const float Scale = float(LIGHT_ZBIN_COUNT) / log2(max(GetFarPlane() / ZNear, 1.0001));
    return (uint)clamp(log2(max(Depth, ZNear) / ZNear) * Scale, 0.0, float(LIGHT_ZBIN_COUNT - 1u));
}

// The screen tile a pixel falls in and the index range of lights its depth bin holds, empty when First passes Last.
struct FLightCell
{
    uint Tile;
    uint First;
    uint Last;
    uint MaskWords;
};

FLightCell GetLightCell(float ViewZ, float2 ScreenPos)
{
    const uint2  Grid     = max(Scene().GridSize.xy, uint2(1u, 1u));
    const float2 TileSize = float2(Scene().ScreenSize.xy) / float2(Grid);
    const uint2  TileXY   = (uint2)clamp(ScreenPos / TileSize, float2(0.0, 0.0), float2(Grid) - float2(1.0, 1.0));
    const uint   Bin      = LightZBin(abs(ViewZ));

    FLightCell Cell;
    Cell.Tile      = TileXY.x + TileXY.y * Grid.x;
    Cell.MaskWords = LightGridWord(LIGHT_GRID_MASK_WORDS);
    Cell.First     = 1u;
    Cell.Last      = 0u;
    if (LightGrid().Contains(LIGHT_GRID_ZBINS + 2u * Bin + 1u))
    {
        Cell.First = LightGrid().At(LIGHT_GRID_ZBINS + 2u * Bin)[0];
        Cell.Last  = ~LightGrid().At(LIGHT_GRID_ZBINS + 2u * Bin + 1u)[0];
    }
    return Cell;
}

// The cell's mask words as [first, end), so a walk loads only words its depth bin can reach.
uint2 GetLightCellWords(FLightCell Cell)
{
    if (Cell.First > Cell.Last)
    {
        return uint2(0u, 0u);
    }
    return uint2(Cell.First >> 5u, min((Cell.Last >> 5u) + 1u, Cell.MaskWords));
}

// Bit b of word w is light 32 * w + b, trimmed at either end to the depth bin's index range.
uint GetLightCellMaskWord(FLightCell Cell, uint Word)
{
    const uint Index = Cell.Tile * Cell.MaskWords + Word;
    const uint Mask  = LightTileMasks().Contains(Index) ? LightTileMasks().At(Index)[0] : 0u;
    const uint Base  = Word << 5u;
    const uint Low   = Cell.First > Base ? Cell.First - Base : 0u;
    const uint High  = Cell.Last - Base < 32u ? Cell.Last - Base : 31u;
    return Mask & (0xFFFFFFFFu << Low) & (0xFFFFFFFFu >> (31u - High));
}

uint GetLightCellCount(FLightCell Cell)
{
    const uint2 Words = GetLightCellWords(Cell);
    uint Count = 0u;
    for (uint Word = Words.x; Word < Words.y; ++Word)
    {
        Count += countbits(GetLightCellMaskWord(Cell, Word));
    }
    return Count;
}

float3 LightComplexityColor(uint Count)
{
    if (Count == 0u)  return float3(0.0, 0.0, 0.0);
    if (Count <= 2u)  return float3(0.0, 0.25, 0.6);
    if (Count <= 4u)  return float3(0.0, 0.6, 0.3);
    if (Count <= 8u)  return float3(0.7, 0.8, 0.0);
    if (Count <= 16u) return float3(1.0, 0.5, 0.0);
    return float3(1.0, 0.0, 0.0);
}

// Green is one triangle per quad, red is one live lane in four.
float3 QuadEfficiencyColor(float Efficiency)
{
    if (Efficiency >= 0.99) return float3(0.0, 0.55, 0.15);
    if (Efficiency >= 0.74) return float3(0.55, 0.75, 0.0);
    if (Efficiency >= 0.49) return float3(1.0, 0.65, 0.0);
    if (Efficiency >= 0.32) return float3(1.0, 0.30, 0.0);
    return float3(1.0, 0.0, 0.0);
}

float3 LightCellDebugColor(FLightCell Cell, uint LightCount)
{
    uint H = (Cell.Tile ^ (Cell.First << 11u)) * 2654435761u;
    H ^= H >> 16; H *= 2246822519u;
    H ^= H >> 13; H *= 3266489917u;
    H ^= H >> 16;

    float3 Hue = float3(
        float( H        & 0xFFu) / 255.0,
        float((H >>  8) & 0xFFu) / 255.0,
        float((H >> 16) & 0xFFu) / 255.0);

    return Hue * ((LightCount == 0u) ? 0.25 : 1.0);
}

#include "MaterialSampling.slang"
// Last, since they read Scene() and the material graph calls them from every template.
#include "VirtualTexture.slang"
#include "GlobalWind.slang"
