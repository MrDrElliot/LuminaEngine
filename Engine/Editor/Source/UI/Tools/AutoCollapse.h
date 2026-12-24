#pragma once

#include "Core/Object/ObjectMacros.h"

namespace Lumina
{
    // Whether a collapsed panel is slid open, from where the cursor is and for how long.
    class FAutoCollapse
    {
    public:

        struct FPointer
        {
            bool    bOverStrip = false;
            bool    bOverPanel = false;
            bool    bClicked = false;
            bool    bButtonDown = false;
            // Something in the panel still needs it, such as an open menu or a camera in flight.
            bool    bPanelBusy = false;
        };

        static constexpr double kOpenDelaySeconds  = 0.15;
        static constexpr double kCloseDelaySeconds = 0.4;

        bool Update(const FPointer& Pointer, double Now)
        {
            const bool bWasOpen = bOpen;
            if (bOpen)
            {
                const bool bWanted = Pointer.bOverStrip || Pointer.bOverPanel || Pointer.bPanelBusy;
                SteadySince = bWanted ? Now : SteadySince;
                bOpen = bWanted || (!Pointer.bClicked && Now - SteadySince < kCloseDelaySeconds);
            }
            else
            {
                // A drag passing over the strip is not reaching for the panel.
                SteadySince = Pointer.bOverStrip && !Pointer.bButtonDown ? SteadySince : Now;
                bOpen = (Pointer.bOverStrip && Pointer.bClicked) || Now - SteadySince >= kOpenDelaySeconds;
            }
            SteadySince = bOpen != bWasOpen ? Now : SteadySince;
            return bOpen;
        }

        NODISCARD bool IsOpen() const { return bOpen; }

    private:

        double  SteadySince = 0.0;
        bool    bOpen = false;
    };
}
