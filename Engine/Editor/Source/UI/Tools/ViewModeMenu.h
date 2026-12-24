#pragma once

#include "Containers/Span.h"
#include "World/Scene/RenderScene/SceneViewSettings.h"

namespace Lumina
{
    class CWorld;
}

// Chooses what one view shows, for the viewport toolbar, each extra view's header and the network tool.
namespace Lumina::ViewModeMenu
{
    struct FOverlayEntry
    {
        ESceneOverlay   Overlay;
        const char*     Label;
        const char*     Tooltip;
        const char*     Shortcut = nullptr;
        bool            bNetworking = false;
    };

    struct FViewTraits
    {
        // Some modes are traced from the main camera, so other views show them as unavailable.
        bool bMainView = true;

        // Offers to hide the editor marks, which a game camera's view never draws.
        bool bOffersGameView = false;
    };

    NODISCARD EDITOR_API const char* GetModeLabel(ESceneViewMode Mode);

    // Every overlay a view can be asked for, leaving out the editor marks that Game View hides.
    NODISCARD EDITOR_API TSpan<const FOverlayEntry> GetOverlays();

    // Turning off one that a console variable forces on turns the variable off too.
    EDITOR_API void ToggleOverlay(SSceneViewSettings& Settings, ESceneOverlay Overlay);

    // The menu's rows for the open popup, returning true when the settings changed.
    EDITOR_API bool Draw(SSceneViewSettings& Settings, CWorld* World, const FViewTraits& Traits);
}
