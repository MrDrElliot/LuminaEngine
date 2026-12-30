// One thread per cell of a camera-centered GridSide x GridSide grid, with rejects ordered cheapest first.

#include "Includes/SceneGlobals.slang"
#include "Includes/TerrainCommon.slang"
#include "Includes/AppendBuffer.slang"
#include "Includes/Culling.slang"

#define LOCAL_SIZE_X 8
#define LOCAL_SIZE_Y 8

// Writes into the retained instance arrays the ordinary cull consumes, in a block the CPU reserved and never writes again.
struct FGrassScatterPushConstants
{
    // Sliced to this species' block, so indices are block-local and the span count is the capacity.
    GPUSpan<FInstanceCullEntry> OutCullEntries;
    GPUSpan<FTransform3x4>      OutTransforms;
    GPUSpan<FInstanceStatic>    OutStatic;
    GPUSpan<uint>               OutCursor;      // blades wanted so far, which can run past the block's capacity

    // The terrain's record in the scene root, which holds its pages.
    uint            TerrainIndex;
    uint            _Pad0;
    uint            _Pad1;
    uint            LayerIndex;            // layer gating this species

    float2 CameraXZ;
    float  Radius;              // cull distance; the grid is a square inscribing this circle
    float  CellSize;            // world units between candidates, from the species density

    float  MinWeight;
    float  MaxSlopeCos;         // cos(MaxSlopeDegrees); reject when normal.y falls below it
    float  ScaleMin;
    float  ScaleMax;

    float  AlignToNormal;
    float  ZOffset;
    uint   bRandomYaw;
    uint   Seed;

    uint   GridSide;            // candidates per axis
    float  TerrainNormalDistance;

    // Constant for the whole species, one mesh and one material, so the CPU interns these once.
    uint   LayerCount;
    uint   DrawIDAndFlags;
    uint   SurfaceDescIndex;
    uint   MeshletHeaderSlot;
    uint   MaterialIndex;
    uint   EntityID;
    float  MeshBoundsRadius;
    float  MaxDrawDistance;

    float2 TerrainOriginXZ;
    float  TileWorldSize;
    float  MaxHeight;
    float  TerrainBaseY;
    uint   Resolution;          // heightmap samples per side
    float  FullDensityDistance; // blades thin past this with the square of distance; 0 keeps full density
    float  RootDarkening;
    // A runtime virtual texture whose MaskChannel shrinks blades, ~0u for none.
    uint   MaskTexture;
    uint   MaskChannel;
    float  MaskStrength;
    float  ThinnedWidening;     // how much the blades left by thinning widen to cover for the rest
};

FGrassScatterPushConstants* Pass() { return GetPassArgs<FGrassScatterPushConstants>(); }

static const float kMostWidened = 2.5;
static const float kEdgeFadeStart = 0.85;

// Deterministic in the cell index so regenerated cells keep their blades and grass does not crawl.
uint HashUint(uint X)
{
    X ^= X >> 17; X *= 0xED5AD4BBu;
    X ^= X >> 11; X *= 0xAC4C1B51u;
    X ^= X >> 15; X *= 0x31848BABu;
    X ^= X >> 14;
    return X;
}

float Hash01(uint X) { return float(HashUint(X) & 0x00FFFFFFu) / 16777216.0; }

[shader("compute")]
[numthreads(LOCAL_SIZE_X, LOCAL_SIZE_Y, 1)]
void main(uint3 Tid : SV_DispatchThreadID)
{
    FGrassScatterPushConstants* P = Pass();

    if (Tid.x >= P->GridSide || Tid.y >= P->GridSide)
    {
        return;
    }

    // Snapped to a global lattice so the pattern is camera-independent.
    const float HalfExtent = P->Radius;
    const float2 GridOrigin = floor((P->CameraXZ - HalfExtent) / P->CellSize) * P->CellSize;
    const uint CellId = Tid.y * P->GridSide + Tid.x;

    // Signed first, since a negative float cast to uint clamps to zero and the pattern then follows the camera.
    const int2 LatticeOrigin = int2(floor(GridOrigin / P->CellSize + 0.5));
    const uint LatticeX = (uint)(LatticeOrigin.x + (int)Tid.x);
    const uint LatticeY = (uint)(LatticeOrigin.y + (int)Tid.y);
    const uint CellHash = HashUint(LatticeX * 73856093u ^ LatticeY * 19349663u ^ P->Seed);

    const float JitterX = Hash01(CellHash * 3u + 0u) - 0.5;
    const float JitterZ = Hash01(CellHash * 3u + 1u) - 0.5;

    float2 WorldXZ;
    WorldXZ.x = GridOrigin.x + (float(Tid.x) + 0.5 + JitterX) * P->CellSize;
    WorldXZ.y = GridOrigin.y + (float(Tid.y) + 0.5 + JitterZ) * P->CellSize;

    // Round region, so grass does not pop in at the corners of the dispatch square.
    const float CameraDistance = distance(WorldXZ, P->CameraXZ);
    if (CameraDistance > P->Radius)
    {
        return;
    }

    // Keeping (F/d)^2 of the blades holds their density on screen roughly constant, since a blade's projected area falls the same way.
    float Keep = 1.0;
    float KeepFade = 1.0;
    if (P->FullDensityDistance > 0.0 && CameraDistance > P->FullDensityDistance)
    {
        const float Ratio = P->FullDensityDistance / CameraDistance;
        Keep = Ratio * Ratio;
        KeepFade = ThinningFade(Keep, Hash01(CellHash ^ 0x27D4EB2Fu));
        if (KeepFade <= 0.0)
        {
            return;
        }
    }

    const float2 Local = (WorldXZ - P->TerrainOriginXZ) / P->TileWorldSize + 0.5;
    if (any(Local < 0.0) || any(Local > 1.0))
    {
        return;
    }

    // Terrain vertex i sits on sample i, so the lattice maps onto samples exactly as the terrain draws it.
    FTerrainRecord* Terrain = GetSceneRoot().Terrains.At(min(P->TerrainIndex, max(GetSceneRoot().Terrains.Count, 1u) - 1u));
    const float2 SamplePos = Local * float(P->Resolution - 1u);

    // One page walk serves the weights, normal and height below.
    const FTerrainMipPair Pages = TerrainFindMipPair(Terrain, SamplePos, 0.0);
    const float4 Weights     = TerrainPairWeights(Terrain, Pages, SamplePos);
    const float4 HighWeights = TerrainPairHighWeights(Terrain, Pages, SamplePos);
    const uint LayerIndex = min(P->LayerIndex, 7u);
    float Weight = LayerIndex < 4u ? Weights[LayerIndex] : HighWeights[LayerIndex - 4u];
    // A missing page zeroes Weights too, so gate on bValid or this would read absent data as unpainted ground and still fill base grass.
    if (LayerIndex == 0u && Pages.Near.bValid)
    {
        float Painted = 0.0;
        for (uint Layer = 1u; Layer < min(P->LayerCount, 8u); ++Layer)
        {
            Painted += Layer < 4u ? Weights[Layer] : HighWeights[Layer - 4u];
        }
        Weight = max(Weight, 1.0 - Painted);
    }
    if (Weight < P->MinWeight)
    {
        return;
    }

    // Stochastic thinning by weight, so coverage fades with the paint instead of ending on a hard edge.
    const float WeightHash = Hash01(CellHash * 3u + 2u);
    if (WeightHash > Weight)
    {
        return;
    }
    const float WeightFade = ThinningFade(saturate(Weight), WeightHash);

    const float3 Normal = TerrainPairNormal(Terrain, Pages, SamplePos);
    if (Normal.y < P->MaxSlopeCos)
    {
        return;
    }

    const float Height = Pages.Near.bValid ? TerrainPageHeight(Terrain, Pages.Near, SamplePos) : 0.0;

    const float3 Position = float3(WorldXZ.x,
                                   P->TerrainBaseY + Height + P->ZOffset,
                                   WorldXZ.y);

    // Survivors spread to cover for the thinned ones but never stand taller, and everything shrinks away over the last stretch so the edge never pops.
    const float Widen = lerp(1.0, min(rsqrt(Keep), kMostWidened), P->ThinnedWidening);
    const float EdgeFade = 1.0 - smoothstep(P->Radius * kEdgeFadeStart, P->Radius, CameraDistance);
    float Scale = lerp(P->ScaleMin, P->ScaleMax, Hash01(CellHash ^ 0x9E3779B9u)) * EdgeFade * KeepFade * WeightFade;
    if (P->MaskTexture != ~0u)
    {
        // Outside the texture's window Valid is zero, so blades there keep their full size.
        const FVirtualTextureSample Mask = SampleVirtualTexture(P->MaskTexture, WorldXZ - GetRenderOrigin().xz);
        Scale *= saturate(1.0 - Mask.Value[P->MaskChannel] * Mask.Valid * P->MaskStrength);
    }
    if (Scale <= 0.001)
    {
        return;
    }

    // Yaw about world up, then tilted toward the surface normal by AlignToNormal.
    const float YawTurn = Hash01(CellHash ^ 0x85EBCA6Bu);
    const float Yaw = P->bRandomYaw == 0u ? 0.0 : YawTurn * TWO_PI;
    const float4 YawQuat = float4(0.0, sin(Yaw * 0.5), 0.0, cos(Yaw * 0.5));

    const float3 Up = float3(0.0, 1.0, 0.0);
    const float3 Target = normalize(lerp(Up, Normal, saturate(P->AlignToNormal)));
    const float3 Axis = cross(Up, Target);
    const float  AxisLen = length(Axis);

    float4 TiltQuat = float4(0.0, 0.0, 0.0, 1.0);
    if (AxisLen > 1e-5)
    {
        const float Angle = asin(saturate(AxisLen));
        TiltQuat = float4(normalize(Axis) * sin(Angle * 0.5), cos(Angle * 0.5));
    }

    // Tilt applied in world space, so it does not rotate with the yaw.
    const float4 Q = float4(
        TiltQuat.w * YawQuat.xyz + YawQuat.w * TiltQuat.xyz + cross(TiltQuat.xyz, YawQuat.xyz),
        TiltQuat.w * YawQuat.w - dot(TiltQuat.xyz, YawQuat.xyz));

    const uint Slot = AppendReserve(P->OutCursor, P->OutCullEntries, /*Base*/ 0u);
    if (Slot == kAppendFull)
    {
        return;
    }

    const float3 C0 = RotateByQuat(Q, float3(Scale * Widen, 0.0, 0.0));
    const float3 C1 = RotateByQuat(Q, float3(0.0, Scale, 0.0));
    const float3 C2 = RotateByQuat(Q, float3(0.0, 0.0, Scale * Widen));

    FTransform3x4 Xf;
    Xf.Row0 = float4(C0.x, C1.x, C2.x, Position.x);
    Xf.Row1 = float4(C0.y, C1.y, C2.y, Position.y);
    Xf.Row2 = float4(C0.z, C1.z, C2.z, Position.z);
    (P->OutTransforms).Set(Slot, Xf);

    FInstanceCullEntry Cull;
    Cull.SphereBounds     = float4(Position, P->MeshBoundsRadius * Scale * Widen);
    // Active is added here rather than by the CPU, so a slot the scatter skipped stays free.
    Cull.DrawIDAndFlags   = P->DrawIDAndFlags | ((uint)EInstanceFlags::Active << 16);
    Cull.SurfaceDescIndex = P->SurfaceDescIndex;
    Cull.MaxDrawDistance  = P->MaxDrawDistance;
    Cull.FlagsAndThinning = 0u;
    (P->OutCullEntries).Set(Slot, Cull);

    FInstanceStatic Static;
    Static.MeshletHeaderSlot       = P->MeshletHeaderSlot;
    // Per blade rather than per pixel, so one blade never shades with two normals; decoded by ApplyGrassShading.
    const float NormalBlend = P->TerrainNormalDistance > 0.0 ? smoothstep(0.0, P->TerrainNormalDistance, CameraDistance) : 0.0;
    const float4 Shading = float4(Normal.xz * 0.5 + 0.5, NormalBlend, saturate(P->RootDarkening));
    const uint4  ShadingBytes = uint4(round(saturate(Shading) * 255.0));
    Static.CustomData.Packed       = ShadingBytes.x | (ShadingBytes.y << 8) | (ShadingBytes.z << 16) | (ShadingBytes.w << 24);
    Static.MaterialIndex           = P->MaterialIndex;
    Static.EntityID                = P->EntityID;
    Static.SkinnedIndex            = kNoSkinnedIndex;
    Static.SkinnedVertexBase       = kNoPreSkinBase;
    Static.MeshletVisibilityBase   = kNoMeshletVisibility;
    Static.RenderLayers            = RENDER_LAYER_DEFAULT_MASK;
    Static.WPODisableDistance      = 0.0;
    Static.TransformOffset         = 0u;
    Static.CaptureFilterMask       = 0u;
    Static.Reserved2               = 0u;
    (P->OutStatic).Set(Slot, Static);
}
