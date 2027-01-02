#include "RuntimePCH.h"
#include "NetReplication.h"
#include "World/ECS/Registry.h"
#include "NetWorldState.h"
#include "ScriptRepState.h"
#include "Core/Profiler/Profile.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Object/Class.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Math/Hash/Hash.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "UI/UIDocumentRef.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/TagComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "Components/NetworkComponent.h"
#include "Net/INetworkTransport.h"
#include "Log/Log.h"
#include "Platform/Time/PlatformTime.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptableObject.h"
#include "Scripting/ScriptNet.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina
{
    FReplTypeTable::FReplTypeTable()
    {
        ForEachComponentStruct([this](CStruct* St)
        {
            // Event types are bound to the type registry too, without component ops.
            if (const FComponentOps* Ops = St->GetComponentOps(); Ops != nullptr && St->IsReplicated())
            {
                ByIndex.Emplace(St, Ops, Ops->New());
            }
        });
        ASSERT(ByIndex.Num() <= static_cast<int32>(FNetDirty::kMaxComponentTypes));
        Algo::Sort(ByIndex, [](const FEntry& A, const FEntry& B)
        {
            return strcmp(*A.Struct->GetName(), *B.Struct->GetName()) < 0;
        });

        for (int32 i = 0; i < ByIndex.Num(); ++i)
        {
            const int32 TypeId = static_cast<int32>(ByIndex[i].Ops->TypeId);
            if (TypeId >= TypeIdToIndex.Num())
            {
                TypeIdToIndex.SetNum(TypeId + 1, Constants::kIndexNone);
            }
            TypeIdToIndex[TypeId] = i;
            if (ByIndex[i].Struct->HasNetAudiences())
            {
                WithAudiences.Add(static_cast<uint32>(i));
            }
        }
    }

    FReplTypeTable::~FReplTypeTable()
    {
        for (const FEntry& Entry : ByIndex)
        {
            if (Entry.Default != nullptr)
            {
                Entry.Ops->Delete(Entry.Default);
            }
        }
    }
}

namespace Lumina::Net
{
    namespace
    {
        // Constant time, since the storage is keyed by type id rather than scanned.
        void* FindComponentPtr(ECS::FRegistry& Registry, ECS::FEntity Entity, const CStruct* Type)
        {
            const FComponentOps* Ops = Type != nullptr ? Type->GetComponentOps() : nullptr;
            if (Ops == nullptr)
            {
                return nullptr;
            }
            if (auto* Set = Registry.FindStorage(static_cast<ECS::FComponentTypeID>(Ops->TypeId)))
            {
                if (Set->Contains(Entity))
                {
                    return Set->GetRaw(Entity);
                }
            }
            return nullptr;
        }

        template<typename TFunc>
        void ForEachReplicatedComponent(ECS::FRegistry& Registry, const FReplTypeTable& Types, ECS::FEntity Entity, TFunc&& Func)
        {
            for (ECS::FSparseSet* Set : Registry.GetActiveStorages())
            {
                const ECS::FComponentTypeID Id = Set->GetTypeInfo().TypeID;
                if (Id >= Types.TypeIdToIndex.Num() || Types.TypeIdToIndex[Id] == Constants::kIndexNone || !Set->Contains(Entity))
                {
                    continue;
                }
                const int32 WireIndex = Types.TypeIdToIndex[Id];
                Func(static_cast<uint32>(WireIndex), Types.ByIndex[WireIndex].Struct, Set->GetRaw(Entity));
            }
        }

        void WriteNews(FNetArchive& Ar, uint32 WireIndex, EComponentNews News)
        {
            WriteVarUInt(Ar, (WireIndex << kNewsBits) | static_cast<uint32>(News));
        }

        // Every value of one component against what the reader starts from, ending on a whole byte.
        void WriteWhole(FNetArchive& Ar, CStruct* Type, void* Data, void* Base, ENetRecipient To)
        {
            if (Data != nullptr)
            {
                Type->NetWriteAllDelta(Ar, Data, Base, To);
                Ar.AlignToByte();
            }
        }

        // Read into a detached copy first, so the component's construct hooks see its real values. False when the bytes were bad.
        bool ReadWhole(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* Type, bool bForThisClient)
        {
            const FComponentOps* Ops = Type->GetComponentOps();
            void* Staged = Ops->New();
            if (Staged == nullptr)
            {
                Ops->EmplaceDefault(Registry, Entity);
                return true;
            }
            Type->NetReadAllDelta(Ar, Staged);
            Ar.AlignToByte();
            const bool bRead = !Ar.HasError();
            void* Live = bRead ? FindComponentPtr(Registry, Entity, Type) : nullptr;
            if (Live != nullptr)
            {
                // One already here keeps what never crosses the network, such as a body it has made.
                for (const FNetField& Field : Type->GetNetWholeFields())
                {
                    if (bForThisClient || Field.Audience == ENetAudience::Everyone)
                    {
                        Field.Property->CopyCompleteValue_InContainer(Live, Staged);
                    }
                }
            }
            else if (bRead)
            {
                Ops->EmplaceCopy(Registry, Entity, Staged);
            }
            Ops->Delete(Staged);
            return bRead;
        }

    }

    void ApplyReplicatedParent(ECS::FRegistry& Registry, ECS::FEntity Child, uint32 ParentGuid)
    {
        FNetWorldState* State = Registry.Ctx().Find<FNetWorldState>();
        if (State == nullptr || !Registry.IsValid(Child))
        {
            return;
        }

        uint32 CurParentGuid = 0;
        if (const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Child); Parent != ECS::NullEntity)
        {
            if (const SNetworkComponent* PNet = Registry.TryGet<ECS::Read<SNetworkComponent>>(Parent))
            {
                CurParentGuid = PNet->NetGUID.Value;
            }
        }

        const uint32 ChildKey = static_cast<uint32>((Child).Value);
        if (CurParentGuid == ParentGuid)
        {
            State->PendingAttach.Remove(ChildKey); // already attached as desired
            return;
        }

        if (ParentGuid == 0)
        {
            ECS::Utils::ReparentEntity(Registry, Child, ECS::NullEntity, /*bPreserveWorld*/ false);
            State->PendingAttach.Remove(ChildKey);
            return;
        }

        const ECS::FEntity Parent = State->GuidTable.Find(SNetGUID{ ParentGuid });
        if (Parent != ECS::NullEntity && Registry.IsValid(Parent))
        {
            ECS::Utils::ReparentEntity(Registry, Child, Parent, /*bPreserveWorld*/ false);
            State->PendingAttach.Remove(ChildKey);
        }
        else
        {
            State->PendingAttach[ChildKey] = ParentGuid; // the parent is not spawned yet, so retry on its spawn
        }
    }

    uint32 GetReplicatedParentGuid(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Entity);
        return ParentReplicates(Registry, Parent) ? Registry.Get<ECS::Read<SNetworkComponent>>(Parent).NetGUID.Value : 0;
    }

    void DrainPendingAttach(ECS::FRegistry& Registry, FNetWorldState& State, uint32 NewGuid, ECS::FEntity NewEntity)
    {
        for (auto It = State.PendingAttach.begin(); It != State.PendingAttach.end(); )
        {
            if (It->Value == NewGuid)
            {
                const ECS::FEntity Child = static_cast<ECS::FEntity>(It->Key);
                if (Registry.IsValid(Child))
                {
                    ECS::Utils::ReparentEntity(Registry, Child, NewEntity, /*bPreserveWorld*/ false);
                }
                It = State.PendingAttach.Remove(It);
            }
            else
            {
                ++It;
            }
        }
    }

    bool ParentReplicates(ECS::FRegistry& Registry, ECS::FEntity Parent)
    {
        if (Parent == ECS::NullEntity)
        {
            return false;
        }
        const SNetworkComponent* PNet = Registry.TryGet<ECS::Read<SNetworkComponent>>(Parent);
        return PNet != nullptr && PNet->bReplicates && PNet->bNetLoadOnClient && PNet->NetGUID.Value != 0;
    }

    void WriteNetGuid(FNetArchive& Ar, uint32 Guid)
    {
        const uint32 Encoded = (Guid >= NetGUID_DynamicStart)
            ? (((Guid - NetGUID_DynamicStart) << 1) | 1u)
            : (Guid << 1);
        WriteVarUInt(Ar, Encoded);
    }

    uint32 ReadNetGuid(FNetArchive& Ar)
    {
        const uint32 Encoded = ReadVarUInt(Ar);
        return (Encoded & 1u) ? (NetGUID_DynamicStart + (Encoded >> 1)) : (Encoded >> 1);
    }

    bool HasAudiences(ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity)
    {
        const SEntityScriptComponent* Scripts = Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Entity);
        return (Scripts != nullptr && Algo::AnyOf(Scripts->Scripts, [](const TStrongObjectPtr<CEntityScript>& Script) { return Script != nullptr && Script->GetClass()->HasNetAudiences(); }))
            || Algo::AnyOf(State.ReplTypes.WithAudiences, [&](uint32 WireIndex) { return State.ReplTypes.ByIndex[WireIndex].Struct->GetComponentOps()->Has(Registry, Entity); });
    }

    namespace
    {
        void KeepFields(FRepFieldSnapshot& Snapshot, const TVector<uint8>& Bytes, const TVector<uint32>& Offsets)
        {
            Snapshot.Bytes.Reset();
            Snapshot.Bytes.Append(Bytes.begin(), Bytes.end());
            Snapshot.Offsets.Reset();
            Snapshot.Offsets.Append(Offsets.begin(), Offsets.end());
        }

        bool Differs(const FRepFieldSnapshot& Snapshot, const FNetDiffer& Differ, uint32 Field)
        {
            const uint32 Size = Differ.Offsets[Field + 1] - Differ.Offsets[Field];
            return Snapshot.FieldSize(Field) != Size || Memory::Memcmp(Snapshot.FieldData(Field), Differ.Bytes.GetData() + Differ.Offsets[Field], Size) != 0;
        }
    }

    bool DiffComponent(FNetDiffer& Differ, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity, FComponentRepState& Sent, uint32 WireIndex, bool bAsked)
    {
        CStruct* const Type = State.ReplTypes.ByIndex[WireIndex].Struct;
        const ECS::FSparseSet* const Pool = Registry.FindStorage(static_cast<ECS::FComponentTypeID>(Type->GetComponentOps()->TypeId));
        const auto IsThisType = [WireIndex](const FComponentRepState::FRemoved& Lost) { return Lost.WireIndex == WireIndex; };
        if (Pool == nullptr || !Pool->Contains(Entity))
        {
            // Told even when no change of it ever was, since clients may have it from the map or the spawn.
            Sent.LastSent.Remove(WireIndex);
            Sent.Removed.RemoveAll(IsThisType);
            Sent.Removed.Emplace(WireIndex, State.PropertyChange);
            return true;
        }

        FRepFieldSnapshot* Snapshot = Sent.LastSent.Find(WireIndex);
        Differ.bNeedsMint = false;
        if (Snapshot == nullptr && !bAsked && !Pool->HasChangedSince(Entity, Sent.ToldTick))
        {
            return false;
        }
        const uint32 AddedTick = Pool->GetAddedTick(Entity);
        const bool bGained = Snapshot != nullptr ? Snapshot->AddedTick != AddedTick : Pool->HasAddedSince(Entity, Sent.ToldTick);
        const bool bWhole  = bGained || (Snapshot == nullptr && Type->FollowsWhole());

        // A tag has no storage, only its presence.
        void* const Data = Pool->GetRaw(Entity);
        Type->NetSerializeSyncFlat(Differ.Hooks, Data, Differ.Bytes, Differ.Offsets);
        Differ.Whole.Reset();
        if (bWhole)
        {
            FNetArchive Writer(Differ.Whole);
            Writer.CopyReferenceHooks(Differ.Hooks);
            WriteWhole(Writer, Type, Data, State.ReplTypes.ByIndex[WireIndex].Default, ENetRecipient::Anyone);
        }
        if (Differ.bNeedsMint)
        {
            return false;
        }

        const uint32 Count  = static_cast<uint32>(Differ.Offsets.Num()) - 1u;
        const bool   bFresh = Snapshot == nullptr || bGained;
        if (Snapshot == nullptr)
        {
            if (!bGained) { std::atomic_ref<bool>(State.ReplTypes.ByIndex[WireIndex].bChanges).store(true, std::memory_order_relaxed); }
            Snapshot = &Sent.LastSent.Add(WireIndex);
        }
        Snapshot->AddedTick = AddedTick;
        Snapshot->Changed.SetNum(Count, State.PropertyChange);
        if (bWhole)
        {
            Snapshot->WholeAt = State.PropertyChange;
            Snapshot->Whole   = Differ.Whole;
            Sent.Removed.RemoveAll(IsThisType);
        }

        bool bNews = bWhole;
        for (uint32 Field = 0; Field < Count; ++Field)
        {
            if (bFresh || Differs(*Snapshot, Differ, Field))
            {
                Snapshot->Changed[Field] = State.PropertyChange;
                bNews = true;
            }
        }
        if (bNews)
        {
            KeepFields(*Snapshot, Differ.Bytes, Differ.Offsets);
        }
        return bNews;
    }

    void KeepAsTold(FNetDiffer& Differ, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity, FComponentRepState& Sent)
    {
        for (int32 WireIndex = 0; WireIndex < State.ReplTypes.ByIndex.Num(); ++WireIndex)
        {
            const FReplTypeTable::FEntry& Entry = State.ReplTypes.ByIndex[WireIndex];
            const ECS::FSparseSet* const  Pool  = Entry.bChanges ? Registry.FindStorage(static_cast<ECS::FComponentTypeID>(Entry.Ops->TypeId)) : nullptr;
            if (Pool == nullptr || !Pool->Contains(Entity))
            {
                continue;
            }
            Differ.bNeedsMint = false;
            Entry.Struct->NetSerializeSyncFlat(Differ.Hooks, Pool->GetRaw(Entity), Differ.Bytes, Differ.Offsets);
            if (!Differ.bNeedsMint)
            {
                FRepFieldSnapshot& Snapshot = Sent.LastSent.Add(static_cast<uint32>(WireIndex));
                Snapshot.AddedTick = Pool->GetAddedTick(Entity);
                Snapshot.Changed.SetNum(Differ.Offsets.Num() - 1, 0u);
                KeepFields(Snapshot, Differ.Bytes, Differ.Offsets);
            }
        }
        Differ.bNeedsMint = false;
    }

    bool ReadEntityComponents(FNetArchive& Ar, ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity)
    {
        LUMINA_PROFILE_SCOPE();
        const uint32 Header = ReadVarUInt(Ar);
        const uint32 Count  = Header >> kUpdateNewsBits;

        // Patched after the loop so an OnRep handler sees every other component already applied.
        TVector<CStruct*>& Applied = State.ReplicationScratch.AppliedTypes;
        Applied.Reset();

        const FReplTypeTable& Types = State.ReplTypes;
        TVector<uint8>& Mask = State.ReplicationScratch.Mask;
        for (uint32 i = 0; i < Count; ++i)
        {
            const uint32 Encoded = ReadVarUInt(Ar);
            const uint32 Index = Encoded >> kNewsBits;
            const EComponentNews News = static_cast<EComponentNews>(Encoded & ((1u << kNewsBits) - 1u));
            if (Ar.HasError())
            {
                return false;
            }

            if (Index >= static_cast<uint32>(Types.ByIndex.Num()))
            {
                // An unknown component cannot be skipped without a size prefix, so abort the entity.
                LOG_WARN("[Net] Replication: component type index {} out of range -- aborting.", Index);
                Ar.SetHasError(true);
                return false;
            }

            CStruct* St = Types.ByIndex[Index].Struct;
            if (News == EComponentNews::Removed)
            {
                St->GetComponentOps()->Remove(Registry, Entity);
                continue;
            }
            if (News == EComponentNews::Whole && !ReadWhole(Ar, Registry, Entity, St, false))
            {
                return false;
            }

            // The bitmask width is the struct's replicated-field count, the same on both peers.
            const uint32 N = static_cast<uint32>(St->GetNetFields().Num());
            const uint32 MaskBytes = (N + 7) / 8;
            Mask.Reset();
            Mask.SetNum(MaskBytes, 0);
            if (MaskBytes > 0)
            {
                Ar.Serialize(Mask.GetData(), static_cast<int64>(MaskBytes));
                if (Ar.HasError())
                {
                    return false;
                }
            }

            // Applies only the changed fields into the live component, emplacing a default first if absent.
            const FComponentOps* Ops = St->GetComponentOps();
            if (!Ops->Has(Registry, Entity))
            {
                Ops->EmplaceDefault(Registry, Entity);
            }

            // A tag has no storage to read into, only its presence.
            void* Ptr = N > 0 ? FindComponentPtr(Registry, Entity, St) : nullptr;
            if (N > 0 && Ptr == nullptr)
            {
                Ar.SetHasError(true); // couldn't materialize, stream would desync
                return false;
            }
            if (Ptr != nullptr)
            {
                St->NetReadSyncMasked(Ar, Ptr, Mask.GetData());
            }
            Applied.Add(St);
        }

        // Fire on_update<T> for each applied component
        for (CStruct* Type : Applied)
        {
            if (!Registry.IsValid(Entity))
            {
                break; // a prior handler's script logic destroyed the entity
            }
            Type->GetComponentOps()->Patch(Registry, Entity);
        }

        if (Header & UpdateNews_Parent)
        {
            const uint32 ParentGuid = ReadNetGuid(Ar);
            if (Registry.IsValid(Entity)) { ApplyReplicatedParent(Registry, Entity, ParentGuid); }
        }
        return (Header & UpdateNews_Scripts) != 0 && !Ar.HasError();
    }

    namespace
    {
        const SEntityScriptComponent* ScriptsOf(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            return Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Entity);
        }

        void WriteClassName(FNetArchive& Ar, FName Name)
        {
            if (Ar.NameToNetIndex)
            {
                WriteVarUInt(Ar, Ar.NameToNetIndex(Name));
                return;
            }
            Ar << Name;
        }

        FName ReadClassName(FNetArchive& Ar)
        {
            FName Name;
            if (Ar.NetIndexToName)
            {
                Ar.NetIndexToName(ReadVarUInt(Ar), Name);
                return Name;
            }
            Ar << Name;
            return Name;
        }
    }

    // The Rate a Sync field declares, as the shortest gap between sends, or zero when it may go every tick.
    static double MinSendInterval(const FProperty* Property)
    {
        const double Hz = Property->GetMetadataNumber("Rate").Get(0.0);
        return Hz > 0.0 ? 1.0 / Hz : 0.0;
    }

    bool DiffScripts(FNetDiffer& Differ, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity, FComponentRepState& Sent, bool& bHeldBack)
    {
        const SEntityScriptComponent* Component = ScriptsOf(Registry, Entity);
        if (Component == nullptr)
        {
            return false;
        }

        const auto IsGone = [Component](const auto& Pair)
        {
            return !Algo::Contains(Component->Scripts, Pair.Key, [](const TStrongObjectPtr<CEntityScript>& S) { return FObjectHandle(S.Get()); });
        };
        Sent.ScriptLastSent.RemoveAll(IsGone);
        Sent.ScriptFieldSentTime.RemoveAll(IsGone);

        bool bNews = false;
        const double Now = PlatformTime::Seconds();
        for (const TStrongObjectPtr<CEntityScript>& Held : Component->Scripts)
        {
            CEntityScript* const Script = Held.Get();
            const TSpan<const FNetField> Fields = Script != nullptr ? Script->GetClass()->GetNetFields() : TSpan<const FNetField>();
            if (Fields.IsEmpty())
            {
                continue;
            }

            const FObjectHandle Handle(Script);
            const bool bFresh = !Sent.ScriptLastSent.Contains(Handle);
            FRepFieldSnapshot& Snapshot = Sent.ScriptLastSent[Handle];
            Snapshot.Changed.SetNum(Fields.Num(), State.PropertyChange);
            Script->GetClass()->NetSerializeSyncFlat(Differ.Hooks, Script, Differ.Bytes, Differ.Offsets);

            // Rebuilt field by field, since one that waits keeps its old bytes and so still reads as changed.
            FRepFieldSnapshot Next;
            Next.Offsets.Add(0u);
            for (int32 Field = 0; Field < Fields.Num(); ++Field)
            {
                bool bChanged = bFresh || Differs(Snapshot, Differ, Field);
                const double Interval = bChanged && !bFresh ? MinSendInterval(Fields[Field].Property) : 0.0;
                if (Interval > 0.0)
                {
                    TVector<double>& SentTimes = Sent.ScriptFieldSentTime[Handle];
                    SentTimes.SetNum(Fields.Num(), -1.0e9);
                    bChanged = Now - SentTimes[Field] >= Interval;
                    if (bChanged) { SentTimes[Field] = Now; }
                    else          { bHeldBack = true; }
                }
                if (bChanged)
                {
                    Snapshot.Changed[Field] = State.PropertyChange;
                    bNews = true;
                    Next.Bytes.Append(Differ.Bytes.GetData() + Differ.Offsets[Field], Differ.Offsets[Field + 1] - Differ.Offsets[Field]);
                }
                else
                {
                    Next.Bytes.Append(Snapshot.FieldData(Field), Snapshot.FieldSize(Field));
                }
                Next.Offsets.Add(static_cast<uint32>(Next.Bytes.Num()));
            }
            KeepFields(Snapshot, Next.Bytes, Next.Offsets);
        }
        return bNews;
    }

    namespace
    {
        // A field mask and the fields it names, as NetReadSyncMasked takes them, straight from the bytes the last diff kept.
        void WriteFieldsSince(FNetArchive& Ar, const FRepFieldSnapshot& Snapshot, TSpan<const FNetField> Fields, uint32 Since, ENetRecipient To)
        {
            const uint32 Count = Snapshot.Num();
            for (uint32 First = 0; First < Count; First += 8)
            {
                uint8 Bits = 0;
                for (uint32 Field = First; Field < Math::Min(First + 8, Count); ++Field)
                {
                    Bits |= Snapshot.IsNews(Field, Fields[Field], Since, To) ? static_cast<uint8>(1u << (Field - First)) : uint8(0);
                }
                Ar << Bits;
            }
            for (uint32 Field = 0; Field < Count; ++Field)
            {
                if (Snapshot.FieldSize(Field) > 0 && Snapshot.IsNews(Field, Fields[Field], Since, To))
                {
                    Ar.Serialize(const_cast<uint8*>(Snapshot.FieldData(Field)), static_cast<int64>(Snapshot.FieldSize(Field)));
                }
            }
        }
    }

    bool WriteEntitySince(FNetArchive& Ar, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity, const FComponentRepState& Sent, uint32 Since, ENetRecipient To)
    {
        const auto ForEachComponent = [&](auto&& Func)
        {
            for (const auto& [WireIndex, Snapshot] : Sent.LastSent)
            {
                const TSpan<const FNetField> Fields = State.ReplTypes.ByIndex[WireIndex].Struct->GetNetFields();
                if (Snapshot.HasNewsSince(Fields, Since, To))
                {
                    Func(WireIndex, Snapshot, Fields);
                }
            }
        };
        const SEntityScriptComponent* Component = Sent.ScriptLastSent.IsEmpty() ? nullptr : ScriptsOf(Registry, Entity);
        const auto ForEachScript = [&](auto&& Func)
        {
            for (int32 Index = 0; Component != nullptr && Index < Component->Scripts.Num(); ++Index)
            {
                const CEntityScript* Script = Component->Scripts[Index].Get();
                const FRepFieldSnapshot* Snapshot = Sent.ScriptLastSent.Find(FObjectHandle(Script));
                if (Snapshot != nullptr && Snapshot->HasNewsSince(Script->GetClass()->GetNetFields(), Since, To))
                {
                    Func(static_cast<uint32>(Index), *Snapshot, Script->GetClass()->GetNetFields());
                }
            }
        };

        uint32 Components = 0;
        uint32 Scripts    = 0;
        ForEachComponent([&Components](auto&&...) { ++Components; });
        ForEachScript([&Scripts](auto&&...) { ++Scripts; });
        for (const FComponentRepState::FRemoved& Removed : Sent.Removed)
        {
            Components += Removed.At > Since ? 1 : 0;
        }
        const bool bParent = Sent.ParentAt > Since;
        if (Components == 0 && Scripts == 0 && !bParent)
        {
            return false;
        }

        WriteVarUInt(Ar, (Components << kUpdateNewsBits) | (bParent ? UpdateNews_Parent : 0u) | (Scripts > 0 ? UpdateNews_Scripts : 0u));
        for (const FComponentRepState::FRemoved& Removed : Sent.Removed)
        {
            if (Removed.At > Since)
            {
                WriteNews(Ar, Removed.WireIndex, EComponentNews::Removed);
            }
        }
        ForEachComponent([&](uint32 WireIndex, const FRepFieldSnapshot& Snapshot, TSpan<const FNetField> Fields)
        {
            const bool bWhole = Snapshot.WholeAt > Since;
            WriteNews(Ar, WireIndex, bWhole ? EComponentNews::Whole : EComponentNews::Fields);
            if (bWhole && !Snapshot.Whole.IsEmpty())
            {
                Ar.Serialize(const_cast<uint8*>(Snapshot.Whole.GetData()), static_cast<int64>(Snapshot.Whole.Num()));
            }
            WriteFieldsSince(Ar, Snapshot, Fields, Since, To);
        });
        if (bParent) { WriteNetGuid(Ar, Sent.ParentGuid); }

        if (Scripts > 0) { WriteVarUInt(Ar, Scripts); }
        ForEachScript([&](uint32 Index, const FRepFieldSnapshot& Snapshot, TSpan<const FNetField> Fields)
        {
            WriteVarUInt(Ar, Index);
            WriteFieldsSince(Ar, Snapshot, Fields, Since, To);
        });
        return true;
    }

    void ReadEntityScripts(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        LUMINA_PROFILE_SCOPE();
        const uint32 Count = ReadVarUInt(Ar);

        FNetReplicationScratch& Scratch = Registry.Ctx().Find<FNetWorldState>()->ReplicationScratch;
        TVector<uint8>&      Mask  = Scratch.Mask;
        TVector<char>&       Names = Scratch.Names;

        for (uint32 i = 0; i < Count; ++i)
        {
            const uint32 Index = ReadVarUInt(Ar);
            if (Ar.HasError())
            {
                return;
            }

            const SEntityScriptComponent* Component = ScriptsOf(Registry, Entity);
            CEntityScript* Script = (Component != nullptr && Index < (uint32)Component->Scripts.Num())
                ? Component->Scripts[Index].Get() : nullptr;
            if (Script == nullptr)
            {
                // Without the class there is no way to know how many bytes to skip.
                LOG_WARN("[Net] Sync fields for missing script {} on entity {}; dropping the rest of the update.", Index, Entity.Value);
                Ar.SetHasError(true);
                return;
            }

            CClass* Class = Script->GetClass();
            const TSpan<const FNetField> Fields = Class->GetNetFields();
            const uint32 N = (uint32)Fields.Num();
            Mask.Init(0, (N + 7) / 8);
            if (!Mask.IsEmpty())
            {
                Ar.Serialize(Mask.GetData(), static_cast<int64>(Mask.Num()));
                if (Ar.HasError())
                {
                    return;
                }
            }

            Names.Reset();
            for (uint32 Field = 0; Field < N; ++Field)
            {
                if (Mask[Field >> 3] & (1u << (Field & 7)))
                {
                    const char* FieldName = *Fields[Field].Property->GetPropertyName();
                    Names.Append(FieldName, FieldName + strlen(FieldName));
                    Names.Add('\0');
                }
            }

            // Only data moves here. The change handlers run at the sync point after this system.
            ScriptNet::BeginSyncArrival(Registry, Entity, *Script, Names.GetData(), (uint32)Names.Num());
            Class->NetReadSyncMasked(Ar, Script, Mask.GetData());
            if (Ar.HasError())
            {
                return;
            }
            if (CWorld* World = Script->GetWorld())
            {
                ScriptNet::QueueSyncArrival(*World, Entity, Index, Names.GetData(), (uint32)Names.Num());
            }
        }
    }

    void AppendScriptRpc(TVector<uint8>& Batch, uint32 Guid, FScriptRpcCall& Call)
    {
        TVector<uint8> Message;
        FNetArchive Writer(Message);
        uint8 Type = static_cast<uint8>(ENetMessage::ScriptRpc);
        Writer << Type;
        WriteNetGuid(Writer, Guid);
        Call.Serialize(Writer);
        AppendFramedMessage(Batch, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
    }

    namespace
    {
        struct FSpawnComponent
        {
            uint32 WireIndex = 0;
            void*  Data      = nullptr;
            void*  Base      = nullptr;
        };

        // A component made off to the side, gone with its scope.
        struct FStagedComponent
        {
            FStagedComponent(const FComponentOps* InOps) : Ops(InOps), Value(InOps->New()) {}
            FStagedComponent(FStagedComponent&& Other) noexcept : Ops(Other.Ops), Value(Other.Value) { Other.Value = nullptr; }
            FStagedComponent& operator = (FStagedComponent&&) = delete;
            ~FStagedComponent() { if (Value != nullptr) { Ops->Delete(Value); } }

            const FComponentOps* Ops   = nullptr;
            void*                Value = nullptr;
        };

        bool SameWhole(const CStruct* Type, const void* A, const void* B)
        {
            return Algo::AllOf(Type->GetNetWholeFields(), [&](const FNetField& Field) { return Field.Property->Identical_InContainer(A, B); });
        }

        FName ScriptClassOf(const TStrongObjectPtr<CEntityScript>& Script)
        {
            return Script != nullptr ? Script->GetClass()->GetName() : FName();
        }

        TSpan<const TStrongObjectPtr<CEntityScript>> ScriptListOf(ECS::FRegistry* Registry, ECS::FEntity Entity)
        {
            const SEntityScriptComponent* Component = Registry != nullptr ? ScriptsOf(*Registry, Entity) : nullptr;
            return Component != nullptr ? TSpan<const TStrongObjectPtr<CEntityScript>>(Component->Scripts.GetData(), Component->Scripts.Num()) : TSpan<const TStrongObjectPtr<CEntityScript>>();
        }

        // Client, gives the entity the host's scripts in the host's order, keeping those the prefab gave it. None of them is attached yet. False when one cannot be made here.
        bool ReadScriptClasses(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            SEntityScriptComponent& Component = Registry.GetOrEmplace<SEntityScriptComponent>(Entity);
            TVector<TStrongObjectPtr<CEntityScript>> Known = Move(Component.Scripts);
            Component.Scripts.Reset();
            bool bAllMade = true;
            for (uint32 Left = ReadVarUInt(Ar); Left > 0 && !Ar.HasError(); --Left)
            {
                const FName ClassName = ReadClassName(Ar);
                const int32 Same = Known.IndexOfByPredicate([&](const TStrongObjectPtr<CEntityScript>& Script) { return ScriptClassOf(Script) == ClassName; });
                if (Same != Constants::kIndexNone)
                {
                    Component.Scripts.Add(Known[Same]);
                    Known.RemoveAt(Same);
                    continue;
                }
                CClass* Class = ClassName.IsNone() ? nullptr : FScriptableRegistry::ResolveClass(ClassName);
                const bool bScript = Class != nullptr && Class->IsChildOf(CEntityScript::StaticClass()) && !Class->IsAbstract();
                if (!bScript && !ClassName.IsNone())
                {
                    bAllMade = false;
                    LOG_WARN("[Net] A spawned entity has script class '{}', which this peer cannot load.", *ClassName);
                }
                Component.Scripts.Add(bScript ? NewObject<CEntityScript>(Class, nullptr, NAME_None, FGuid::New(), OF_Transient) : TStrongObjectPtr<CEntityScript>());
            }
            EntityScripts::NoteStructureChange();
            return bAllMade;
        }
    }

    void WriteSpawnedEntity(FNetArchive& Ar, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity, const FNetAuthored& Authored, bool bPlaced, ENetRecipient To)
    {
        LUMINA_PROFILE_SCOPE();
        const FReplTypeTable& Types = State.ReplTypes;
        TVector<FSpawnComponent>  Components;
        TVector<uint32>           Removed;
        TVector<FStagedComponent> Renamed;
        ForEachReplicatedComponent(Registry, Types, Entity, [&](uint32 WireIndex, CStruct* Type, void* Data)
        {
            if (Type == STagComponent::StaticStruct())
            {
                return;
            }
            const FReplTypeTable::FEntry& Entry = Types.ByIndex[WireIndex];
            bool  bKnown = Authored.Registry != nullptr && Entry.Ops->Has(*Authored.Registry, Authored.Entity);
            void* Base   = bKnown ? FindComponentPtr(*Authored.Registry, Authored.Entity, Type) : Entry.Default;
            if (Type == SNetworkComponent::StaticStruct() && !bKnown && Authored.Inherited != nullptr)
            {
                bKnown = true;
                Base   = const_cast<SNetworkComponent*>(Authored.Inherited);
            }
            else if (Type == STransformComponent::StaticStruct())
            {
                // First, since what reacts to the others arriving may ask where the entity is.
                if (bPlaced) { Base = Data; }
                if (!bKnown) { Components.Insert(FSpawnComponent{ WireIndex, Data, Base }, 0); return; }
            }
            if (bKnown && Data != nullptr && Authored.Copies != nullptr && Base != Data && Base != Authored.Inherited)
            {
                FStagedComponent& Copy = Renamed.EmplaceGetRef(Entry.Ops);
                for (const FNetField& Field : Type->GetNetWholeFields())
                {
                    Field.Property->CopyCompleteValue_InContainer(Copy.Value, Base);
                }
                ECS::Utils::RemapEntityReferences(Type, Copy.Value, *Authored.Copies, true);
                Base = Copy.Value;
            }
            if (!bKnown || (Data != nullptr && Base != Data && !SameWhole(Type, Data, Base)))
            {
                Components.Emplace(WireIndex, Data, Base);
            }
        });
        for (const uint32 WireIndex : Authored.Components)
        {
            if (!Types.ByIndex[WireIndex].Ops->Has(Registry, Entity) && Types.ByIndex[WireIndex].Struct != STagComponent::StaticStruct())
            {
                Removed.Add(WireIndex);
            }
        }

        TVector<FName> Tags;
        TVector<FName> KnownTags;
        ECS::Utils::ForEachEntityTag(Registry, Entity, [&](const FName& Tag) { Tags.Add(Tag); });
        if (Authored.Registry != nullptr)
        {
            ECS::Utils::ForEachEntityTag(*Authored.Registry, Authored.Entity, [&](const FName& Tag) { KnownTags.Add(Tag); });
        }

        const TSpan<const TStrongObjectPtr<CEntityScript>> Scripts      = ScriptListOf(&Registry, Entity);
        const TSpan<const TStrongObjectPtr<CEntityScript>> KnownScripts = ScriptListOf(Authored.Registry, Authored.Entity);
        bool bSameScripts = Scripts.Num() == KnownScripts.Num();
        bool bSameStates  = Authored.Copies == nullptr;
        for (int32 Index = 0; Index < static_cast<int32>(Scripts.Num()); ++Index)
        {
            bSameScripts = bSameScripts && ScriptClassOf(Scripts[Index]) == ScriptClassOf(KnownScripts[Index]);
            bSameStates  = bSameStates && bSameScripts && (Scripts[Index] == nullptr || SameWhole(Scripts[Index]->GetClass(), Scripts[Index].Get(), KnownScripts[Index].Get()));
        }
        const bool bHasStates = Algo::AnyOf(Scripts, [](const TStrongObjectPtr<CEntityScript>& Script) { return Script != nullptr && !Script->GetClass()->GetNetWholeFields().IsEmpty(); });

        uint8 News = 0;
        News |= !Components.IsEmpty() || !Removed.IsEmpty() ? SpawnNews_Components : 0;
        News |= Tags.Num() != KnownTags.Num() || !Algo::AllOf(Tags, [&](const FName& Tag) { return KnownTags.Contains(Tag); }) ? SpawnNews_Tags : 0;
        News |= !bSameScripts ? SpawnNews_Scripts : 0;
        News |= bHasStates && !bSameStates ? SpawnNews_ScriptStates : 0;
        Ar << News;

        if (News & SpawnNews_Components)
        {
            WriteVarUInt(Ar, static_cast<uint32>(Components.Num() + Removed.Num()));
            for (const uint32 WireIndex : Removed)
            {
                WriteNews(Ar, WireIndex, EComponentNews::Removed);
            }
            for (const FSpawnComponent& Component : Components)
            {
                WriteNews(Ar, Component.WireIndex, EComponentNews::Whole);
                WriteWhole(Ar, Types.ByIndex[Component.WireIndex].Struct, Component.Data, Component.Base, To);
            }
        }
        if (News & SpawnNews_Tags)
        {
            WriteVarUInt(Ar, static_cast<uint32>(Tags.Num()));
            for (FName& Tag : Tags) { Ar.SerializeName(Tag); }
        }
        if (News & SpawnNews_Scripts)
        {
            WriteVarUInt(Ar, static_cast<uint32>(Scripts.Num()));
            for (const TStrongObjectPtr<CEntityScript>& Script : Scripts) { WriteClassName(Ar, ScriptClassOf(Script)); }
        }
        if (News & SpawnNews_ScriptStates)
        {
            for (const TStrongObjectPtr<CEntityScript>& Script : Scripts)
            {
                if (Script != nullptr) { Script->GetClass()->NetSerializeWhole(Ar, Script.Get(), To); }
            }
        }
    }

    void ReadSpawnedEntity(FNetArchive& Ar, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity)
    {
        LUMINA_PROFILE_SCOPE();
        uint8 News = 0;
        Ar << News;

        TVector<CStruct*> Applied;
        const FReplTypeTable& Types = State.ReplTypes;
        for (uint32 Left = (News & SpawnNews_Components) ? ReadVarUInt(Ar) : 0u; Left > 0; --Left)
        {
            const uint32 Encoded = ReadVarUInt(Ar);
            const uint32 Index   = Encoded >> kNewsBits;
            if (Ar.HasError() || Index >= static_cast<uint32>(Types.ByIndex.Num()))
            {
                Ar.SetHasError(true);
                return;
            }
            CStruct* const Type = Types.ByIndex[Index].Struct;
            if (static_cast<EComponentNews>(Encoded & ((1u << kNewsBits) - 1u)) == EComponentNews::Removed)
            {
                Types.ByIndex[Index].Ops->Remove(Registry, Entity);
                continue;
            }
            if (void* const Live = FindComponentPtr(Registry, Entity, Type))
            {
                // It is what the host wrote against, so only what differs is read over it.
                Type->NetReadAllDelta(Ar, Live);
                Ar.AlignToByte();
            }
            else
            {
                ReadWhole(Ar, Registry, Entity, Type, true);
            }
            if (Ar.HasError())
            {
                return;
            }
            Applied.Add(Type);
        }

        if (News & SpawnNews_Tags)
        {
            ECS::Utils::SetEntityTag(Registry, Entity, FName());
            for (uint32 Left = ReadVarUInt(Ar); Left > 0 && !Ar.HasError(); --Left)
            {
                FName Tag;
                Ar.SerializeName(Tag);
                if (!Tag.IsNone()) { Registry.NamedStorage<STagComponent>(Tag).EmplaceOrReplace(Entity).Tag = Tag; }
            }
        }
        const bool bAllScripts = !(News & SpawnNews_Scripts) || ReadScriptClasses(Ar, Registry, Entity);
        if (News & SpawnNews_ScriptStates)
        {
            if (!bAllScripts)
            {
                // Without the class its bytes cannot be skipped, so the rest of the message is unreadable.
                Ar.SetHasError(true);
                return;
            }
            for (const TStrongObjectPtr<CEntityScript>& Script : ScriptListOf(&Registry, Entity))
            {
                if (Script != nullptr) { Script->GetClass()->NetSerializeWhole(Ar, Script.Get()); }
            }
        }

        for (CStruct* Type : Applied)
        {
            Type->GetComponentOps()->Patch(Registry, Entity);
        }
    }

    void AppendFramedMessage(TVector<uint8>& Batch, const uint8* Msg, SIZE_T MsgSize)
    {
        if (MsgSize == 0)
        {
            return;
        }
        if (MsgSize > MaxFramedMessageSize)
        {
            LOG_ERROR("[Net] A message of type {} takes {} bytes and one may hold {}, so it was not sent.", Msg[0], (uint64)MsgSize, (uint64)MaxFramedMessageSize);
            return;
        }
        const uint16 Len = static_cast<uint16>(MsgSize);
        Batch.Add(static_cast<uint8>(Len & 0xFF));
        Batch.Add(static_cast<uint8>((Len >> 8) & 0xFF));
        Batch.Append(Msg, IntCastChecked<int32>(MsgSize));
    }

    void AppendCountedMessages(TVector<uint8>& Batch, ENetMessage Type, int32 NumEntries, TFunctionRef<bool(FNetArchive&, int32)> WriteEntry)
    {
        constexpr SIZE_T HeaderBytes = sizeof(uint8) + sizeof(uint16);
        TVector<uint8> Entries;
        TVector<uint8> Entry;
        TVector<uint8> Message;
        uint16 Count = 0;
        auto Flush = [&]()
        {
            if (Count == 0)
            {
                return;
            }
            Message.Reset();
            FNetArchive Writer(Message);
            uint8 TypeByte = static_cast<uint8>(Type);
            Writer << TypeByte;
            Writer << Count;
            Message.Append(Entries.GetData(), Entries.Num());
            AppendFramedMessage(Batch, Message.GetData(), static_cast<SIZE_T>(Message.Num()));
            Entries.Reset();
            Count = 0;
        };
        for (int32 Index = 0; Index < NumEntries; ++Index)
        {
            Entry.Reset();
            FNetArchive Writer(Entry);
            if (!WriteEntry(Writer, Index))
            {
                continue;
            }
            if (HeaderBytes + Entries.Num() + Entry.Num() > MaxFramedMessageSize || Count == UINT16_MAX)
            {
                Flush();
            }
            Entries.Append(Entry.GetData(), Entry.Num());
            ++Count;
        }
        Flush();
    }

    void SendFramed(INetworkTransport& Transport, FConnectionHandle Connection, const uint8* Msg, SIZE_T MsgSize, uint8 Channel, ESendMode Mode)
    {
        TVector<uint8> Framed;
        Framed.Reserve(IntCastChecked<int32>(MsgSize + 2));
        AppendFramedMessage(Framed, Msg, MsgSize);
        Transport.Send(Connection, Framed.GetData(), static_cast<SIZE_T>(Framed.Num()), Channel, Mode);
    }

    void ForEachFramedMessage(const uint8* Data, SIZE_T Size, const TFunction<void(const uint8*, SIZE_T)>& Fn)
    {
        SIZE_T Offset = 0;
        while (Offset + 2 <= Size)
        {
            const uint16 Len = static_cast<uint16>(Data[Offset]) | (static_cast<uint16>(Data[Offset + 1]) << 8);
            Offset += 2;
            if (Offset + Len > Size)
            {
                break; // truncated / corrupt
            }
            Fn(Data + Offset, static_cast<SIZE_T>(Len));
            Offset += Len;
        }
    }

    namespace
    {
        // A peer refuses indices at or past MaxIncomingNetIndex, so minting one further is never deliverable.
        template <typename TMap>
        bool TryMintOutgoingIndex(TMap& Map, const char* Kind, uint32& OutIndex)
        {
            if (Map.NextIndex >= MaxIncomingNetIndex)
            {
                if (!Map.bLoggedRefusal)
                {
                    LOG_WARN("[Net] Outgoing {} index space is exhausted at {}, peers will drop any further export.", Kind, MaxIncomingNetIndex);
                    Map.bLoggedRefusal = true;
                }
                return false;
            }
            OutIndex = Map.NextIndex++;
            return true;
        }

        // Get-or-assign a stable index for an object, queuing an export of its GUID the first time.
        uint32 NetObj_GetOrAssign(FNetObjectMap& Map, CObject* Obj)
        {
            const FGuid Guid = Obj != nullptr ? Obj->GetGUID() : FGuid::Invalid();
            if (!Guid.IsValid()) { return 0; }
            auto It = Map.GuidToIndex.Find(Guid);
            if (It != nullptr) { return (*It); }
            uint32 Index = 0;
            if (!TryMintOutgoingIndex(Map, "object", Index)) { return 0; }
            Map.GuidToIndex[Guid]  = Index;
            Map.IndexToGuid[Index] = Guid;
            Map.PendingExports.Add(Index);
            return Index;
        }

        // A failure is cached, so a missing asset is tried once rather than per reference, while one that died since is looked up again.
        CObject* NetObj_Resolve(FNetObjectMap& Map, uint32 Index)
        {
            if (Index == 0)
            {
                return nullptr;
            }
            auto Oit = Map.IndexToObject.Find(Index);
            if (Oit != nullptr)
            {
                if (CObject* Live = Oit->Get())
                {
                    return Live;
                }
                Map.IndexToObject.Remove(Index);
            }
            else if (Map.FailedIndices.Contains(Index))
            {
                return nullptr;
            }
            
            auto Git = Map.IndexToGuid.Find(Index);
            if (Git == nullptr)
            {
                return nullptr;
            }
            
            CObject* Obj = FindObject<CObject>(*Git);
            if (Obj == nullptr)
            {
                Obj = StaticLoadObject(*Git);
            }
            
            if (Obj == nullptr)
            {
                LOG_WARN("[Net] Replicated object index {} (GUID {}) not found and load failed -- marking failed (null).", Index, *Git->ToString());
            }
            if (Obj != nullptr)
            {
                Map.IndexToObject[Index] = Obj;
            }
            else
            {
                Map.FailedIndices.Add(Index);
            }
            return Obj;
        }

        const FString& DocumentKey(const SUIDocumentRef& Ref)
        {
            return !Ref.Guid.IsEmpty() ? Ref.Guid : Ref.Path;
        }

        // Get-or-assign a stable index for an asset ref, keyed by GUID (else Path) so it dedupes.
        uint32 NetAsset_GetOrAssign(FNetAssetMap& Map, const SUIDocumentRef& Ref)
        {
            if (Ref.IsNull()) { return 0; }
            const FString& Key = DocumentKey(Ref);
            auto It = Map.KeyToIndex.Find(Key);
            if (It != nullptr) { return (*It); }
            uint32 Index = 0;
            if (!TryMintOutgoingIndex(Map, "asset", Index)) { return 0; }
            Map.KeyToIndex[Key]   = Index;
            Map.IndexToRef[Index] = Ref;
            Map.PendingExports.Add(Index);
            return Index;
        }

        SUIDocumentRef NetAsset_Resolve(FNetAssetMap& Map, uint32 Index)
        {
            if (Index == 0) { return SUIDocumentRef(); }
            auto It = Map.IndexToRef.Find(Index);
            return It != nullptr ? (*It) : SUIDocumentRef();
        }

        // Get-or-assign a stable index for a name, keyed by the FName itself so it dedupes.
        uint32 NetName_GetOrAssign(FNetNameMap& Map, const FName& Name)
        {
            if (Name.IsNone()) { return 0; }
            auto It = Map.KeyToIndex.Find(Name);
            if (It != nullptr) { return (*It); }
            uint32 Index = 0;
            if (!TryMintOutgoingIndex(Map, "name", Index)) { return 0; }
            Map.KeyToIndex[Name]   = Index;
            Map.IndexToName[Index] = Name;
            Map.PendingExports.Add(Index);
            return Index;
        }

        FName NetName_Resolve(FNetNameMap& Map, uint32 Index)
        {
            if (Index == 0) { return FName(); }
            auto It = Map.IndexToName.Find(Index);
            return It != nullptr ? (*It) : FName();
        }

        bool AcceptIncomingIndex(uint32 Index, bool& bLoggedRefusal, const char* Kind)
        {
            if (Index < MaxIncomingNetIndex)
            {
                return true;
            }
            if (!bLoggedRefusal)
            {
                LOG_WARN("[Net] Dropped a {} export with index {}, a peer may use at most {} indices.", Kind, Index, MaxIncomingNetIndex);
                bLoggedRefusal = true;
            }
            return false;
        }

        uint32 EntityToNetGuid(const FNetWorldState& State, uint32 Raw)
        {
            const ECS::FEntity Entity = static_cast<ECS::FEntity>(Raw);
            if (State.Registry == nullptr || Entity == ECS::NullEntity || !State.Registry->IsValid(Entity))
            {
                return 0u;
            }
            const SNetworkComponent* Net = State.Registry->TryGet<ECS::Read<SNetworkComponent>>(Entity);
            return Net != nullptr ? Net->NetGUID.Value : 0u;
        }

        uint32 NetGuidToEntity(const FNetWorldState& State, uint32 Guid)
        {
            const ECS::FEntity Entity = Guid != 0 ? State.GuidTable.Find(SNetGUID{ Guid }) : ECS::NullEntity;
            return static_cast<uint32>(Entity.Value);
        }
    }

    void BindWriters(FNetArchive& Ar, FNetWorldState& State)
    {
        Ar.EntityToNetGUID    = [&State](uint32 Raw)         { return EntityToNetGuid(State, Raw); };
        Ar.ObjectToNetIndex   = [&State](CObject* O)        { return NetObj_GetOrAssign(State.OutObjects, O); };
        Ar.DocumentRefToNetIndex = [&State](const SUIDocumentRef& R) { return NetAsset_GetOrAssign(State.OutAssets, R); };
        Ar.NameToNetIndex     = [&State](const FName& N)     { return NetName_GetOrAssign(State.OutNames, N); };
    }

    void BindMinting(FNetDiffer& Differ, FNetWorldState& State)
    {
        BindWriters(Differ.Hooks, State);
    }

    void BindLooking(FNetArchive& Ar, const FNetWorldState& State, bool& bNeedsMint)
    {
        const auto Look = [&bNeedsMint](const auto& Indices, const auto& Key) -> uint32
        {
            const uint32* const Index = Indices.Find(Key);
            bNeedsMint |= Index == nullptr;
            return Index != nullptr ? *Index : 0u;
        };
        Ar.EntityToNetGUID  = [&State](uint32 Raw) { return EntityToNetGuid(State, Raw); };
        Ar.ObjectToNetIndex = [&State, Look](CObject* Object)
        {
            const FGuid Guid = Object != nullptr ? Object->GetGUID() : FGuid::Invalid();
            return Guid.IsValid() ? Look(State.OutObjects.GuidToIndex, Guid) : 0u;
        };
        Ar.DocumentRefToNetIndex = [&State, Look](const SUIDocumentRef& Ref)
        {
            return Ref.IsNull() ? 0u : Look(State.OutAssets.KeyToIndex, DocumentKey(Ref));
        };
        Ar.NameToNetIndex = [&State, Look](const FName& Name) { return Name.IsNone() ? 0u : Look(State.OutNames.KeyToIndex, Name); };
    }

    void BindEntityIds(FNetArchive& Ar, FNetWorldState& State)
    {
        Ar.EntityToNetGUID = [&State](uint32 Raw)  { return EntityToNetGuid(State, Raw); };
        Ar.NetGUIDToEntity = [&State](uint32 Guid) { return NetGuidToEntity(State, Guid); };
    }

    const char* MessageName(uint32 Type)
    {
        switch (static_cast<ENetMessage>(Type))
        {
            case ENetMessage::TransformSnapshot: return "transform";
            case ENetMessage::ScriptRpc:         return "rpc";
            case ENetMessage::OwnershipUpdate:   return "ownership";
            case ENetMessage::SpawnEntity:       return "spawn";
            case ENetMessage::DespawnEntity:     return "despawn";
            case ENetMessage::TearOffEntity:     return "tearoff";
            case ENetMessage::EventMessage:      return "message";
            case ENetMessage::LoadSubLevel:
            case ENetMessage::UnloadSubLevel:    return "sublevel";
            case ENetMessage::PropertyUpdate:
            case ENetMessage::PropertyPacket:    return "property";
            case ENetMessage::MoveAck:           return "moveack";
            case ENetMessage::ObjectExport:      return "objects";
            case ENetMessage::AssetExport:       return "assets";
            case ENetMessage::NameExport:        return "names";
            case ENetMessage::AssignPeerId:
            case ENetMessage::Welcome:
            case ENetMessage::ClientReady:       return "handshake";
            case ENetMessage::SimStart:
            case ENetMessage::SimInput:
            case ENetMessage::SimChecksum:       return "simulation";
            case ENetMessage::PropertyFence:     return "fence";
            case ENetMessage::Transfer:          return "transfer";
            case ENetMessage::StateRequest:      return "staterequest";
            default:                             return "other";
        }
    }

    void BindReaders(FNetArchive& Ar, FNetWorldState& State)
    {
        // An update that failed halfway leaves names behind that are not this one's.
        State.References.Named.Reset();
        Ar.NetGUIDToEntity = [&State](uint32 Guid)
        {
            State.References.Name(Guid);
            return NetGuidToEntity(State, Guid);
        };

        Ar.NetIndexToObject = [&State, &Ar](uint32 I)
        {
            const FNetObjectMap& Map = State.InObjects;
            Ar.bUnresolvedReference |= I != 0 && Map.IndexToGuid.Find(I) == nullptr && Map.IndexToObject.Find(I) == nullptr;
            return NetObj_Resolve(State.InObjects, I);
        };

        Ar.NetIndexToDocumentRef = [&State, &Ar](uint32 I, SUIDocumentRef& Out)
        {
            Ar.bUnresolvedReference |= I != 0 && State.InAssets.IndexToRef.Find(I) == nullptr;
            Out = NetAsset_Resolve(State.InAssets, I);
        };

        Ar.NetIndexToName = [&State, &Ar](uint32 I, FName& Out)
        {
            Ar.bUnresolvedReference |= I != 0 && State.InNames.IndexToName.Find(I) == nullptr;
            Out = NetName_Resolve(State.InNames, I);
        };
    }

    void BuildObjectExport(const FNetObjectMap& Map, const TVector<uint32>& Indices, TVector<uint8>& Batch)
    {
        AppendCountedMessages(Batch, ENetMessage::ObjectExport, Indices.Num(), [&](FNetArchive& Writer, int32 Entry)
        {
            uint32 Index = Indices[Entry];
            auto It = Map.IndexToGuid.Find(Index);
            if (It == nullptr) { return false; }
            FGuid Guid = (*It);
            Writer << Index;
            Writer << Guid;
            return true;
        });
    }

    void ApplyObjectExport(FNetObjectMap& Map, const uint8* Data, SIZE_T Size)
    {
        FNetArchive Reader(Data, Size);
        uint8  Type  = 0;
        uint16 Count = 0;
        Reader << Type;
        Reader << Count;
        for (uint16 i = 0; i < Count; ++i)
        {
            uint32 Index = 0;
            FGuid  Guid;
            Reader << Index;
            Reader << Guid;
            if (Reader.HasError()) { break; }
            if (!AcceptIncomingIndex(Index, Map.bLoggedRefusal, "object")) { continue; }
            Map.IndexToGuid[Index] = Guid;
            Map.IndexToObject.Remove(Index); // re-resolve lazily against the latest GUID
            Map.FailedIndices.Remove(Index);
        }
    }

    void BuildAssetExport(const FNetAssetMap& Map, const TVector<uint32>& Indices, TVector<uint8>& Batch)
    {
        AppendCountedMessages(Batch, ENetMessage::AssetExport, Indices.Num(), [&](FNetArchive& Writer, int32 Entry)
        {
            uint32 Index = Indices[Entry];
            auto It = Map.IndexToRef.Find(Index);
            if (It == nullptr) { return false; }
            FString Path = It->Path;
            FString Guid = It->Guid;
            Writer << Index;
            Writer << Path;
            Writer << Guid;
            return true;
        });
    }

    void ApplyAssetExport(FNetAssetMap& Map, const uint8* Data, SIZE_T Size)
    {
        FNetArchive Reader(Data, Size);
        uint8  Type  = 0;
        uint16 Count = 0;
        Reader << Type;
        Reader << Count;
        for (uint16 i = 0; i < Count; ++i)
        {
            uint32  Index = 0;
            FString Path, Guid;
            Reader << Index;
            Reader << Path;
            Reader << Guid;
            if (Reader.HasError()) { break; }
            if (!AcceptIncomingIndex(Index, Map.bLoggedRefusal, "asset")) { continue; }
            SUIDocumentRef Ref;
            Ref.Path = Path;
            Ref.Guid = Guid;
            Map.IndexToRef[Index] = Ref;
        }
    }

    void BuildNameExport(const FNetNameMap& Map, const TVector<uint32>& Indices, TVector<uint8>& Batch)
    {
        AppendCountedMessages(Batch, ENetMessage::NameExport, Indices.Num(), [&](FNetArchive& Writer, int32 Entry)
        {
            uint32 Index = Indices[Entry];
            auto It = Map.IndexToName.Find(Index);
            if (It == nullptr) { return false; }
            FString Str = It->ToString();
            Writer << Index;
            Writer << Str;
            return true;
        });
    }

    void ApplyNameExport(FNetNameMap& Map, const uint8* Data, SIZE_T Size)
    {
        FNetArchive Reader(Data, Size);
        uint8  Type  = 0;
        uint16 Count = 0;
        Reader << Type;
        Reader << Count;
        for (uint16 i = 0; i < Count; ++i)
        {
            uint32  Index = 0;
            FString Str;
            Reader << Index;
            Reader << Str;
            if (Reader.HasError()) { break; }
            if (!AcceptIncomingIndex(Index, Map.bLoggedRefusal, "name")) { continue; }
            Map.IndexToName[Index] = FName(Str); // interns the string in this peer's name table
        }
    }
}
