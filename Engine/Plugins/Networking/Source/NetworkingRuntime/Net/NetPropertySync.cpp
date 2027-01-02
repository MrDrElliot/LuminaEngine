#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Net/NetPrediction.h"
#include "Net/NetReplication.h"
#include "Net/NetSimulation.h"
#include "Net/NetWorldState.h"
#include "TaskSystem/TaskSystem.h"
#include "Net/ScriptRepState.h"
#include "Networking/NetworkEvents.h"
#include "Platform/Time/PlatformTime.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptNet.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Systems/ScriptSyncSystem.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
        ENetRecipient RecipientOf(uint32 Owner, uint32 Connection)
        {
            return Owner != 0 && Owner == Connection ? ENetRecipient::Owner : ENetRecipient::Other;
        }

        void WriteStateSince(ECS::FRegistry& Registry, const FNetWorldState& State, uint32 Guid, uint32 Since, ENetRecipient To, TVector<uint8>& OutMsg)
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
            if (!Net::WriteEntitySince(Writer, Registry, State, Entity, *Sent, Since, To))
            {
                OutMsg.Reset();
            }
        }

        FNetDirty& MarkDirty(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            FNetDirty* Dirty = Registry.TryGet<ECS::Write<FNetDirty>>(Entity);
            return Dirty != nullptr ? *Dirty : Registry.Emplace<FNetDirty>(Entity);
        }

        void NoteOwnerChange(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity)
        {
            State.OwnershipChanged.Add(Entity);
            if (Net::HasAudiences(Registry, State, Entity))
            {
                MarkDirty(Registry, Entity).bOwnerChanged = true;
            }
        }

        namespace
        {
            // What a client has of a map's entity is what the map holds, and of any other only what a spawn told it, so one never told has nothing to update.
            FComponentRepState* SentStateOf(ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity, uint32 Guid)
            {
                FComponentRepState* Sent = Registry.TryGet<ECS::Write<FComponentRepState>>(Entity);
                if (Sent == nullptr && Guid != 0 && Guid < NetGUID_DynamicStart)
                {
                    const FNetSubLevel* Level = State.FindSubLevelOf(Guid);
                    Sent = &Registry.Emplace<FComponentRepState>(Entity);
                    Sent->ToldTick = Level != nullptr ? Level->AuthoredTick : State.AuthoredTick;
                }
                return Sent;
            }

            template<typename TFunc>
            void ForEachHeldType(ECS::FRegistry& Registry, const FReplTypeTable& Types, ECS::FEntity Entity, TFunc&& Func)
            {
                for (uint32 WireIndex = 0; WireIndex < static_cast<uint32>(Types.ByIndex.Num()); ++WireIndex)
                {
                    if (Types.ByIndex[WireIndex].Struct->GetComponentOps()->Has(Registry, Entity))
                    {
                        Func(WireIndex);
                    }
                }
            }

            // What only the owner or everyone else may have goes to another client now, so every client is told its share of it again.
            void ResendAudiences(ECS::FRegistry& Registry, const FNetWorldState& State, FNetDirtyEntity& Item)
            {
                const auto Resend = [&](FRepFieldSnapshot& Snapshot, TSpan<const FNetField> Fields)
                {
                    for (uint32 Field = 0; Field < Snapshot.Num(); ++Field)
                    {
                        if (Fields[Field].Audience != ENetAudience::Everyone)
                        {
                            Snapshot.Changed[Field] = State.PropertyChange;
                            Item.bNews = true;
                        }
                    }
                };
                for (const uint32 WireIndex : State.ReplTypes.WithAudiences)
                {
                    const CStruct* Type = State.ReplTypes.ByIndex[WireIndex].Struct;
                    if (FRepFieldSnapshot* Snapshot = Item.Sent->LastSent.Find(WireIndex))
                    {
                        Resend(*Snapshot, Type->GetNetFields());
                    }
                    else if (Type->GetComponentOps()->Has(Registry, Item.Entity))
                    {
                        Item.Dirty->Name(WireIndex);
                        Item.Dirty->bAsked = true;
                    }
                }
                if (const SEntityScriptComponent* Scripts = Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Item.Entity))
                {
                    for (const TStrongObjectPtr<CEntityScript>& Script : Scripts->Scripts)
                    {
                        if (FRepFieldSnapshot* Snapshot = Item.Sent->ScriptLastSent.Find(FObjectHandle(Script.Get())))
                        {
                            Resend(*Snapshot, Script->GetClass()->GetNetFields());
                        }
                    }
                }
            }

            constexpr uint32 kEntitiesPerJob = 16;

            // One for each thread that may compare.
            void FitDiffers(FNetWorldState& State)
            {
                for (int32 Thread = State.Differs.Num(), Threads = Jobs::IsRuntimeRunning() ? static_cast<int32>(Jobs::GetNumThreadSlots()) : 1; Thread < Threads; ++Thread)
                {
                    State.Differs.Add(MakeUnique<Net::FNetDiffer>());
                    Net::BindLooking(State.Differs[Thread]->Hooks, State, State.Differs[Thread]->bNeedsMint);
                }
            }

            // Leaves named only what needs an index minted.
            void DiffNamed(Net::FNetDiffer& Differ, ECS::FRegistry& Registry, const FNetWorldState& State, FNetDirtyEntity& Item)
            {
                for (uint32 Word = 0; Word < std::size(Item.Dirty->Components); ++Word)
                {
                    for (uint64 Left = Item.Dirty->Components[Word]; Left != 0; Left &= Left - 1)
                    {
                        const uint32 Bit = static_cast<uint32>(std::countr_zero(Left));
                        Item.bNews |= Net::DiffComponent(Differ, Registry, State, Item.Entity, *Item.Sent, Word * 64 + Bit, Item.Dirty->bAsked);
                        if (!Differ.bNeedsMint)
                        {
                            Item.Dirty->Components[Word] &= ~(uint64(1) << Bit);
                        }
                        Differ.bNeedsMint = false;
                    }
                }
            }
        }

        // Diffs each dirty entity once for every client, then clears the tag. What each client is told of it is up to its own budget.
        void ReplicateDirtyProperties(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            LUMINA_PROFILE_SCOPE();
            State.ChangedGuids.Reset();
            ++State.PropertyChange;

            TVector<FNetDirtyEntity>& Dirty = State.DirtyScratch;
            Dirty.Reset();
            for (ECS::FEntity Entity : Registry.View<ECS::Read<FNetDirty>>())
            {
                Dirty.EmplaceGetRef().Entity = Entity;
            }
            Dirty.RemoveAll([&](FNetDirtyEntity& Item)
            {
                const SNetworkComponent* Net = Registry.TryGet<ECS::Read<SNetworkComponent>>(Item.Entity);
                Item.Guid = Net != nullptr && Net->bReplicates ? Net->NetGUID.Value : 0;
                const bool bTold = Item.Guid != 0 && SentStateOf(Registry, State, Item.Entity, Item.Guid) != nullptr;
                if (!bTold) { Registry.Remove<FNetDirty>(Item.Entity); }
                return !bTold;
            });
            // Only now, since making one state may have moved the others.
            for (FNetDirtyEntity& Item : Dirty)
            {
                Item.Dirty = Registry.TryGet<ECS::Write<FNetDirty>>(Item.Entity);
                Item.Sent  = Registry.TryGet<ECS::Write<FComponentRepState>>(Item.Entity);
                if (Item.Dirty->bOwnerChanged)
                {
                    ResendAudiences(Registry, State, Item);
                }
            }

            if (State.Minter == nullptr)
            {
                State.Minter = MakeUnique<Net::FNetDiffer>();
                Net::BindMinting(*State.Minter, State);
            }
            FitDiffers(State);

            Jobs::ParallelForOrSerial(static_cast<uint32>(Dirty.Num()), 2 * kEntitiesPerJob, [&](const Jobs::FRange& Range)
            {
                for (uint32 Index = Range.Start; Index < Range.End; ++Index)
                {
                    DiffNamed(*State.Differs[Range.Thread], Registry, State, Dirty[static_cast<int32>(Index)]);
                }
            }, kEntitiesPerJob);

            for (FNetDirtyEntity& Item : Dirty)
            {
                DiffNamed(*State.Minter, Registry, State, Item);
                bool bHeldBack = false;
                Item.bNews |= Net::DiffScripts(*State.Minter, Registry, State, Item.Entity, *Item.Sent, bHeldBack);
                const uint32 ParentGuid = Net::GetReplicatedParentGuid(Registry, Item.Entity);
                const bool   bWasKnown  = Item.Sent->ParentGuid != FComponentRepState::UnknownParent;
                if (ParentGuid != Item.Sent->ParentGuid && (bWasKnown || Item.Dirty->bReparented))
                {
                    Item.Sent->ParentAt = State.PropertyChange;
                    Item.bNews = true;
                }
                Item.Sent->ParentGuid = ParentGuid;
                if (Item.bNews)
                {
                    State.ChangedGuids.Add(Item.Guid);
                    ++State.Stats.PropertyUpdatesSent;
                }
                Item.Dirty->bOwnerChanged = Item.Dirty->bReparented = Item.Dirty->bAsked = false;
                Item.bNews = bHeldBack;
            }
            for (const FNetDirtyEntity& Item : Dirty)
            {
                if (!Item.bNews) { Registry.Remove<FNetDirty>(Item.Entity); }
            }

            LUMINA_PROFILE_VALUE("Net/DirtyEntities", Dirty.Num());
            LUMINA_PROFILE_VALUE("Net/ChangedEntities", State.ChangedGuids.Num());
        }

        void KeepAsTold(ECS::FRegistry& Registry, FNetWorldState& State, TSpan<const ECS::FEntity> Entities)
        {
            if (Entities.IsEmpty() || Algo::NoneOf(State.ReplTypes.ByIndex, [](const FReplTypeTable::FEntry& Entry) { return Entry.bChanges; }))
            {
                return;
            }
            FitDiffers(State);
            Jobs::ParallelForOrSerial(static_cast<uint32>(Entities.Num()), 2 * kEntitiesPerJob, [&](const Jobs::FRange& Range)
            {
                for (uint32 Index = Range.Start; Index < Range.End; ++Index)
                {
                    const ECS::FEntity Entity = Entities[static_cast<int32>(Index)];
                    Net::KeepAsTold(*State.Differs[Range.Thread], Registry, State, Entity, Registry.Get<ECS::Write<FComponentRepState>>(Entity));
                }
            }, kEntitiesPerJob);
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
            const bool bScripts = Net::ReadEntityComponents(Reader, Registry, State, Entity);
            if (bScripts && Registry.IsValid(Entity))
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

        void ApplyStateRequest(ECS::FRegistry& Registry, FNetWorldState& State, uint32 Sender, const uint8* Data, SIZE_T Size)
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
                const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
                if (!State.HoldsEntity(Sender, Guid) || !Registry.IsValid(Entity))
                {
                    continue;
                }

                // It names no component, and only those that changed since have a snapshot to send again.
                const FComponentRepState* Sent = Registry.TryGet<ECS::Read<FComponentRepState>>(Entity);
                FNetDirty& Dirty = MarkDirty(Registry, Entity);
                ForEachHeldType(Registry, State.ReplTypes, Entity, [&](uint32 WireIndex)
                {
                    if (Sent == nullptr || !Sent->LastSent.Contains(WireIndex)) { Dirty.Name(WireIndex); }
                });
                Dirty.bAsked = true;
                NetProperties::Owe(View->Properties, Guid, 0, PlatformTime::Seconds());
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
                // A pool made since the map loaded, all of which is new to the clients, and tracking stamps it so.
                if (!Pool->IsTrackingChanges())
                {
                    Pool->TrackChanges();
                }

                if (Pool->HasRemovalsSince(Since))
                {
                    Pool->ForEachRemovedSince(Since, Mark);
                }

                if (!Pool->HasAnyChangeSince(Since))
                {
                    continue;
                }

                // When none of its fields follow, only having the component is news.
                const bool          bSyncsFields = !State.ReplTypes.ByIndex[WireIndex].Struct->GetNetFields().IsEmpty();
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

            // Nobody is told of a change to what nobody was told of, and until clients come that is every entity but the map's.
            for (const FNetWrittenComponent& Written : Changed)
            {
                const uint32 Guid = Registry.Get<ECS::Read<SNetworkComponent>>(Written.Entity).NetGUID.Value;
                if (Guid != 0 && (Guid < NetGUID_DynamicStart || Registry.HasAll<FComponentRepState>(Written.Entity)))
                {
                    MarkDirty(Registry, Written.Entity).Name(Written.WireIndex);
                }
            }
        }

        uint32 TrackReplicatedChanges(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            for (const FReplTypeTable::FEntry& Entry : State.ReplTypes.ByIndex)
            {
                if (ECS::FSparseSet* Pool = Registry.FindStorage(static_cast<uint32>(Entry.Struct->GetComponentOps()->TypeId)))
                {
                    Pool->TrackChanges();
                }
            }
            State.SyncChangeTick = ECS::FSparseSet::AdvanceChangeTick();
            State.AuthoredTick   = State.SyncChangeTick;
            return State.AuthoredTick;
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
                    MarkDirty(Registry, Entity);
                }
            }
        }
    }
}
