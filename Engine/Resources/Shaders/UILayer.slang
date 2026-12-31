#include "Includes/UICommon.slang"

// Matches EPass in UIRenderer.cpp.
static const uint kPassColor  = 0u;
static const uint kPassBlur   = 1u;
static const uint kPassShadow = 2u;
static const uint kPassCopy   = 3u;

// Matches FLayerArgs in UIRenderer.cpp. All colors are premultiplied.
struct FUILayerArgs
{
    float4     Rows[3];
    float4     Tint;
    // What turns a pixel of the target into a UV of each texture, as scale and offset.
    float4     SourceUV;
    float4     BlurredUV;
    float4     MaskUV;
    // The part of a texture that holds anything, as its lowest and highest UV.
    float4     SourceBounds;
    float4     BlurredBounds;
    // How much of the target one pixel of the layer covers, and where the layer starts on it.
    float2     PixelScale;
    float2     PixelOrigin;
    // One texel along the direction of the blur.
    float2     BlurStep;
    // In pixels of the target.
    float2     BlurOffset;
    float2     PagePerPixel;
    float      Sigma;
    float      Opacity;
    uint       Kind;
    FTexture2D Source;
    FTexture2D Blurred;
    FTexture2D Mask;
    uint       Clip;
    uint       _Pad0;
    uint2      _Pad1;
    GPUSpan<FUIClip>     Clips;
    GPUSpan<FUIClipMask> Masks;
};

struct FPixelInput
{
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
};

float4 BlurredTexel(FUILayerArgs* Args, float2 UV)
{
    return Args.Blurred.SampleLevel(Samplers::LinearClamp, clamp(UV, Args.BlurredBounds.xy, Args.BlurredBounds.zw), 0.0);
}

// Two texels per sample, weighed by where between them it lands.
float4 Blur(FUILayerArgs* Args, float2 Pixel)
{
    const float  Falloff = -0.5 / (Args.Sigma * Args.Sigma);
    const uint   Reach   = uint(ceil(Args.Sigma * 3.0));
    const float2 At      = Pixel * Args.BlurredUV.xy + Args.BlurredUV.zw;
    float4 Sum    = BlurredTexel(Args, At);
    float  Weight = 1.0;
    for (uint I = 1u; I <= Reach; I += 2u)
    {
        const float  Near  = exp(float(I * I) * Falloff);
        const float  Far   = exp(float((I + 1u) * (I + 1u)) * Falloff);
        const float  Both  = Near + Far;
        const float2 Step  = Args.BlurStep * (float(I) + Far / Both);
        Sum    += (BlurredTexel(Args, At + Step) + BlurredTexel(Args, At - Step)) * Both;
        Weight += 2.0 * Both;
    }
    return Sum / Weight;
}

[shader("fragment")]
float4 FragmentMain(FPixelInput Input) : SV_Target0
{
    FUILayerArgs* Args = GetArgs<FUILayerArgs>();
    const float2 Pixel = Input.Position.xy * Args.PixelScale + Args.PixelOrigin;
    float Strength = Args.Opacity;
    if (Args.Clip != 0xFFFFFFFFu)
    {
        Strength *= UIClipCoverage(Args.Clips, Args.Masks, Args.Clip, Pixel * Args.PagePerPixel);
    }
    if (Args.Mask.IsValid())
    {
        Strength *= Args.Mask.SampleLevel(Samplers::LinearClamp, Pixel * Args.MaskUV.xy + Args.MaskUV.zw, 0.0).a;
    }
    if (Args.Kind == kPassBlur)
    {
        return Blur(Args, Pixel) * Strength;
    }
    const float2 SourceAt = clamp(Pixel * Args.SourceUV.xy + Args.SourceUV.zw, Args.SourceBounds.xy, Args.SourceBounds.zw);
    float4 Color = Args.Source.SampleLevel(Samplers::LinearClamp, SourceAt, 0.0);
    if (Args.Kind == kPassCopy)
    {
        return Color * Strength;
    }
    if (Args.Kind == kPassShadow)
    {
        return (Color + Args.Tint * Blur(Args, Pixel - Args.BlurOffset).a * (1.0 - Color.a)) * Strength;
    }
    const float4 Straight = float4(Color.a > 1e-5 ? Color.rgb / Color.a : float3(0.0), 1.0);
    const float3 Changed  = float3(dot(Args.Rows[0], Straight), dot(Args.Rows[1], Straight), dot(Args.Rows[2], Straight));
    return float4(saturate(Changed) * Color.a, Color.a) * Strength;
}
