#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Object.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Net/NetCountingTransport.h"
#include "Net/NetPrediction.h"
#include "Net/NetReplication.h"
#include "Net/NetSimulation.h"
#include "Net/NetWorldState.h"
#include "Net/INetworkTransport.h"
#include "Networking/NetMessages.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptNet.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Systems/SystemContext.h"
#include "World/World.h"
#include "World/WorldContext.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
        void ReceiveScriptRpc(ECS::FRegistry& Registry, FNetWorldState& State, bool bServer, uint32 Sender, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8 Type = 0;
            Reader << Type;
            const uint32 Guid = Net::ReadNetGuid(Reader);
            FScriptRpcCall Call;
            const bool bWhole = Call.Serialize(Reader);
            const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
            CWorld* const* World = Registry.Ctx().Find<CWorld*>();
            if (!bWhole || World == nullptr || Entity == ECS::NullEntity || !Registry.IsValid(Entity))
            {
                return;
            }

            // Queued, never run here, so a script's RPC body always runs at the sync point after this system.
            if (!bServer)
            {
                ScriptNet::QueueRpc(**World, Entity, Call.ScriptIndex, Call.RpcId, Call.Caller, Move(Call.Payload));
                return;
            }

            const SNetworkComponent* Net = Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity);
            const uint32 Owner = Net != nullptr ? Net->OwningConnectionId : 0u;
            Call.Caller = Sender;
            if (ScriptNet::AcceptRpc(**World, Entity, Owner, Call))
            {
                SendToClients(State, Guid, Owner, Call);
            }
        }

        void SendToClients(FNetWorldState& State, uint32 Guid, uint32 Owner, FScriptRpcCall& Call)
        {
            TVector<uint8> Message;
            Net::AppendScriptRpc(Message, Guid, Call);

            const bool bToOwner = Call.Target == ERpcTarget::Owner;
            const TSpan<const uint32> Clients = bToOwner ? TSpan<const uint32>(&Owner, 1) : TSpan<const uint32>(State.ReadyClientIds);
            bool bMissed = false;
            {
                TScopeLock Scope(State.MessageLock);
                for (const uint32 Client : Clients)
                {
                    if (Client == Call.Caller || !HasJoined(State, Client))
                    {
                        continue;
                    }
                    if (State.HoldsEntity(Client, Guid))
                    {
                        (Call.IsReliable() ? State.PendingMessages : State.PendingUnreliable)[Client].Append(Message);
                    }
                    else
                    {
                        bMissed = true;
                    }
                }
            }
            if (bMissed && Call.IsReliable() && Guid >= NetGUID_DynamicStart)
            {
                State.MissedCalls.Add(FNetMissedCall{ Guid, Call.Caller, bToOwner ? Owner : 0u, State.RelevancyTick, Move(Message) });
            }
        }

        void SendEarlyCalls(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            for (FNetEarlyCall& Early : State.EarlyCalls)
            {
                const SNetworkComponent* Net = Registry.IsValid(Early.Entity) ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Early.Entity) : nullptr;
                if (Net != nullptr && Net->NetGUID.IsValid())
                {
                    SendToClients(State, Net->NetGUID.Value, Net->OwningConnectionId, Early.Call);
                }
            }
            State.EarlyCalls.Reset();
        }

        void ApplyEventMessage(FNetWorldState& State, uint32 Sender, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            Net::BindEntityIds(Reader, State);
            uint8 Type = 0;
            Reader << Type;
            NetMessages::Read(Reader, *State.Events, Sender);
        }

        void SendBatch(FNetWorldState& State, uint32 Connection, TVector<uint8>& Batch, uint8 Channel, ESendMode Mode)
        {
            if (!Batch.IsEmpty())
            {
                State.Transport->Send(FConnectionHandle{ Connection }, Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), Channel, Mode);
                Batch.Reset();
            }
        }

        void FlushMessages(FNetWorldState& State, uint32 Connection)
        {
            TScopeLock Scope(State.MessageLock);
            if (TVector<uint8>* Batch = State.PendingMessages.Find(Connection))
            {
                SendBatch(State, Connection, *Batch, 0, ESendMode::Reliable);
            }
        }

        void FlushMessages(FNetWorldState& State)
        {
            TScopeLock Scope(State.MessageLock);
            for (auto& [Connection, Batch] : State.PendingMessages)
            {
                SendBatch(State, Connection, Batch, 0, ESendMode::Reliable);
            }
            for (auto& [Connection, Batch] : State.PendingUnreliable)
            {
                SendBatch(State, Connection, Batch, 1, ESendMode::UnreliableSequenced);
            }
        }
    }
}
