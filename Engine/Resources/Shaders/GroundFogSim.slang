#include "Includes/SceneGlobals.slang"
#include "Includes/GroundFog.slang"
#include "Includes/GlobalRHI.slang"

// The ground fog around the camera as a shallow layer of heavy gas, which runs off whatever stands in it, piles up where it is pushed and pours back into the gaps.

struct FPushConstants
{
    GPUSpan<FGroundFogSim>   Params;
    GPUSpan<FGroundFogForce> Forces;
    uint         Stage;
    FTexture2D   FlowIn;
    FTexture2D   FillIn;
    FRWTexture2D FlowOut;
    FRWTexture2D FillOut;
    FTexture2D   Obstacles;
    uint         _Pad0;
    uint         _Pad1;
};
FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

static const uint kStageFlow   = 0u;
static const uint kStageHeight = 1u;

// Share of the flow and of a swell kept per step at the very edge of the window, so nothing reflects off it.
static const float kSpongeKeep = 0.85;

// Most of a column that may cross one face in a step, which keeps the four faces together from draining more than it holds.
static const float kMaxFaceShare = 0.45;

static const int2 kFaces[4]   = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
static const int2 kCorners[4] = { int2(-1, -1), int2(1, -1), int2(-1, 1), int2(1, 1) };

static const float4 kRestFlow = float4(0.0, 0.0, 0.0, 0.0);
static const float4 kRestFill = float4(1.0, 0.0, 0.0, 1.0);

FGroundFogSim Sim() { return Pass().Params.Get(0u); }

bool InWindow(int2 Texel, uint Resolution)
{
    return all(Texel >= 0) && all(Texel < int(Resolution));
}

// Past the window the fog lies at rest, which is what an open boundary flows out into.
float4 LoadOr(FTexture2D Image, int2 Texel, uint Resolution, float4 Rest)
{
    return InWindow(Texel, Resolution) ? Image.Load(int3(Texel, 0)) : Rest;
}

float4 SampleOr(FTexture2D Image, float2 TexelCoord, uint Resolution, float4 Rest)
{
    const float2 UV = TexelCoord / float(Resolution);
    if (any(UV < 0.0) || any(UV > 1.0))
    {
        return Rest;
    }
    return Image.SampleLevel(Samplers::LinearClamp, UV, 0.0);
}

float SpongeKeep(int2 Texel, uint Resolution)
{
    const float2 UV   = (float2(Texel) + 0.5) / float(Resolution);
    const float2 Edge = min(UV, 1.0 - UV);
    return lerp(kSpongeKeep, 1.0, saturate(min(Edge.x, Edge.y) * 12.0));
}

float ObstacleOccupancyAt(FGroundFogSim S, int2 Texel, int2 Size)
{
    const float Depth = Pass().Obstacles.Load(int3(clamp(Texel, int2(0, 0), Size - 1), 0)).r;
    if (Depth >= 1.0)
    {
        return 0.0;
    }
    const float BodyBottom = Depth * S.DepthToY.x + S.DepthToY.y;
    return saturate((S.BandTop - max(BodyBottom, S.BandBottom)) / max(S.BandTop - S.BandBottom, 1.0e-3));
}

// Fraction of the fog band a body fills over a column, filtered across the four nearest obstacle texels so a limb moving under a texel does not flicker.
float ObstacleOccupancy(FGroundFogSim S, float2 WorldXZ)
{
    if (!Pass().Obstacles.IsValid())
    {
        return 0.0;
    }

    uint Width;
    uint Height;
    Pass().Obstacles.GetDimensions(Width, Height);
    const int2   Size  = int2(Width, Height);
    const float2 UV    = float2(dot(S.ObstacleU.xy, WorldXZ) + S.ObstacleU.z, dot(S.ObstacleV.xy, WorldXZ) + S.ObstacleV.z);
    const float2 Coord = UV * float2(Size) - 0.5;
    const int2   Base  = int2(floor(Coord));
    const float2 Frac  = Coord - float2(Base);

    const float O00 = ObstacleOccupancyAt(S, Base, Size);
    const float O10 = ObstacleOccupancyAt(S, Base + int2(1, 0), Size);
    const float O01 = ObstacleOccupancyAt(S, Base + int2(0, 1), Size);
    const float O11 = ObstacleOccupancyAt(S, Base + int2(1, 1), Size);
    return lerp(lerp(O00, O10, Frac.x), lerp(O01, O11, Frac.x), Frac.y);
}

// Height the fog and the bodies standing in it reach together, which the fog flows to level.
float Surface(FGroundFogSim S, int2 Texel)
{
    const float4 Fill = LoadOr(Pass().FillIn, Texel, S.Resolution, kRestFill);
    return Fill.x + Fill.y * S.Displacement;
}

// Fog cannot stand where a body is, however much of it the flow has yet to carry away.
float Standing(float4 Fill)
{
    return min(Fill.x, 1.0 - Fill.y);
}

float ForceWeight(FGroundFogForce Force, float2 Offset)
{
    const float T = saturate(length(Offset) * Force.Center.z);
    const float W = 1.0 - T * T;
    return W * W;
}

// Reads the last step's flow and columns, and writes the flow that carries this step's columns.
void StepFlow(FGroundFogSim S, int2 Texel)
{
    const float  H      = S.TexelWorld;
    const float2 World  = S.Origin + (float2(Texel) + 0.5) * H;
    const int2   Source = Texel + S.Shift;

    // Back along the flow the fog drifts with, in the texel space of the state as it was written.
    const float4 Here      = LoadOr(Pass().FlowIn, Source, S.Resolution, kRestFlow);
    const float2 FromCoord = float2(Source) + 0.5 - (Here.xy + S.Wind) * (S.Dt / H);
    const float4 Carried   = SampleOr(Pass().FlowIn, FromCoord, S.Resolution, kRestFlow);

    const float InvTwoH = 0.5 / H;
    const float2 Slope  = float2(Surface(S, Source + int2(1, 0)) - Surface(S, Source + int2(-1, 0)),
                                 Surface(S, Source + int2(0, 1)) - Surface(S, Source + int2(0, -1))) * InvTwoH;
    float2 Velocity = Carried.xy - Slope * (S.Gravity * S.Dt);

    // Vorticity confinement feeds back the curl the coarse grid smears away, which is what rolls a wake into eddies.
    if (S.Vorticity > 0.0)
    {
        const float  Curl = LoadOr(Pass().FillIn, Source, S.Resolution, kRestFill).z;
        const float  CL = abs(LoadOr(Pass().FillIn, Source + int2(-1, 0), S.Resolution, kRestFill).z);
        const float  CR = abs(LoadOr(Pass().FillIn, Source + int2(1, 0), S.Resolution, kRestFill).z);
        const float  CB = abs(LoadOr(Pass().FillIn, Source + int2(0, -1), S.Resolution, kRestFill).z);
        const float  CT = abs(LoadOr(Pass().FillIn, Source + int2(0, 1), S.Resolution, kRestFill).z);
        const float2 Gradient = float2(CR - CL, CT - CB) * InvTwoH;
        const float  Length   = length(Gradient);
        if (Length > 1.0e-5)
        {
            const float2 N = Gradient / Length;
            Velocity += float2(N.y, -N.x) * Curl * S.Vorticity * H * S.Dt;
        }
    }

    for (uint Index = 0u; Index < Pass().Forces.Count; ++Index)
    {
        const FGroundFogForce Force = Pass().Forces.Get(Index);
        const float2 Offset   = World - Force.Center.xy;
        const float  Distance = length(Offset);
        const float2 Away     = Distance > 1.0e-4 ? Offset / Distance : float2(0.0, 0.0);
        const float2 Push     = Force.Push.xy + Away * Force.Push.z + float2(-Away.y, Away.x) * Force.Push.w;
        Velocity += Push * (ForceWeight(Force, Offset) * S.Dt);
    }

    Velocity *= S.VelocityKeep * SpongeKeep(Texel, S.Resolution);
    const float Speed = length(Velocity);
    if (Speed > S.MaxSpeed)
    {
        Velocity *= S.MaxSpeed / Speed;
    }

    const float2 WispOffset = (Carried.zw + Velocity * S.Dt) * S.SwirlKeep;
    Pass().FlowOut[Texel] = float4(Velocity, WispOffset);
}

// Carries the columns along the flow this step wrote, which is already in the moved window's texel space.
void StepHeight(FGroundFogSim S, int2 Texel)
{
    const float  H      = S.TexelWorld;
    const float2 World  = S.Origin + (float2(Texel) + 0.5) * H;
    const int2   Source = Texel + S.Shift;

    const float4 Last = LoadOr(Pass().FillIn, Source, S.Resolution, kRestFill);
    const float2 Here = Pass().FlowIn.Load(int3(Texel, 0)).xy;

    // Each face passes fog from whichever side the flow comes from, so what one column loses its neighbor gains and a front stays soft.
    float2 Beside[4];
    float  Leaving = 0.0;
    float  Around  = 0.0;
    // A front is a texel wide in the columns, so the fog shown is their blur, which draws it as a slope instead of as steps.
    float  Shown   = Standing(Last) * 0.25;
    [unroll]
    for (int Face = 0; Face < 4; ++Face)
    {
        Beside[Face] = LoadOr(Pass().FlowIn, Texel + kFaces[Face], S.Resolution, kRestFlow).xy;
        const float4 Neighbor = LoadOr(Pass().FillIn, Source + kFaces[Face], S.Resolution, kRestFill);
        const float4 Corner   = LoadOr(Pass().FillIn, Source + kCorners[Face], S.Resolution, kRestFill);
        const float  Across   = clamp(dot((Here + Beside[Face]) * 0.5 + S.Wind, float2(kFaces[Face])) * (S.Dt / H), -kMaxFaceShare, kMaxFaceShare);
        Leaving += Across * (Across > 0.0 ? Last.x : Neighbor.x);
        Around  += Neighbor.x * 0.25;
        Shown   += Standing(Neighbor) * 0.125 + Standing(Corner) * 0.0625;
    }
    const float Curl = ((Beside[1].y - Beside[0].y) - (Beside[3].x - Beside[2].x)) * (0.5 / H);

    // Centered pressure lets odd and even texels drift apart, which a little spreading between neighbors holds together.
    float Column = Last.x - Leaving + (Around - Last.x) * S.Spread;

    // Occupancy belongs to the ground, not to the fog drifting over it, so it is read in place rather than advected.
    const float Occupancy = S.bIngest != 0u ? ObstacleOccupancy(S, World) : Last.y;
    const float Room      = saturate(1.0 - Occupancy * S.Displacement);
    Column += (Room - Column) * S.RefillRate;
    if (S.bSettle != 0u)
    {
        Column = min(Column, Room);
    }

    for (uint Index = 0u; Index < Pass().Forces.Count; ++Index)
    {
        const FGroundFogForce Force = Pass().Forces.Get(Index);
        Column += Force.Center.w * ForceWeight(Force, World - Force.Center.xy) * S.Dt;
    }

    Column = lerp(1.0, Column, SpongeKeep(Texel, S.Resolution));
    Pass().FillOut[Texel] = float4(clamp(Column, 0.0, kGroundFogMaxRise), Occupancy, Curl, Shown);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ComputeMain(uint3 DTid : SV_DispatchThreadID)
{
    const FGroundFogSim S = Sim();
    const int2 Texel = int2(DTid.xy);
    if (!InWindow(Texel, S.Resolution))
    {
        return;
    }

    if (Pass().Stage == kStageFlow)
    {
        StepFlow(S, Texel);
    }
    else
    {
        StepHeight(S, Texel);
    }
}
