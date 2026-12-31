#pragma once
#include "UICommon.slang"

// Matches FQuadArgs in UIRenderer.cpp.
struct FUIDrawArgs
{
    GPUSpan<FUIQuad>      Quads;
    GPUSpan<float4>       Extras;
    GPUSpan<FUITransform> Transforms;
    GPUSpan<FUIClip>      Clips;
    GPUSpan<FUIClipMask>  Masks;
    GPUSpan<FUIPicture>   Pictures;
    GPUSpan<uint>         Pages;
    float2                PageSize;
    // How much of the page one pixel of the target shows.
    float2                PagePerPixel;
    uint                  FirstQuad;
    uint                  _Pad0;
    // The pixel of the target that a layer starts at.
    float2                PixelOrigin;
};

FUIDrawArgs* UIArgs() { return GetArgs<FUIDrawArgs>(); }

struct FUIVertex
{
    float4 Position : SV_Position;
    // From the corner of the quad.
    float2 Local    : TEXCOORD0;
    nointerpolation uint Quad : TEXCOORD1;
};
