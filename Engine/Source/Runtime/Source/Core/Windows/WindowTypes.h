#pragma once
#include <Containers/String.h>
#include "Core/Math/Math.h"

namespace Lumina
{
    struct FWindowSpecs
    {
        FString Title = "Lumina";
        FUIntVector2 Extent{};              // zero sizes the window off the primary monitor
        bool bStartMaximized = false;       // fills the monitor's work area, and Extent is ignored
        bool bShowTitlebar = true;
        bool bStartHidden = false;          // the owner calls Show once there is a frame to see
    };

    enum class ECursorMode
    {
        Normal,     // visible, free
        Hidden,     // hidden, free
        Disabled,   // hidden, locked/captured
    };

    // The cursor shapes every desktop draws itself.
    enum class ESystemCursor : uint8
    {
        Arrow,
        TextBeam,
        Crosshair,
        PointingHand,
        ResizeEastWest,
        ResizeNorthSouth,
        ResizeNorthWestSouthEast,
        ResizeNorthEastSouthWest,
        ResizeAll,
        NotAllowed,
        Hidden,
    };
}
