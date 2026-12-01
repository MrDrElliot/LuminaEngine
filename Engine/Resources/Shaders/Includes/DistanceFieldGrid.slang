#pragma once
#include "Includes/DistanceField.slang"

// Mesh distance fields culled and binned into a 2D grid on a plane, which the world distance field merges a column of bricks at a time.

static const uint kDFGridObjectCounter = 0u;
static const uint kDFGridLargeCounter  = 1u;

// Past this many cells an object is binned by a whole group, since one lane walking them in turn stalls the pass.
static const uint kDFGridLargeObjectCells = 64u;

// Set on every object over kDFGridLargeObjectCells so the per-lane binning skips it, which drops one the full large list could not take.
static const uint kDFGridLargeObject = 2u;

// Mirror of Lumina::FDFObject (112 B). One object, already inverted so a trace never touches its transform.
struct FDFObject
{
    FTransform3x4 WorldToLocal;
    float4        Sphere;
    float3        VolumeMin;
    float         MaxDistance;
    float3        VolumeSize;
    float         MinScale;
    FTexture3D    Texture;
    uint          Flags;
    float         VoxelSize;
    uint          _Pad0;
};

// Mirror of Lumina::FDFObjectGrid. A square grid spanned by Right and Up, each object binned over its sphere grown by SpherePad.
struct FDFObjectGrid
{
    GPUSpan<FDFObject> Objects;
    // One past the cells, and after binning each holds the cell's first item while the extra slot holds the total.
    GPUSpan<uint>      CellCounts;
    GPUSpan<uint>      CellItems;
    GPUSpan<uint>      Counters;
    float3             Right;
    float              CellSize;
    float3             Up;
    float              MinRadius;
    float2             Origin;
    uint               Dimension;
    float              SpherePad;

    // The cell under a world point, negative or past Dimension when the point is off the grid.
    int2 CellAt(float3 P)
    {
        return int2(floor((float2(dot(P, Right), dot(P, Up)) - Origin) / CellSize));
    }

    // Unclamped first cell in xy and last in zw that a sphere grown by SpherePad covers.
    float4 CellBounds(float4 Sphere)
    {
        const float2 XY     = float2(dot(Sphere.xyz, Right), dot(Sphere.xyz, Up));
        const float  Radius = Sphere.w + SpherePad;
        return float4(floor((XY - Radius - Origin) / CellSize), floor((XY + Radius - Origin) / CellSize));
    }

    // CellBounds clamped after the conversion, so no float it mishandles can widen a loop past the grid.
    int4 CellRange(float4 Sphere)
    {
        const float4 Bounds   = CellBounds(Sphere);
        const int    LastCell = int(Dimension) - 1;
        const int2   First = clamp(int2(max(Bounds.xy, 0.0)), int2(0, 0), int2(LastCell, LastCell));
        const int2   Last  = clamp(int2(min(Bounds.zw, float2(LastCell, LastCell))), int2(0, 0), int2(LastCell, LastCell));
        return int4(First, Last);
    }
};

float SampleDFObject(FDFObject Object, float3 LocalPosition)
{
    const float3 UVW = (LocalPosition - Object.VolumeMin) / max(Object.VolumeSize, float3(1e-6));
    const float  Encoded = Object.Texture
        .SampleLevel(Samplers::LinearClamp, UVW, 0.0).r;
    return (Object.Flags & kDistanceFieldTwoSided) != 0u
        ? Encoded * Object.MaxDistance
        : (Encoded * 2.0 - 1.0) * Object.MaxDistance;
}

float3 DFObjectLocalPoint(FDFObject Object, float3 P)
{
    return float3(dot(Object.WorldToLocal.Row0, float4(P, 1.0)), dot(Object.WorldToLocal.Row1, float4(P, 1.0)), dot(Object.WorldToLocal.Row2, float4(P, 1.0)));
}

// Distance from P to the caster's surface in world units, out to the box around its volume where the bake has no samples.
float CasterDistance(FDFObject Object, float3 P)
{
    const float3 Local   = DFObjectLocalPoint(Object, P);
    const float3 Clamped = clamp(Local, Object.VolumeMin, Object.VolumeMin + Object.VolumeSize);
    const float  Raw     = SampleDFObject(Object, Clamped);

    // The bake caps how far it records, so a capped sample says only that the surface is at least that far, never that it is near.
    if (Raw >= Object.MaxDistance * 0.98)
    {
        return 1.0e6;
    }

    float Inside = Raw;
    if ((Object.Flags & kDistanceFieldTwoSided) != 0u)
    {
        Inside -= Object.VoxelSize * 0.5;
    }

    // A row of the inverse is one local axis over its world scale, so the gap to the box is measured in world units on every axis.
    const float3 AxisScale = 1.0 / max(float3(length(Object.WorldToLocal.Row0.xyz), length(Object.WorldToLocal.Row1.xyz), length(Object.WorldToLocal.Row2.xyz)), 1e-6);

    // A scaled plane at local distance d lies d / |n / scale| away in the world, where the smallest scale alone darkens a flattened caster's whole box.
    float InsideScale = Object.MinScale;
    // Inside, the local gradient often runs along a stretched axis and would sink the depth far below the surface, so the smallest scale stays.
    if (Inside > 0.0 && max(AxisScale.x, max(AxisScale.y, AxisScale.z)) > Object.MinScale * 1.01)
    {
        // Centered a voxel inside the volume, since past the outermost texel centers the clamped sampler repeats the border and flattens that axis of the gradient.
        const float  Half     = Object.VoxelSize * 0.5;
        const float3 Center   = clamp(Clamped, Object.VolumeMin + Object.VoxelSize, Object.VolumeMin + Object.VolumeSize - Object.VoxelSize);
        const float3 Gradient = float3(SampleDFObject(Object, Center + float3(Half, 0.0, 0.0)) - SampleDFObject(Object, Center - float3(Half, 0.0, 0.0)),
                                       SampleDFObject(Object, Center + float3(0.0, Half, 0.0)) - SampleDFObject(Object, Center - float3(0.0, Half, 0.0)),
                                       SampleDFObject(Object, Center + float3(0.0, 0.0, Half)) - SampleDFObject(Object, Center - float3(0.0, 0.0, Half)));
        if (dot(Gradient, Gradient) > 1e-12)
        {
            InsideScale = 1.0 / length(normalize(Gradient) / AxisScale);
        }
    }
    return Inside * InsideScale + length((Local - Clamped) * AxisScale);
}
