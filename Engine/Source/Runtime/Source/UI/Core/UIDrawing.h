#pragma once

#include "UI/Core/UIMarkup.h"

namespace Lumina
{
    // A picture made of shapes, from an .svg file or from markup on a page, which is drawn anew for every size it shows at.
    struct FUIDrawing
    {
        // Null when there is nothing to draw in the text.
        NODISCARD RUNTIME_API static TSharedPtr<const FUIDrawing> Parse(FStringView Text, FName Path, TVector<FUIDiagnostic>& Out);
        NODISCARD static TSharedPtr<const FUIDrawing> Make(FUIMarkupNode Root, FName Path, TVector<FUIDiagnostic>& Out);

        // In display pixels. Cropped to what is painted, the empty room around it does not count.
        NODISCARD RUNTIME_API FVector2 GetSize(bool bCropped) const;
        // Fills Out with four bytes for each pixel, the colors multiplied with the alpha.
        RUNTIME_API void Draw(FUIntVector2 Pixels, bool bCropped, TVector<uint8>& Out) const;

    private:

        friend class FUIDrawingPen;

        struct FRule
        {
            // Whichever of these are given have to match.
            FName   Tag;
            FName   Id;
            FName   Class;
            FString Declarations;
        };

        FUIMarkupNode                          Root;
        THashMap<FName, const FUIMarkupNode*>  Ids;
        TVector<FRule>                         Rules;
        FVector2                               Size{ 0.0f, 0.0f };
        // Left, top, width and height of what the shapes are measured in, and of the part that is painted.
        FVector4                               View{ 0.0f, 0.0f, 0.0f, 0.0f };
        FVector4                               Painted{ 0.0f, 0.0f, 0.0f, 0.0f };
    };
}
