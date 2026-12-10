#pragma once
#include "SceneGlobals.slang"

// Matches FDebugShapeInstance in DebugDrawRenderer.h (64 B). The axes carry rotation and scale, the shape's local frame is built from them.
struct FDebugShape
{
    float3 Position;
    uint   Color;
    float3 AxisX;
    float  Param0;
    float3 AxisY;
    float  Param1;
    float3 AxisZ;
    float  Thickness;
};

// Matches FDebugShapePassArgs in SceneRenderer_Overlay.cpp.
struct FDebugShapePass
{
    GPUSpan<FDebugShape> Shapes;
    float2 ViewportSize;
    uint   Shape;
    uint   Pad;
};
FDebugShapePass* Pass() { return GetPassArgs<FDebugShapePass>(); }

// Matches EDebugWireShape and EDebugSolidShape in DebugDrawRenderer.h.
static const uint kWireLine     = 0;
static const uint kWireBox      = 1;
static const uint kWireSphere   = 2;
static const uint kWireCircle   = 3;
static const uint kWireCylinder = 4;
static const uint kWireCone     = 5;
static const uint kWireCapsule  = 6;
static const uint kWireArrow    = 7;
static const uint kWirePoint    = 8;

static const uint kSolidBox      = 0;
static const uint kSolidSphere   = 1;
static const uint kSolidCylinder = 2;
static const uint kSolidCone     = 3;
static const uint kSolidCapsule  = 4;
static const uint kSolidDisc     = 5;
static const uint kSolidArrow    = 6;

static const uint kWireRing  = 32;
static const uint kArcSteps  = 16;
static const uint kSolidRing = 24;
static const uint kSphereRings = 12;
static const uint kCapRings  = 6;
static const uint kArrowRing = 12;

static const uint kQuadCorner[6] = { 0, 1, 2, 0, 2, 3 };

bool IsPadShape(FDebugShape Shape)
{
    return isinf(Shape.Position.x);
}

float2 RingPoint(uint Index, uint Steps, float Sweep)
{
    const float Angle = Sweep * float(Index) / float(Steps);
    return float2(cos(Angle), sin(Angle));
}

float3 ShapeToWorld(FDebugShape Shape, float3 Local)
{
    return Shape.Position + Shape.AxisX * Local.x + Shape.AxisY * Local.y + Shape.AxisZ * Local.z;
}

// Exact for orthogonal axes of any scale, which is every shape the CPU builds.
float3 ShapeNormalToWorld(FDebugShape Shape, float3 Local)
{
    const float3 N = Shape.AxisX * (Local.x / max(dot(Shape.AxisX, Shape.AxisX), 1e-12))
                   + Shape.AxisY * (Local.y / max(dot(Shape.AxisY, Shape.AxisY), 1e-12))
                   + Shape.AxisZ * (Local.z / max(dot(Shape.AxisZ, Shape.AxisZ), 1e-12));
    return normalize(N);
}

uint WireSegmentCount(uint Shape)
{
    switch (Shape)
    {
    case kWireLine:     return 1;
    case kWireBox:      return 12;
    case kWireSphere:   return 3 * kWireRing;
    case kWireCircle:   return kWireRing;
    case kWireCylinder: return 2 * kWireRing + 4;
    case kWireCone:     return kWireRing + 4;
    case kWireCapsule:  return 2 * kWireRing + 4 + 4 * kArcSteps;
    case kWireArrow:    return 9;
    case kWirePoint:    return 3;
    default:            return 0;
    }
}

float3 BoxCorner(uint Index)
{
    return float3((Index & 1u) != 0u ? 1.0 : -1.0, (Index & 2u) != 0u ? 1.0 : -1.0, (Index & 4u) != 0u ? 1.0 : -1.0);
}

static const uint kBoxEdges[24] = { 0,1, 1,3, 3,2, 2,0, 4,5, 5,7, 7,6, 6,4, 0,4, 1,5, 2,6, 3,7 };

float3 ArrowHeadCorner(uint Corner, float Base, float HalfWidth)
{
    const float2 Signs[4] = { float2(1.0, 1.0), float2(-1.0, 1.0), float2(-1.0, -1.0), float2(1.0, -1.0) };
    return float3(Signs[Corner & 3u] * HalfWidth, Base);
}

// Both ends of one wire segment, in the shape's local frame.
void WireSegment(FDebugShape Shape, uint Type, uint Segment, out float3 A, out float3 B)
{
    const float TwoPi = 6.28318530718;
    A = float3(0.0, 0.0, 0.0);
    B = float3(0.0, 0.0, 1.0);

    switch (Type)
    {
    case kWireBox:
    {
        A = BoxCorner(kBoxEdges[Segment * 2u + 0u]);
        B = BoxCorner(kBoxEdges[Segment * 2u + 1u]);
        break;
    }
    case kWireSphere:
    {
        const uint Ring = Segment / kWireRing;
        const float2 P0 = RingPoint(Segment % kWireRing, kWireRing, TwoPi);
        const float2 P1 = RingPoint(Segment % kWireRing + 1u, kWireRing, TwoPi);
        A = Ring == 0u ? float3(P0, 0.0) : (Ring == 1u ? float3(P0.x, 0.0, P0.y) : float3(0.0, P0));
        B = Ring == 0u ? float3(P1, 0.0) : (Ring == 1u ? float3(P1.x, 0.0, P1.y) : float3(0.0, P1));
        break;
    }
    case kWireCircle:
    {
        const float Sweep = Shape.Param0;
        A = float3(RingPoint(Segment, kWireRing, Sweep), 0.0);
        B = float3(RingPoint(Segment + 1u, kWireRing, Sweep), 0.0);
        break;
    }
    case kWireCylinder:
    {
        if (Segment < 2u * kWireRing)
        {
            const float Z = Segment < kWireRing ? -1.0 : 1.0;
            A = float3(RingPoint(Segment % kWireRing, kWireRing, TwoPi), Z);
            B = float3(RingPoint(Segment % kWireRing + 1u, kWireRing, TwoPi), Z);
        }
        else
        {
            const float2 P = RingPoint(Segment - 2u * kWireRing, 4u, TwoPi);
            A = float3(P, -1.0);
            B = float3(P, 1.0);
        }
        break;
    }
    case kWireCone:
    {
        if (Segment < kWireRing)
        {
            A = float3(RingPoint(Segment, kWireRing, TwoPi), 1.0);
            B = float3(RingPoint(Segment + 1u, kWireRing, TwoPi), 1.0);
        }
        else
        {
            A = float3(0.0, 0.0, 0.0);
            B = float3(RingPoint(Segment - kWireRing, 4u, TwoPi), 1.0);
        }
        break;
    }
    case kWireCapsule:
    {
        const float H = Shape.Param0;
        if (Segment < 2u * kWireRing)
        {
            const float Z = Segment < kWireRing ? -H : H;
            A = float3(RingPoint(Segment % kWireRing, kWireRing, TwoPi), Z);
            B = float3(RingPoint(Segment % kWireRing + 1u, kWireRing, TwoPi), Z);
        }
        else if (Segment < 2u * kWireRing + 4u)
        {
            const float2 P = RingPoint(Segment - 2u * kWireRing, 4u, TwoPi);
            A = float3(P, -H);
            B = float3(P, H);
        }
        else
        {
            const uint Arc  = (Segment - 2u * kWireRing - 4u) / kArcSteps;
            const uint Step = (Segment - 2u * kWireRing - 4u) % kArcSteps;
            const float2 P0 = RingPoint(Step, kArcSteps, 3.14159265359);
            const float2 P1 = RingPoint(Step + 1u, kArcSteps, 3.14159265359);
            const float Side = (Arc & 2u) != 0u ? -1.0 : 1.0;
            const float Offset = Side * H;
            A = (Arc & 1u) != 0u ? float3(0.0, P0.x, Side * P0.y + Offset) : float3(P0.x, 0.0, Side * P0.y + Offset);
            B = (Arc & 1u) != 0u ? float3(0.0, P1.x, Side * P1.y + Offset) : float3(P1.x, 0.0, Side * P1.y + Offset);
        }
        break;
    }
    case kWireArrow:
    {
        const float Length = max(length(Shape.AxisZ), 1e-6);
        const float Head = min(Shape.Param0, Length);
        const float Base = 1.0 - Head / Length;
        const float Half = 0.5 * Head;
        if (Segment == 0u)
        {
            A = float3(0.0, 0.0, 0.0);
            B = float3(0.0, 0.0, 1.0);
        }
        else if (Segment < 5u)
        {
            A = float3(0.0, 0.0, 1.0);
            B = ArrowHeadCorner(Segment - 1u, Base, Half);
        }
        else
        {
            A = ArrowHeadCorner(Segment - 5u, Base, Half);
            B = ArrowHeadCorner(Segment - 4u, Base, Half);
        }
        break;
    }
    case kWirePoint:
    {
        const float3 Axis = Segment == 0u ? float3(1.0, 0.0, 0.0) : (Segment == 1u ? float3(0.0, 1.0, 0.0) : float3(0.0, 0.0, 1.0));
        A = -Axis;
        B = Axis;
        break;
    }
    default:
        break;
    }
}

uint SolidVertexCount(uint Shape)
{
    switch (Shape)
    {
    case kSolidBox:      return 36;
    case kSolidSphere:   return kSphereRings * kSolidRing * 6;
    case kSolidCylinder: return kSolidRing * 6 + kSolidRing * 6;
    case kSolidCone:     return kSolidRing * 3 + kSolidRing * 3;
    case kSolidCapsule:  return kSolidRing * 6 + 2 * kCapRings * kSolidRing * 6;
    case kSolidDisc:     return kWireRing * 3;
    case kSolidArrow:    return kArrowRing * 6 + kArrowRing * 3 + kArrowRing * 3;
    default:             return 0;
    }
}

// One vertex of a lat-long band, Lat from 0 at +Z to 1 at -Z over the whole sphere.
void SphereBandVertex(uint Vertex, uint Rings, uint Steps, float LatStart, float LatEnd, out float3 Position, out float3 Normal)
{
    const float Pi = 3.14159265359;
    const uint Quad = Vertex / 6u;
    const uint Corner = kQuadCorner[Vertex % 6u];
    const uint Ring = Quad / Steps + ((Corner == 2u || Corner == 3u) ? 1u : 0u);
    const uint Step = Quad % Steps + ((Corner == 1u || Corner == 2u) ? 1u : 0u);
    const float Theta = Pi * lerp(LatStart, LatEnd, float(Ring) / float(Rings));
    const float Phi = 2.0 * Pi * float(Step) / float(Steps);
    Normal = float3(sin(Theta) * cos(Phi), sin(Theta) * sin(Phi), cos(Theta));
    Position = Normal;
}

// A band of quads around the Z axis, from ZStart to ZEnd at radius one.
void TubeVertex(uint Vertex, uint Steps, float ZStart, float ZEnd, float RadiusStart, float RadiusEnd, out float3 Position, out float3 Normal)
{
    const float TwoPi = 6.28318530718;
    const uint Quad = Vertex / 6u;
    const uint Corner = kQuadCorner[Vertex % 6u];
    const bool bEnd = Corner == 2u || Corner == 3u;
    const uint Step = Quad + ((Corner == 1u || Corner == 2u) ? 1u : 0u);
    const float2 P = RingPoint(Step, Steps, TwoPi);
    const float Radius = bEnd ? RadiusEnd : RadiusStart;
    Position = float3(P * Radius, bEnd ? ZEnd : ZStart);
    const float Slope = (RadiusStart - RadiusEnd) / max(abs(ZEnd - ZStart), 1e-6);
    Normal = normalize(float3(P, Slope * sign(ZEnd - ZStart)));
}

// A fan around the Z axis at height Z, facing Facing.
void FanVertex(uint Vertex, uint Steps, float Sweep, float Z, float Radius, float Facing, out float3 Position, out float3 Normal)
{
    const uint Tri = Vertex / 3u;
    const uint Corner = Vertex % 3u;
    Normal = float3(0.0, 0.0, Facing);
    if (Corner == 0u)
    {
        Position = float3(0.0, 0.0, Z);
        return;
    }
    const uint Step = Tri + (Corner == 2u ? 1u : 0u);
    Position = float3(RingPoint(Step, Steps, Sweep) * Radius, Z);
}

void SolidVertex(FDebugShape Shape, uint Type, uint Vertex, out float3 Position, out float3 Normal)
{
    const float TwoPi = 6.28318530718;
    Position = float3(0.0, 0.0, 0.0);
    Normal = float3(0.0, 0.0, 1.0);

    switch (Type)
    {
    case kSolidBox:
    {
        const uint Face = Vertex / 6u;
        const uint Corner = kQuadCorner[Vertex % 6u];
        const uint Axis = Face >> 1u;
        const float Side = (Face & 1u) != 0u ? 1.0 : -1.0;
        float3 N = float3(0.0, 0.0, 0.0);
        N[Axis] = Side;
        const float3 U = Axis == 0u ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        const float3 V = cross(N, U);
        const float2 C = float2((Corner == 1u || Corner == 2u) ? 1.0 : -1.0, (Corner >= 2u) ? 1.0 : -1.0);
        Position = N + U * C.x + V * C.y;
        Normal = N;
        break;
    }
    case kSolidSphere:
    {
        SphereBandVertex(Vertex, kSphereRings, kSolidRing, 0.0, 1.0, Position, Normal);
        break;
    }
    case kSolidCylinder:
    {
        if (Vertex < kSolidRing * 6u)
        {
            TubeVertex(Vertex, kSolidRing, -1.0, 1.0, 1.0, 1.0, Position, Normal);
        }
        else
        {
            const uint Cap = Vertex - kSolidRing * 6u;
            const bool bTop = Cap >= kSolidRing * 3u;
            FanVertex(Cap % (kSolidRing * 3u), kSolidRing, TwoPi, bTop ? 1.0 : -1.0, 1.0, bTop ? 1.0 : -1.0, Position, Normal);
        }
        break;
    }
    case kSolidCone:
    {
        if (Vertex < kSolidRing * 3u)
        {
            const uint Tri = Vertex / 3u;
            const uint Corner = Vertex % 3u;
            const float2 Mid = RingPoint(Tri * 2u + 1u, kSolidRing * 2u, TwoPi);
            const float2 P = RingPoint(Tri + (Corner == 2u ? 1u : 0u), kSolidRing, TwoPi);
            Position = Corner == 0u ? float3(0.0, 0.0, 0.0) : float3(P, 1.0);
            Normal = normalize(float3(Corner == 0u ? Mid : P, -1.0));
        }
        else
        {
            FanVertex(Vertex - kSolidRing * 3u, kSolidRing, TwoPi, 1.0, 1.0, 1.0, Position, Normal);
        }
        break;
    }
    case kSolidCapsule:
    {
        const float H = Shape.Param0;
        const uint Side = kSolidRing * 6u;
        const uint Cap = kCapRings * kSolidRing * 6u;
        if (Vertex < Side)
        {
            TubeVertex(Vertex, kSolidRing, -H, H, 1.0, 1.0, Position, Normal);
        }
        else if (Vertex < Side + Cap)
        {
            SphereBandVertex(Vertex - Side, kCapRings, kSolidRing, 0.0, 0.5, Position, Normal);
            Position.z += H;
        }
        else
        {
            SphereBandVertex(Vertex - Side - Cap, kCapRings, kSolidRing, 0.5, 1.0, Position, Normal);
            Position.z -= H;
        }
        break;
    }
    case kSolidDisc:
    {
        FanVertex(Vertex, kWireRing, Shape.Param0, 0.0, 1.0, 1.0, Position, Normal);
        break;
    }
    case kSolidArrow:
    {
        const float Length = max(length(Shape.AxisZ), 1e-6);
        const float Head = min(Shape.Param0, Length);
        const float Base = 1.0 - Head / Length;
        const float HeadRadius = Shape.Param1;
        const float ShaftRadius = HeadRadius * 0.4;
        const uint Shaft = kArrowRing * 6u;
        if (Vertex < Shaft)
        {
            TubeVertex(Vertex, kArrowRing, 0.0, Base, ShaftRadius, ShaftRadius, Position, Normal);
        }
        else if (Vertex < Shaft + kArrowRing * 3u)
        {
            const uint Local = Vertex - Shaft;
            const uint Tri = Local / 3u;
            const uint Corner = Local % 3u;
            const float2 P = RingPoint(Tri + (Corner == 1u ? 1u : 0u), kArrowRing, TwoPi);
            Position = Corner == 2u ? float3(0.0, 0.0, 1.0) : float3(P * HeadRadius, Base);
            const float2 Radial = Corner == 2u ? RingPoint(Tri * 2u + 1u, kArrowRing * 2u, TwoPi) : P;
            Normal = normalize(float3(Radial * (Head / Length), HeadRadius));
        }
        else
        {
            FanVertex(Vertex - Shaft - kArrowRing * 3u, kArrowRing, TwoPi, Base, HeadRadius, -1.0, Position, Normal);
        }
        break;
    }
    default:
        break;
    }
}

// Pulls the end of a clip-space segment that is behind the eye onto the near side, so a thick line never flips across the screen.
void ClipSegmentToEye(inout float4 A, inout float4 B)
{
    const float kMinW = 1e-4;
    if (A.w < kMinW)
    {
        A = lerp(A, B, (kMinW - A.w) / (B.w - A.w));
    }
    else if (B.w < kMinW)
    {
        B = lerp(B, A, (kMinW - B.w) / (A.w - B.w));
    }
}

float4 RenderToClip(float3 RenderPosition)
{
    return mul(GetCameraProjection(), mul(GetCameraView(), float4(RenderPosition, 1.0)));
}

// Lit from the eye so a solid reads as a volume with no scene light involved.
float3 HeadlightShade(float3 Color, float3 WorldNormal, float3 RenderPosition)
{
    const float3 ToEye = normalize(GetCameraPosition() - RenderPosition);
    return Color * (0.45 + 0.55 * abs(dot(WorldNormal, ToEye)));
}

struct FDebugShapeVSOutput
{
    float4 Position : SV_Position;
    float4 Color    : COLOR;
    // Signed pixel distance from a thick line's center, and its half width; zero for everything else.
    float2 Edge     : TEXCOORD0;
};

FDebugShapeVSOutput CulledShapeVertex()
{
    FDebugShapeVSOutput Output;
    Output.Position = float4(2.0, 2.0, 2.0, 1.0);
    Output.Color = float4(0.0, 0.0, 0.0, 0.0);
    Output.Edge = float2(0.0, 0.0);
    return Output;
}
