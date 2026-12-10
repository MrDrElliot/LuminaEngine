#pragma once

#include "World/ECS/Registry.h"


#include "Networking/INetworkRuntime.h"
#include "Net/NetMessages.h"
#include "Net/NetSessions.h"
#include "Net/NetTravel.h"

namespace Lumina
{
    class FNetLoadBotSwarm;
    class INetTransportProvider;
    struct FWorldContext;

    // Lumina's own netcode behind the engine's networking interface, which only ever sees INetworkRuntime.
    class FLuminaNetworkRuntime final : public INetworkRuntime
    {
    public:

        NETWORKINGRUNTIME_API static FLuminaNetworkRuntime& Get();

        // A plugin's backend, held until it unregisters, and a name already taken is refused so two plugins never fight over one backend.
        NETWORKINGRUNTIME_API void RegisterTransportProvider(INetTransportProvider* Provider);
        NETWORKINGRUNTIME_API void UnregisterTransportProvider(INetTransportProvider* Provider);
        NETWORKINGRUNTIME_API INetTransportProvider* FindTransportProvider(FStringView Name) const;

        // Somewhere besides the local network to list and find sessions, held until it unregisters.
        NETWORKINGRUNTIME_API void RegisterSessionService(INetSessionService* Service);
        NETWORKINGRUNTIME_API void UnregisterSessionService(INetSessionService* Service);

        // ENet unless a provider claims the address.
        TUniquePtr<INetworkTransport> CreateClientTransport(FStringView Host);

        // ENet, plus every provider that also listens for this world, so one host takes LAN and Steam players together.
        TUniquePtr<INetworkTransport> CreateServerTransport(const FWorldContext* Context);

        void Initialize() override;
        void Shutdown() override;
        void Update() override;


        int32 GetConnectedClientCount(const CWorld* World) const override;
        void OnWorldTraveling(CWorld* OldWorld, CWorld* NewWorld, ENetMode NewMode) override;

        // What the world World replaced left it across the map change. False when it starts with nothing.
        bool TakeTravelCarry(const CWorld* World, FNetTravelCarry& OutCarry);

        void OnWorldEntitiesLoaded(CWorld* World) override;
        void OnEntityAttachmentChanged(CWorld* World, ECS::FEntity Entity) override;
        void OnLevelInstantiated(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities) override;
        void OnLevelUnloading(CWorld* World, ECS::FEntity Instance, TSpan<const ECS::FEntity> Entities) override;

        uint32 GetLocalConnectionId(const CWorld* World) const override;
        void GetConnectionIds(const CWorld* World, TVector<uint32>& OutIds) const override;
        FString GetConnectionAddress(const CWorld* World, uint32 ConnectionId) const override;
        uint32 GetConnectionPing(const CWorld* World, uint32 ConnectionId) const override;
        FString GetConnectionOption(const CWorld* World, uint32 ConnectionId, FStringView Key) const override;
        bool KickConnection(CWorld* World, uint32 ConnectionId, bool bBan) override;

        // A client world lost or never reached its host, which ends the session it joined to get there.
        void OnLeftHost() { Sessions.LeaveJoined(); }

        // Whether the host refuses the player at Host, the machine or account part of an address.
        bool IsBanned(FStringView Host) const;
        bool IsEntityNetworked(const CWorld* World, ECS::FEntity Entity) const override;
        uint32 GetEntityOwner(const CWorld* World, ECS::FEntity Entity) const override;
        bool SetEntityOwner(CWorld* World, ECS::FEntity Entity, uint32 ConnectionId) override;
        bool StartSimulationSession(CWorld* World, const CStruct* InputStruct, uint64 Seed) override;
        void MarkEntityDirty(CWorld* World, ECS::FEntity Entity) override;
        void TearOff(CWorld* World, ECS::FEntity Entity) override;
        uint32 EntityToNetId(const CWorld* World, ECS::FEntity Entity) const override;
        ECS::FEntity NetIdToEntity(const CWorld* World, uint32 NetId) const override;
        bool SendScriptRpc(CEntityScript* Script, uint32 RpcId, ERpcTarget Target, uint8 Flags,
            const uint8* Payload, uint32 PayloadSize) override;
        bool IsJoined(const CWorld* World) const override;
        ECS::FEntity FindOwnedPawn(const CWorld* World, uint32 ConnectionId) const override;
        void BindEntityIds(const CWorld* World, FNetArchive& Ar) const override;
        uint32 PredictSpawn(CWorld* World, ECS::FEntity StandIn, bool bKeepStandIn) override;
        void ConfirmPredictedSpawn(CWorld* World, ECS::FEntity Entity, uint32 ConnectionId, uint32 Key) override;
        bool SendNetMessage(CWorld* World, ENetMessageTarget Target, uint32 Connection, ECS::FComponentTypeID TypeID, const void* Message) override;
        void RegisterScriptNetMessage(ECS::FComponentTypeID TypeID, uint32 SenderOffset, TSpan<const uint32> EntityOffsets) override;

        bool CreateSession(CWorld* World, const SNetSessionSettings& Settings) override;
        void LeaveSession() override;
        const SNetSessionInfo* GetSession() const override;
        bool FindSessions(FStringView Service) override;
        bool IsFindingSessions() const override;
        TSpan<const SNetSessionInfo> GetFoundSessions() const override;
        bool JoinSession(CWorld* World, const SNetSessionInfo& Session, FStringView Options) override;

        const FScriptNetMessages& GetScriptNetMessages() const { return ScriptNetMessages; }

    private:

        TUniquePtr<FNetLoadBotSwarm>    BotSwarm;
        FScriptNetMessages              ScriptNetMessages;
        TVector<INetTransportProvider*> TransportProviders;
        FNetSessions                    Sessions;

        // Keyed by the world that takes it, so several worlds traveling in one frame each get their own.
        THashMap<const CWorld*, FNetTravelCarry> TravelCarries;

        // Kept for the run and across map changes, so a banned player cannot rejoin on the next map.
        TVector<FString> BannedHosts;

        // Reused by ping queries, which a scoreboard asks every frame.
        mutable TVector<FConnectionStats> StatsScratch;
    };
}
