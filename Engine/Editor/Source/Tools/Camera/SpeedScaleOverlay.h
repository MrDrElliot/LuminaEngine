#pragma once

namespace Lumina
{
    class FEditorCamera;
    struct FViewportPanel;

    // The bar at the top of a viewport that shows the camera's speed scale while it changes, then fades out.
    class FSpeedScaleOverlay
    {
    public:

        // Drawn after the viewport's toolbar, whose row it lines up with.
        void Draw(const FEditorCamera& Camera, const FViewportPanel& Panel);

    private:

        float   Alpha = 0.0f;
        float   LastSeenScale = -1.0f;
        double  LastChangeTime = -1.0e9;
    };
}
