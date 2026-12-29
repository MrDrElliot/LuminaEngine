#pragma once

#include "Containers/Vector.h"
#include "Memory/SmartPtr.h"
#include "Net/INetworkTransport.h"

namespace Lumina
{
    class FNetCountingTransport;

    // A world's live transport held across a map change, so the world that replaces it keeps every connection.
    struct FNetTravelCarry
    {
        TUniquePtr<INetworkTransport> Transport;
        FNetCountingTransport*        CountingTransport = nullptr;
        bool                          bServer = false;

        // Host, the port it listens on and every open connection, each of which follows it to the new map.
        uint16                        Port = 0;
        TVector<uint32>               Clients;

        // Client, its link to the host and the peer id the host gave it.
        FConnectionHandle             ServerConnection;
        uint32                        LocalPeerId = 0;

        // Which of the host's maps this is about.
        uint32                        MapSerial = 0;
    };
}
