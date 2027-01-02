#pragma once

#include "Memory/SmartPtr.h"
#include "Net/INetworkTransport.h"

namespace Lumina
{
    // Hands everything to the real transport, for one that only watches what goes by.
    class FNetForwardingTransport : public INetworkTransport
    {
    public:

        explicit FNetForwardingTransport(TUniquePtr<INetworkTransport> InInner)
            : Inner(Move(InInner))
        {}

        bool StartServer(const FListenParams& Params) override { return Inner->StartServer(Params); }
        FConnectionHandle ConnectToServer(const FConnectParams& Params) override { return Inner->ConnectToServer(Params); }
        bool IsServer() const override { return Inner->IsServer(); }
        void Disconnect(FConnectionHandle Connection, uint32 Reason, bool bForce) override { Inner->Disconnect(Connection, Reason, bForce); }
        void Service(TVector<FNetworkEvent>& OutEvents) override { Inner->Service(OutEvents); }
        void Flush() override { Inner->Flush(); }
        EConnectionState GetConnectionState(FConnectionHandle Connection) const override { return Inner->GetConnectionState(Connection); }
        uint32 GetReliableBacklogBytes(FConnectionHandle Connection) const override { return Inner->GetReliableBacklogBytes(Connection); }
        FString GetRemoteAddress(FConnectionHandle Connection) const override { return Inner->GetRemoteAddress(Connection); }
        FNetworkStats GetStats() const override { return Inner->GetStats(); }
        bool GetConnectionStats(FConnectionHandle Connection, FConnectionStats& OutStats) const override { return Inner->GetConnectionStats(Connection, OutStats); }

        bool Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode) override
        {
            return Inner->Send(Connection, Data, Size, Channel, Mode);
        }
        void SendAll(TSpan<const FNetPacket> Packets) override { Inner->SendAll(Packets); }

        // Gives the real one back, after which this may only be destroyed.
        TUniquePtr<INetworkTransport> TakeInner() { return Move(Inner); }

    protected:

        TUniquePtr<INetworkTransport> Inner;
    };
}
