#pragma once
#include "Includes/SceneGlobals.slang"
#include "Includes/GlobalRHI.slang"
#include "Includes/DistanceFieldGrid.slang"
#include "Includes/WorldDistanceField.slang"
#include "Includes/TerrainHeightfield.slang"

// Writes bricks of the world distance field, either merged from the casters binned over the brick's column and the terrains under it, or cleared to empty space.

static const uint kWorldDFComposite = 1u << 8u;
// More casters than this within one brick's reach keep only the first, which a 4 m brick at the finest level never comes near.
static const uint kMaxBrickCasters = 256u;

// Mirror of Lumina::FWorldDFBrickGPU.
struct FWorldDFBrick
{
    int3 Brick;
    uint LevelAndMode;
};

// Mirror of Lumina::FWorldDFUpdateArgs.
struct FPushConstants
{
    GPUSpan<FWorldDFBrick> Bricks;
    float4                 LevelBoxes[kWorldDFLevels];
    FRWTexture3D           Levels[kWorldDFLevels];
    uint                   _Pad;
    // Binned over the composite level's bricks, one cell per column of bricks.
    FDFObjectGrid          Grid;
};
FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

groupshared uint gsCasters[kMaxBrickCasters];
groupshared uint gsCasterCount;

// Where a cell of a grid laid over the world starts in render space, which loses nothing far out since whole cells come off as integers.
float3 GridToRender(int3 Cell, float Size)
{
    const float3 Whole = floor(GetRenderOrigin() / Size);
    return float3(Cell - int3(Whole)) * Size - (GetRenderOrigin() - Whole * Size);
}

[shader("compute")]
[numthreads(8, 8, 8)]
void ComputeMain(uint3 GroupID : SV_GroupID, uint3 LocalID : SV_GroupThreadID, uint LocalIndex : SV_GroupIndex)
{
    const uint BrickIndex = GroupID.x + GroupID.y * MAX_DISPATCH_AXIS;
    if (!Pass().Bricks.Contains(BrickIndex))
    {
        return;
    }
    const FWorldDFBrick Brick = Pass().Bricks.Get(BrickIndex);
    const uint  Level = Brick.LevelAndMode & 0xFFu;
    const float Voxel = Pass().LevelBoxes[Level].w;
    const float Band  = Voxel * kWorldDFBandVoxels;

    const int3   VoxelIndex = Brick.Brick * int(kWorldDFBrickSize) + int3(LocalID);
    const float3 P          = GridToRender(VoxelIndex, Voxel) + 0.5 * Voxel;

    float Distance = Band;
    if ((Brick.LevelAndMode & kWorldDFComposite) != 0u)
    {
        if (LocalIndex == 0u)
        {
            gsCasterCount = 0u;
        }
        GroupMemoryBarrierWithGroupSync();

        FDFObjectGrid* Grid = &Pass().Grid;
        const float  BrickWorld = Voxel * float(kWorldDFBrickSize);
        const float3 BoxMin     = GridToRender(Brick.Brick, BrickWorld);
        const float3 BoxMax     = BoxMin + BrickWorld;
        const int2   Cell       = Grid.CellAt((BoxMin + BoxMax) * 0.5);
        if (all(Cell >= 0) && all(Cell < int(Grid.Dimension)))
        {
            const uint CellIndex = uint(Cell.y) * Grid.Dimension + uint(Cell.x);
            const uint First     = Grid.CellCounts.Get(CellIndex);
            const uint End       = min(Grid.CellCounts.Get(CellIndex + 1u), Grid.CellItems.Count);
            // The column holds every height, so each caster is kept only when its sphere reaches the brick within the band.
            for (uint Item = First + LocalIndex; Item < End; Item += 512u)
            {
                const uint   ObjectIndex = Grid.CellItems.Get(Item);
                const float4 Sphere      = Grid.Objects.Get(ObjectIndex).Sphere;
                const float3 Outside     = max(BoxMin - Sphere.xyz, 0.0) + max(Sphere.xyz - BoxMax, 0.0);
                if (length(Outside) < Sphere.w + Band + Voxel)
                {
                    uint Slot;
                    InterlockedAdd(gsCasterCount, 1u, Slot);
                    if (Slot < kMaxBrickCasters)
                    {
                        gsCasters[Slot] = ObjectIndex;
                    }
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();

        const uint Count = min(gsCasterCount, kMaxBrickCasters);
        [loop]
        for (uint Index = 0u; Index < Count; ++Index)
        {
            Distance = min(Distance, CasterDistance(Grid.Objects.Get(gsCasters[Index]), P));
        }

        const GPUSpan<FTerrainRecord> Terrains = GetSceneRoot().Terrains;
        [loop]
        for (uint TerrainIndex = 0u; TerrainIndex < Terrains.Count; ++TerrainIndex)
        {
            FTerrainRecord* Terrain = Terrains.At(TerrainIndex);
            if (TerrainIsHeightfield(Terrain) && TerrainCovers(Terrain, P.xz))
            {
                // Taken over at least a voxel, since a finer slope would read heightmap noise the level cannot hold.
                const float Step = max(Terrain.Params.SampleSpacing, Voxel);
                // Sunk half a step below the triangulated ground it was sampled from, so a pixel on that ground never reads as inside it.
                Distance = min(Distance, TerrainSurfaceDistance(Terrain, P, Step) + 0.5 * Step);
            }
        }
    }

    const uint3 Texel = uint3(((VoxelIndex % int(kWorldDFResolution)) + int(kWorldDFResolution)) % int(kWorldDFResolution));
    Pass().Levels[Level][Texel] = float4(clamp(Distance, -Band, Band), 0.0, 0.0, 0.0);
}
