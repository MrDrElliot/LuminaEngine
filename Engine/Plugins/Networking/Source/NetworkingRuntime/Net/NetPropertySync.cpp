#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Net/NetPrediction.h"
#include "Net/NetReplication.h"
#include "Net/NetSimulation.h"
#include "Net/NetWorldState.h"
#include "Net/ScriptRepState.h"
#include "Networking/NetworkEvents.h"
#include "Platform/Time/PlatformTime.h"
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

        void WriteStateSince(ECS::FRegistry& Registry, const FNetWorldState& State, uint32 Guid, uint32 Since, TVector<uint8>& OutMsg)
        {
            const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
            const FComponentRepState* Sent = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<FComponentRepState>>(Entity) : nullptr;
            if (Sent == nullptr)
            {
                return;
            }
            FNetArchive Writer(OutMsg);
            uint8 Type = static_cast<uint8>(ENetMessage::PropertyUpdate);
            Writer << Type;
            Net::WriteNetGuid(Writer, Guid);
            Net::WriteEntitySince(Writer, Registry, Entity, *Sent, Since);
        }

        // Diffs each dirty entity once for every client, then clears the tag. What each client is told of it is up to its own budget.
        void ReplicateDirtyProperties(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            LUMINA_PROFILE_SCOPE();
            State.ChangedGuids.Reset();
            ++State.PropertyChange;

            TVector<ECS::FEntity>& Dirty = State.DirtyScratch;
            Dirty.Reset();
            for (ECS::FEntity Entity : Registry.View<ECS::Read<SNetworkComponent>, ECS::Read<FNetDirty>>())
            {
                Dirty.Add(Entity);
            }

            // Parked across entities so a tick's worth of updates reuses one set of buffers.
            TVector<Net::FComponentRepOut>& Comps   = State.ReplicationScratch.Comps;
            TVector<Net::FScriptRepOut>&    Scripts = State.ReplicationScratch.Scripts;
            for (ECS::FEntity Entity : Dirty)
            {
                const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
                if (!Net.bReplicates || Net.NetGUID.Value == 0)
                {
                    Registry.Remove<FNetDirty>(Entity);
                    continue;
                }

                FComponentRepState& Sent = Registry.GetOrEmplace<FComponentRepState>(Entity);
                Net::CollectComponentFieldsInto(Registry, Entity, State, /*bBaseline*/false, &Sent, Comps, Registry.TryGet<ECS::Read<FNetDirty>>(Entity));
                const bool bHeldBack = Net::CollectScriptFieldsInto(Registry, Entity, State, /*bBaseline*/false, &Sent, Scripts);
                const uint32 ParentGuid = Net::GetReplicatedParentGuid(Registry, Entity);
                if (!Comps.IsEmpty() || !Scripts.IsEmpty() || ParentGuid != Sent.ParentGuid)
                {
                    Sent.ParentGuid = ParentGuid;
                    State.ChangedGuids.Add(Net.NetGUID.Value);
                    ++State.Stats.PropertyUpdatesSent;
                }

                // Still waiting on a script's rate-limited field when held back.
                if (bHeldBack) { Registry.EmplaceOrReplace<FNetDirty>(Entity, FNetDirty{ .bEverything = false }); }
                else           { Registry.Remove<FNetDirty>(Entity); }
            }

            LUMINA_PROFILE_VALUE("Net/DirtyEntities", Dirty.Num());
            LUMINA_PROFILE_VALUE("Net/ChangedEntities", State.ChangedGuids.Num());
        }

        // False when the entity has not spawned here yet or a reference's export has not arrived, so the host should send it again.
        bool ApplyPropertyUpdate(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size)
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

            Net::BindReaders(Reader, State);
            Net::ReadEntityComponents(Reader, Registry, State, Entity);
            if (!Reader.HasError() && Registry.IsValid(Entity))
            {
                Net::ReadEntityScripts(Reader, Registry, Entity);
            }
            State.References.Assign(Guid);
            if (Registry.IsValid(Entity))
            {
                SNetReplicatedEvent Replicated;
                Replicated.Entity = Entity;
                ECS::SendEventIfRead(State.Events, Replicated);
            }
            return !Reader.bUnresolvedReference;
        }

        void ApplyPropertyPacket(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size)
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
                    bLanded &= ApplyPropertyUpdate(Registry, State, Msg, MsgSize);
                }
            });
            if (bLanded)
            {
                NetProperties::NoteReceived(State.PropertyAcks, Seq);
            }
        }

        void SendStateRequests(FNetWorldState& State)
        {
            TVector<uint32>& Holders = State.StaleHolders;
            Holders.RemoveAll([&](uint32 Guid) { return State.GuidTable.Find(SNetGUID{ Guid }) == ECS::NullEntity; });
            if (Holders.IsEmpty())
            {
                return;
            }
            Algo::Sort(Holders);
            Net::AppendCountedMessages(State.PendingMessages[State.ServerConnection.Value], ENetMessage::StateRequest, Holders.Num(), [&](FNetArchive& Writer, int32 Index)
            {
                const bool bRepeat = Index > 0 && Holders[Index - 1] == Holders[Index];
                Net::WriteNetGuid(Writer, Holders[Index]);
                return !bRepeat;
            });
            Holders.Reset();
        }

        void ApplyStateRequest(FNetWorldState& State, uint32 Sender, const uint8* Data, SIZE_T Size)
        {
            FNetClientView* View = State.ClientViews.Find(Sender);
            FNetArchive Reader(Data, Size);
            uint8  Type  = 0;
            uint16 Count = 0;
            Reader << Type;
            Reader << Count;
            for (uint16 Index = 0; Index < Count && View != nullptr; ++Index)
            {
                const uint32 Guid = Net::ReadNetGuid(Reader);
                if (Reader.HasError())
                {
                    return;
                }
                if (State.HoldsEntity(Sender, Guid))
                {
                    NetProperties::Owe(View->Properties, Guid, 0, PlatformTime::Seconds());
                }
            }
        }

        void MarkSyncChanges(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            LUMINA_PROFILE_SCOPE();
            const ECS::FSparseSet* Networked = Registry.FindStorage(static_cast<uint32>(ECS::GetComponentTypeID<SNetworkComponent>()));
            if (Networked == nullptr || Networked->GetDenseSize() == 0)
            {
                return;
            }

            const uint32 Since = State.SyncChangeTick;
            const TVector<int32>& TypeIdToIndex = State.ReplTypes.TypeIdToIndex;
            TVector<FNetWrittenComponent>& Changed = State.SyncChangeScratch;
            Changed.Reset();
            for (int32 TypeID = 0; TypeID < TypeIdToIndex.Num(); ++TypeID)
            {
                const int32 WireIndex = TypeIdToIndex[TypeID];
                ECS::FSparseSet* Pool = WireIndex >= 0 ? Registry.FindStorage(static_cast<uint32>(TypeID)) : nullptr;
                if (Pool == nullptr)
                {
                    continue;
                }
                const auto Mark = [&](ECS::FEntity Entity, uint32 = 0)
                {
                    if (Networked->Contains(Entity))
                    {
                        Changed.Emplace(Entity, static_cast<uint32>(WireIndex));
                    }
                };
                // Tracking stamps the whole pool at once, so the first scan of a pool sends everything it holds.
                if (!Pool->IsTrackingChanges())
                {
                    Pool->TrackChanges();
                }

                // The log keeps a removal for two frames, so a host that sends less often looks at what each entity last sent.
                if (Pool->HasDroppedRemovalsSince(Since))
                {
                    Registry.View<ECS::Read<FComponentRepState>>().ForEach([&](ECS::FEntity Entity, const FComponentRepState& Sent)
                    {
                        if (Sent.LastSent.Contains(static_cast<uint32>(WireIndex)) && !Pool->Contains(Entity))
                        {
                            Mark(Entity);
                        }
                    });
                }
                else if (Pool->HasRemovalsSince(Since))
                {
                    Pool->ForEachRemovedSince(Since, Mark);
                }

                if (!Pool->HasAnyChangeSince(Since))
                {
                    continue;
                }

                // Without Sync fields only having the component is news, and moving a character writes several of those every frame.
                const bool          bSyncsFields = State.ReplTypes.ByIndex[WireIndex].Struct->GetNetSyncPropertyCount() > 0;
                const ECS::FEntity* Dense = Pool->GetDenseData();
                const uint32*       Ticks = bSyncsFields ? Pool->GetChangeTickData() : Pool->GetAddedTickData();
                const uint32        TickSince = Pool->ClampSince(Since);
                for (int32 Index = 0; Index < Pool->GetDenseSize(); ++Index)
                {
                    if (!Dense[Index].IsTombstone() && ECS::FSparseSet::IsNewerTick(Ticks[Index], TickSince))
                    {
                        Mark(Dense[Index]);
                    }
                }
            }

            // Only now, since the pools first tracked above were stamped with this tick.
            State.SyncChangeTick = ECS::FSparseSet::AdvanceChangeTick();

            for (const FNetWrittenComponent& Written : Changed)
            {
                FNetDirty* Dirty = Registry.TryGet<ECS::Write<FNetDirty>>(Written.Entity);
                if (Dirty == nullptr)
                {
                    Dirty = &Registry.Emplace<FNetDirty>(Written.Entity, FNetDirty{ .bEverything = false });
                }
                Dirty->Name(Written.WireIndex);
            }
        }

        void SeedDirtyBaselines(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            TVector<ECS::FEntity> Dirty;
            for (ECS::FEntity Entity : Registry.View<ECS::Read<FNetDirty>>())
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
                    Diff.ParentGuid = Net::GetReplicatedParentGuid(Registry, Entity);
                    Net::CollectComponentFieldsInto(Registry, Entity, State, /*bBaseline*/false, &Diff, Comps, Registry.TryGet<ECS::Read<FNetDirty>>(Entity));
                    if (Net::CollectScriptFieldsInto(Registry, Entity, State, /*bBaseline*/false, &Diff, Scripts))
                    {
                        continue;
                    }
                }
                Registry.Remove<FNetDirty>(Entity);
            }
        }

        // CScriptSyncSystem compares Sync fields only where this marks the entity networked, so a standalone script costs it nothing.
        void TrackScriptSync(ECS::FRegistry& Registry, bool bServer)
        {
            TVector<ECS::FEntity> Untracked;
            Registry.View<ECS::Read<SEntityScriptComponent>, ECS::Read<SNetworkComponent>>(ECS::TExclude<FScriptSyncState>{}).ForEachEntity([&](ECS::FEntity Entity) { Untracked.Add(Entity); });
            for (ECS::FEntity Entity : Untracked)
            {
                // What a script wrote before this is in the values taken here, so the host sends them once.
                if (ScriptNet::TrackSync(Registry, Entity) && bServer)
                {
                    Registry.EmplaceOrReplace<FNetDirty>(Entity);
                }
            }
        }
    }
}
