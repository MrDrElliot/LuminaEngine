#include "RuntimePCH.h"
#include "NetMultiTransport.h"

namespace Lumina
{
    FNetMultiTransport::FNetMultiTransport(TVector<TUniquePtr<INetworkTransport>> InTransports)
        : Transports(Move(InTransports))
    {
        OuterByInner.SetNum(Transports.Num());
    }

    bool FNetMultiTransport::StartServer(const FListenParams& Params)
    {
        bool bAny = false;
        for (const TUniquePtr<INetworkTransport>& Transport : Transports)
        {
            bAny |= Transport->StartServer(Params);
        }
        return bAny;
    }

    FConnectionHandle FNetMultiTransport::ConnectToServer(const FConnectParams& Params)
    {
        LOG_ERROR("[Net] A transport listening on several backends cannot dial a host.");
        return FConnectionHandle::Invalid();
    }

    bool FNetMultiTransport::IsServer() const
    {
        for (const TUniquePtr<INetworkTransport>& Transport : Transports)
        {
            if (Transport->IsServer())
            {
                return true;
            }
        }
        return false;
    }

    uint32 FNetMultiTransport::ToOuter(int32 Index, FConnectionHandle Inner)
    {
        if (const uint32* Known = OuterByInner[Index].Find(Inner.Value))
        {
            return *Known;
        }
        const uint32 Outer = NextHandle;
        NextHandle = NextHandle == UINT32_MAX ? 1 : NextHandle + 1;
        OuterByInner[Index].Emplace(Inner.Value, Outer);
        Routes.Emplace(Outer, FRoute{ Index, Inner });
        return Outer;
    }

    void FNetMultiTransport::Forget(FConnectionHandle Connection)
    {
        if (const FRoute* Route = FindRoute(Connection))
        {
            OuterByInner[Route->Index].Remove(Route->Inner.Value);
            Routes.Remove(Connection.Value);
        }
    }

    void FNetMultiTransport::Disconnect(FConnectionHandle Connection, uint32 Reason, bool bForce)
    {
        const FRoute* Route = FindRoute(Connection);
        if (Route == nullptr)
        {
            return;
        }
        Transports[Route->Index]->Disconnect(Route->Inner, Reason, bForce);
        // A forced drop raises no event, so the handle goes now as it does in each backend.
        if (bForce)
        {
            Forget(Connection);
        }
    }

    bool FNetMultiTransport::Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode)
    {
        const FRoute* Route = FindRoute(Connection);
        return Route != nullptr && Transports[Route->Index]->Send(Route->Inner, Data, Size, Channel, Mode);
    }

    void FNetMultiTransport::Broadcast(const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode)
    {
        for (const TUniquePtr<INetworkTransport>& Transport : Transports)
        {
            Transport->Broadcast(Data, Size, Channel, Mode);
        }
    }

    void FNetMultiTransport::Service(TVector<FNetworkEvent>& OutEvents)
    {
        for (int32 Index = 0; Index < Transports.Num(); ++Index)
        {
            EventScratch.Reset();
            Transports[Index]->Service(EventScratch);
            for (FNetworkEvent& Event : EventScratch)
            {
                const uint32 Outer = ToOuter(Index, Event.Connection);
                if (Event.Type == ENetworkEventType::Disconnected)
                {
                    Forget(FConnectionHandle{ Outer });
                }
                Event.Connection = FConnectionHandle{ Outer };
                OutEvents.Add(Move(Event));
            }
        }
    }

    void FNetMultiTransport::Flush()
    {
        for (const TUniquePtr<INetworkTransport>& Transport : Transports)
        {
            Transport->Flush();
        }
    }

    EConnectionState FNetMultiTransport::GetConnectionState(FConnectionHandle Connection) const
    {
        const FRoute* Route = FindRoute(Connection);
        return Route != nullptr ? Transports[Route->Index]->GetConnectionState(Route->Inner) : EConnectionState::Disconnected;
    }

    uint32 FNetMultiTransport::GetReliableBacklogBytes(FConnectionHandle Connection) const
    {
        const FRoute* Route = FindRoute(Connection);
        return Route != nullptr ? Transports[Route->Index]->GetReliableBacklogBytes(Route->Inner) : 0;
    }

    FString FNetMultiTransport::GetRemoteAddress(FConnectionHandle Connection) const
    {
        const FRoute* Route = FindRoute(Connection);
        return Route != nullptr ? Transports[Route->Index]->GetRemoteAddress(Route->Inner) : FString();
    }

    FNetworkStats FNetMultiTransport::GetStats() const
    {
        FNetworkStats Total;
        for (const TUniquePtr<INetworkTransport>& Transport : Transports)
        {
            const FNetworkStats Stats = Transport->GetStats();
            Total.TotalSentBytes       += Stats.TotalSentBytes;
            Total.TotalReceivedBytes   += Stats.TotalReceivedBytes;
            Total.TotalSentPackets     += Stats.TotalSentPackets;
            Total.TotalReceivedPackets += Stats.TotalReceivedPackets;
            Total.IncomingBandwidth    += Stats.IncomingBandwidth;
            Total.OutgoingBandwidth    += Stats.OutgoingBandwidth;
        }
        return Total;
    }

    void FNetMultiTransport::GetConnectionStats(TVector<FConnectionStats>& OutStats) const
    {
        OutStats.Reset();
        for (int32 Index = 0; Index < Transports.Num(); ++Index)
        {
            Transports[Index]->GetConnectionStats(StatsScratch);
            for (FConnectionStats& Stats : StatsScratch)
            {
                if (const uint32* Outer = OuterByInner[Index].Find(Stats.ConnectionId))
                {
                    Stats.ConnectionId = *Outer;
                    OutStats.Add(Stats);
                }
            }
        }
    }
}
