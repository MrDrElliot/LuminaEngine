#pragma once

#include "Containers/Vector.h"
#include "Net/NetReplicationGraph.h"

namespace Lumina
{
    struct FNetWorldState;
    struct SDefaultWorldSettings;

    // What a worker reuses from one client to the next.
    struct FNetInterestScratch
    {
        struct FFound
        {
            uint32      Group      = 0;
            ENetLODTier Tier       = ENetLODTier::Near;
            float       DistanceSq = 0.0f; // to its closest edge
            float       Score      = 0.0f; // the least is kept when there are too many
        };

        TVector<FFound> Found;
        TVector<int32>  WatchOf; // by group, where the client's watch of it is, -1 for none
    };

    // What holds for every client of one send.
    struct FNetSendPass
    {
        ECS::FRegistry&              Registry;
        FNetWorldState&              State;
        const SDefaultWorldSettings& Settings;
        double                       ServerTime      = 0.0;
        double                       Now             = 0.0; // the platform's clock, which packets and debts are timed by
        double                       PacketTimeout   = 0.0;
        int32                        MaxRelevant     = 0;   // entities a client is sent at once, 0 for any number
        int32                        BytesPerSecond  = 0;   // 0 for any number
    };

    namespace NetInterest
    {
        // Brings the client's view up to date, and leaves in its outbox what it is owed, asking for each shared block that takes. Safe to run for several clients at once.
        void Listen(const FNetSendPass& Pass, uint32 Connection, float SinceServiced, uint32 Thread, FNetClientView& View);
    }
}
