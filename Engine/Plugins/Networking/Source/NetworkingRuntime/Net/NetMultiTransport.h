#pragma once

#include "Containers/HashTable.h"
#include "Memory/SmartPtr.h"
#include "Networking/INetworkTransport.h"

namespace Lumina
{
    // A server listening on several backends at once, such as ENet and Steam, seen by the netcode as one transport with one set of handles.
    class FNetMultiTransport final : public INetworkTransport
    {
    public:

        explicit FNetMultiTransport(TVector<TUniquePtr<INetworkTransport>> InTransports);

        bool StartServer(const FListenParams& Params) override;
        FConnectionHandle ConnectToServer(const FConnectParams& Params) override;
        bool IsServer() const override;

        void Disconnect(FConnectionHandle Connection, uint32 Reason, bool bForce) override;

        bool Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode) override;
        void Broadcast(const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode) override;

        void Service(TVector<FNetworkEvent>& OutEvents) override;
        void Flush() override;

        EConnectionState GetConnectionState(FConnectionHandle Connection) const override;
        uint32 GetReliableBacklogBytes(FConnectionHandle Connection) const override;
        FString GetRemoteAddress(FConnectionHandle Connection) const override;

        FNetworkStats GetStats() const override;
        void GetConnectionStats(TVector<FConnectionStats>& OutStats) const override;

    private:

        struct FRoute
        {
            int32             Index = 0;
            FConnectionHandle Inner;
        };

        const FRoute* FindRoute(FConnectionHandle Connection) const { return Routes.Find(Connection.Value); }
        uint32 ToOuter(int32 Index, FConnectionHandle Inner);
        void Forget(FConnectionHandle Connection);

        TVector<TUniquePtr<INetworkTransport>> Transports;
        TVector<THashMap<uint32, uint32>>      OuterByInner;
        THashMap<uint32, FRoute>               Routes;
        uint32                                 NextHandle = 1;
        mutable TVector<FConnectionStats>      StatsScratch;
        TVector<FNetworkEvent>                 EventScratch;
    };
}
