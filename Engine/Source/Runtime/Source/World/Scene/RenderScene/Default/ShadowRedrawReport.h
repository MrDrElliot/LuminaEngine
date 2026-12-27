#pragma once

#include "Containers/HashTable.h"
#include "Containers/Span.h"
#include "World/Scene/RenderScene/SceneRenderTypes.h"

#include <atomic>

#if !defined(LE_SHIPPING)

namespace Lumina
{
    class CWorld;
    class FSunShadowCache;

    // What made the sun's cached shadow pages draw again, drawn through the Shadow Page Redraws overlay.
    class RUNTIME_API FShadowRedrawReport
    {
    public:
        // From the render thread, how many pages one frame drew again for each VSM_CAUSE_*.
        void AddPages(TSpan<const uint32> PagesByCause);

        // Marks and names this frame's culprits, and lists what each cause cost over the last second.
        void Draw(CWorld& World, TSpan<const FVirtualShadowTouch> Touches, const FSunShadowCache& Cache, bool bSunShadow);

    private:
        // One entity's recent redraws, kept while it goes on causing them.
        struct FCulprit
        {
            uint32   EntityID = 0;
            uint32   LastCause = VSM_CAUSE_NONE;
            uint32   CauseBits = 0;
            uint32   Count = 0;
            FVector4 Sphere = FVector4(0.0f);
            double   LastTime = 0.0;
        };

        void UpdateRates(double Now);
        void GatherCulprits(TSpan<const FVirtualShadowTouch> Touches, double Now);

        THashMap<uint32, FCulprit>  Culprits;
        TVector<FCulprit>           Ranked;
        std::atomic<uint32>         PendingPages[VSM_CAUSE_COUNT] = {};
        uint32                      PagesPerSecond[VSM_CAUSE_COUNT] = {};
        double                      WindowStart = 0.0;
    };
}

#endif
