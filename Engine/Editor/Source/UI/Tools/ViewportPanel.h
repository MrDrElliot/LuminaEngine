#pragma once

#include "Core/Math/Math.h"

#define USE_IMGUI_API
#include <imgui.h>

namespace Lumina
{
    // A tool's main view as it was last drawn, in screen space.
    struct FViewportPanel
    {
        ImVec2          Min = ImVec2(0.0f, 0.0f);
        ImVec2          Size = ImVec2(0.0f, 0.0f);

        // The bar over its top left, empty when the tool draws none.
        ImVec2          ToolbarMin = ImVec2(0.0f, 0.0f);
        ImVec2          ToolbarMax = ImVec2(0.0f, 0.0f);

        bool            bFocused = false;
        bool            bHovered = false;
        bool            bFullscreen = false;
        // While the next click chooses an element of a page in the picture rather than something in the world.
        bool            bPicksElement = false;

        // The slot of the extra pane under the cursor, or zero, and whether one is flying its camera.
        int32           HoveredPane = 0;
        bool            bPaneLooking = false;

        // Last asked of the renderer, and held while a drag moves the panel.
        FUIntVector2    RenderSize = FUIntVector2(0u);

        NODISCARD bool IsAnyViewHovered() const { return bHovered || HoveredPane != 0; }
        NODISCARD bool HasToolbar() const { return ToolbarMax.y > ToolbarMin.y; }
    };
}
