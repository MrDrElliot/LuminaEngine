#pragma once
#include "GlobalRHI.slang"

// Matches EUIQuad in UIPaint.h.
static const uint kUIFill   = 0u;
static const uint kUIGlyph  = 1u;
static const uint kUIImage  = 2u;
static const uint kUIBorder = 3u;
static const uint kUIShadow = 4u;
static const uint kUILinear = 5u;
static const uint kUIRadial = 6u;
static const uint kUIConic  = 7u;

static const uint kUIStraightAlpha = 1u;
static const uint kUISRGB          = 2u;

// Matches FUIQuad in UIPaint.h.
struct FUIQuad
{
    float2 Position;
    float2 Size;
    float2 UV;
    float2 UVSize;
    uint2  Radius;
    uint   Color;
    uint   Source;
    uint   Extra;
    uint   Place;
    uint2  _Pad;
};

// The next three match UIDrawList.h.
struct FUITransform
{
    float4 Rows[3];
};

struct FUIClip
{
    float4 Rect;
    uint   FirstMask;
    uint   NumMasks;
    uint2  _Pad;
};

struct FUIClipMask
{
    float2       Center;
    float2       HalfSize;
    float4       Radius;
    FUITransform Inverse;
};

// Matches FPictureGPU in UIRenderer.cpp.
struct FUIPicture
{
    uint Texture;
    uint Flags;
};

// How far a point is outside of a shape, and the direction in which that grows fastest.
struct FUIDistance
{
    float  Value;
    float2 Slope;
};

float4 UIUnpackColor(uint Packed)
{
    return float4(float(Packed & 0xFFu), float((Packed >> 8) & 0xFFu), float((Packed >> 16) & 0xFFu), float(Packed >> 24)) / 255.0;
}

// Radii run clockwise from the top left.
float UICorner(float2 FromCenter, float4 Radii)
{
    const float2 Side = FromCenter.x < 0.0 ? Radii.xw : Radii.yz;
    return FromCenter.y < 0.0 ? Side.x : Side.y;
}

FUIDistance UIRoundedBox(float2 FromCenter, float2 HalfSize, float4 Radii)
{
    const float  Radius = UICorner(FromCenter, Radii);
    const float2 Away   = float2(FromCenter.x < 0.0 ? -1.0 : 1.0, FromCenter.y < 0.0 ? -1.0 : 1.0);
    const float2 Past   = abs(FromCenter) - HalfSize + Radius;
    FUIDistance Out;
    if (Radius > 0.0 && Past.x > 0.0 && Past.y > 0.0)
    {
        const float Length = length(Past);
        Out.Value = Length - Radius;
        Out.Slope = Away * Past / Length;
        return Out;
    }
    Out.Value = max(Past.x, Past.y) - Radius;
    Out.Slope = Past.x > Past.y ? float2(Away.x, 0.0) : float2(0.0, Away.y);
    return Out;
}

// The change of the position over a pixel tells how wide the edge is on screen.
float UICoverage(FUIDistance Distance, float2 Dx, float2 Dy)
{
    const float Width = length(float2(dot(Distance.Slope, Dx), dot(Distance.Slope, Dy)));
    return saturate(0.5 - Distance.Value / max(Width, 1e-5));
}

float UIClipCoverage(GPUSpan<FUIClip> Clips, GPUSpan<FUIClipMask> Masks, uint Index, float2 Page)
{
    const FUIClip Clip = *Clips.At(Index);
    float Coverage = all(Page >= Clip.Rect.xy) && all(Page <= Clip.Rect.zw) ? 1.0 : 0.0;
    for (uint I = 0u; I < Clip.NumMasks; ++I)
    {
        const FUIClipMask Mask = *Masks.At(Clip.FirstMask + I);
        const float3 Point = float3(Page, 1.0);
        const float2 Local = float2(dot(Mask.Inverse.Rows[0].xyz, Point), dot(Mask.Inverse.Rows[1].xyz, Point)) / dot(Mask.Inverse.Rows[2].xyz, Point);
        Coverage *= UICoverage(UIRoundedBox(Local - Mask.Center, Mask.HalfSize, Mask.Radius), ddx(Local), ddy(Local));
    }
    return Coverage;
}
