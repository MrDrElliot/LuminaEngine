#pragma once

#include "Containers/Vector.h"

namespace Lumina
{
    class CWorld;
    class FNetTraffic;
    class FNetTrafficTap;
    struct FNetWorldState;

    // Puts a tap on the connections of each world it is asked about, and takes them all off when it goes.
    class FNetTrafficWatcher
    {
    public:

        FNetTrafficWatcher() = default;
        ~FNetTrafficWatcher() { StopAll(); }
        FNetTrafficWatcher(const FNetTrafficWatcher&) = delete;
        FNetTrafficWatcher& operator=(const FNetTrafficWatcher&) = delete;

        // What the world has sent and received since it was first asked about, through any change of map. Null when it is not networked.
        FNetTraffic* Watch(CWorld* World);
        void StopAll();

        // Null unless the world has a live connection or listens for some.
        static FNetWorldState* NetStateOf(CWorld* World);

    private:

        friend class FNetTrafficTap;

        // Owned by the worlds they are in, and gone from here when those are.
        TVector<FNetTrafficTap*> Taps;
    };
}
