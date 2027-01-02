#pragma once

#include "imgui.h"
#include "NetTraffic.h"

namespace Lumina
{
    // Draws what a peer's traffic is made of, as a graph of the last minute over a table that opens down to single fields.
    class FNetTrafficPanel
    {
    public:

        void Draw(FNetTraffic& Traffic);

    private:

        void DrawToolbar(FNetTraffic& Traffic);
        void DrawGraph(const FNetTraffic& Traffic);
        void DrawTable(const FNetTrafficRow& Root, double Seconds, int32 Players);
        void DrawRow(const FNetTrafficRow& Row, const FNetTrafficRow& Root, double Seconds, int32 Players, int32 Depth, bool bParentShown);

        FNetTrafficView View;
        int32           Window = 1;

        // The moment picked in the graph, counted back from the newest while paused, or none for the newest stretch.
        int32           Picked = Constants::kIndexNone;
        ImGuiTextFilter Filter;
    };
}
