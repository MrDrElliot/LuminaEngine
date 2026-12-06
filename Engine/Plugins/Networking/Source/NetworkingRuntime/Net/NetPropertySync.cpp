#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Config/NetworkSettings.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Net/NetMessages.h"
#include "Net/NetPrediction.h"
#include "Net/NetReplication.h"
#include "Net/NetSimulation.h"
#include "Net/NetWorldState.h"
#include "Net/ScriptRepState.h"
#include "Networking/NetworkEvents.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptNet.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Systems/ScriptSyncSystem.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
        // Writes the components and script fields the last collect left in the replication scratch.
        void WritePropertyUpdate(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity, uint32 Guid, TVector<uint8>& OutMsg)
        {
            FNetArchive Writer(OutMsg);
            Net::BindWriters(Writer, State);
            uint8 Type = static_cast<uint8>(ENetMessage::PropertyUpdate);
            Writer << Type;
            Net::WriteNetGuid(Writer, Guid);
            Net::WriteEntityComponents(Writer, Registry, Entity, &State.ReplicationScratch.Comps);
            Net::WriteEntityScripts(Writer, State.ReplicationScratch.Scripts);
        }

        // Seeds DiffState and appends a full PropertyUpdate to OutMsg, each only when given.
        void CollectBaseline(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity, uint32 Guid,
            FComponentRepState* DiffState, TVector<uint8>* OutMsg)
        {
            TVector<Net::FComponentRepOut>& Comps   = State.ReplicationScratch.Comps;
            TVector<Net::FScriptRepOut>&    Scripts = State.ReplicationScratch.Scripts;
            Net::CollectComponentFieldsInto(Registry, Entity, State, /*bBaseline*/true, DiffState, Comps);
            Net::CollectScriptFieldsInto(Registry, Entity, State, /*bBaseline*/true, DiffState, Scripts);
            if (OutMsg != nullptr)
            {
                WritePropertyUpdate(Registry, State, Entity, Guid, *OutMsg);
            }
        }

        void WritePropertyResync(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity, uint32 Guid, TVector<uint8>& OutMsg)
        {
            // No diff state, so the shared baseline every other client's deltas come from stays where it was.
            CollectBaseline(Registry, State, Entity, Guid, nullptr, nullptr);
            TVector<Net::FComponentRepOut>& Comps = State.ReplicationScratch.Comps;
            if (const FComponentRepState* Diff = Registry.TryGet<ECS::Read<FComponentRepState>>(Entity))
            {
                for (uint32 WireIndex : Diff->RemovedWireIndices)
                {
                    Net::FComponentRepOut& Removed = Comps.EmplaceGetRef();
                    Removed.WireIndex = WireIndex;
                    Removed.bRemoved  = true;
                    Removed.Block.Reset();
                }
            }
            WritePropertyUpdate(Registry, State, Entity, Guid, OutMsg);
        }

        // Diffs each dirty entity once for every client, then clears the tag. Each client's copy goes out in its property packets.
        void ReplicateDirtyProperties(ECS::FRegistry& Registry, FNetWorldState& State, double NowTime)
        {
            LUMINA_PROFILE_SCOPE();
            const int32 BudgetBytes = GetDefault<CNetworkSettings>()->MaxPropertyBytesPerTick;

            // Clearing the flag from entities that cannot replicate stops them re-evaluating every tick.
            struct FDirtyEntry { ECS::FEntity Entity; double LastTime; uint32 Guid; };
            TVector<FDirtyEntry> Dirty;
            {
                auto View = Registry.View<ECS::Read<SNetworkComponent>, FNetDirty>();
                for (ECS::FEntity Entity : View)
                {
                    const SNetworkComponent& Net = View.Get<ECS::Read<SNetworkComponent>>(Entity);
                    if (!Net.bReplicates || Net.NetGUID.Value == 0)
                    {
                        Registry.Remove<FNetDirty>(Entity);
                        continue;
                    }
                    const FComponentRepState* Cs = Registry.TryGet<ECS::Read<FComponentRepState>>(Entity);
                    Dirty.Emplace(Entity, Cs ? Cs->LastReplicatedTime : 0.0, Net.NetGUID.Value);
                }
            }

            // Oldest first with a GUID tie-break, so a backlog spreads across ticks without starving one.
            Algo::Sort(Dirty, [](const FDirtyEntry& A, const FDirtyEntry& B)
            {
                return (A.LastTime != B.LastTime) ? (A.LastTime < B.LastTime) : (A.Guid < B.Guid);
            });

            int32 BytesThisTick = 0;
            for (const FDirtyEntry& D : Dirty)
            {
                // Only sent entities Collect, so a deferred entity's change is never lost from the diff baseline.
                if (BudgetBytes > 0 && BytesThisTick >= BudgetBytes)
                {
                    break;
                }

                const ECS::FEntity Entity = D.Entity;
                const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);

                // Diff the native replicated component fields once (recipient-independent); updates the snapshot.
                FComponentRepState& CompDiff = Registry.GetOrEmplace<FComponentRepState>(Entity);

                // Parked across entities so a tick's worth of updates reuses one set of buffers.
                TVector<Net::FComponentRepOut>& Comps   = State.ReplicationScratch.Comps;
                TVector<Net::FScriptRepOut>&    Scripts = State.ReplicationScratch.Scripts;
                TVector<uint8>&                 Buffer  = State.ReplicationScratch.Buffer;
                Net::CollectComponentFieldsInto(Registry, Entity, State, /*bBaseline*/false, &CompDiff, Comps);
                const bool bHeldBack = Net::CollectScriptFieldsInto(Registry, Entity, State, /*bBaseline*/false, &CompDiff, Scripts);
                // Waiting on a rate-limited field with nothing else to say, so this tick sends nothing at all.
                if (bHeldBack && Comps.IsEmpty() && Scripts.IsEmpty())
                {
                    continue;
                }

                // Written once and copied only to clients that hold the entity, which happens after relevancy runs.
                Buffer.Reset();
                WritePropertyUpdate(Registry, State, Entity, Net.NetGUID.Value, Buffer);
                const int32 Before = State.PendingPropertyBytes.Num();
                Net::AppendFramedMessage(State.PendingPropertyBytes, Buffer.GetData(), static_cast<SIZE_T>(Buffer.Num()));
                const uint32 Framed = static_cast<uint32>(State.PendingPropertyBytes.Num() - Before);
                State.PendingProperties.Emplace(Net.NetGUID.Value, static_cast<uint32>(Before), Framed);
                BytesThisTick += static_cast<int32>(Framed);

                CompDiff.LastReplicatedTime = NowTime; // mark sent -> drives the oldest-first fairness above
                if (!bHeldBack)
                {
                    Registry.Remove<FNetDirty>(Entity); // sent this tick; deferred entities keep the flag
                }
                ++State.Stats.PropertyUpdatesSent;
            }

            LUMINA_PROFILE_VALUE("Net/DirtyEntities",  Dirty.Num());
            LUMINA_PROFILE_VALUE("Net/DirtyPropBytes", BytesThisTick);
        }

        // False when the entity has not spawned here yet or a reference's export has not arrived, so the host should send it again.
        bool ApplyPropertyUpdate(ECS::FRegistry& Registry, FNetWorldState& State, uint32 SenderConn, const uint8* Data, SIZE_T Size)
        {
            LUMINA_PROFILE_SCOPE();
            FNetArchive Reader(Data, Size);
            uint8 Type = 0;
            Reader << Type;
            const uint32 Guid = Net::ReadNetGuid(Reader);
            if (Reader.HasError())
            {
                return true;
            }
            const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
            if (Entity == ECS::NullEntity)
            {
                return false;
            }
            if (!Registry.IsValid(Entity))
            {
                return true;
            }

            Net::BindReaders(Reader, State, SenderConn);
            Net::ReadEntityComponents(Reader, Registry, State, Entity);
            if (!Reader.HasError() && Registry.IsValid(Entity))
            {
                Net::ReadEntityScripts(Reader, Registry, Entity);
            }
            if (Registry.IsValid(Entity))
            {
                SNetReplicatedEvent Replicated;
                Replicated.Entity = Entity;
                ECS::SendEventIfRead(State.Events, Replicated);
            }
            return !Reader.bUnresolvedReference;
        }

        void ApplyPropertyPacket(ECS::FRegistry& Registry, FNetWorldState& State, uint32 SenderConn, const uint8* Data, SIZE_T Size)
        {
            uint32 Seq = 0;
            const SIZE_T Start = NetProperties::ReadPacketHeader(Data, Size, Seq);
            if (Start == 0 || Seq < State.PropertyAcks.Floor)
            {
                return;
            }

            // Left unacknowledged when anything in it could not land, so the host sends those entities' current state again.
            bool bLanded = true;
            Net::ForEachFramedMessage(Data + Start, Size - Start, [&](const uint8* Msg, SIZE_T MsgSize)
            {
                if (MsgSize > 0 && static_cast<ENetMessage>(Msg[0]) == ENetMessage::PropertyUpdate)
                {
                    bLanded &= ApplyPropertyUpdate(Registry, State, SenderConn, Msg, MsgSize);
                }
            });
            if (bLanded)
            {
                NetProperties::NoteReceived(State.PropertyAcks, Seq);
            }
        }

        void MarkSyncChanges(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            LUMINA_PROFILE_SCOPE();
            const ECS::FSparseSet* Networked = Registry.FindStorage(static_cast<uint32>(ECS::GetComponentTypeID<SNetworkComponent>()));
            const uint32 Since = State.SyncChangeTick;
            State.SyncChangeTick = ECS::FSparseSet::AdvanceChangeTick();
            if (Networked == nullptr || Networked->GetDenseSize() == 0)
            {
                return;
            }

            const TVector<int32>& TypeIdToIndex = State.ReplTypes.TypeIdToIndex;
            if (State.SyncWriteEpochs.Num() < TypeIdToIndex.Num())
            {
                State.SyncWriteEpochs.SetNum(TypeIdToIndex.Num(), ~0ull);
            }

            TVector<ECS::FEntity>& Changed = State.SyncChangeScratch;
            Changed.Reset();
            for (int32 TypeID = 0; TypeID < TypeIdToIndex.Num(); ++TypeID)
            {
                ECS::FSparseSet* Pool = TypeIdToIndex[TypeID] >= 0 ? Registry.FindStorage(static_cast<uint32>(TypeID)) : nullptr;
                if (Pool == nullptr)
                {
                    continue;
                }
                // Tracking stamps the whole pool at once, so the first scan of a pool sends everything it holds.
                if (!Pool->IsTrackingChanges())
                {
                    Pool->TrackChanges();
                }
                const uint64 Epoch = Pool->GetWriteEpoch();
                if (State.SyncWriteEpochs[TypeID] == Epoch)
                {
                    continue;
                }
                State.SyncWriteEpochs[TypeID] = Epoch;

                const ECS::FEntity* Dense = Pool->GetDenseData();
                const uint32*       Ticks = Pool->GetChangeTickData();
                const uint32        TickSince = Pool->ClampSince(Since);
                for (int32 Index = 0; Index < Pool->GetDenseSize(); ++Index)
                {
                    const ECS::FEntity Entity = Dense[Index];
                    if (!Entity.IsTombstone() && ECS::FSparseSet::IsNewerTick(Ticks[Index], TickSince)
                        && Networked->Contains(Entity))
                    {
                        Changed.Add(Entity);
                    }
                }
            }

            for (ECS::FEntity Entity : Changed)
            {
                if (!Registry.HasAll<FNetDirty>(Entity))
                {
                    Registry.Emplace<FNetDirty>(Entity);
                }
            }
        }

        void SeedDirtyBaselines(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            TVector<ECS::FEntity> Dirty;
            for (ECS::FEntity Entity : Registry.View<FNetDirty>())
            {
                Dirty.Add(Entity);
            }
            TVector<Net::FComponentRepOut>& Comps   = State.ReplicationScratch.Comps;
            TVector<Net::FScriptRepOut>&    Scripts = State.ReplicationScratch.Scripts;
            for (ECS::FEntity Entity : Dirty)
            {
                if (Registry.HasAll<SNetworkComponent>(Entity))
                {
                    FComponentRepState& Diff = Registry.GetOrEmplace<FComponentRepState>(Entity);
                    Net::CollectComponentFieldsInto(Registry, Entity, State, /*bBaseline*/false, &Diff, Comps);
                    if (Net::CollectScriptFieldsInto(Registry, Entity, State, /*bBaseline*/false, &Diff, Scripts))
                    {
                        continue;
                    }
                }
                Registry.Remove<FNetDirty>(Entity);
            }
        }

        // CScriptSyncSystem compares Sync fields only where this marks the entity networked, so a standalone script costs it nothing.
        void TrackScriptSync(ECS::FRegistry& Registry)
        {
            TVector<ECS::FEntity> Untracked;
            Registry.View<ECS::Read<SEntityScriptComponent>, ECS::Read<SNetworkComponent>>(ECS::TExclude<FScriptSyncState>{}).ForEachEntity([&](ECS::FEntity Entity) { Untracked.Add(Entity); });
            for (ECS::FEntity Entity : Untracked)
            {
                Registry.Emplace<FScriptSyncState>(Entity);
            }
        }
    }
}
