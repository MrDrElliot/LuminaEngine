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
            if (St->GetComponentOps() != nullptr && St->IsReplicated())
            {
                ByIndex.Emplace(St);
            }
        });
        Algo::Sort(ByIndex, [](const FEntry& A, const FEntry& B)
        {
            return strcmp(*A.Struct->GetName(), *B.Struct->GetName()) < 0;
        });

        for (int32 i = 0; i < ByIndex.Num(); ++i)
        {
            const int32 TypeId = static_cast<int32>(ByIndex[i].Struct->GetComponentOps()->TypeId);
            if (TypeId >= TypeIdToIndex.Num())
            {
                TypeIdToIndex.SetNum(TypeId + 1, Constants::kIndexNone);
            }
            TypeIdToIndex[TypeId] = i;
        }
    }

    FReplTypeTable::~FReplTypeTable()
    {
        for (const FEntry& Entry : ByIndex)
        {
            if (Entry.Default != nullptr)
            {
                Entry.Struct->GetComponentOps()->Delete(Entry.Default);
            }
        }
    }

    void* FReplTypeTable::DefaultFor(uint32 WireIndex)
    {
        FEntry& Entry = ByIndex[WireIndex];
        if (Entry.Default == nullptr)
        {
            Entry.Default = Entry.Struct->GetComponentOps()->New();
        }
        return Entry.Default;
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

        constexpr uint32 kNewsBits = 2;

        void WriteNews(FNetArchive& Ar, uint32 WireIndex, EComponentNews News)
        {
            WriteVarUInt(Ar, (WireIndex << kNewsBits) | static_cast<uint32>(News));
        }

        // Every value of one component against its default, ending on a whole byte.
        void WriteWhole(FNetArchive& Ar, FReplTypeTable& Types, uint32 WireIndex, void* Data)
        {
            if (Data != nullptr)
            {
                Types.ByIndex[WireIndex].Struct->NetWriteAllDelta(Ar, Data, Types.DefaultFor(WireIndex));
                Ar.AlignToByte();
            }
        }

        // Read into a detached copy first, so the component's construct hooks see its real values. False when the bytes were bad.
        bool ReadWhole(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* Type)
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
                for (const FProperty* Property : Type->GetProperties())
                {
                    if (Property->IsNetSerialized())
                    {
                        Property->CopyCompleteValue_InContainer(Live, Staged);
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

        // A parent guid of 0 detaches, and an unspawned parent is retried when it spawns.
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

    void CollectComponentFieldsInto(ECS::FRegistry& Registry, ECS::FEntity Entity, FNetWorldState& State,
                                    bool bBaseline, FComponentRepState* DiffState, TVector<FComponentRepOut>& Out, const FNetDirty* Changed)
    {
        LUMINA_PROFILE_SCOPE();

        // Elements are reused so each block keeps its capacity instead of being freed and remade.
        int32 Emitted = 0;

        FNetReplicationScratch& Scratch = State.ReplicationScratch;
        TVector<uint8>&  CurBytes   = Scratch.FieldBytes;
        TVector<uint32>& CurOffsets = Scratch.FieldOffsets;
        TVector<uint8>&  Mask       = Scratch.Mask;

        Scratch.HookBytes.Reset();

        // BindWriters sets the hooks so refs mint into the outgoing maps exactly as a live write would.
        FNetArchive HookSrc(Scratch.HookBytes);
        Net::BindWriters(HookSrc, State);

        auto NextOut = [&]() -> FComponentRepOut&
        {
            FComponentRepOut& C = (Emitted < Out.Num()) ? Out[Emitted] : Out.EmplaceGetRef();
            ++Emitted;
            C.Block.Reset();
            return C;
        };

        // A client builds the entity from its spawn or its map, so only what came after the first diff has to arrive whole.
        const FComponentRepState* Told = DiffState != nullptr ? DiffState : Registry.TryGet<ECS::Read<FComponentRepState>>(Entity);
        const bool bMayGain = Told != nullptr && !Told->LastSent.IsEmpty();

        if (DiffState == nullptr && Told != nullptr)
        {
            // Its map gave a joiner everything the entity was authored with.
            for (const FComponentRepState::FRemoved& Lost : Told->Removed)
            {
                FComponentRepOut& C = NextOut();
                C.WireIndex = Lost.WireIndex;
                C.News = EComponentNews::Removed;
            }
        }

        const auto TellLost = [&](uint32 WireIndex)
        {
            FComponentRepOut& C = NextOut();
            C.WireIndex = WireIndex;
            C.News = EComponentNews::Removed;
            DiffState->Removed.Emplace(WireIndex, State.PropertyChange);
        };

        const auto Compare = [&](uint32 WireIndex, CStruct* St, void* Ptr)
        {
            // Current field bytes, flat; compare to the last-sent baseline to build the changed-field mask.
            St->NetSerializeSyncFlat(HookSrc, Ptr, CurBytes, CurOffsets);
            const uint32 N = CurOffsets.IsEmpty() ? 0u : (uint32)CurOffsets.Num() - 1u;

            const FRepFieldSnapshot* Before = Told != nullptr ? Told->LastSent.Find(WireIndex) : nullptr;
            const bool bWhole  = bMayGain && (Before == nullptr || (bBaseline && !Before->Whole.IsEmpty()));
            const bool bGained = DiffState != nullptr && Before == nullptr;

            FRepFieldSnapshot* Base = DiffState != nullptr ? &DiffState->LastSent[WireIndex] : nullptr;
            if (bGained)
            {
                Base->Added = State.PropertyChange;
                DiffState->Removed.RemoveAll([WireIndex](const FComponentRepState::FRemoved& R) { return R.WireIndex == WireIndex; });
            }

            // A layout change makes the old snapshot meaningless, so every field counts as changed.
            const bool bBaseUsable = Base != nullptr && Base->Num() == N;

            if (Base != nullptr)
            {
                Base->Changed.SetNum(N, State.PropertyChange);
            }

            const uint32 MaskBytes = (N + 7) / 8;
            Mask.Reset();
            Mask.SetNum(MaskBytes, 0);

            bool bAny = false;
            for (uint32 i = 0; i < N; ++i)
            {
                const uint32 Size = CurOffsets[i + 1] - CurOffsets[i];

                const bool bChanged = bBaseline || !bBaseUsable
                    || Base->FieldSize(i) != Size
                    || Memory::Memcmp(Base->FieldData(i), CurBytes.GetData() + CurOffsets[i], Size) != 0;

                if (bChanged)
                {
                    if (Base != nullptr)
                    {
                        Base->Changed[i] = State.PropertyChange;
                    }
                    Mask[i >> 3] |= static_cast<uint8>(1u << (i & 7));
                    bAny = true;
                }
            }

            if (Base != nullptr && (bAny || !bBaseUsable))
            {
                Base->Bytes.Reset();
                Base->Bytes.Append(CurBytes.begin(), CurBytes.end());
                Base->Offsets.Reset();
                Base->Offsets.Append(CurOffsets.begin(), CurOffsets.end());
            }

            // A component without fields still goes out once, so the client gains the tag too.
            if (!bBaseline && !bAny && !bGained)
            {
                return;
            }

            FComponentRepOut& C = NextOut();
            C.WireIndex = WireIndex;
            C.News = bWhole ? EComponentNews::Whole : EComponentNews::Fields;
            if (bWhole)
            {
                FNetArchive Writer(C.Block);
                Net::BindWriters(Writer, State);
                WriteWhole(Writer, State.ReplTypes, WireIndex, Ptr);
                if (Base != nullptr)
                {
                    Base->Whole = C.Block;
                }
            }
            C.Block.Append(Mask);
            for (uint32 i = 0; i < N; ++i)
            {
                if (Mask[i >> 3] & (1u << (i & 7)))
                {
                    const uint8* Field = CurBytes.GetData() + CurOffsets[i];
                    C.Block.Append(Field, Field + (CurOffsets[i + 1] - CurOffsets[i]));
                }
            }
        };

        if (Changed != nullptr && !Changed->bEverything && DiffState != nullptr && !bBaseline && !DiffState->LastSent.IsEmpty())
        {
            for (uint32 Word = 0; Word < std::size(Changed->Components); ++Word)
            {
                for (uint64 Left = Changed->Components[Word]; Left != 0; Left &= Left - 1)
                {
                    const uint32 WireIndex = Word * 64 + static_cast<uint32>(std::countr_zero(Left));
                    CStruct* Type = State.ReplTypes.ByIndex[WireIndex].Struct;
                    ECS::FSparseSet* Set = Registry.FindStorage(static_cast<ECS::FComponentTypeID>(Type->GetComponentOps()->TypeId));
                    if (Set != nullptr && Set->Contains(Entity))
                    {
                        Compare(WireIndex, Type, Set->GetRaw(Entity));
                    }
                    else if (DiffState->LastSent.Remove(WireIndex))
                    {
                        TellLost(WireIndex);
                    }
                }
            }
        }
        else
        {
            // A baseline reaches one client, so a removal waits for the next diff, which every client receives.
            if (DiffState != nullptr && !bBaseline)
            {
                DiffState->LastSent.RemoveAll([&](const auto& Pair)
                {
                    const bool bHeld = State.ReplTypes.ByIndex[Pair.Key].Struct->GetComponentOps()->Has(Registry, Entity);
                    if (!bHeld) { TellLost(Pair.Key); }
                    return !bHeld;
                });
            }
            ForEachReplicatedComponent(Registry, State.ReplTypes, Entity, Compare);
        }

        Out.SetNum(Emitted);
    }

    void WriteEntityComponents(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity, const TVector<FComponentRepOut>* Components)
    {
        LUMINA_PROFILE_SCOPE();
        // Recipient-independent, so the same precomputed blocks serve every recipient.
        uint16 Count = Components ? static_cast<uint16>(Components->Num()) : 0;
        Ar << Count;
        if (Components != nullptr)
        {
            for (const FComponentRepOut& C : *Components)
            {
                WriteNews(Ar, C.WireIndex, C.News);
                if (!C.Block.IsEmpty())
                {
                    Ar.Serialize(const_cast<uint8*>(C.Block.GetData()), static_cast<int64>(C.Block.Num()));
                }
            }
        }

        WriteNetGuid(Ar, GetReplicatedParentGuid(Registry, Entity));
    }

    void ReadEntityComponents(FNetArchive& Ar, ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity)
    {
        LUMINA_PROFILE_SCOPE();
        uint16 Count = 0;
        Ar << Count;

        // Patched after the loop so an OnRep handler sees every other component already applied.
        TVector<CStruct*>& Applied = State.ReplicationScratch.AppliedTypes;
        Applied.Reset();

        const FReplTypeTable& Types = State.ReplTypes;
        TVector<uint8>& Mask = State.ReplicationScratch.Mask;
        for (uint16 i = 0; i < Count; ++i)
        {
            const uint32 Encoded = ReadVarUInt(Ar);
            const uint32 Index = Encoded >> kNewsBits;
            const EComponentNews News = static_cast<EComponentNews>(Encoded & ((1u << kNewsBits) - 1u));
            if (Ar.HasError())
            {
                return;
            }

            if (Index >= static_cast<uint32>(Types.ByIndex.Num()))
            {
                // An unknown component cannot be skipped without a size prefix, so abort the entity.
                LOG_WARN("[Net] Replication: component type index {} out of range -- aborting.", Index);
                Ar.SetHasError(true);
                return;
            }

            CStruct* St = Types.ByIndex[Index].Struct;
            if (News == EComponentNews::Removed)
            {
                St->GetComponentOps()->Remove(Registry, Entity);
                continue;
            }
            if (News == EComponentNews::Whole && !ReadWhole(Ar, Registry, Entity, St))
            {
                return;
            }

            // The bitmask width is the struct's replicated-field count, the same on both peers.
            const uint32 N = St->GetNetSyncPropertyCount();
            const uint32 MaskBytes = (N + 7) / 8;
            Mask.Reset();
            Mask.SetNum(MaskBytes, 0);
            if (MaskBytes > 0)
            {
                Ar.Serialize(Mask.GetData(), static_cast<int64>(MaskBytes));
                if (Ar.HasError())
                {
                    return;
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
                return;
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

        // Always read to stay aligned, then resolved and reparented.
        const uint32 ParentGuid = ReadNetGuid(Ar);
        ApplyReplicatedParent(Registry, Entity, ParentGuid);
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

    bool CollectScriptFieldsInto(ECS::FRegistry& Registry, ECS::FEntity Entity, FNetWorldState& State,
                                 bool bBaseline, FComponentRepState* DiffState, TVector<FScriptRepOut>& Out)
    {
        LUMINA_PROFILE_SCOPE();
        Out.Reset();

        const SEntityScriptComponent* Component = ScriptsOf(Registry, Entity);
        if (Component == nullptr)
        {
            return false;
        }

        if (DiffState != nullptr)
        {
            auto IsLiveScript = [Component](const FObjectHandle& Handle)
            {
                return Algo::Contains(Component->Scripts, Handle, [](const TStrongObjectPtr<CEntityScript>& S) { return FObjectHandle(S.Get()); });
            };
            DiffState->ScriptLastSent.RemoveAll([&IsLiveScript](const auto& Pair) { return !IsLiveScript(Pair.Key); });
            DiffState->ScriptFieldSentTime.RemoveAll([&IsLiveScript](const auto& Pair) { return !IsLiveScript(Pair.Key); });
        }

        FNetReplicationScratch& Scratch = State.ReplicationScratch;
        TVector<uint8>&      CurBytes      = Scratch.FieldBytes;
        TVector<uint32>&     CurOffsets    = Scratch.FieldOffsets;
        TVector<FProperty*>& Fields        = Scratch.Fields;
        TVector<uint8>&      Held          = Scratch.Held;
        TVector<uint8>&      Merged        = Scratch.Merged;
        TVector<uint32>&     MergedOffsets = Scratch.MergedOffsets;
        bool bAnyHeld = false;
        const double Now = PlatformTime::Seconds();

        Scratch.HookBytes.Reset();
        FNetArchive HookSrc(Scratch.HookBytes);
        Net::BindWriters(HookSrc, State);

        for (int32 Index = 0; Index < Component->Scripts.Num(); ++Index)
        {
            CEntityScript* Script = Component->Scripts[Index].Get();
            if (Script == nullptr)
            {
                continue;
            }
            CClass* Class = Script->GetClass();
            if (Class->GetNetSyncPropertyCount() == 0)
            {
                continue;
            }

            Class->NetSerializeSyncFlat(HookSrc, Script, CurBytes, CurOffsets);
            const uint32 N = CurOffsets.IsEmpty() ? 0u : (uint32)CurOffsets.Num() - 1u;

            const FObjectHandle ScriptHandle(Script);
            FRepFieldSnapshot* Base = DiffState != nullptr ? &DiffState->ScriptLastSent[ScriptHandle] : nullptr;
            const bool bBaseUsable = Base != nullptr && Base->Num() == N;
            if (Base != nullptr)
            {
                Base->Changed.SetNum(N, State.PropertyChange);
            }

            FScriptRepOut Rep;
            Rep.ScriptIndex = Index;
            Rep.Block.SetNum((N + 7) / 8, 0);

            Held.Init(0, N);
            bool bFieldsResolved = false;

            bool bAny = false;
            bool bHeldHere = false;
            for (uint32 i = 0; i < N; ++i)
            {
                const uint32 Size = CurOffsets[i + 1] - CurOffsets[i];
                const bool bChanged = bBaseline || !bBaseUsable
                    || Base->FieldSize(i) != Size
                    || Memory::Memcmp(Base->FieldData(i), CurBytes.GetData() + CurOffsets[i], Size) != 0;
                if (!bChanged)
                {
                    continue;
                }

                // A rate-limited field that went out too recently waits, keeping its old baseline so it still reads as changed.
                if (!bBaseline && bBaseUsable && DiffState != nullptr)
                {
                    if (!bFieldsResolved)
                    {
                        Class->GetNetSyncProperties(Fields);
                        bFieldsResolved = true;
                    }
                    const double Interval = i < static_cast<uint32>(Fields.Num()) ? MinSendInterval(Fields[i]) : 0.0;
                    if (Interval > 0.0)
                    {
                        TVector<double>& SentTimes = DiffState->ScriptFieldSentTime[ScriptHandle];
                        SentTimes.SetNum(N, -1.0e9);
                        if (Now - SentTimes[i] < Interval)
                        {
                            Held[i] = 1;
                            bHeldHere = true;
                            continue;
                        }
                        SentTimes[i] = Now;
                    }
                }

                if (Base != nullptr)
                {
                    Base->Changed[i] = State.PropertyChange;
                }
                Rep.Block[i >> 3] |= static_cast<uint8>(1u << (i & 7));
                bAny = true;
            }

            if (Base != nullptr && !bHeldHere)
            {
                Base->Bytes.Reset();
                Base->Bytes.Append(CurBytes.begin(), CurBytes.end());
                Base->Offsets.Reset();
                Base->Offsets.Append(CurOffsets.begin(), CurOffsets.end());
            }
            else if (Base != nullptr)
            {
                Merged.Reset();
                MergedOffsets.Init(0u, 1);
                for (uint32 i = 0; i < N; ++i)
                {
                    const uint8* Source = Held[i] ? Base->FieldData(i) : CurBytes.GetData() + CurOffsets[i];
                    const uint32 Size = Held[i] ? Base->FieldSize(i) : CurOffsets[i + 1] - CurOffsets[i];
                    Merged.Append(Source, Size);
                    MergedOffsets.Add(static_cast<uint32>(Merged.Num()));
                }
                Base->Bytes.Reset();
                Base->Bytes.Append(Merged.begin(), Merged.end());
                Base->Offsets.Reset();
                Base->Offsets.Append(MergedOffsets.begin(), MergedOffsets.end());
                bAnyHeld = true;
            }

            if (!bAny)
            {
                continue;
            }

            for (uint32 i = 0; i < N; ++i)
            {
                if (Rep.Block[i >> 3] & (1u << (i & 7)))
                {
                    const uint8* Field = CurBytes.GetData() + CurOffsets[i];
                    Rep.Block.Append(Field, Field + (CurOffsets[i + 1] - CurOffsets[i]));
                }
            }
            Out.Add(Move(Rep));
        }
        return bAnyHeld;
    }

    void WriteScriptManifest(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SEntityScriptComponent* Component = ScriptsOf(Registry, Entity);
        const uint32 Count = Component != nullptr ? (uint32)Component->Scripts.Num() : 0u;
        WriteVarUInt(Ar, Count);
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            CEntityScript* Script = Component->Scripts[Index].Get();
            WriteClassName(Ar, Script != nullptr ? Script->GetClass()->GetName() : FName());
        }
    }

    uint32 ReadScriptManifest(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const uint32 Count = ReadVarUInt(Ar);
        for (uint32 Index = 0; Index < Count && !Ar.HasError(); ++Index)
        {
            const FName ClassName = ReadClassName(Ar);
            const SEntityScriptComponent* Component = ScriptsOf(Registry, Entity);
            const uint32 Present = Component != nullptr ? (uint32)Component->Scripts.Num() : 0u;
            if (Index < Present || ClassName.IsNone())
            {
                continue;
            }

            CClass* ScriptClass = FScriptableRegistry::ResolveClass(ClassName);
            if (ScriptClass == nullptr || EntityScripts::Attach(Registry, Entity, ScriptClass) == nullptr)
            {
                LOG_WARN("[Net] Spawned entity names script class '{}', which this peer cannot load; its later scripts shift index.", *ClassName);
            }
        }
        return Count;
    }

    void WriteEntityScripts(FNetArchive& Ar, const TVector<FScriptRepOut>& Scripts)
    {
        WriteVarUInt(Ar, (uint32)Scripts.Num());
        for (const FScriptRepOut& Rep : Scripts)
        {
            WriteVarUInt(Ar, Rep.ScriptIndex);
            if (!Rep.Block.IsEmpty())
            {
                Ar.Serialize(const_cast<uint8*>(Rep.Block.GetData()), static_cast<int64>(Rep.Block.Num()));
            }
        }
    }

    namespace
    {
        // A field mask and the fields it names, as NetReadSyncMasked takes them, straight from the bytes the last diff kept.
        void WriteFieldsSince(FNetArchive& Ar, const FRepFieldSnapshot& Snapshot, uint32 Since)
        {
            const uint32 Count = Snapshot.Num();
            for (uint32 First = 0; First < Count; First += 8)
            {
                uint8 Bits = 0;
                for (uint32 i = First; i < Math::Min(First + 8, Count); ++i)
                {
                    Bits |= Snapshot.Changed[i] > Since ? static_cast<uint8>(1u << (i - First)) : uint8(0);
                }
                Ar << Bits;
            }
            for (uint32 i = 0; i < Count; ++i)
            {
                if (Snapshot.Changed[i] > Since && Snapshot.FieldSize(i) > 0)
                {
                    Ar.Serialize(const_cast<uint8*>(Snapshot.FieldData(i)), static_cast<int64>(Snapshot.FieldSize(i)));
                }
            }
        }
    }

    void WriteEntitySince(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity, const FComponentRepState& State, uint32 Since)
    {
        uint16 Components = 0;
        for (const auto& [WireIndex, Snapshot] : State.LastSent)
        {
            Components += Snapshot.HasNewsSince(Since) ? 1 : 0;
        }
        for (const FComponentRepState::FRemoved& Removed : State.Removed)
        {
            Components += Removed.At > Since ? 1 : 0;
        }
        Ar << Components;
        for (const FComponentRepState::FRemoved& Removed : State.Removed)
        {
            if (Removed.At > Since)
            {
                WriteNews(Ar, Removed.WireIndex, EComponentNews::Removed);
            }
        }
        for (const auto& [WireIndex, Snapshot] : State.LastSent)
        {
            if (!Snapshot.HasNewsSince(Since))
            {
                continue;
            }
            const bool bWhole = Snapshot.Added > Since && !Snapshot.Whole.IsEmpty();
            WriteNews(Ar, WireIndex, bWhole ? EComponentNews::Whole : EComponentNews::Fields);
            if (bWhole)
            {
                Ar.Serialize(const_cast<uint8*>(Snapshot.Whole.GetData()), static_cast<int64>(Snapshot.Whole.Num()));
            }
            WriteFieldsSince(Ar, Snapshot, bWhole ? Snapshot.Added : Since);
        }
        WriteNetGuid(Ar, State.ParentGuid);

        const SEntityScriptComponent* Component = State.ScriptLastSent.IsEmpty() ? nullptr : ScriptsOf(Registry, Entity);
        const auto ForEachScript = [&](auto&& Func)
        {
            for (int32 Index = 0; Component != nullptr && Index < Component->Scripts.Num(); ++Index)
            {
                const FRepFieldSnapshot* Snapshot = State.ScriptLastSent.Find(FObjectHandle(Component->Scripts[Index].Get()));
                if (Snapshot != nullptr && Snapshot->HasNewsSince(Since))
                {
                    Func(static_cast<uint32>(Index), *Snapshot);
                }
            }
        };
        uint32 Scripts = 0;
        ForEachScript([&Scripts](uint32, const FRepFieldSnapshot&) { ++Scripts; });
        WriteVarUInt(Ar, Scripts);
        ForEachScript([&Ar, Since](uint32 Index, const FRepFieldSnapshot& Snapshot)
        {
            WriteVarUInt(Ar, Index);
            WriteFieldsSince(Ar, Snapshot, Since);
        });
    }

    void ReadEntityScripts(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        LUMINA_PROFILE_SCOPE();
        const uint32 Count = ReadVarUInt(Ar);

        FNetReplicationScratch& Scratch = Registry.Ctx().Find<FNetWorldState>()->ReplicationScratch;
        TVector<FProperty*>& Props = Scratch.Fields;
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
            Class->GetNetSyncProperties(Props);
            const uint32 N = (uint32)Props.Num();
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
                    const char* FieldName = *Props[Field]->GetPropertyName();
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

    void WriteSpawnComponents(FNetArchive& Ar, ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity)
    {
        LUMINA_PROFILE_SCOPE();
        struct FSpawnComponent { uint32 WireIndex; void* Data; };
        TVector<FSpawnComponent> Components;

        const CStruct* TransformStruct = STransformComponent::StaticStruct();
        ForEachReplicatedComponent(Registry, State.ReplTypes, Entity, [&](uint32 WireIndex, CStruct* St, void* Data)
        {
            const FSpawnComponent Entry{ WireIndex, Data };
            if (St == TransformStruct)
            {
                Components.Insert(Entry, 0);
            }
            else
            {
                Components.Add(Entry);
            }
        });

        uint16 Count = static_cast<uint16>(Components.Num());
        Ar << Count;
        for (const FSpawnComponent& Component : Components)
        {
            WriteVarUInt(Ar, Component.WireIndex);
            WriteWhole(Ar, State.ReplTypes, Component.WireIndex, Component.Data);
        }

        WriteNetGuid(Ar, GetReplicatedParentGuid(Registry, Entity));
    }

    void ReadSpawnComponents(FNetArchive& Ar, ECS::FRegistry& Registry, const FNetWorldState& State, ECS::FEntity Entity)
    {
        LUMINA_PROFILE_SCOPE();
        uint16 Count = 0;
        Ar << Count;

        TVector<CStruct*> Applied;
        const FReplTypeTable& Types = State.ReplTypes;
        for (uint16 i = 0; i < Count; ++i)
        {
            const uint32 Index = ReadVarUInt(Ar);
            if (Ar.HasError() || Index >= static_cast<uint32>(Types.ByIndex.Num()))
            {
                Ar.SetHasError(true);
                return;
            }
            CStruct* St = Types.ByIndex[Index].Struct;
            if (!ReadWhole(Ar, Registry, Entity, St))
            {
                return;
            }
            Applied.Add(St);
        }

        for (CStruct* Type : Applied)
        {
            if (!Registry.IsValid(Entity))
            {
                break;
            }
            Type->GetComponentOps()->Patch(Registry, Entity);
        }

        const uint32 ParentGuid = ReadNetGuid(Ar);
        ApplyReplicatedParent(Registry, Entity, ParentGuid);
    }

    void WriteScriptStates(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SEntityScriptComponent* Component = Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Entity);
        const uint32 Count = Component != nullptr ? (uint32)Component->Scripts.Num() : 0u;
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            if (CEntityScript* Script = Component->Scripts[Index].Get())
            {
                Script->GetClass()->NetSerializeAll(Ar, Script);
            }
        }
    }

    void ReadScriptStates(FNetArchive& Ar, ECS::FRegistry& Registry, ECS::FEntity Entity, uint32 Count)
    {
        for (uint32 Index = 0; Index < Count && !Ar.HasError(); ++Index)
        {
            CEntityScript* Script = ScriptNet::ScriptAt(Registry, Entity, Index);
            if (Script == nullptr)
            {
                // Without the class the bytes cannot be skipped, so the rest of the message is unreadable.
                Ar.SetHasError(true);
                return;
            }
            Script->GetClass()->NetSerializeAll(Ar, Script);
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

        // Get-or-assign a stable index for an asset ref, keyed by GUID (else Path) so it dedupes.
        uint32 NetAsset_GetOrAssign(FNetAssetMap& Map, const SUIDocumentRef& Ref)
        {
            if (Ref.IsNull()) { return 0; }
            const FString& Key = !Ref.Guid.IsEmpty() ? Ref.Guid : Ref.Path;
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
