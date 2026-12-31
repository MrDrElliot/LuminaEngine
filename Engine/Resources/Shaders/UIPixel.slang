#include "Includes/UIDrawArgs.slang"
#include "Includes/Tonemap.slang"

static const float kTurn = 6.28318530718;

float2 Erf(float2 X)
{
    const float2 A = abs(X);
    float2 R = 1.0 + (0.278393 + (0.230389 + 0.078108 * (A * A)) * A) * A;
    R *= R;
    return sign(X) * (1.0 - 1.0 / (R * R));
}

// How much of a blurred rounded box covers a point, exact across and sampled down.
float BlurredBox(float2 FromCenter, float2 HalfSize, float4 Radii, float Sigma)
{
    const float Low   = clamp(FromCenter.y - HalfSize.y, -3.0 * Sigma, 3.0 * Sigma);
    const float High  = clamp(FromCenter.y + HalfSize.y, -3.0 * Sigma, 3.0 * Sigma);
    const uint  Steps = 8u;
    const float Step  = (High - Low) / float(Steps);
    float Sum = 0.0;
    for (uint I = 0u; I < Steps; ++I)
    {
        const float  Away  = Low + (float(I) + 0.5) * Step;
        const float  Y     = FromCenter.y - Away;
        const float2 Sides = Y < 0.0 ? Radii.xy : Radii.wz;
        const float2 Past  = max(Sides - (HalfSize.y - abs(Y)), float2(0.0));
        const float2 Reach = HalfSize.x - Sides + sqrt(max(Sides * Sides - Past * Past, float2(0.0)));
        const float2 Across = 0.5 + 0.5 * Erf((FromCenter.x + float2(Reach.x, -Reach.y)) * (0.70710678 / Sigma));
        Sum += (Across.x - Across.y) * exp(-0.5 * Away * Away / (Sigma * Sigma));
    }
    return saturate(Sum * Step * 0.39894228 / Sigma);
}

float ShadowCoverage(FUIDrawArgs* Args, uint Extra, float2 Local, float2 Dx, float2 Dy)
{
    const float4 Shape      = *Args.Extras.At(Extra);
    const float4 Radii      = *Args.Extras.At(Extra + 1u);
    const float4 Look       = *Args.Extras.At(Extra + 2u);
    const float4 Element    = *Args.Extras.At(Extra + 3u);
    const float4 ElementRadii = *Args.Extras.At(Extra + 4u);
    const float2 Half       = Shape.zw * 0.5;
    const float2 FromCenter = Local - Shape.xy - Half;
    const float Shadow = Look.x > 0.1 ? BlurredBox(FromCenter, max(Half, float2(0.0)), Radii, Look.x)
        : UICoverage(UIRoundedBox(FromCenter, Half, Radii), Dx, Dy);
    const float2 ElementHalf = Element.zw * 0.5;
    const float Inside = UICoverage(UIRoundedBox(Local - Element.xy - ElementHalf, ElementHalf, ElementRadii), Dx, Dy);
    return Look.y > 0.5 ? (1.0 - Shadow) * Inside : Shadow * (1.0 - Inside);
}

float4 StopColor(float4 Pair, bool bSecond) { return UIUnpackColor(asuint(bSecond ? Pair.z : Pair.x)); }

float4 GradientColor(FUIDrawArgs* Args, uint Kind, uint Extra, float2 Local)
{
    const float4 Shape = *Args.Extras.At(Extra);
    const float4 Stops = *Args.Extras.At(Extra + 1u);
    const float2 From  = Local - Shape.xy;
    float T;
    if (Kind == kUILinear)
    {
        T = dot(From, Shape.zw);
    }
    else if (Kind == kUIRadial)
    {
        T = length(From * Shape.zw);
    }
    else
    {
        const float2 Up = Shape.zw;
        T = atan2(dot(From, float2(-Up.y, Up.x)), dot(From, Up)) / kTurn;
        T += T < 0.0 ? 1.0 : 0.0;
    }
    if (Stops.y > 0.5)
    {
        const float Length = max(Stops.w - Stops.z, 1e-6);
        T = Stops.z + frac((T - Stops.z) / Length) * Length;
    }
    const uint Count = uint(Stops.x);
    float4 Pair = *Args.Extras.At(Extra + 2u);
    float4 Last = StopColor(Pair, false);
    float  LastAt = Pair.y;
    for (uint I = 1u; I < Count; ++I)
    {
        if ((I & 1u) == 0u)
        {
            Pair = *Args.Extras.At(Extra + 2u + I / 2u);
        }
        const float  At    = (I & 1u) != 0u ? Pair.w : Pair.y;
        const float4 Color = StopColor(Pair, (I & 1u) != 0u);
        if (T <= At)
        {
            return lerp(Last, Color, saturate((T - LastAt) / max(At - LastAt, 1e-6)));
        }
        Last = Color;
        LastAt = At;
    }
    return Last;
}

float4 BorderColor(FUIDrawArgs* Args, FUIQuad Quad, uint Extra, float2 Local, float4 Radii, float2 Dx, float2 Dy)
{
    const float4 Edges    = *Args.Extras.At(Extra);
    const float4 Colors   = *Args.Extras.At(Extra + 1u);
    // Each point belongs to the edge it is relatively closest to, which splits corners on their diagonal.
    const float4 Reach    = float4(Local.y, Quad.Size.x - Local.x, Quad.Size.y - Local.y, Local.x);
    const float4 Relative = select(Edges > 0.0, Reach / max(Edges, float4(1e-4)), float4(1e6));
    const float  Least    = min(min(Relative.x, Relative.y), min(Relative.z, Relative.w));
    const float  Color    = Relative.x == Least ? Colors.x : Relative.y == Least ? Colors.y : Relative.z == Least ? Colors.z : Colors.w;

    const float2 Low    = float2(Edges.w, Edges.x);
    const float2 High   = Quad.Size - float2(Edges.y, Edges.z);
    const float2 Half   = (High - Low) * 0.5;
    const float2 From   = Local - (High + Low) * 0.5;
    const float2 Away   = float2(From.x < 0.0 ? -1.0 : 1.0, From.y < 0.0 ? -1.0 : 1.0);
    const float2 Edge   = float2(From.x < 0.0 ? Edges.w : Edges.y, From.y < 0.0 ? Edges.x : Edges.z);
    const float2 Radius = max(UICorner(From, Radii) - Edge, float2(0.0));
    const float2 Past   = abs(From) - Half + Radius;
    FUIDistance Inner;
    if (all(Radius > 0.0) && all(Past > 0.0))
    {
        const float2 Scaled = Past / Radius;
        const float2 Steep  = Scaled / Radius;
        const float  Length = length(Scaled);
        Inner.Value = (Length - 1.0) * Length / max(length(Steep), 1e-5);
        Inner.Slope = Away * normalize(Steep);
    }
    else
    {
        const float2 Outside = abs(From) - Half;
        Inner.Value = max(Outside.x, Outside.y);
        Inner.Slope = Outside.x > Outside.y ? float2(Away.x, 0.0) : float2(0.0, Away.y);
    }
    return lerp(UIUnpackColor(asuint(Color)), UIUnpackColor(Quad.Color), UICoverage(Inner, Dx, Dy));
}

float4 ImageColor(FUIDrawArgs* Args, FUIQuad Quad, float2 Local)
{
    if (!Args.Pictures.Contains(Quad.Source >> 4))
    {
        return float4(0.0);
    }
    const FUIPicture Picture = *Args.Pictures.At(Quad.Source >> 4);
    const bool   bRepeats = any(abs(Quad.UVSize) > 1.0);
    const float2 Across   = bRepeats ? Local / Quad.Size : saturate(Local / Quad.Size);
    const float2 UV       = Quad.UV + Quad.UVSize * Across;
    const FSampler Sampler = bRepeats ? Samplers::LinearWrap : Samplers::LinearClamp;
    float4 Color = FTexture2D(Picture.Texture).Sample(Sampler, UV);
    if ((Picture.Flags & kUISRGB) != 0u)
    {
        Color.rgb = EncodeSRGB(Color.rgb);
    }
    Color.rgb *= (Picture.Flags & kUIStraightAlpha) != 0u ? Color.a : 1.0;
    return Color * UIUnpackColor(Quad.Color);
}

float4 GlyphColor(FUIDrawArgs* Args, FUIQuad Quad, float2 Local)
{
    if (!Args.Pages.Contains(Quad.Source >> 4))
    {
        return float4(0.0);
    }
    const float2 UV = Quad.UV + Quad.UVSize * saturate(Local / Quad.Size);
    return UIUnpackColor(Quad.Color) * FTexture2D(*Args.Pages.At(Quad.Source >> 4)).Sample(Samplers::LinearClamp, UV).r;
}

[shader("fragment")]
float4 FragmentMain(FUIVertex Input) : SV_Target0
{
    FUIDrawArgs*  Args  = UIArgs();
    const FUIQuad Quad  = *Args.Quads.At(Input.Quad);
    const uint    Kind  = Quad.Source & 0xFu;
    const float2  Local = Input.Local;
    const float2  Dx    = ddx(Local);
    const float2  Dy    = ddy(Local);
    const uint    Extra = Quad.Extra;
    const float4  Radii = float4(float(Quad.Radius.x & 0xFFFFu), float(Quad.Radius.x >> 16), float(Quad.Radius.y & 0xFFFFu), float(Quad.Radius.y >> 16)) * 0.5;
    const float2  Half  = Quad.Size * 0.5;

    float Coverage = UIClipCoverage(Args.Clips, Args.Masks, Quad.Place >> 16, (Input.Position.xy + Args.PixelOrigin) * Args.PagePerPixel);
    Coverage *= UICoverage(UIRoundedBox(Local - Half, Half, Radii), Dx, Dy);

    float4 Color;
    switch (Kind)
    {
    case kUIGlyph:  Color = GlyphColor(Args, Quad, Local); break;
    case kUIImage:  Color = ImageColor(Args, Quad, Local); break;
    case kUIBorder: Color = BorderColor(Args, Quad, Extra, Local, Radii, Dx, Dy); break;
    case kUIShadow: Color = UIUnpackColor(Quad.Color) * ShadowCoverage(Args, Extra, Local, Dx, Dy); break;
    case kUILinear:
    case kUIRadial:
    case kUIConic:  Color = UIUnpackColor(Quad.Color) * GradientColor(Args, Kind, Extra, Local); break;
    default:        Color = UIUnpackColor(Quad.Color); break;
    }
    return Color * Coverage;
}
