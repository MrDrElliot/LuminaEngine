#include "Networking/INetworkRuntime.h"

#include "Core/Engine/Engine.h"
#include "Core/Engine/EngineURL.h"
#include "Log/Log.h"
#include "Networking/NetBackend.h"
#include "Networking/NetMessages.h"
#include "Scripting/ScriptNet.h"
#include "World/ECS/EventQueue.h"
#include "World/World.h"
#include "World/WorldContext.h"

namespace Lumina
{
    namespace
    {
        // Null until a netcode plugin installs its own.
        INetworkRuntime* GNetworkRuntime = nullptr;

        // Stands in while no plugin is installed. Each world is answered by the project's CNetBackend, or as standalone when it has none.
        class FProjectNetworkRuntime final : public INetworkRuntime
        {
        public:

            bool OpenWorld(CWorld* World) override
            {
                CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr && Backend->Open(*World->GetWorldContext());
            }

            int32 GetConnectedClientCount(const CWorld* World) const override
            {
                const CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr ? static_cast<int32>(Backend->GetClients().Num()) : 0;
            }

            uint32 GetLocalConnectionId(const CWorld* World) const override
            {
                const CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr ? Backend->GetLocalConnection() : 0u;
            }

            void GetConnectionIds(const CWorld* World, TVector<uint32>& OutIds) const override
            {
                if (const CNetBackend* Backend = BackendOf(World))
                {
                    OutIds = Backend->GetClients();
                }
            }

            uint32 GetConnectionPing(const CWorld* World, uint32 ConnectionId) const override
            {
                CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr ? static_cast<uint32>(Math::Max(Backend->GetPing(ConnectionId), 0)) : 0u;
            }

            bool KickConnection(CWorld* World, uint32 ConnectionId, bool bBan) override
            {
                CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr && Backend->Refuse(ConnectionId, bBan ? ENetLeaveReason::Banned : ENetLeaveReason::Kicked);
            }

            FString GetConnectionAddress(const CWorld* World, uint32 ConnectionId) const override
            {
                CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr ? FURL::Parse(Backend->GetClientAddress(ConnectionId)).Host : FString();
            }

            FString GetConnectionOption(const CWorld* World, uint32 ConnectionId, FStringView Key) const override
            {
                CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr ? FURL::Parse(Backend->GetClientAddress(ConnectionId)).GetOption(Key) : FString();
            }

            uint32 PredictSpawn(CWorld* World, ECS::FEntity StandIn, bool bKeepStandIn) override
            {
                if (IsJoined(World))
                {
                    LOG_WARN_ONCE("[Net] PredictSpawn is part of the Networking plugin, so on a network backend a client's stand-in is never confirmed.");
                }
                return 0;
            }

            bool TransferConnection(CWorld* World, uint32 ConnectionId, FStringView Address) override
            {
                CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr && Backend->SendTransfer(ConnectionId, Address);
            }

            bool IsEntityNetworked(const CWorld* World, ECS::FEntity Entity) const override
            {
                return EntityToNetId(World, Entity) != 0;
            }

            uint32 GetEntityOwner(const CWorld* World, ECS::FEntity Entity) const override
            {
                const CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr ? Backend->GetOwner(Entity) : 0u;
            }

            bool SetEntityOwner(CWorld* World, ECS::FEntity Entity, uint32 ConnectionId) override
            {
                CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr && Backend->SetOwner(Entity, ConnectionId);
            }

            void MarkEntityDirty(CWorld* World, ECS::FEntity Entity) override
            {
                if (CNetBackend* Backend = BackendOf(World))
                {
                    Backend->MarkDirty(Entity);
                }
            }

            void TearOff(CWorld* World, ECS::FEntity Entity) override
            {
                if (CNetBackend* Backend = BackendOf(World))
                {
                    Backend->TearOff(Entity);
                }
            }

            uint32 EntityToNetId(const CWorld* World, ECS::FEntity Entity) const override
            {
                const CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr ? Backend->FindNetId(Entity) : 0u;
            }

            ECS::FEntity NetIdToEntity(const CWorld* World, uint32 NetId) const override
            {
                const CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr ? Backend->FindEntity(NetId) : ECS::NullEntity;
            }

            bool SendNetMessage(CWorld* World, ENetMessageTarget Target, uint32 Connection, ECS::FComponentTypeID TypeID, const void* Message) override
            {
                if (CNetBackend* Backend = BackendOf(World))
                {
                    return Backend->SendNetMessage(Target, Connection, TypeID, Message);
                }
                // The world is its own host, so a message for the host or everyone simply lands here.
                const bool bHere = NetMessages::IsForHost(Target, Connection);
                if (bHere)
                {
                    NetMessages::Deliver(World->GetEventQueues(), TypeID, Message, 0);
                }
                return bHere;
            }

            bool SendScriptRpc(CWorld* World, ECS::FEntity Entity, FScriptRpcCall& Call) override
            {
                CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr && Backend->SendRpc(Entity, Call);
            }

            bool IsJoined(const CWorld* World) const override
            {
                const CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr && Backend->IsJoined();
            }

            ECS::FEntity FindOwnedPawn(const CWorld* World, uint32 ConnectionId) const override
            {
                const CNetBackend* Backend = BackendOf(World);
                return Backend != nullptr ? Backend->FindOwnedPawn(ConnectionId) : ECS::NullEntity;
            }

            void BindEntityIds(const CWorld* World, FNetArchive& Ar) const override
            {
                if (const CNetBackend* Backend = BackendOf(World))
                {
                    Backend->BindEntityIds(Ar);
                }
            }

            bool CreateSession(CWorld*, const SNetSessionSettings&) override { return RefuseSessions(); }
            bool FindSessions(FStringView) override { return RefuseSessions(); }
            bool JoinSession(CWorld*, const SNetSessionInfo&, FStringView) override { return RefuseSessions(); }

        private:

            static CNetBackend* BackendOf(const CWorld* World)
            {
                const FWorldContext* Context = World != nullptr ? World->GetWorldContext() : nullptr;
                return Context != nullptr ? Context->Backend.Get() : nullptr;
            }

            static bool RefuseSessions()
            {
                LOG_WARN_ONCE("[Net] Sessions are part of the Networking plugin, which is disabled.");
                return false;
            }
        };
    }

    INetworkRuntime* SetNetworkRuntime(INetworkRuntime* Runtime)
    {
        INetworkRuntime* const Previous = GNetworkRuntime;
        GNetworkRuntime = Runtime;
        return Previous;
    }

    INetworkRuntime& GetNetworkRuntime()
    {
        // Holds no state, so every world shares it.
        static FProjectNetworkRuntime ProjectRuntime;
        return GNetworkRuntime != nullptr ? *GNetworkRuntime : ProjectRuntime;
    }

    bool HasNetworkRuntime()
    {
        return GNetworkRuntime != nullptr;
    }

    void FollowTransfer(CWorld* World, FStringView Address)
    {
        // Only another host, so a server can never have a player open a local level or start hosting.
        const FURL URL = FURL::Parse(Address);
        if (URL.IsClient() && !URL.bListen && Global::GEngine != nullptr)
        {
            LOG_DISPLAY("[Net][Client] The host is sending this player on to {}:{}", *URL.Host, URL.Port);
            Global::GEngine->OpenLevel(URL, World);
        }
    }
}
