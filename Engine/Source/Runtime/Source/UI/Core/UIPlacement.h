#pragma once

#include "UI/Core/UIElement.h"

namespace Lumina
{
    // A rounded rectangle that cuts off everything outside of it, in its own space before Inverse.
    struct FUIClipMask
    {
        FVector2 Center{ 0.0f, 0.0f };
        FVector2 HalfSize{ 0.0f, 0.0f };
        float    Radius[4] = {};
        // Brings a point of the page into the space of the shape, null for the page itself.
        const FUITransformState* Transform = nullptr;
    };

    // Everything that limits where an element shows, shared by all elements with the same limits.
    struct FUIClipArea
    {
        // Left, top, right and bottom on the page.
        FVector4 Rect{ -FLT_MAX, -FLT_MAX, FLT_MAX, FLT_MAX };
        // The same with transformed ancestors included, for a point already brought through the transform.
        FVector4 HitRect{ -FLT_MAX, -FLT_MAX, FLT_MAX, FLT_MAX };
        int32    FirstMask = 0;
        int32    NumMasks = 0;
    };

    namespace UIPlacement
    {
        // Works out where everything on a page is after its boxes were laid out or something scrolled.
        void Run(FUIDocument& Document);
        // The frontmost element at a point of the page, where whatever is in Ignore and everything inside it is looked through.
        NODISCARD FUIElement* ElementAt(FUIElement& Root, FVector2 Point, TSpan<const FUIElement* const> Ignore);
        // The corner and the size of an area once both are aligned with whole pixels.
        void SnapArea(const FUIElement& Element, EUIBoxArea Area, FVector2& OutCorner, FVector2& OutSize);
        // Shrinks corners that would run into each other inside of that size, and keeps them on whole pixels.
        void FitRadii(const float (&Wanted)[4], FVector2 Inside, float (&Out)[4]);
        // The corners an element asks for, before they are made to fit.
        void WantedRadii(const FUIElement& Element, float (&Out)[4]);
        // What is left of corners inside of edges of that width.
        void ShrinkRadii(float (&Radius)[4], const float (&Edges)[4]);
        // The rounded corners of an area that has that size.
        void FindRadii(const FUIElement& Element, EUIBoxArea Area, FVector2 Size, float (&Out)[4]);
    }
}
