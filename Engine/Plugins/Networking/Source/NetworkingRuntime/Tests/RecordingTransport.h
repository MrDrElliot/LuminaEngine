#pragma once

#include "Net/INetworkTransport.h"

namespace Lumina
{
    // Reaches nobody, and keeps what a test's peer sent and which connections it closed.
    struct FRecordingTransport final : INetworkTransport
    {
        TVector<TVector<uint8>> Sent;
        TVector<ESendMode>      Modes; // of each one in Sent
        TVector<uint32>         To;
        TVector<uint32>         CloseReasons;

        bool StartServer(const FListenParams&) override { return false; }
        FConnectionHandle ConnectToServer(const FConnectParams&) override { return {}; }
        bool IsServer() const override { return false; }
        void Disconnect(FConnectionHandle, uint32 Reason, bool) override { CloseReasons.Add(Reason); }
        void Service(TVector<FNetworkEvent>&) override {}
        EConnectionState GetConnectionState(FConnectionHandle) const override { return EConnectionState::Connected; }

        bool Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8, ESendMode Mode) override
        {
            const uint8* Bytes = static_cast<const uint8*>(Data);
            Sent.Add(TVector<uint8>(Bytes, Bytes + Size));
            Modes.Add(Mode);
            To.Add(Connection.Value);
            return true;
        }
    };
}
