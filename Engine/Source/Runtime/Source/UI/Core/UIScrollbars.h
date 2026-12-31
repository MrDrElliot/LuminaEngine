#pragma once

#include "UI/Core/UIElement.h"

namespace Lumina::UIScrollbars
{
    // How much room the bar takes, which adds the bar to the element when it has none yet.
    NODISCARD float Thickness(FUIElement& Element, bool bVertical, float PaddingWidth);
    // Places the bars of an element whose size or contents changed, and hides those it no longer needs.
    void Arrange(FUIElement& Element);
    // Moves the handles to where the element is scrolled to.
    void Follow(FUIElement& Element);
}
