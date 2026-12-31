#include "Includes/UIDrawArgs.slang"

static const float2 kCorners[6] = { float2(0.0, 0.0), float2(1.0, 0.0), float2(1.0, 1.0), float2(0.0, 0.0), float2(1.0, 1.0), float2(0.0, 1.0) };

[shader("vertex")]
FUIVertex VertexMain(uint VertexIndex : SV_VertexID)
{
    FUIDrawArgs* Args = UIArgs();
    const uint    Index  = Args.FirstQuad + VertexIndex / 6u;
    const FUIQuad Quad   = *Args.Quads.At(Index);
    const float2  Corner = kCorners[VertexIndex % 6u];
    const uint    Place  = Quad.Place & 0xFFFFu;

    FUIVertex Out;
    Out.Quad = Index;
    float3 Page;
    if (Place == 0u)
    {
        // Edges only fall between pixels when the target shows the page at another scale.
        const float2 Grow = any(Args.PagePerPixel != float2(1.0)) ? Args.PagePerPixel : float2(0.0);
        const float4 Clip = Args.Clips.At(Quad.Place >> 16).Rect;
        const float2 Low  = max(Quad.Position - Grow, Clip.xy);
        const float2 High = max(min(Quad.Position + Quad.Size + Grow, Clip.zw), Low);
        Page = float3(lerp(Low, High, Corner), 1.0);
        Out.Local = Page.xy - Quad.Position;
    }
    else
    {
        const FUITransform Transform = *Args.Transforms.At(Place);
        const float3x3 Rows = float3x3(Transform.Rows[0].xyz, Transform.Rows[1].xyz, Transform.Rows[2].xyz);
        const float2 At = Quad.Position + Corner * Quad.Size;
        const float  W  = max(mul(Rows, float3(At, 1.0)).z, 1e-4);
        const float2 Scale = float2(length(float2(Rows[0].x, Rows[1].x)), length(float2(Rows[0].y, Rows[1].y))) / W;
        // Room for the soft edge, unless the shape is seen from its side.
        const float2 Grow = min(max(Args.PagePerPixel.x, Args.PagePerPixel.y) * 1.5 / max(Scale, float2(1e-3)), Quad.Size + 4.0);
        Out.Local = Corner * Quad.Size + (Corner * 2.0 - 1.0) * Grow;
        Page = mul(Rows, float3(Quad.Position + Out.Local, 1.0));
    }
    Out.Position = float4(Page.xy / Args.PageSize * 2.0 - Page.z, 0.0, Page.z);
    return Out;
}
