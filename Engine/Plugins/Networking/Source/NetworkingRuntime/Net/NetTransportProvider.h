#pragma once

#include "Memory/SmartPtr.h"
#include "Networking/INetworkTransport.h"

namespace Lumina
{
    struct FWorldContext;

    // A backend that carries this netcode beside ENet, such as Steam, chosen by the address a client dials.
    class INetTransportProvider
    {
    public:

        virtual ~INetTransportProvider() = default;

        virtual FStringView GetName() const = 0;

        // Once a frame from the network runtime's update, before any world ticks.
        virtual void Tick() {}

        // True for an address only this backend can dial, such as one written with its scheme.
        virtual bool HandlesAddress(FStringView Host) const = 0;

        // A transport that dials Host, or null when the backend is unavailable.
        virtual TUniquePtr<INetworkTransport> CreateClientTransport(FStringView Host) = 0;

        // A transport the server world also listens on, or null to leave that world to the others.
        virtual TUniquePtr<INetworkTransport> CreateServerTransport(const FWorldContext& Context) = 0;
    };
}
