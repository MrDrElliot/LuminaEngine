#pragma once
#include "Includes/GlobalRHI.slang"
#include "Includes/SceneGlobals.slang"

// Every settled distance field caster merged into a camera-centered clipmap, toroidally addressed so a level scrolls without moving its texels.

static const uint  kWorldDFLevels     = 7u;
static const uint  kWorldDFResolution = 128u;
static const uint  kWorldDFBrickSize  = 8u;
static const float kWorldDFBandVoxels = 4.0;

// Mirror of Lumina::FWorldDistanceFieldArgs.
struct FWorldDistanceField
{
    // Each level's minimum corner in xyz and its voxel size in w.
    float4     LevelBoxes[kWorldDFLevels];
    FTexture3D Levels[kWorldDFLevels];
    // Zero while the field is off, which every sample then reads as open space.
    uint       NumLevels;
};

// Free functions over the pointer, because a method call loads the whole struct and its dynamically indexed arrays then live in local memory.

// The finest level from FirstLevel up holding P a voxel inside its edge, so the trilinear read never wraps onto the far side.
uint WorldDFLevelAt(FWorldDistanceField* Field, float3 P, uint FirstLevel = 0u)
{
    const uint NumLevels = Field.NumLevels;
    [loop]
    for (uint Level = FirstLevel; Level < NumLevels; ++Level)
    {
        // Inside [1, R - 1] on every axis is a voxel's distance from the box center, one compare instead of six.
        // Voxel sizes are powers of two, so one reciprocal stands in for three divides without changing a bit.
        const float4 Box = Field.LevelBoxes[Level];
        const float3 FromCenter = abs((P - Box.xyz) * (1.0 / Box.w) - 0.5 * float(kWorldDFResolution));
        if (max(FromCenter.x, max(FromCenter.y, FromCenter.z)) <= 0.5 * float(kWorldDFResolution) - 1.0)
        {
            return Level;
        }
    }
    return kWorldDFLevels;
}

float WorldDFVoxelSize(FWorldDistanceField* Field, uint Level)
{
    return Field.LevelBoxes[min(Level, kWorldDFLevels - 1u)].w;
}

float WorldDFSampleLevel(FWorldDistanceField* Field, uint Level, float3 P)
{
    // Voxel i of the world sits at texel i mod the resolution, so the wrap sampler reads neighbors across the seam correctly.
    const float  InvPeriod = 1.0 / (Field.LevelBoxes[Level].w * float(kWorldDFResolution));
    // The render origin is a whole number of half periods and the period a power of two, so its share of the address is exact.
    const float3 UVW       = P * InvPeriod + frac(GetRenderOrigin() * InvPeriod);
    return Field.Levels[Level].SampleLevel(Samplers::LinearWrap, UVW, 0.0).r;
}

// Distance in meters to the nearest merged caster, searching from Level, which returns the level used and kWorldDFLevels past the field.
// A march resumes from its last level, since its samples move away from the receiver into coarser levels.
float WorldDFSample(FWorldDistanceField* Field, float3 P, inout uint Level)
{
    Level = WorldDFLevelAt(Field, P, Level);
    return Level < kWorldDFLevels ? WorldDFSampleLevel(Field, Level, P) : 1.0e6;
}
