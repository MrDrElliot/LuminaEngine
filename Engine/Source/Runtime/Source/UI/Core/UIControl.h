#pragma once

#include "UI/Core/UIContext.h"

namespace Lumina
{
    class FUIPainter;

    // The behavior behind a tag that is more than a box, such as a text field or an image.
    class FUIControl
    {
    public:

        explicit FUIControl(FUIElement& InElement) : Element(InElement) {}
        virtual ~FUIControl() = default;

        // Null for tags without behavior.
        NODISCARD static TUniquePtr<FUIControl> Make(FUIElement& Element);

        // Runs once the attributes are set and before any child is added.
        virtual void Begin() {}
        // Where a child written inside this element goes, or null when the control has taken care of it.
        virtual FUIElement* ParentOf(const FUIMarkupNode& Node) { return &Element; }
        // Runs once everything written inside the element is there.
        virtual void Finish() {}
        virtual void OnAttribute(FName Name) {}
        // The default action, after every listener had its turn.
        virtual void OnEvent(FUIElementEvent& Event) {}
        // Whether the control acts before anything around the element hears about the event.
        NODISCARD virtual bool ActsFirst(EUIEvent Event) const { return false; }
        // Runs every update while the page is shown.
        virtual void Tick() {}
        // Runs when the box of the element was laid out.
        virtual void OnLayout() {}

        // Returns whether the element has a size of its own, where a negative side is unknown and the ratio is width by height.
        virtual bool Measure(FVector2& OutSize, float& OutRatio) { return false; }
        virtual void Paint(FUIPainter& Painter) {}

        NODISCARD virtual bool HasValue() const { return false; }
        NODISCARD virtual FString GetValue() const { return FString(); }
        virtual void SetValue(FStringView Value) {}

        FUIElement& Element;
    };
}
