#pragma once

#include "UI/Core/UIPaint.h"

namespace Lumina
{
    // Brings a point of the page to where it shows, as the rows for x, y and w. Laid out like FUITransform in UICommon.slang.
    struct FUIDrawTransform
    {
        FVector4 Rows[3] = { FVector4(1.0f, 0.0f, 0.0f, 0.0f), FVector4(0.0f, 1.0f, 0.0f, 0.0f), FVector4(0.0f, 0.0f, 1.0f, 0.0f) };
    };
    static_assert(sizeof(FUIDrawTransform) == 48);

    // Laid out like FUIClip in UICommon.slang.
    struct FUIDrawClip
    {
        FVector4 Rect{ -FLT_MAX, -FLT_MAX, FLT_MAX, FLT_MAX };
        uint32   FirstMask = 0;
        uint32   NumMasks = 0;
        uint32   Unused[2] = {};
    };
    static_assert(sizeof(FUIDrawClip) == 32);

    // Laid out like FUIClipMask in UICommon.slang.
    struct FUIDrawMask
    {
        FVector2         Center{ 0.0f, 0.0f };
        FVector2         HalfSize{ 0.0f, 0.0f };
        FVector4         Radius{ 0.0f, 0.0f, 0.0f, 0.0f };
        // From where a pixel shows back to the page the shape was laid out on.
        FUIDrawTransform Inverse;
    };
    static_assert(sizeof(FUIDrawMask) == 80);

    // A filter with every length in pixels of the page.
    struct FUIDrawFilter
    {
        EUIFilter Kind = EUIFilter::Opacity;
        float     Value = 1.0f;
        float     Sigma = 0.0f;
        FVector2  Offset{ 0.0f, 0.0f };
        FUIColor  Color;
    };

    enum class EUICommand : uint8
    {
        // Draws a range of quads onto the current layer.
        Draw,
        // Everything until the matching pop, which is command First, goes to an empty layer that covers Region.
        PushLayer,
        // Filters the current layer, multiplies it with a range of quads when there are any, and draws it onto the one below.
        PopLayer,
        // Filters what is already there and draws it within the clip area.
        Backdrop,
    };

    struct FUICommand
    {
        EUICommand Kind = EUICommand::Draw;
        // For a backdrop, whether to read the layer below the current one.
        bool       bBelow = false;
        EUIBlend   Blend = EUIBlend::Normal;
        uint32     First = 0;
        uint32     Count = 0;
        uint32     FirstFilter = 0;
        uint32     NumFilters = 0;
        uint32     Clip = 0;
        float      Opacity = 1.0f;
        // Left, top, right and bottom of what the filters can touch on the page.
        FVector4   Region{ 0.0f, 0.0f, 0.0f, 0.0f };
        // The same for a layer that looks the same as before, zero when nothing can tell.
        uint64     Key = 0;
    };

    // One picture of a surface, ready for the GPU.
    struct FUIDrawList
    {
        TVector<FUIQuad>          Quads;
        // The first value is never used, just like the first transform and the first clip area leave everything as it is.
        TVector<FVector4>         Extras;
        TVector<FUIDrawTransform> Transforms;
        TVector<FUIDrawClip>      Clips;
        TVector<FUIDrawMask>      Masks;
        TVector<FUIDrawFilter>    Filters;
        TVector<FUICommand>       Commands;
        // The layout size of the surface, which its target may show at another scale.
        FVector2                  Size{ 0.0f, 0.0f };

        void Reset();
    };
}
