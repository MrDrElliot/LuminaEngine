#pragma once

#include "UI/Core/UIElement.h"

namespace Lumina::UIStylePass
{
    // Works out the style of everything on a page whose rules, states or inherited values changed.
    void Run(FUIDocument& Document);
    // For an element added while boxes are already being placed.
    void RunFor(FUIElement& Element);
}
