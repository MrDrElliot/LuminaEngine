#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Object.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Net/NetCountingTransport.h"
#include "Net/NetMessages.h"
#include "Net/NetPrediction.h"
#include "Net/NetReplication.h"
#include "Net/NetSimulation.h"
#include "Net/NetWorldState.h"
#include "Networking/INetworkTransport.h"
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
        // The server always trusts its own idea of the sender, never the caller id a client wrote.
        void ReceiveScriptRpc(ECS::FRegistry& Registry, FNetWorldState& State, bool bServer, uint32 Sender, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8 Type = 0, TargetByte = 0, Flags = 0;
            Reader << Type;
            const uint32 Guid        = Net::ReadNetGuid(Reader);
            const uint32 ScriptIndex = ReadVarUInt(Reader);
            const uint32 RpcId       = ReadVarUInt(Reader);
            Reader << TargetByte;
            Reader << Flags;
            const uint32 Caller      = ReadVarUInt(Reader);
            const uint32 PayloadSize = ReadVarUInt(Reader);
            if (Reader.HasError() || PayloadSize > Net::MaxFramedMessageSize)
            {
                return;
            }

            TVector<uint8> Payload(PayloadSize);
            if (PayloadSize > 0)
            {
                Reader.Serialize(Payload.GetData(), static_cast<int64>(PayloadSize));
                if (Reader.HasError())
                {
                    return;
                }
            }

            const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
            if (Entity == ECS::NullEntity || !Registry.IsValid(Entity))
            {
                return;
            }
            CEntityScript* Script = Net::GetScriptAt(Registry, Entity, ScriptIndex);
            if (Script == nullptr)
            {
                return;
            }

            // Queued, never run here, so a script's RPC body always runs at the sync point after this system.
            auto Queue = [&](uint32 From)
            {
                if (CWorld* World = Script->GetWorld())
                {
                    ScriptNet::QueueRpc(*World, Entity, ScriptIndex, RpcId, From, Move(Payload));
                }
            };

            if (!bServer)
            {
                Queue(Caller);
                return;
            }

            ERpcTarget Target = ERpcTarget::Broadcast;
            if (!ScriptNet::FindRpcTarget(Script, RpcId, Target) || Target != static_cast<ERpcTarget>(TargetByte))
            {
                return;
            }
            const bool bReliable = (Flags & static_cast<uint8>(ENetFlags::Unreliable)) == 0;
            auto Relay = [&](uint32 Connection)
            {
                TVector<uint8>& Batch = bReliable ? State.PendingRpcReliable[Connection] : State.PendingRpcUnreliable[Connection];
                Net::AppendScriptRpc(Batch, Guid, ScriptIndex, RpcId, Target, Flags, Sender, Payload.GetData(), PayloadSize);
            };

            switch (Target)
            {
            case ERpcTarget::Host:
                Queue(Sender);
                break;
            case ERpcTarget::Broadcast:
                for (uint32 Connection : State.ReadyClientIds)
                {
                    if (Connection != Sender && State.HoldsEntity(Connection, Guid))
                    {
                        Relay(Connection);
                    }
                }
                Queue(Sender);
                break;
            case ERpcTarget::Owner:
            {
                const SNetworkComponent* Net = Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity);
                const uint32 Owner = Net != nullptr ? Net->OwningConnectionId : 0u;
                if (Owner == 0)
                {
                    Queue(Sender);
                }
                else if (Owner != Sender)
                {
                    Relay(Owner);
                }
                break;
            }
            }
        }

        void FlushRpcs(FNetWorldState& State)
        {
            {
                TScopeLock Scope(State.MessageLock);
                for (auto& [Connection, Batch] : State.PendingMessages)
                {
                    if (!Batch.IsEmpty())
                    {
                        State.Transport->Send(FConnectionHandle{ Connection }, Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), 0, ESendMode::Reliable);
                        Batch.Reset();
                    }
                }
            }
            for (auto& [Connection, Batch] : State.PendingRpcReliable)
            {
                if (!Batch.IsEmpty())
                {
                    State.Transport->Send(FConnectionHandle{ Connection }, Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), 0, ESendMode::Reliable);
                    Batch.Reset();
                }
            }
            for (auto& [Connection, Batch] : State.PendingRpcUnreliable)
            {
                if (!Batch.IsEmpty())
                {
                    State.Transport->Send(FConnectionHandle{ Connection }, Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), 1, ESendMode::UnreliableSequenced);
                    Batch.Reset();
                }
            }
        }
    }
}
