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

        TVector<uint32> ClientsReachedBy(const FNetWorldState& State, const FNetMessageRoute& Route)
        {
            TVector<uint32> Reached = State.ReadyClientIds;
            Reached.RemoveAll([&](uint32 Client)
            {
                const uint32* Record = State.OwnerToRecord.Find(Client);
                return Record != nullptr && *Record < State.Extract.Num() && !Route.Reaches(State.Extract.WorldPos[*Record]);
            });
            return Reached;
        }

        bool QueueEventMessage(FNetWorldState& State, TSpan<const uint32> Connections, bool bReliable, ECS::FComponentTypeID TypeID, const void* Message)
        {
            const bool bHost = !State.ServerConnection.IsValid();
            uint32 NewestNamed = 0;
            TVector<uint8> Bytes;
            FNetArchive Writer(Bytes);
            Net::BindEntityIds(Writer, State);
            if (bHost)
            {
                Writer.EntityToNetGUID = [&](uint32 Raw)
                {
                    const uint32 Guid = NameEntity(State, static_cast<ECS::FEntity>(Raw));
                    NewestNamed = Math::Max(NewestNamed, Guid);
                    return Guid;
                };
            }
            uint8 Type = static_cast<uint8>(ENetMessage::EventMessage);
            Writer << Type;
            if (!NetMessages::Write(Writer, TypeID, Message))
            {
                return false;
            }
            if (static_cast<SIZE_T>(Bytes.Num()) > Net::MaxFramedMessageSize)
            {
                LOG_WARN("[Net] {} takes {} bytes and a net message holds {}, so it was not sent.",
                    *ECS::FComponentTypeRegistry::Get().GetInfo(TypeID).Name.ToString(), Bytes.Num(), Net::MaxFramedMessageSize);
                return false;
            }
            for (const uint32 Connection : Connections)
            {
                Net::AppendFramedMessage((bReliable ? State.PendingMessages : State.PendingUnreliable)[Connection], Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));

                // Clients take turns being serviced, and one not told of the entity yet would read the message as naming nothing.
                if (FNetClientView* View = bHost ? State.ClientViews.Find(Connection) : nullptr; View != nullptr && NewestNamed >= View->UnseenGuid)
                {
                    View->NextServiceTime = Math::Max(View->LastServiceTime, 0.0);
                }
            }
            return true;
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
            if (TVector<uint8>* Batch = State.PendingMessages.Find(Connection))
            {
                SendBatch(State, Connection, *Batch, 0, ESendMode::Reliable);
            }
        }

        void FlushMessages(FNetWorldState& State)
        {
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
