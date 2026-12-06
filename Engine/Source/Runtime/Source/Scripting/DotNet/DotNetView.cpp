#include "DotNetExport.h"
#include "ExportSignature.h"
#include "LayoutRegistry.h"
#include "Memory/Construct.h"
#include "World/ECS/Registry.h"
#include "Containers/Vector.h"
#include "Memory/Memory.h"
#include "Scripting/EntityScript.h"
#include "World/World.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Systems/SystemContext.h"

// One boundary crossing per CHUNK rather than per entity, rebinding a reused wrapper handle.

namespace Lumina::DotNetViewInternal
{
    // Snapshotting rather than holding a live iterator is what makes the view mutation-safe.
    struct FViewState
    {
        // The entities ViewBegin will offer, walked back to front like a native view.
        TVector<ECS::FEntity>      Entities;
        size_t                     Remaining = 0;
        const ECS::FSparseSet*     Driver = nullptr;
        int32                      DriverInclude = 0;
        TVector<ECS::FSparseSet*>  IncludeStorages;
        TVector<ECS::FSparseSet*>  ExcludeStorages;
        TVector<ECS::FSparseSet*>  RequireStorages;

        // The tracked includes a query writes in place, whose rows hand out their change-tick slots so a write handle stamps only what it touches.
        uint32                     StampMask = 0;
        uint32                     StampTick = 0;
        uint32                     TickSink = 0;

        // Set when the snapshot is the driver's dense array as it stood, so an unmoved driver finds each row at its snapshot slot.
        bool                       bSnapshotIsDriver = false;

        // Keeps every allocation, so a query that hands its state back walks again without one.
        void Reset()
        {
            Entities.Reset();
            IncludeStorages.Reset();
            ExcludeStorages.Reset();
            RequireStorages.Reset();
            Remaining = 0;
            Driver = nullptr;
            DriverInclude = 0;
            StampMask = 0;
            StampTick = 0;
            bSnapshotIsDriver = false;
        }
    };

    // Mirrors WalkHeader in QueryWalk.cs, everything a walk needs from its one crossing.
    struct FManagedWalk
    {
        const uint32* Entities;
        const uint32* Generation;
        int32 Count;
        int32 DriverInclude;
        uint32 StampTick;
        uint32 SeenGeneration;
        int32 NumProbes;
        int32 NumExcludes;
        int32 NumRequires;
        int32 Pad;
    };

    LE_REGISTER_LAYOUT_FIELDS("ECS.WalkHeader", FManagedWalk, Entities, Generation, Count, DriverInclude, StampTick, SeenGeneration, NumProbes, NumExcludes, NumRequires, Pad);

    // Mirrors RowProbe in View.cs, one pool's lookup, payload and stamp layout for a walk that finds its rows in C#.
    struct FManagedRowProbe
    {
        const ECS::FEntity* const* Pages;
        uint64 PageCount;
        uint8* const* PayloadPages;
        uint8* Packed;
        uint32* TickBase;
        const uint32* EpochSlot;
        uint32 ElementSize;
        uint32 PageShift;
        uint32 PageMask;
        uint32 TickStride;
        uint32 bPaged;
        uint32 Epoch;
    };

    LE_REGISTER_LAYOUT_FIELDS("ECS.RowProbe", FManagedRowProbe, Pages, PageCount, PayloadPages, Packed, TickBase, EpochSlot, ElementSize, PageShift, PageMask, TickStride, bPaged, Epoch);

    // PoolView in PoolLookup.cs reads a pool's own lookup block in place, through these three.
    LE_REGISTER_LAYOUT_FIELDS("ECS.MembershipProbe", ECS::FMembershipProbe, Pages, PageCount);
    LE_REGISTER_LAYOUT_FIELDS("ECS.RowLookup", ECS::FRowProbe, Membership, PayloadPages, Packed, ElementSize, PageShift, PageMask, bPaged);
    LE_REGISTER_LAYOUT_FIELDS("ECS.PoolLookup", ECS::FPoolLookup, Row, LayoutEpoch, bTracksChanges);

    LE_REGISTER_CONSTANT("ECS.EntityIndexBits", ECS::FEntity::IndexBits);
    LE_REGISTER_CONSTANT("ECS.TombstoneVersion", ECS::FEntity::TombstoneVersion);
    LE_REGISTER_CONSTANT("ECS.InvalidDense", ECS::FSparseSet::InvalidDenseIndex);
    LE_REGISTER_CONSTANT("ECS.SparsePageSize", ECS::FSparseSet::SparsePageSize);
    LE_REGISTER_CONSTANT("ECS.DeadLayoutEpoch", ECS::FSparseSet::DeadLayoutEpoch);

    // Written in place, since a packed pool reads as one page whose pointer is the probe's own Packed field.
    void WriteManagedProbe(FManagedRowProbe& Out, const ECS::FSparseSet& Pool, uint32* TickBase, uint32 TickStride)
    {
        constexpr uint32 PackedAsOnePageShift = 31;
        const ECS::FRowProbe Row = Pool.MakeRowProbe();
        const bool bOnePage = !Row.bPaged || Row.ElementSize == 0;
        Out = FManagedRowProbe{ Row.Membership.Pages, Row.Membership.PageCount, nullptr, Row.ElementSize != 0 ? Row.Packed : nullptr, TickBase, Pool.GetLayoutEpoch(),
                                Row.ElementSize, bOnePage ? PackedAsOnePageShift : Row.PageShift, bOnePage ? (1u << PackedAsOnePageShift) - 1u : Row.PageMask, TickStride,
                                Row.bPaged ? 1u : 0u, *Pool.GetLayoutEpoch() };
        Out.PayloadPages = bOnePage ? &Out.Packed : Row.PayloadPages;
    }

    NODISCARD uint32 AllIncludes(int NInc)
    {
        return NInc >= 32 ? ~0u : (1u << NInc) - 1u;
    }

    NODISCARD ECS::FSparseSet* FindStorage(ECS::FRegistry& Registry, const void* Ops)
    {
        return Ops != nullptr ? Registry.FindStorage(static_cast<uint32>(static_cast<const FComponentOps*>(Ops)->TypeId)) : nullptr;
    }

    // Leaves IncludeStorages empty when an include or a required pool is missing or empty, which reads as an empty view.
    NODISCARD FViewState* BeginView(FViewState* Reuse, ECS::FRegistry& Registry, const void* const* IncludeOps, int NInc, uint32 WriteMask, const void* const* ExcludeOps, int NExc,
                                    const void* const* RequireOps, int NReq)
    {
        FViewState* State = Reuse != nullptr ? Reuse : Memory::ConstructAt(static_cast<FViewState*>(Memory::Malloc(sizeof(FViewState), alignof(FViewState))));
        State->Reset();
        State->IncludeStorages.Reserve(NInc);

        for (int i = 0; i < NInc; ++i)
        {
            ECS::FSparseSet* Storage = FindStorage(Registry, IncludeOps[i]);
            if (Storage == nullptr)
            {
                State->IncludeStorages.Reset();
                State->StampMask = 0;
                return State;
            }
            State->IncludeStorages.Add(Storage);
            if ((WriteMask & (1u << i)) != 0 && Storage->IsTrackingChanges())
            {
                Storage->MarkPointersEscaped();
                State->StampTick = ECS::FSparseSet::GetChangeTick();
                Storage->NoteStampTick(State->StampTick);
                State->StampMask |= 1u << i;
            }

            // The cheapest snapshot drives, by dense slots as FRuntimeView picks it, and an empty pool outranks every size.
            const auto ScanCost = [](const ECS::FSparseSet* Set) { return Set->Num() == 0 ? 0 : Set->GetDenseSize(); };
            if (State->Driver == nullptr || ScanCost(Storage) < ScanCost(State->Driver))
            {
                State->Driver = Storage;
                State->DriverInclude = i;
            }
        }

        // An empty excluded pool rejects nothing, so the walk skips its probe as a native view skips inert filters.
        for (int i = 0; i < NExc; ++i)
        {
            if (ECS::FSparseSet* Storage = ExcludeOps != nullptr ? FindStorage(Registry, ExcludeOps[i]) : nullptr; Storage != nullptr && Storage->Num() != 0)
            {
                State->ExcludeStorages.Add(Storage);
            }
        }

        for (int i = 0; i < NReq; ++i)
        {
            ECS::FSparseSet* Storage = FindStorage(Registry, RequireOps[i]);
            if (Storage == nullptr || Storage->Num() == 0)
            {
                State->IncludeStorages.Reset();
                State->StampMask = 0;
                return State;
            }
            State->RequireStorages.Add(Storage);
        }
        return State;
    }

    // Matching waits for the chunk walk, which looks every row up anyway, so the snapshot is one copy.
    void SnapshotDriver(FViewState& State)
    {
        const ECS::FEntity* Dense = State.Driver->GetDenseData();
        State.Entities.Reset();
        State.Entities.Append(Dense, Dense + State.Driver->GetDenseSize());
        State.Remaining = State.Entities.Num();
        State.bSnapshotIsDriver = true;
    }

    // TQuery's filtered walk: the first filter's pool by its ticks, then every other filter, with the chunk walk matching the includes after.
    void SnapshotFiltered(ECS::FRegistry& Registry, FViewState& State, const void* const* FilterOps, int NFilter, uint32 AddedMask, uint32 Since)
    {
        State.Entities.Reset();
        State.Remaining = 0;

        TInlineVector<ECS::FSparseSet*, 8> Pools;
        Pools.Reserve(NFilter);
        for (int f = 0; f < NFilter; ++f)
        {
            ECS::FSparseSet* Pool = FindStorage(Registry, FilterOps[f]);
            if (Pool != nullptr && !Pool->IsTrackingChanges())
            {
                Pool->TrackChanges();
            }
            Pools.Add(Pool);
        }

        const ECS::FSparseSet* First = Pools[0];
        if (First == nullptr)
        {
            return;
        }

        const uint32* Ticks = (AddedMask & 1u) != 0 ? First->GetAddedTickData() : First->GetChangeTickData();
        const ECS::FEntity* Dense = First->GetDenseData();
        const int32 Size = static_cast<int32>(First->GetDenseSize());
        const uint32 TickSince = First->ClampSince(Since);
        for (int32 Index = 0; Index < Size; ++Index)
        {
            const ECS::FEntity Entity = Dense[Index];
            if (Entity.IsTombstone() || (Ticks != nullptr && !ECS::FSparseSet::IsNewerTick(Ticks[Index], TickSince)))
            {
                continue;
            }

            bool bPasses = true;
            for (int f = 1; f < NFilter && bPasses; ++f)
            {
                const ECS::FSparseSet* Pool = Pools[f];
                bPasses = Pool != nullptr && ((AddedMask & (1u << f)) != 0 ? Pool->HasAddedSince(Entity, Since) : Pool->HasChangedSince(Entity, Since));
            }
            if (bPasses)
            {
                State.Entities.Add(Entity);
            }
        }
        State.Remaining = State.Entities.Num();
    }

    // Every pool's layout is read once per chunk into locals, so the output writes cannot force a reload per row.
    template<int N>
    int GatherChunk(FViewState& State, uint32* RESTRICT OutEntities, void** RESTRICT OutPtrs, int MaxCount)
    {
        ECS::FRowProbe Probes[N];
        for (int k = 0; k < N; ++k)
        {
            Probes[k] = State.IncludeStorages[k]->MakeRowProbe();
        }

        constexpr int32 MaxMembershipProbes = 4;
        ECS::FMembershipProbe Excludes[MaxMembershipProbes];
        ECS::FMembershipProbe Requires[MaxMembershipProbes];
        const int32 NumExcludes = Math::Min(State.ExcludeStorages.Num(), MaxMembershipProbes);
        const int32 NumRequires = Math::Min(State.RequireStorages.Num(), MaxMembershipProbes);
        for (int32 e = 0; e < NumExcludes; ++e)
        {
            Excludes[e] = State.ExcludeStorages[e]->MakeProbe();
        }
        for (int32 r = 0; r < NumRequires; ++r)
        {
            Requires[r] = State.RequireStorages[r]->MakeProbe();
        }

        const int32 DriverInclude = State.DriverInclude;
        const ECS::FEntity* DriverDense = State.Driver->GetDenseData();
        const size_t DriverSize = State.Driver->GetDenseSize();
        const ECS::FEntity* Snapshot = State.Entities.GetData();

        size_t Remaining = State.Remaining;
        int Count = 0;
        while (Count < MaxCount && Remaining > 0)
        {
            const size_t Slot = --Remaining;
            const ECS::FEntity Entity = Snapshot[Slot];
            if (Entity.IsTombstone())
            {
                continue;
            }

            uint32 Dense[N];
            bool bMatches = true;
            for (int k = 0; k < N; ++k)
            {
                const bool bDriverSlot = k == DriverInclude && Slot < DriverSize && DriverDense[Slot] == Entity;
                Dense[k] = bDriverSlot ? static_cast<uint32>(Slot) : Probes[k].FindLiveDense(Entity);
                bMatches &= Dense[k] != ECS::FRowProbe::InvalidDense;
            }
            for (int32 e = 0; e < NumExcludes && bMatches; ++e)
            {
                bMatches = !Excludes[e].Contains(Entity);
            }
            for (int32 r = 0; r < NumRequires && bMatches; ++r)
            {
                bMatches = Requires[r].Contains(Entity);
            }
            if (!bMatches)
            {
                continue;
            }

            void** Row = OutPtrs + static_cast<size_t>(Count) * N;
            for (int k = 0; k < N; ++k)
            {
                Row[k] = Probes[k].PayloadAt(Dense[k]);
            }
            OutEntities[Count] = static_cast<uint32>(Entity.Value);
            ++Count;
        }

        State.Remaining = Remaining;
        return Count;
    }

    int WriteRowProbes(FViewState* State, void* OutProbes, int MaxProbes, int* OutExcludes, int* OutRequires, const uint32** OutGeneration, uint32* OutSeenGeneration)
    {
        FManagedRowProbe* Out = static_cast<FManagedRowProbe*>(OutProbes);
        *OutExcludes = 0;
        *OutRequires = 0;

        // Read before the probes, so a move while they are built still shows as a newer generation.
        std::atomic<uint32>* Generation = ECS::FComponentTypeRegistry::Get().GetLayoutGeneration();
        *OutGeneration = reinterpret_cast<const uint32*>(Generation);
        *OutSeenGeneration = Generation->load(std::memory_order_relaxed);
        if (State == nullptr || State->Driver == nullptr)
        {
            return 0;
        }

        const int Includes = State->IncludeStorages.Num();
        const int Excludes = State->ExcludeStorages.Num();
        const int Requires = State->RequireStorages.Num();
        if (Includes + Excludes + Requires > MaxProbes)
        {
            return 0;
        }

        int Written = 0;
        for (int k = 0; k < Includes; ++k)
        {
            ECS::FSparseSet* Pool = State->IncludeStorages[k];
            const bool bStamps = (State->StampMask & (1u << k)) != 0;
            WriteManagedProbe(Out[Written++], *Pool, bStamps ? Pool->GetChangeTickSlot(0, State->TickSink) : nullptr, bStamps && Pool->IsTrackingChanges() ? 1u : 0u);
        }
        for (ECS::FSparseSet* Pool : State->ExcludeStorages)
        {
            WriteManagedProbe(Out[Written++], *Pool, nullptr, 0);
        }
        for (ECS::FSparseSet* Pool : State->RequireStorages)
        {
            WriteManagedProbe(Out[Written++], *Pool, nullptr, 0);
        }
        *OutExcludes = Excludes;
        *OutRequires = Requires;
        return Written;
    }
}

// The runtime view is consumed here, and only the snapshot and storages live on. Every include is handed out writable and, like a plain T walk, never stamped.
LUMINA_DOTNET_EXPORT(void*, ViewBegin)(uint64 World, const void* const* IncludeOps, int NInc, const void* const* ExcludeOps, int NExc)
{
    Lumina::CWorld* W = Lumina::DotNet::AsWorld(World);
    if (W == nullptr || IncludeOps == nullptr || NInc <= 0)
    {
        return nullptr;
    }

    Lumina::DotNetViewInternal::FViewState* State = Lumina::DotNetViewInternal::BeginView(nullptr, W->GetEntityRegistry(), IncludeOps, NInc, Lumina::DotNetViewInternal::AllIncludes(NInc), ExcludeOps, NExc, nullptr, 0);
    if (!State->IncludeStorages.IsEmpty())
    {
        Lumina::DotNetViewInternal::SnapshotDriver(*State);
    }
    return State;
}

// One crossing hands a C# query field its entities, its pools' probes and the tick its Write terms stamp, a filtered one only the rows written or added after Since. Without bSnapshot an unfiltered walk reads the driver in place.
LUMINA_DOTNET_EXPORT(void*, QueryWalkBegin)(void* Reuse, uint64 World, const void* const* IncludeOps, int NInc, uint32 WriteMask, const void* const* ExcludeOps, int NExc,
                                            const void* const* RequireOps, int NReq, const void* const* FilterOps, int NFilter, uint32 AddedMask, uint32 Since,
                                            int bSnapshot, void* OutWalk, void* OutProbes, int MaxProbes)
{
    using namespace Lumina::DotNetViewInternal;
    FManagedWalk& Walk = *static_cast<FManagedWalk*>(OutWalk);
    Walk = FManagedWalk{};
    Walk.DriverInclude = -1;

    Lumina::CWorld* W = Lumina::DotNet::AsWorld(World);
    if (W == nullptr || IncludeOps == nullptr || NInc <= 0)
    {
        return Reuse;
    }

    Lumina::ECS::FRegistry& Registry = W->GetEntityRegistry();
    FViewState* State = BeginView(static_cast<FViewState*>(Reuse), Registry, IncludeOps, NInc, WriteMask, ExcludeOps, NExc, RequireOps, NReq);
    Walk.StampTick = State->StampTick;
    if (!State->IncludeStorages.IsEmpty())
    {
        const bool bFiltered = FilterOps != nullptr && NFilter > 0;
        if (bFiltered)
        {
            SnapshotFiltered(Registry, *State, FilterOps, NFilter, AddedMask, Since);
        }
        else if (bSnapshot != 0)
        {
            SnapshotDriver(*State);
        }

        if (bFiltered || bSnapshot != 0)
        {
            Walk.Entities = reinterpret_cast<const Lumina::uint32*>(State->Entities.GetData());
            Walk.Count = static_cast<Lumina::int32>(State->Remaining);
            Walk.DriverInclude = State->bSnapshotIsDriver ? State->DriverInclude : -1;
        }
        else
        {
            // A walk that forbids structural changes reads the driver's dense array where it lies.
            Walk.Entities = reinterpret_cast<const Lumina::uint32*>(State->Driver->GetDenseData());
            Walk.Count = static_cast<Lumina::int32>(State->Driver->GetDenseSize());
            Walk.DriverInclude = State->DriverInclude;
        }
    }
    else
    {
        State->Driver = nullptr;
    }
    Walk.NumProbes = WriteRowProbes(State, OutProbes, MaxProbes, &Walk.NumExcludes, &Walk.NumRequires, &Walk.Generation, &Walk.SeenGeneration);
    return State;
}

// Whether any entity holds every include and With and no exclude, stopping at the first, for a query asked if it is empty.
LUMINA_DOTNET_EXPORT(int, QueryHasMatch)(uint64 World, const void* const* IncludeOps, int NInc, const void* const* ExcludeOps, int NExc, const void* const* RequireOps, int NReq)
{
    using namespace Lumina::DotNetViewInternal;
    Lumina::CWorld* W = Lumina::DotNet::AsWorld(World);
    if (W == nullptr || IncludeOps == nullptr || NInc <= 0)
    {
        return 0;
    }

    Lumina::ECS::FRegistry& Registry = W->GetEntityRegistry();
    Lumina::ECS::FRuntimeView View;
    for (int i = 0; i < NInc + NReq; ++i)
    {
        const Lumina::ECS::FSparseSet* Storage = FindStorage(Registry, i < NInc ? IncludeOps[i] : RequireOps[i - NInc]);
        if (Storage == nullptr)
        {
            return 0;
        }
        View.AddInclude(*Storage);
    }
    for (int i = 0; i < NExc; ++i)
    {
        if (const Lumina::ECS::FSparseSet* Storage = FindStorage(Registry, ExcludeOps[i]))
        {
            View.AddExclude(*Storage);
        }
    }
    return View.begin() != View.end() ? 1 : 0;
}

// Moves with every pool's layout epoch, so a lookup that found a pool missing knows when to ask again.
LUMINA_DOTNET_EXPORT(const void*, LayoutGeneration)()
{
    return Lumina::ECS::FComponentTypeRegistry::Get().GetLayoutGeneration();
}

// Whether one entity matches a query, and its row of the pool TermOps names, for the random access that has to stamp or reads a filter's component.
LUMINA_DOTNET_EXPORT(int, QueryFind)(uint64 World, uint32 Entity, const void* const* IncludeOps, int NInc, const void* const* ExcludeOps, int NExc, const void* const* RequireOps, int NReq,
                                     const void* TermOps, int bWrite, void** OutComponent)
{
    using namespace Lumina::DotNetViewInternal;
    const Lumina::ECS::FEntity Handle = static_cast<Lumina::ECS::FEntity>(Entity);
    Lumina::EntityScripts::CheckParallelAccess(Handle, "QueryFind");
    Lumina::CWorld* W = Lumina::DotNet::AsWorld(World);
    if (W == nullptr)
    {
        return 0;
    }

    Lumina::ECS::FRegistry& Registry = W->GetEntityRegistry();
    for (int i = 0; i < NInc + NReq; ++i)
    {
        const Lumina::ECS::FSparseSet* Storage = FindStorage(Registry, i < NInc ? IncludeOps[i] : RequireOps[i - NInc]);
        if (Storage == nullptr || !Storage->Contains(Handle))
        {
            return 0;
        }
    }
    for (int i = 0; i < NExc; ++i)
    {
        if (const Lumina::ECS::FSparseSet* Storage = FindStorage(Registry, ExcludeOps[i]); Storage != nullptr && Storage->Contains(Handle))
        {
            return 0;
        }
    }
    if (TermOps == nullptr)
    {
        return 1;
    }

    Lumina::ECS::FSparseSet* Pool = FindStorage(Registry, TermOps);
    if (Pool == nullptr || !Pool->Contains(Handle))
    {
        return 0;
    }
    if (bWrite != 0)
    {
        Pool->MarkPointersEscaped();
        *OutComponent = Pool->GetRawForWrite(Handle);
    }
    else
    {
        *OutComponent = Pool->GetRaw(Handle);
    }
    return 1;
}

// A filtered query's CompleteRun, handing back the tick its next run reads changes after.
LUMINA_DOTNET_EXPORT(uint32, AdvanceChangeTick)()
{
    return Lumina::ECS::FSparseSet::AdvanceChangeTick();
}

// Pointers resolve fresh per chunk, so a storage realloc between chunks is harmless.
LUMINA_DOTNET_EXPORT(int, ViewNextChunk)(void* StatePtr, uint32* OutEntities, void** OutPtrs, int MaxCount, int NInclude)
{
    using namespace Lumina::DotNetViewInternal;
    FViewState* State = static_cast<FViewState*>(StatePtr);
    if (State == nullptr || OutEntities == nullptr || OutPtrs == nullptr || MaxCount <= 0 || State->Driver == nullptr || NInclude != State->IncludeStorages.Num())
    {
        return 0;
    }

    switch (NInclude)
    {
    case 1: return GatherChunk<1>(*State, OutEntities, OutPtrs, MaxCount);
    case 2: return GatherChunk<2>(*State, OutEntities, OutPtrs, MaxCount);
    case 3: return GatherChunk<3>(*State, OutEntities, OutPtrs, MaxCount);
    case 4: return GatherChunk<4>(*State, OutEntities, OutPtrs, MaxCount);
    case 5: return GatherChunk<5>(*State, OutEntities, OutPtrs, MaxCount);
    case 6: return GatherChunk<6>(*State, OutEntities, OutPtrs, MaxCount);
    case 7: return GatherChunk<7>(*State, OutEntities, OutPtrs, MaxCount);
    case 8: return GatherChunk<8>(*State, OutEntities, OutPtrs, MaxCount);
    default: return 0;
    }
}

// Every include's probe, then every exclude's, then every With pool's, fetched again once any of their epochs moves.
LUMINA_DOTNET_EXPORT(int, ViewRowProbes)(void* StatePtr, void* OutProbes, int MaxProbes, int* OutExcludes, int* OutRequires, const uint32** OutGeneration, uint32* OutSeenGeneration)
{
    return Lumina::DotNetViewInternal::WriteRowProbes(static_cast<Lumina::DotNetViewInternal::FViewState*>(StatePtr), OutProbes, MaxProbes, OutExcludes, OutRequires, OutGeneration, OutSeenGeneration);
}

// Each include's layout epoch, so a handle the view hands out can tell when its pool has moved.
LUMINA_DOTNET_EXPORT(void, ViewIncludeEpochs)(void* StatePtr, const uint32** OutSlots, int NInclude)
{
    const Lumina::DotNetViewInternal::FViewState* State = static_cast<const Lumina::DotNetViewInternal::FViewState*>(StatePtr);
    for (int i = 0; i < NInclude; ++i)
    {
        const bool bKnown = State != nullptr && i < State->IncludeStorages.Num();
        OutSlots[i] = bKnown ? State->IncludeStorages[i]->GetLayoutEpoch() : nullptr;
    }
}

// Frees the per-call view state allocated by ViewBegin.
LUMINA_DOTNET_EXPORT(void, ViewEnd)(void* StatePtr)
{
    Lumina::DotNetViewInternal::FViewState* State = static_cast<Lumina::DotNetViewInternal::FViewState*>(StatePtr);
    if (State != nullptr)
    {
        State->~FViewState();
        Lumina::Memory::Free(State);
    }
}

LUMINA_DOTNET_SIGNATURES(
    LUMINA_DOTNET_SIG(ViewBegin),
    LUMINA_DOTNET_SIG(QueryWalkBegin),
    LUMINA_DOTNET_SIG(QueryHasMatch),
    LUMINA_DOTNET_SIG(LayoutGeneration),
    LUMINA_DOTNET_SIG(QueryFind),
    LUMINA_DOTNET_SIG(AdvanceChangeTick),
    LUMINA_DOTNET_SIG(ViewNextChunk),
    LUMINA_DOTNET_SIG(ViewIncludeEpochs),
    LUMINA_DOTNET_SIG(ViewRowProbes),
    LUMINA_DOTNET_SIG(ViewEnd)
);
