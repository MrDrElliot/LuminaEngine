#include "Includes/SceneGlobals.slang"
#include "Includes/GlobalRHI.slang"
#include "Includes/GBuffer.slang"
#include "Includes/ShadowSampling.slang"

// Short screen-space march toward the sun, folded into the sun mask so props stop floating where a shadow texel is coarser than the gap.

// Mirror of Lumina::FSunContactShadowArgs.
struct FPushConstants
{
    uint2          ScreenSize;
    FTexture2D     Depth;
    FTexture2D     GBufferB;
    float3         ToSun;
    float          Length;
    FTexture2DUInt SlotImage;  // slot + 1 per pixel from the classify count, 0 where nothing deferred shades it
    FTexture2D     FarMask;    // what the far trace left, invalid when it did not run
    FRWTexture2D   Output;
    uint           Steps;
    uint           _Pad0;
    uint           _Pad1;
    uint           _Pad2;
    uint           _Pad3;
};
FPushConstants* Pass() { return GetPassArgs<FPushConstants>(); }

// Pixels the march always covers, so a receiver too far for the light's own reach still picks up the detail its shadow texels miss.
static const float kContactMinReachPixels = 8.0;

// The receiver's true plane from the nearer neighbor on each axis, which is the one less likely to lie across an edge.
float3 PlaneNormal(int2 Pixel, float Raw, float3 ViewP, float2 Size)
{
    const int2   Last = int2(Size) - 1;
    const float2 H    = float2(Pass().Depth.Load(int3(max(Pixel.x - 1, 0), Pixel.y, 0)).r, Pass().Depth.Load(int3(min(Pixel.x + 1, Last.x), Pixel.y, 0)).r);
    const float2 V    = float2(Pass().Depth.Load(int3(Pixel.x, max(Pixel.y - 1, 0), 0)).r, Pass().Depth.Load(int3(Pixel.x, min(Pixel.y + 1, Last.y), 0)).r);

    // A clamped tap at the screen edge is the pixel itself, so that side never wins.
    const int HSign = Pixel.x >= Last.x || (Pixel.x > 0 && abs(H.x - Raw) < abs(H.y - Raw)) ? -1 : 1;
    const int VSign = Pixel.y >= Last.y || (Pixel.y > 0 && abs(V.x - Raw) < abs(V.y - Raw)) ? -1 : 1;

    const float4x4 InvProj = GetInverseCameraProjection();
    const float3 ViewH = ReconstructViewPos((float2(Pixel + int2(HSign, 0)) + 0.5) / Size, HSign < 0 ? H.x : H.y, InvProj);
    const float3 ViewV = ReconstructViewPos((float2(Pixel + int2(0, VSign)) + 0.5) / Size, VSign < 0 ? V.x : V.y, InvProj);
    return normalize(cross(float(VSign) * (ViewV - ViewP), float(HSign) * (ViewH - ViewP)));
}

float2 TraceContact(int2 Pixel, float Raw, float3 ViewP)
{
    const float2 Size  = float2(Pass().ScreenSize);
    const float3 ViewL = NormalWorldToView(Pass().ToSun);

    // Custom depth geometry leaves no GBuffer, so only deferred pixels carry the opt-out bit and a shading normal.
    float ShadingNdotL = 1.0;
    if (Pass().SlotImage.Load(Pixel) != 0u)
    {
        const float4 B = Pass().GBufferB.Load(int3(Pixel, 0));
        ShadingNdotL   = dot(NormalWorldToView(OctDecode01(B.rg)), ViewL);
        if (B.a >= 0.5 || ShadingNdotL <= 0.0)
        {
            return float2(1.0);
        }
    }

    // The march tests against the true surface, and light skimming it finds that surface's own bumps whatever the shading normal says.
    const float3 PlaneN = PlaneNormal(Pixel, Raw, ViewP, Size);
    const float  Weight = ContactGrazingWeight(abs(dot(PlaneN, ViewL))) * ContactGrazingWeight(ShadingNdotL);
    if (Weight <= 0.0)
    {
        return float2(1.0);
    }

    const float Reach = Pass().Length * max(1.0, kContactMinReachPixels / ContactReachPixels(Pass().Length, ViewP.z, Size.y));
    return lerp(float2(1.0), ContactShadow(ViewP, PlaneN, ViewL, OrderedContactJitter(Pixel), Reach, Pass().Steps), Weight);
}

// One trace per pixel, its unit strides folded into red at once and its jittered ones kept in green for SunContactResolve.slang to box.
[shader("compute")]
[numthreads(8, 8, 1)]
void ComputeMain(uint3 DTid : SV_DispatchThreadID)
{
    const int2 Pixel = int2(DTid.xy);
    if (any(Pixel >= int2(Pass().ScreenSize)))
    {
        return;
    }

    const float Far = Pass().FarMask.IsValid() ? Pass().FarMask.Load(int3(Pixel, 0)).r : 1.0;

    // Reversed Z clears to zero, so the sky stays lit, and a pixel the far trace already shadowed has nothing left to lose.
    float2 Contact = float2(1.0);
    const float Raw = Pass().Depth.Load(int3(Pixel, 0)).r;
    if (Raw > 0.0 && Far > 0.0)
    {
        const float3 ViewP = ReconstructViewPos((float2(Pixel) + 0.5) / float2(Pass().ScreenSize), Raw, GetInverseCameraProjection());
        Contact = TraceContact(Pixel, Raw, ViewP);
    }
    Pass().Output[Pixel] = float4(Far * Contact.x, Contact.y, 0.0, 0.0);
}
