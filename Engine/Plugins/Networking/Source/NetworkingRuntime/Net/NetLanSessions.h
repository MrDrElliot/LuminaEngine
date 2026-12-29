#pragma once

#include "Net/NetSessionService.h"

namespace Lumina
{
    // Sessions on the local network. A host answers broadcast queries on the discovery port, and a search is one such query and the answers that come back.
    class FNetLanSessions final : public INetSessionService
    {
    public:

        ~FNetLanSessions() override;

        FStringView GetName() const override { return "Lan"; }
        void Publish(const SNetSessionSettings& Settings, const SNetSessionInfo& Session, uint16 HostPort) override;
        void Unpublish() override;
        ENetSessionListing GetListing() const override { return Listing; }
        bool StartSearch() override;
        bool IsSearching() const override { return SearchSocket != NoSocket; }
        void AppendFound(TVector<SNetSessionInfo>& OutSessions) const override;

        void Tick();

    private:

        // ENet's socket handle, kept as a plain integer so this header needs none of ENet.
        using FSocket = uint64;
        static constexpr FSocket NoSocket = ~FSocket(0);

        static FSocket OpenSocket(uint16 Port, bool bBroadcast);
        static void CloseSocket(FSocket& Socket);

        void AnswerQueries();
        void SendQuery();
        void CollectAnswers();

        SNetSessionInfo             Listed;
        ENetSessionListing          Listing = ENetSessionListing::None;
        uint16                      ListedPort = 0;
        FSocket                     ListenSocket = NoSocket;

        // Which game and build this is, taken as a socket opens so a query costs no walk of the types.
        uint32                      GameKey = 0;

        FSocket                     SearchSocket = NoSocket;
        TVector<SNetSessionInfo>    Found;
        double                      SearchStarted = 0.0;
        double                      QuerySent = 0.0;
        uint32                      QueryNonce = 0;
        int32                       QueriesSent = 0;

        TVector<uint8>              Scratch;
    };
}
