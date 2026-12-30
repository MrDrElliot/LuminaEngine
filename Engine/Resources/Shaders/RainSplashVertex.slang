#include "Includes/Weather.slang"
#include "Includes/RainCommon.slang"

static const float3 kGravity = float3(0.0, -9.8, 0.0);
static const float  kSplashMistOpacity = 0.03;

// A drop landing on hard ground throws a crown of droplets and a puff of spray, on standing water it mostly rings.
[shader("vertex")]
FRainVertexOutput VertexMain(uint VertexIndex : SV_VulkanVertexID, uint InstanceIndex : SV_VulkanInstanceID)
{
    uint Element;
    const FRainSplash Splash = SplashOfQuad(InstanceIndex, Element);
    const FWeatherData W     = GetWeather();
    const float3 Position    = WorldToRender(Splash.WorldPosition);
    const float  Age         = W.Surface2.z - Splash.SpawnTime;
    const float  T       = saturate(Age / kSplashLifetime);
    const float  Puddle  = saturate(UnpackHalf(Splash.PackedLightB >> 16u));
    const float3 Normal  = UnpackNormal(Splash.PackedNormal);
    const float2 LightRG = UnpackHalf2(Splash.PackedLightRG);
    const float3 Color   = float3(LightRG, UnpackHalf(Splash.PackedLightB & 0xFFFFu)) * RainWaterTint(W, Splash.Seed) * W.RainLook.y + W.RainEmissive.rgb;
    // Faded out right at the lens, where a centimeter ring would fill the screen, and past where a crown is resolvable.
    const float  Distance = length(Position - GetCameraPosition());
    const float  Opacity  = W.RainLook.z * saturate((Distance - 0.5) / 1.5);
    const float  DropletOpacity = Opacity * 0.3 * saturate((kSplashDropletReach - Distance) / 6.0);

    uint Seed = Splash.Seed;
    const float Size    = W.Surface2.w * (0.6 + 0.8 * WeatherRandom(Seed));
    const float2 Corner = kRainQuadCorners[VertexIndex];

    const float3 Tangent   = normalize(abs(Normal.y) < 0.99 ? cross(Normal, float3(0.0, 1.0, 0.0)) : float3(1.0, 0.0, 0.0));
    const float3 Bitangent = cross(Normal, Tangent);

    if (Element < 2u)
    {
        // Standing water carries a wider ring and a second one chasing it, hard ground only a faint wet mark.
        const bool  bSecond = Element == 1u;
        const float Delay   = bSecond ? kSplashSecondRingDelay : 0.0;
        const float RingT   = saturate((Age / kSplashLifetime - Delay) / (1.0 - Delay));
        const float Reach   = lerp(0.05, 0.11, Puddle) * (bSecond ? 1.35 : 1.0);
        const float Strength = bSecond ? Puddle * 0.6 : lerp(0.35, 0.6, Puddle);
        const float Radius = Size * (0.01 + Reach * sqrt(RingT));
        return ExpandQuad(Position + Normal * 0.004, Tangent * Radius, Bitangent * Radius, Corner, Color,
                          Opacity * Strength * (1.0 - RingT) * (1.0 - RingT), kRainKindRing);
    }

    if (Element == 2u)
    {
        const float MistT   = Age / kSplashMistLifetime;
        const float Heavy   = W.RainDrops.x * W.RainDrops.x;
        const float Amount  = W.RainOptics.w * Heavy * (1.0 - Puddle * 0.7) * saturate((kSplashMistReach - Distance) / 6.0);
        const float  Radius = Size * (0.04 + 0.1 * sqrt(MistT));
        const float3 Drift  = float3(W.Motion.x, 0.0, W.Motion.y) * (0.15 * Age) + Normal * (Radius * 0.5);
        const float  Fade   = smoothstep(0.0, 0.15, MistT) * (1.0 - MistT) * (1.0 - MistT);
        return ExpandQuad(Position + Drift, GetCameraRight() * Radius, GetCameraUp() * Radius, Corner, Color,
                          Opacity * Amount * kSplashMistOpacity * Fade, kRainKindMist);
    }

    for (uint Skip = kSplashFirstDroplet; Skip < Element; ++Skip)
    {
        WeatherRandom(Seed);
        WeatherRandom(Seed);
        WeatherRandom(Seed);
    }
    const float Angle  = WeatherRandom(Seed) * TWO_PI;
    // Water swallows most of the impact, so a puddle throws lower droplets than stone.
    const float Lift   = lerp(1.0, 0.6, Puddle);
    const float Up     = (1.1 + 1.1 * WeatherRandom(Seed)) * sqrt(Size) * Lift;
    const float Spread = (0.4 + 0.8 * WeatherRandom(Seed)) * sqrt(Size);

    const float3 Launch   = Normal * Up + (Tangent * cos(Angle) + Bitangent * sin(Angle)) * Spread;
    const float3 Head     = Position + Launch * Age + 0.5 * kGravity * Age * Age;
    const float3 Velocity = Launch + kGravity * Age;
    const float3 Tail     = Head - Velocity * 0.02;

    return ExpandStreak(Head, Tail, 0.0012 * Size, Corner, Color, DropletOpacity * (1.0 - T));
}
