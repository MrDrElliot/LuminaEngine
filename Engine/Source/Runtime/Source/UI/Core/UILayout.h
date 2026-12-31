#pragma once

#include "UI/Core/UIElement.h"

namespace Lumina
{
    // Everything from the outside that the boxes inside an element depend on.
    struct FUILayoutInput
    {
        enum class EKind : uint8 { Boxes, FitWidth, ContentSize };

        EKind    Kind = EKind::Boxes;
        // Whether FitWidth of the output is asked for as well.
        bool     bFitWidth = false;
        bool     bBox = false;
        FVector2 Containing{ 0.0f, 0.0f };
        // The size the surroundings already decided on.
        FUIBox   Box;

        NODISCARD bool Answers(const FUILayoutInput& Other) const
        {
            return Kind == Other.Kind && (bFitWidth || !Other.bFitWidth) && bBox == Other.bBox && Containing == Other.Containing && (!bBox || Box == Other.Box);
        }
    };

    struct FUILayoutOutput
    {
        FUIBox   Box;
        // How far anything visible reaches, from the border corner.
        FVector2 Overflow{ 0.0f, 0.0f };
        // The width without wrapping, or the content size of a flex container that has all the room it wants.
        FVector2 FitSize{ 0.0f, 0.0f };
        // From the bottom of the margin up to the line the surrounding text sits on.
        float    Baseline = 0.0f;
        // From the border corner down to the baseline of the last line.
        float    LastLine = 0.0f;
        bool     bLastLine = false;
    };

    // A positioned element on its way to the box it is placed against.
    struct FUIPositioned
    {
        FUIElement* Element = nullptr;
        // Where it would have been without its position, from the border corner of StaticParent.
        FVector2    Static{ 0.0f, 0.0f };
        FUIElement* StaticParent = nullptr;
    };

    // Remembers what an element with its own insides came out as, so that a change elsewhere does not lay it out again.
    struct FUIFormattingCache
    {
        static constexpr int32 kMostMeasured = 6;

        struct FEntry
        {
            FUILayoutInput  Input;
            FUILayoutOutput Output;
        };

        TVector<FEntry, 2>      Measured;
        // What the boxes stored in the elements belong to.
        FEntry                  Placed;
        bool                    bPlaced = false;
        int32                   NextMeasured = 0;
        // Placed against something further out, which has to hear about them again when this element is skipped.
        TVector<FUIPositioned>  Escaped;
    };

    namespace UILayout
    {
        // Gives every box of a page that something changed for its new size and place.
        void Run(FUIDocument& Document);

        // For controls that arrange their own parts.
        NODISCARD FUIBox MakeBox(FUIElement& Element, FVector2 Containing);
        void Format(FUIElement& Element, FVector2 Containing, const FUIBox* Box = nullptr);
        void SetBox(FUIElement& Element, const FUIBox& Box);
        void SetOffset(FUIElement& Element, FVector2 Offset, FUIElement* OffsetParent);
    }
}
