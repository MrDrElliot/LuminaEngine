#include "Includes/UICommon.slang"

// Matches EPass in UIRenderer.cpp.
static const uint kPassColor  = 0u;
static const uint kPassBlur   = 1u;
static const uint kPassShadow = 2u;

// Matches FLayerArgs in UIRenderer.cpp. All colors are premultiplied.
struct FUILayerArgs
{
    float4     Rows[3];
    float4     Tint;
    // The part of the blurred texture that holds anything, as its lowest and highest UV.
    float4     BlurBounds;
    float2     BlurScale;
    // One texel along the direction of the blur.
    float2     BlurStep;
    float2     BlurOffset;
    float2     SourceScale;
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
    return Args.Blurred.SampleLevel(Samplers::LinearClamp, clamp(UV, Args.BlurBounds.xy, Args.BlurBounds.zw), 0.0);
}

// Two texels per sample, weighed by where between them it lands.
float4 Blur(FUILayerArgs* Args, float2 UV)
{
    const float  Falloff = -0.5 / (Args.Sigma * Args.Sigma);
    const uint   Reach   = uint(ceil(Args.Sigma * 3.0));
    const float2 At      = UV * Args.BlurScale;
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
    float Strength = Args.Opacity;
    if (Args.Clip != 0xFFFFFFFFu)
    {
        Strength *= UIClipCoverage(Args.Clips, Args.Masks, Args.Clip, Input.Position.xy * Args.PagePerPixel);
    }
    if (Args.Mask.IsValid())
    {
        Strength *= Args.Mask.SampleLevel(Samplers::LinearClamp, Input.UV, 0.0).a;
    }
    if (Args.Kind == kPassBlur)
    {
        return Blur(Args, Input.UV) * Strength;
    }
    float4 Color = Args.Source.SampleLevel(Samplers::LinearClamp, Input.UV * Args.SourceScale, 0.0);
    if (Args.Kind == kPassShadow)
    {
        return (Color + Args.Tint * Blur(Args, Input.UV - Args.BlurOffset).a * (1.0 - Color.a)) * Strength;
    }
    const float4 Straight = float4(Color.a > 1e-5 ? Color.rgb / Color.a : float3(0.0), 1.0);
    const float3 Changed  = float3(dot(Args.Rows[0], Straight), dot(Args.Rows[1], Straight), dot(Args.Rows[2], Straight));
    return float4(saturate(Changed) * Color.a, Color.a) * Strength;
}
