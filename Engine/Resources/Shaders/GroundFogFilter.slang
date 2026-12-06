#include "Includes/SceneGlobals.slang"
#include "Includes/GlobalRHI.slang"

// Averages each ground fog texel with the neighbors marched against a like depth, the three by three block the march's jitter is spread to cancel over.

struct FPushConstants
{
    FTexture2D   Source;         // rgb in-scatter, a transmittance
    FTexture2D   SourceDepth;    // raw depth each texel marched against
    FRWTexture2D Output;
    uint         Width;

    uint Height;
    uint _Pad0;
    uint _Pad1;
    uint _Pad2;
};
FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

// Relative depth difference at which a neighbor counts for half, so fog in front of a trunk never bleeds over the ground behind it.
static const float kDepthTolerance = 0.03;

// Far enough that sky texels only ever match one another.
static const float kSkyDepth = 1.0e9;

float LinearOrSky(float Raw)
{
    return Raw > 0.0 ? LinearizeSceneDepth(Raw) : kSkyDepth;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ComputeMain(uint3 DTid : SV_DispatchThreadID)
{
    const int2 Size = int2(Pass().Width, Pass().Height);
    const int2 P    = int2(DTid.xy);
    if (any(P >= Size))
    {
        return;
    }

    const float Center = LinearOrSky(Pass().SourceDepth.Load(int3(P, 0)).r);

    float4 Sum       = float4(0.0, 0.0, 0.0, 0.0);
    float  WeightSum = 0.0;
    for (int Y = -1; Y <= 1; ++Y)
    {
        for (int X = -1; X <= 1; ++X)
        {
            const int2  Texel  = clamp(P + int2(X, Y), int2(0, 0), Size - 1);
            const float Depth  = LinearOrSky(Pass().SourceDepth.Load(int3(Texel, 0)).r);
            const float Weight = 1.0 / (1.0 + abs(Depth - Center) / (Center * kDepthTolerance));
            Sum       += Pass().Source.Load(int3(Texel, 0)) * Weight;
            WeightSum += Weight;
        }
    }

    Pass().Output[P] = Sum / WeightSum;
}
