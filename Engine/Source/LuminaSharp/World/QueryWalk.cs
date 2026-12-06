using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Threading;

namespace LuminaSharp;

// Mirrors FManagedRowProbe in DotNetView.cpp, one pool's lookup, payload and stamp layout, good while its layout epoch holds.
[NativeLayout("ECS.RowProbe")]
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct RowProbe
{
    private readonly uint** Pages;
    private readonly ulong PageCount;
    private readonly byte** PayloadPages;
    private readonly byte* Packed;
    private readonly uint* TickBase;
    private readonly uint* EpochSlot;
    private readonly uint ElementSize;
    private readonly int PageShift;
    private readonly uint PageMask;
    private readonly uint TickStride;
    private readonly uint bPaged;
    private readonly uint Epoch;

    public bool Moved
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => *EpochSlot != Epoch;
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public uint FindLiveDense(uint Entity) => EcsLayout.FindLiveDense(Pages, PageCount, Entity);

    // A packed pool arrives as one page, and a tag as a null one, so every pool resolves the same way.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public nint PayloadAt(uint Dense) => (nint)(PayloadPages[Dense >> PageShift] + (nuint)(Dense & PageMask) * ElementSize);

    // Null for a pool that does not stamp, whose base is null with no stride.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public uint* TickAt(uint Dense) => TickBase + Dense * TickStride;

    // The payload layout as locals a walk keeps in registers, where a row is Table[Dense >> Shift] + (Dense & Mask) * Stride.
    public byte** Table
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => PayloadPages;
    }

    public int Shift
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => PageShift;
    }

    public uint Mask
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => PageMask;
    }

    public nuint Stride
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => ElementSize;
    }

    public uint* Ticks
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => TickStride != 0 ? TickBase : null;
    }
}

// Mirrors FManagedWalk in DotNetView.cpp, everything a walk learns from its one crossing.
[NativeLayout("ECS.WalkHeader")]
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct WalkHeader
{
    public uint* Entities;
    public uint* Generation;
    public int Count;
    public int DriverInclude;
    public uint StampTick;
    public uint SeenGeneration;
    public int NumProbes;
    public int NumExcludes;
    public int NumRequires;
    private int Pad;
}

// Every pool a query names, for random access that stays in C#. A null one did not exist when it was resolved.
internal sealed unsafe class QueryLookup
{
    public const int NoMatch = 0;
    public const int Match = 1;

    // Some pool moved or appeared since this was resolved, so resolve again before asking.
    public const int Stale = -1;

    // The term's pool tracks changes, so a write to it has to stamp through native.
    public const int Stamps = -2;

    private readonly PoolLookup?[] Pools;

    // Each pool's own block, null for a missing one, so a lookup reaches the pages without going through Pools.
    private readonly PoolView*[] Views;
    private readonly int Includes;
    private readonly int Excludes;
    private readonly uint* Generation;
    private uint Seen;

    private QueryLookup(PoolLookup?[] Pools, int Includes, int Excludes)
    {
        this.Pools = Pools;
        this.Includes = Includes;
        this.Excludes = Excludes;
        Views = new PoolView*[Pools.Length];
        for (int i = 0; i < Pools.Length; ++i)
        {
            Views[i] = Pools[i] is { } Pool ? Pool.View : null;
        }
        Generation = (uint*)Native.LayoutGeneration();
    }

    // The lookup for Query as its pools stand, which is Previous when every pool it holds is still the one named.
    public static QueryLookup Resolve(SystemParamBlock* Query, QueryLookup? Previous)
    {
        // Read before the pools, so one made while they resolve still moves it.
        uint Generation = *(uint*)Native.LayoutGeneration();
        int Named = Query->NumIncludes + Query->NumExcludes + Query->NumRequires;
        PoolLookup?[] Pools = Previous?.Pools ?? new PoolLookup?[Named];
        for (int i = 0; i < Named; ++i)
        {
            IntPtr Ops = (IntPtr)(i < Query->NumIncludes ? Query->Includes[i]
                                : i < Query->NumIncludes + Query->NumExcludes ? Query->Excludes[i - Query->NumIncludes]
                                : Query->Requires[i - Query->NumIncludes - Query->NumExcludes]);
            PoolLookup? Existing = Previous?.Pools[i];
            PoolLookup? Pool = Existing is { IsCurrent: true } ? Existing : PoolLookup.Resolve((ulong)Query->World, Ops, Existing);
            if (ReferenceEquals(Pool, Existing))
            {
                continue;
            }
            if (ReferenceEquals(Pools, Previous?.Pools))
            {
                Pools = (PoolLookup?[])Pools.Clone();
            }
            Pools[i] = Pool;
        }

        QueryLookup Resolved = ReferenceEquals(Pools, Previous?.Pools) ? Previous! : new QueryLookup(Pools, Query->NumIncludes, Query->NumExcludes);
        Resolved.Seen = Generation;
        return Resolved;
    }

    // Whether Entity holds every include and With and no exclude, with its row of include Term when one is asked for.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public int Find(uint Entity, int Term, bool bWrite, out nint Found)
    {
        Found = 0;

        // Moves whenever any pool anywhere moved or appeared, so while it holds every pool here is as it was resolved.
        if (*Generation != Seen)
        {
            return Stale;
        }

        PoolView*[] Named = Views;
        for (int i = 0; i < Named.Length; ++i)
        {
            PoolView* Pool = Named[i];
            bool bExclude = (uint)(i - Includes) < (uint)Excludes;
            if (Pool == null)
            {
                if (bExclude)
                {
                    continue;
                }
                return NoMatch;
            }

            uint Dense = Pool->FindLiveDense(Entity);
            if ((Dense != EcsLayout.InvalidDense) == bExclude)
            {
                return NoMatch;
            }
            if (i == Term)
            {
                if (bWrite && Pool->Stamps)
                {
                    return Stamps;
                }
                Found = Pool->PayloadAt(Dense);
            }
        }
        return Match;
    }
}

// What a walk leaves behind for the next one, the native view state and the probe buffer after it in the same block.
internal unsafe struct WalkScratch
{
    public const int MaxProbes = SystemParamBlock.MaxIncludes + SystemParamBlock.MaxExcludes + SystemParamBlock.MaxRequires;

    public IntPtr State;

    // Where a foreach keeps its walk, so the enumerator holds a pointer and its own fields stay in registers.
    public QueryWalk Walk;

    public RowProbe* Probes => (RowProbe*)((byte*)Unsafe.AsPointer(ref this) + sizeof(WalkScratch));

    // Exchanged, since two workers may open the same query at once and only one gets the spare.
    public static WalkScratch* Take(ref IntPtr Spare)
    {
        IntPtr Taken = Interlocked.Exchange(ref Spare, IntPtr.Zero);
        return Taken != IntPtr.Zero ? (WalkScratch*)Taken : (WalkScratch*)NativeMemory.AllocZeroed((nuint)(sizeof(WalkScratch) + MaxProbes * sizeof(RowProbe)));
    }

    public static void Return(ref IntPtr Spare, WalkScratch* Scratch)
    {
        if (Scratch != null && Interlocked.CompareExchange(ref Spare, (IntPtr)Scratch, IntPtr.Zero) != IntPtr.Zero)
        {
            Free((IntPtr)Scratch);
        }
    }

    public static void Free(IntPtr Scratch)
    {
        if (Scratch == IntPtr.Zero)
        {
            return;
        }
        if (((WalkScratch*)Scratch)->State != IntPtr.Zero)
        {
            Native.ViewEnd(((WalkScratch*)Scratch)->State);
        }
        NativeMemory.Free((void*)Scratch);
    }
}


// A query's walk that finds each row itself from its pools' probes, so nothing is gathered and read back. Probes are fetched again whenever a callback moved a pool.
internal unsafe struct QueryWalk
{
    private WalkScratch* Scratch;
    private RowProbe* ProbeData;
    private uint* Generation;
    private uint SeenGeneration;
    private int NumProbes;
    private int NumExcludes;
    private int NumRequires;
    private int Includes;
    private int Driver;

    public readonly uint* Snapshot;
    public readonly int Count;
    public readonly uint Now;

    // Without a snapshot the walk reads the driver's own entity array, which is only safe while no pool it touches may move.
    public QueryWalk(SystemParamBlock* Query, bool bSnapshot, WalkScratch* Scratch)
    {
        this.Scratch = Scratch;
        ProbeData = Scratch->Probes;
        WalkHeader Header;
        Scratch->State = Native.QueryWalkBegin(Scratch->State, (ulong)Query->World, (IntPtr*)Query->Includes, Query->NumIncludes, Query->WriteMask, (IntPtr*)Query->Excludes, Query->NumExcludes,
                                               (IntPtr*)Query->Requires, Query->NumRequires, (IntPtr*)Query->Filters, Query->NumFilters, Query->AddedMask, Query->LastRunTick,
                                               bSnapshot ? 1 : 0, &Header, ProbeData, WalkScratch.MaxProbes);
        Includes = Query->NumIncludes;
        Now = Header.StampTick;
        Snapshot = Header.Entities;
        Driver = Header.DriverInclude;
        NumProbes = Header.NumProbes;
        NumExcludes = Header.NumExcludes;
        NumRequires = Header.NumRequires;
        Generation = Header.Generation;
        SeenGeneration = Header.SeenGeneration;
        Count = NumProbes < Includes ? 0 : Header.Count;
    }

    public RowProbe* Probes => ProbeData;

    // The include whose dense slot is the snapshot slot, or -1 once its pool moved or when the snapshot is not its dense array.
    public int InPlaceInclude => Driver;

    // Moves whenever any pool anywhere moved, so a walk that saw Seen here has nothing to check.
    public uint* GenerationSlot => Generation;

    public uint Seen => SeenGeneration;

    public bool HasMembershipProbes => NumExcludes + NumRequires != 0;

    // After the generation moved, checks each probe, and true once they were all fetched again.
    [MethodImpl(MethodImplOptions.NoInlining)]
    public bool Revalidate()
    {
        uint Current = *Generation;
        for (int i = 0; i < NumProbes; ++i)
        {
            if (ProbeData[i].Moved)
            {
                Driver = -1;
                Refresh();
                return true;
            }
        }
        SeenGeneration = Current;
        return false;
    }

    // For workers sharing one walk, which cannot fetch probes again, so a pool that moved under them is an error. Returns the generation checked.
    [MethodImpl(MethodImplOptions.NoInlining)]
    public readonly uint CheckUnmoved()
    {
        uint Current = *Generation;
        for (int i = 0; i < NumProbes; ++i)
        {
            if (ProbeData[i].Moved)
            {
                throw new InvalidOperationException("A pool this query walks changed during its parallel walk. Queue structural changes on the system context so they wait for the walk to end.");
            }
        }
        return Current;
    }

    // The exclude and With pools, which only say whether Entity is in the walk.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public readonly bool PassesMembership(uint Entity)
    {
        RowProbe* Excluded = ProbeData + Includes;
        for (int e = 0; e < NumExcludes; ++e)
        {
            if (Excluded[e].FindLiveDense(Entity) != EcsLayout.InvalidDense)
            {
                return false;
            }
        }
        RowProbe* Required = Excluded + NumExcludes;
        for (int r = 0; r < NumRequires; ++r)
        {
            if (Required[r].FindLiveDense(Entity) == EcsLayout.InvalidDense)
            {
                return false;
            }
        }
        return true;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private void Refresh()
    {
        int Excludes = 0;
        int Requires = 0;
        uint* GenerationSlot = null;
        uint Seen = 0;
        NumProbes = Native.ViewRowProbes(Scratch->State, ProbeData, WalkScratch.MaxProbes, &Excludes, &Requires, &GenerationSlot, &Seen);
        NumExcludes = Excludes;
        NumRequires = Requires;
        Generation = GenerationSlot;
        SeenGeneration = Seen;
    }

    // Hands the scratch back for the query's next walk.
    public WalkScratch* Release()
    {
        WalkScratch* Released = Scratch;
        Scratch = null;
        ProbeData = null;
        return Released;
    }
}
