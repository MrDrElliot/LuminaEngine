using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Threading;
using Lumina;

namespace LuminaSharp;

// Mirrors FManagedSystemParam in EntitySystem.cpp, which binds it to the world and asks it for work.
[NativeLayout("ECS.SystemParam")]
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct SystemParamBlock
{
    public const int MaxIncludes = 8;
    public const int MaxExcludes = 4;
    public const int MaxFilters = 4;
    public const int MaxRequires = 4;
    [NativeConstant("ECS.SystemParam.KindBound")] public const uint KindBound = 0;
    [NativeConstant("ECS.SystemParam.KindQuery")] public const uint KindQuery = 1;
    [NativeConstant("ECS.SystemParam.KindEventReader")] public const uint KindEventReader = 2;

    public IntPtr World;
    public ulong Cursor;
    public uint Kind;
    public uint EventType;
    public int NumIncludes;
    public uint LastRunTick;
    public fixed long Includes[MaxIncludes];
    public uint WriteMask;
    public uint AddedMask;
    public int NumExcludes;
    public int NumFilters;
    public fixed long Excludes[MaxExcludes];
    public fixed long Filters[MaxFilters];
    public fixed long Requires[MaxRequires];
    public int NumRequires;
}

// A field of a C# entity system that declares its access by existing, the way a C++ system member does.
public abstract unsafe class SystemParam
{
    internal SystemParamBlock* Block;
    internal CWorld? BoundWorld;

    private protected SystemParam()
    {
    }

    ~SystemParam()
    {
        if (Block != null)
        {
            NativeMemory.Free(Block);
            Block = null;
        }
    }

    internal void Bind(CEntitySystem System, FieldInfo Field)
    {
        if (Block == null)
        {
            Block = (SystemParamBlock*)NativeMemory.AllocZeroed((nuint)sizeof(SystemParamBlock));
            Describe(Block, Field);
        }
        System.DeclareManagedParam((IntPtr)Block);
        BoundWorld = Block->World != IntPtr.Zero ? NativeObjectMarshal.FromHandle<CWorld>(Block->World) : null;
        OnBound();
        Declare(System);
    }

    private protected abstract void Describe(SystemParamBlock* Into, FieldInfo Field);

    private protected abstract void Declare(CEntitySystem System);

    private protected virtual void OnBound()
    {
    }

    private protected ulong WorldHandle => Block != null ? (ulong)Block->World : 0;

    private protected CMessageSubsystem RequireBus(CMessageSubsystem? Bus)
        => Bus ?? throw new InvalidOperationException($"{GetType().Name} is usable only once its system is configured in a world.");
}

// Finds a system's member fields once per type, weakly keyed so a reloaded script assembly can still unload.
internal static class SystemParams
{
    private static readonly ConditionalWeakTable<Type, FieldInfo[]> FieldsByType = new();

    internal static FieldInfo[] FieldsOf(Type SystemType) => FieldsByType.GetValue(SystemType, Discover);

    private static FieldInfo[] Discover(Type SystemType)
    {
        var Found = new List<FieldInfo>();
        for (Type? At = SystemType; At != null && At != typeof(CEntitySystem); At = At.BaseType)
        {
            foreach (FieldInfo Field in At.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
            {
                if (typeof(SystemParam).IsAssignableFrom(Field.FieldType))
                {
                    Found.Add(Field);
                }
            }
        }
        return Found.ToArray();
    }
}

[EditorBrowsable(EditorBrowsableState.Never)]
public enum QueryArgKind
{
    Read,
    Write,
    With,
    Without,
    Changed,
    Added,
    Allow,
}

// One argument of a TQuery, either a term the callback receives or a filter that only narrows the walk.
public interface IQueryArg<TSelf> where TSelf : struct, IQueryArg<TSelf>
{
    [EditorBrowsable(EditorBrowsableState.Never)]
    static abstract IntPtr Token { get; }

    [EditorBrowsable(EditorBrowsableState.Never)]
    static abstract QueryArgKind Kind { get; }

    [EditorBrowsable(EditorBrowsableState.Never)]
    static abstract string ComponentName { get; }
}

// One component a query hands its callback and how it may touch it, Read<T> or Write<T>.
public interface IQueryTerm<TSelf> : IQueryArg<TSelf> where TSelf : struct, IQueryTerm<TSelf>
{
    [EditorBrowsable(EditorBrowsableState.Never)]
    static abstract bool IsWrite { get; }

    [EditorBrowsable(EditorBrowsableState.Never)]
    static abstract unsafe TSelf At(nint Component, uint* Tick, uint Now);
}

// A component a query matches on without handing it to the callback, With<T>, Without<T>, Changed<T> or Added<T>.
public interface IQueryFilter<TSelf> : IQueryArg<TSelf> where TSelf : struct, IQueryFilter<TSelf>
{
}

// A query term that reads T in place, so the system runs beside any other reader of T. Its Value, T.ReadOnly, is a generated extension.
public readonly unsafe struct Read<T> : IQueryTerm<Read<T>> where T : struct, IComponent<T>
{
    private readonly nint Pointer;

    internal Read(nint Pointer)
    {
        this.Pointer = Pointer;
    }

    [EditorBrowsable(EditorBrowsableState.Never)]
    public nint Address => Pointer;

    static IntPtr IQueryArg<Read<T>>.Token => ComponentOps<T>.Token;
    static QueryArgKind IQueryArg<Read<T>>.Kind => QueryArgKind.Read;
    static string IQueryArg<Read<T>>.ComponentName => T.NativeName;
    static bool IQueryTerm<Read<T>>.IsWrite => false;
    static Read<T> IQueryTerm<Read<T>>.At(nint Component, uint* Tick, uint Now) => new(Component);
}

// A query term that writes T in place, so the system runs alone against anything else touching T. Like ECS::TMut, only mutable access stamps the row.
public readonly unsafe struct Write<T> : IQueryTerm<Write<T>> where T : struct, IComponent<T>
{
    private readonly nint Pointer;
    private readonly uint* Tick;
    private readonly uint Now;

    private Write(nint Pointer, uint* Tick, uint Now)
    {
        this.Pointer = Pointer;
        this.Tick = Tick;
        this.Now = Now;
    }

    public ref T Value
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get
        {
            Stamp();
            return ref BypassChangeDetection();
        }
    }

    // The same row as a Read<T>, which never stamps.
    public Read<T> AsRead => new(Pointer);

    // Returns whether it wrote, so an unchanged value leaves Changed<T> quiet, for example Transform.SetIfChanged(static (in STransformComponent Row) => ref Row.Transform.Location.X, 1.0f).
    public bool SetIfChanged<TField>(FieldOf<T, TField> Field, TField NewValue)
    {
        ref TField Dest = ref Field(in BypassChangeDetection());
        if (EqualityComparer<TField>.Default.Equals(Dest, NewValue))
        {
            return false;
        }
        Dest = NewValue;
        Stamp();
        return true;
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    private void Stamp()
    {
        if (Tick != null)
        {
            *Tick = Now;
        }
    }

    // For a write no Changed<T> reader should see.
    public ref T BypassChangeDetection() => ref Unsafe.AsRef<T>((void*)Pointer);

    static IntPtr IQueryArg<Write<T>>.Token => ComponentOps<T>.Token;
    static QueryArgKind IQueryArg<Write<T>>.Kind => QueryArgKind.Write;
    static string IQueryArg<Write<T>>.ComponentName => T.NativeName;
    static bool IQueryTerm<Write<T>>.IsWrite => true;
    static Write<T> IQueryTerm<Write<T>>.At(nint Component, uint* Tick, uint Now) => new(Component, Tick, Now);
}

// Leaves out entities carrying T, like ECS::Without.
public readonly struct Without<T> : IQueryFilter<Without<T>> where T : struct, IComponent<T>
{
    static IntPtr IQueryArg<Without<T>>.Token => ComponentOps<T>.Token;
    static QueryArgKind IQueryArg<Without<T>>.Kind => QueryArgKind.Without;
    static string IQueryArg<Without<T>>.ComponentName => T.NativeName;
}

// Keeps only entities carrying T without reading it, like ECS::With, so the query runs beside systems writing T.
public readonly struct With<T> : IQueryFilter<With<T>> where T : struct, IComponent<T>
{
    static IntPtr IQueryArg<With<T>>.Token => ComponentOps<T>.Token;
    static QueryArgKind IQueryArg<With<T>>.Kind => QueryArgKind.With;
    static string IQueryArg<With<T>>.ComponentName => T.NativeName;
}

// Walks entities carrying the disabling component T as well, like ECS::Allow, which every other query leaves out.
public readonly struct Allow<T> : IQueryFilter<Allow<T>> where T : struct, IComponent<T>
{
    static IntPtr IQueryArg<Allow<T>>.Token => ComponentOps<T>.Token;
    static QueryArgKind IQueryArg<Allow<T>>.Kind => QueryArgKind.Allow;
    static string IQueryArg<Allow<T>>.ComponentName => T.NativeName;
}

// Keeps only entities whose T was written since the query's last full run, like ECS::Changed. T need not be a term, and reads as one.
public readonly struct Changed<T> : IQueryFilter<Changed<T>> where T : struct, IComponent<T>
{
    static IntPtr IQueryArg<Changed<T>>.Token => ComponentOps<T>.Token;
    static QueryArgKind IQueryArg<Changed<T>>.Kind => QueryArgKind.Changed;
    static string IQueryArg<Changed<T>>.ComponentName => T.NativeName;
}

// Keeps only entities that gained T since the query's last full run, like ECS::Added.
public readonly struct Added<T> : IQueryFilter<Added<T>> where T : struct, IComponent<T>
{
    static IntPtr IQueryArg<Added<T>>.Token => ComponentOps<T>.Token;
    static QueryArgKind IQueryArg<Added<T>>.Kind => QueryArgKind.Added;
    static string IQueryArg<Added<T>>.ComponentName => T.NativeName;
}

public delegate ref TField FieldOf<T, TField>(in T Row);

public delegate void QueryFunc<T1>(FEntity Entity, T1 First);
public delegate void QueryFunc<T1, T2>(FEntity Entity, T1 First, T2 Second);
public delegate void QueryFunc<T1, T2, T3>(FEntity Entity, T1 First, T2 Second, T3 Third);
public delegate void QueryFunc<T1, T2, T3, T4>(FEntity Entity, T1 First, T2 Second, T3 Third, T4 Fourth);

// A ForEach body as a struct, which the JIT compiles into the walk itself rather than calling through a delegate. Passed by ref, so its fields carry back what it gathered.
public interface IQueryFunc<T1>
{
    void Invoke(FEntity Entity, T1 First);
}

public interface IQueryFunc<T1, T2>
{
    void Invoke(FEntity Entity, T1 First, T2 Second);
}

public interface IQueryFunc<T1, T2, T3>
{
    void Invoke(FEntity Entity, T1 First, T2 Second, T3 Third);
}

public interface IQueryFunc<T1, T2, T3, T4>
{
    void Invoke(FEntity Entity, T1 First, T2 Second, T3 Third, T4 Fourth);
}

internal readonly struct DelegateFunc<T1>(QueryFunc<T1> Func) : IQueryFunc<T1>
{
    public void Invoke(FEntity Entity, T1 First) => Func(Entity, First);
}

internal readonly struct DelegateFunc<T1, T2>(QueryFunc<T1, T2> Func) : IQueryFunc<T1, T2>
{
    public void Invoke(FEntity Entity, T1 First, T2 Second) => Func(Entity, First, Second);
}

internal readonly struct DelegateFunc<T1, T2, T3>(QueryFunc<T1, T2, T3> Func) : IQueryFunc<T1, T2, T3>
{
    public void Invoke(FEntity Entity, T1 First, T2 Second, T3 Third) => Func(Entity, First, Second, Third);
}

internal readonly struct DelegateFunc<T1, T2, T3, T4>(QueryFunc<T1, T2, T3, T4> Func) : IQueryFunc<T1, T2, T3, T4>
{
    public void Invoke(FEntity Entity, T1 First, T2 Second, T3 Third, T4 Fourth) => Func(Entity, First, Second, Third, Fourth);
}

internal readonly record struct QueryArgInfo(IntPtr Token, QueryArgKind Kind, string Name)
{
    public static QueryArgInfo Of<T>() where T : struct, IQueryArg<T> => new(T.Token, T.Kind, T.ComponentName);

    public bool bTerm => Kind is QueryArgKind.Read or QueryArgKind.Write;
}

// What every arity of TQuery shares: the view it opens, the access it declares and the parallel split.
public abstract unsafe class QueryParam : SystemParam
{
    private IntPtr[] Tokens = Array.Empty<IntPtr>();
    private IntPtr[] FilterTokens = Array.Empty<IntPtr>();
    private uint WriteMask;

    // What the last walk left, a WalkScratch the next one takes so it allocates nothing.
    private IntPtr SpareScratch;

    private protected QueryParam()
    {
    }

    ~QueryParam()
    {
        WalkScratch.Free(SpareScratch);
        SpareScratch = IntPtr.Zero;
    }

    private protected abstract QueryArgInfo[] Args { get; }

    private IntPtr[] TokensOf(QueryArgKind Kind) => Args.Where(Arg => Arg.Kind == Kind).Select(Arg => Arg.Token).Distinct().ToArray();

    private protected override void Describe(SystemParamBlock* Into, FieldInfo Field)
    {
        QueryArgInfo[] Named = Args.TakeWhile(Arg => Arg.bTerm).ToArray();
        if (Named.Length == 0 || Args.Skip(Named.Length).Any(Arg => Arg.bTerm))
        {
            throw new InvalidOperationException($"Query field '{Field.Name}' must list its Read and Write terms first, then its filters.");
        }
        Tokens = new IntPtr[Named.Length];
        Into->Kind = SystemParamBlock.KindQuery;
        Into->NumIncludes = Named.Length;
        for (int Index = 0; Index < Named.Length; ++Index)
        {
            Tokens[Index] = Named[Index].Token;
            Into->Includes[Index] = Named[Index].Token;
            Into->WriteMask |= Named[Index].Kind == QueryArgKind.Write ? 1u << Index : 0u;
        }
        WriteMask = Into->WriteMask;

        IntPtr[] ExcludeTokens = TokensOf(QueryArgKind.Without);
        IntPtr Disabling = Native.FindDisablingComponentOps();
        if (Disabling != IntPtr.Zero && !Args.Any(Arg => Arg.Token == Disabling))
        {
            ExcludeTokens = [.. ExcludeTokens, Disabling];
        }
        if (ExcludeTokens.Length > SystemParamBlock.MaxExcludes)
        {
            throw new InvalidOperationException($"Query field '{Field.Name}' excludes {ExcludeTokens.Length} components; at most {SystemParamBlock.MaxExcludes} are supported.");
        }
        Into->NumExcludes = ExcludeTokens.Length;
        for (int Index = 0; Index < ExcludeTokens.Length; ++Index)
        {
            Into->Excludes[Index] = ExcludeTokens[Index];
        }

        IntPtr[] RequireTokens = TokensOf(QueryArgKind.With);
        if (RequireTokens.Length > SystemParamBlock.MaxRequires)
        {
            throw new InvalidOperationException($"Query field '{Field.Name}' requires {RequireTokens.Length} components through With; at most {SystemParamBlock.MaxRequires} are supported.");
        }
        if (RequireTokens.Any(Token => Tokens.Contains(Token) || ExcludeTokens.Contains(Token)))
        {
            throw new InvalidOperationException($"Query field '{Field.Name}' names a With component that is already a term or a Without.");
        }
        Into->NumRequires = RequireTokens.Length;
        for (int Index = 0; Index < RequireTokens.Length; ++Index)
        {
            Into->Requires[Index] = RequireTokens[Index];
        }

        QueryArgInfo[] Filters = Args.Where(Arg => Arg.Kind is QueryArgKind.Changed or QueryArgKind.Added).Distinct().ToArray();
        if (Filters.Length > SystemParamBlock.MaxFilters)
        {
            throw new InvalidOperationException($"Query field '{Field.Name}' has {Filters.Length} Changed or Added filters; at most {SystemParamBlock.MaxFilters} are supported.");
        }
        FilterTokens = new IntPtr[Filters.Length];
        Into->NumFilters = Filters.Length;
        for (int Index = 0; Index < Filters.Length; ++Index)
        {
            FilterTokens[Index] = Filters[Index].Token;
            Into->Filters[Index] = Filters[Index].Token;
            Into->AddedMask |= Filters[Index].Kind == QueryArgKind.Added ? 1u << Index : 0u;
        }
    }

    // DeclareManagedParam declares the terms and filters from the block, as TQuery declares its own.
    private protected override void Declare(CEntitySystem System)
    {
    }

    private bool HasFilters => FilterTokens.Length > 0;

    private QueryWalk OpenWalk(bool bSnapshot = true) => Block != null ? new QueryWalk(Block, bSnapshot, WalkScratch.Take(ref SpareScratch)) : default;

    private void CloseWalk(ref QueryWalk Walk) => WalkScratch.Return(ref SpareScratch, Walk.Release());

    // A foreach's walk, kept in the scratch it was opened on; null for a query no system has bound.
    internal QueryWalk* OpenRows()
    {
        if (Block == null)
        {
            return null;
        }
        WalkScratch* Scratch = WalkScratch.Take(ref SpareScratch);
        Scratch->Walk = new QueryWalk(Block, bSnapshot: true, Scratch);
        return &Scratch->Walk;
    }

    internal void CloseRows(QueryWalk* Walk)
    {
        if (Walk != null)
        {
            CloseWalk(ref *Walk);
            CompleteRun();
        }
    }

    // After the visits, so their writes carry this run's tick and are not reported back to the next run.
    private protected void CompleteRun()
    {
        if (HasFilters && Block != null)
        {
            Block->LastRunTick = Native.AdvanceChangeTick();
        }
    }

    // Exact, so a query whose every candidate is filtered out reads as empty. Ignores the Changed and Added filters.
    public bool IsEmpty => Block == null || Native.QueryHasMatch((ulong)Block->World, (IntPtr*)Block->Includes, Block->NumIncludes, (IntPtr*)Block->Excludes, Block->NumExcludes,
                                                                 (IntPtr*)Block->Requires, Block->NumRequires) == 0;

    public bool Contains(FEntity Entity) => FindCached(Entity, NoTerm, false, out _);

    // Random access, only to the components the query names, only as it names them, and only on an entity the query matches.
    public bool TryGet<TTerm>(FEntity Entity, out TTerm Term) where TTerm : struct, IQueryTerm<TTerm>
    {
        int Include = RequireTerm<TTerm>();
        nint Found;
        bool bFound;
        if (Include == NoTerm)
        {
            // Kept apart from Found, whose address would otherwise escape and home it on the stack.
            bFound = FindNative(Entity, TTerm.Token, false, out nint Crossed);
            Found = Crossed;
        }
        else
        {
            bFound = FindCached(Entity, Include, TTerm.IsWrite, out Found);
        }
        Term = bFound ? TTerm.At(Found, null, 0) : default;
        return bFound;
    }

    private const int NoTerm = -1;

    // The pools random access reads in place, replaced when one of them is no longer the pool it names.
    private QueryLookup? Lookup;

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    private bool FindCached(FEntity Entity, int Include, bool bWrite, out nint Found)
    {
        QueryLookup? Cached = Lookup;
        Found = 0;
        int Result = Cached != null ? Cached.Find(Entity.Id, Include, bWrite, out Found) : QueryLookup.Stale;
        if (Result < 0)
        {
            Result = FindRefreshed(Cached, Entity, Include, bWrite, out nint Refreshed);
            Found = Refreshed;
        }
        return Result > 0;
    }

    // Looks again at the pools that moved, and hands a write to a tracked pool to native, which stamps it.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private int FindRefreshed(QueryLookup? Cached, FEntity Entity, int Include, bool bWrite, out nint Found)
    {
        Found = 0;
        if (Block == null)
        {
            return QueryLookup.NoMatch;
        }

        QueryLookup Fresh = QueryLookup.Resolve(Block, Cached);
        if (!ReferenceEquals(Fresh, Cached))
        {
            Volatile.Write(ref Lookup, Fresh);
        }
        int Result = Fresh.Find(Entity.Id, Include, bWrite, out Found);
        if (Result >= 0)
        {
            return Result;
        }
        return FindNative(Entity, Include == NoTerm ? IntPtr.Zero : Tokens[Include], bWrite, out Found) ? QueryLookup.Match : QueryLookup.NoMatch;
    }

    // A filter's component is no include and a tracked pool stamps a write as it is handed out, so both ask native.
    private bool FindNative(FEntity Entity, IntPtr Term, bool bWrite, out nint Found)
    {
        nint Component = 0;
        bool bMatches = Block != null && Native.QueryFind((ulong)Block->World, Entity.Id, (IntPtr*)Block->Includes, Block->NumIncludes, (IntPtr*)Block->Excludes, Block->NumExcludes,
                                                          (IntPtr*)Block->Requires, Block->NumRequires, Term, bWrite ? 1 : 0, &Component) != 0;
        Found = Component;
        return bMatches;
    }

    public TTerm Get<TTerm>(FEntity Entity) where TTerm : struct, IQueryTerm<TTerm>
        => TryGet(Entity, out TTerm Term) ? Term : throw new InvalidOperationException($"{Entity} has no {TTerm.ComponentName}.");

    // The include the term reads or writes, or NoTerm for a component only a Changed or Added filter names.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    private int RequireTerm<TTerm>() where TTerm : struct, IQueryTerm<TTerm>
    {
        IntPtr Token = TTerm.Token;
        IntPtr[] Named = Tokens;
        for (int Index = 0; Index < Named.Length; ++Index)
        {
            if (Named[Index] == Token && (!TTerm.IsWrite || (WriteMask & (1u << Index)) != 0))
            {
                return Index;
            }
        }
        return RequireFilterTerm<TTerm>();
    }

    // No include names the term, which leaves a filter's component, readable through native, or a mistake.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private int RequireFilterTerm<TTerm>() where TTerm : struct, IQueryTerm<TTerm>
    {
        if (!TTerm.IsWrite && Array.IndexOf(FilterTokens, TTerm.Token) >= 0)
        {
            return NoTerm;
        }
        throw new InvalidOperationException($"This query does not name {TTerm.ComponentName} with {(TTerm.IsWrite ? "write" : "read")} access.");
    }

    internal void Each<T1, TFunc>(ref TFunc Func) where T1 : struct, IQueryTerm<T1> where TFunc : struct, IQueryFunc<T1>
    {
        QueryWalk Walk = OpenWalk();
        try
        {
            WalkRows<T1, TFunc>(ref Walk, 0, Walk.Count, false, ref Func);
        }
        finally
        {
            CloseWalk(ref Walk);
        }
        CompleteRun();
    }

    // Each worker runs its slice of the pools as they stand on its own copy of Func, so nothing is gathered or copied first and a structural change mid-walk throws.
    internal void EachParallel<T1, TFunc>(TFunc Func, int MinRange) where T1 : struct, IQueryTerm<T1> where TFunc : struct, IQueryFunc<T1>
    {
        QueryWalk Walk = OpenWalk(bSnapshot: false);
        try
        {
            uint Range = (uint)Math.Max(MinRange, 1);
            if (Walk.Count <= Range)
            {
                WalkRows<T1, TFunc>(ref Walk, 0, Walk.Count, true, ref Func);
            }
            else
            {
                CTaskLibrary.ParallelFor((uint)Walk.Count, Range, ScriptCallback.Bind(new RangeBody<T1, TFunc>(Walk, Func)), 1);
            }
        }
        finally
        {
            CloseWalk(ref Walk);
        }
        CompleteRun();
    }

    private static void WalkRows<T1, TFunc>(ref QueryWalk Walk, int Begin, int End, bool bShared, ref TFunc Func) where T1 : struct, IQueryTerm<T1> where TFunc : struct, IQueryFunc<T1>
    {
        uint Seen = Walk.Seen;
        int InPlace = Walk.InPlaceInclude;
        for (int Slot = End; Slot > Begin;)
        {
            Slot = WalkSpan<T1, TFunc>(ref Walk, Begin, Slot, Seen, InPlace, ref Func);
            if (Slot > Begin)
            {
                if (bShared)
                {
                    Seen = Walk.CheckUnmoved();
                }
                else
                {
                    Walk.Revalidate();
                    Seen = Walk.Seen;
                    InPlace = Walk.InPlaceInclude;
                }
            }
        }
    }

    // The rows from End down to Begin, stopping early at the slot count left once any pool moved. Kept out of line and free of calls, so its state stays in registers.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int WalkSpan<T1, TFunc>(ref QueryWalk Walk, int Begin, int End, uint Seen, int InPlace, ref TFunc Func) where T1 : struct, IQueryTerm<T1> where TFunc : struct, IQueryFunc<T1>
    {
        uint* Snapshot = Walk.Snapshot;
        RowProbe* Probes = Walk.Probes;
        uint* Generation = Walk.GenerationSlot;
        uint Now = Walk.Now;
        bool bMembership = Walk.HasMembershipProbes;
        byte** Table1 = Probes[0].Table;
        int Shift1 = Probes[0].Shift;
        uint Mask1 = Probes[0].Mask;
        nuint Stride1 = Probes[0].Stride;
        uint* Ticks1 = Probes[0].Ticks;
        for (int Slot = End; Slot > Begin; --Slot)
        {
            if (*Generation != Seen)
            {
                return Slot;
            }
            uint Entity = Snapshot[Slot - 1];
            if (Entity >> EcsLayout.EntityIndexBits == EcsLayout.TombstoneVersion)
            {
                continue;
            }
            uint Dense1 = InPlace == 0 ? (uint)(Slot - 1) : Probes[0].FindLiveDense(Entity);
            if (Dense1 == EcsLayout.InvalidDense)
            {
                continue;
            }
            if (!bMembership || Walk.PassesMembership(Entity))
            {
                Func.Invoke(new FEntity(Entity), T1.At((nint)(Table1[Dense1 >> Shift1] + (Dense1 & Mask1) * Stride1), Ticks1 != null ? Ticks1 + Dense1 : null, Now));
            }
        }
        return Begin;
    }

    private sealed class RangeBody<T1, TFunc> : ScriptClosure where T1 : struct, IQueryTerm<T1> where TFunc : struct, IQueryFunc<T1>
    {
        private QueryWalk Walk;
        private readonly TFunc Func;

        public RangeBody(QueryWalk Walk, TFunc Func)
        {
            this.Walk = Walk;
            this.Func = Func;
        }

        public override ulong Invoke(ulong Payload)
        {
            TFunc Local = Func;
            WalkRows<T1, TFunc>(ref Walk, (int)(uint)Payload, (int)(Payload >> 32), true, ref Local);
            return 0;
        }
    }

    internal void Each<T1, T2, TFunc>(ref TFunc Func) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where TFunc : struct, IQueryFunc<T1, T2>
    {
        QueryWalk Walk = OpenWalk();
        try
        {
            WalkRows<T1, T2, TFunc>(ref Walk, 0, Walk.Count, false, ref Func);
        }
        finally
        {
            CloseWalk(ref Walk);
        }
        CompleteRun();
    }

    // Each worker runs its slice of the pools as they stand on its own copy of Func, so nothing is gathered or copied first and a structural change mid-walk throws.
    internal void EachParallel<T1, T2, TFunc>(TFunc Func, int MinRange) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where TFunc : struct, IQueryFunc<T1, T2>
    {
        QueryWalk Walk = OpenWalk(bSnapshot: false);
        try
        {
            uint Range = (uint)Math.Max(MinRange, 1);
            if (Walk.Count <= Range)
            {
                WalkRows<T1, T2, TFunc>(ref Walk, 0, Walk.Count, true, ref Func);
            }
            else
            {
                CTaskLibrary.ParallelFor((uint)Walk.Count, Range, ScriptCallback.Bind(new RangeBody<T1, T2, TFunc>(Walk, Func)), 1);
            }
        }
        finally
        {
            CloseWalk(ref Walk);
        }
        CompleteRun();
    }

    private static void WalkRows<T1, T2, TFunc>(ref QueryWalk Walk, int Begin, int End, bool bShared, ref TFunc Func) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where TFunc : struct, IQueryFunc<T1, T2>
    {
        uint Seen = Walk.Seen;
        int InPlace = Walk.InPlaceInclude;
        for (int Slot = End; Slot > Begin;)
        {
            Slot = WalkSpan<T1, T2, TFunc>(ref Walk, Begin, Slot, Seen, InPlace, ref Func);
            if (Slot > Begin)
            {
                if (bShared)
                {
                    Seen = Walk.CheckUnmoved();
                }
                else
                {
                    Walk.Revalidate();
                    Seen = Walk.Seen;
                    InPlace = Walk.InPlaceInclude;
                }
            }
        }
    }

    // The rows from End down to Begin, stopping early at the slot count left once any pool moved. Kept out of line and free of calls, so its state stays in registers.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int WalkSpan<T1, T2, TFunc>(ref QueryWalk Walk, int Begin, int End, uint Seen, int InPlace, ref TFunc Func) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where TFunc : struct, IQueryFunc<T1, T2>
    {
        uint* Snapshot = Walk.Snapshot;
        RowProbe* Probes = Walk.Probes;
        uint* Generation = Walk.GenerationSlot;
        uint Now = Walk.Now;
        bool bMembership = Walk.HasMembershipProbes;
        byte** Table1 = Probes[0].Table;
        int Shift1 = Probes[0].Shift;
        uint Mask1 = Probes[0].Mask;
        nuint Stride1 = Probes[0].Stride;
        uint* Ticks1 = Probes[0].Ticks;
        byte** Table2 = Probes[1].Table;
        int Shift2 = Probes[1].Shift;
        uint Mask2 = Probes[1].Mask;
        nuint Stride2 = Probes[1].Stride;
        uint* Ticks2 = Probes[1].Ticks;
        for (int Slot = End; Slot > Begin; --Slot)
        {
            if (*Generation != Seen)
            {
                return Slot;
            }
            uint Entity = Snapshot[Slot - 1];
            if (Entity >> EcsLayout.EntityIndexBits == EcsLayout.TombstoneVersion)
            {
                continue;
            }
            uint Dense1 = InPlace == 0 ? (uint)(Slot - 1) : Probes[0].FindLiveDense(Entity);
            if (Dense1 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Dense2 = InPlace == 1 ? (uint)(Slot - 1) : Probes[1].FindLiveDense(Entity);
            if (Dense2 == EcsLayout.InvalidDense)
            {
                continue;
            }
            if (!bMembership || Walk.PassesMembership(Entity))
            {
                Func.Invoke(new FEntity(Entity), T1.At((nint)(Table1[Dense1 >> Shift1] + (Dense1 & Mask1) * Stride1), Ticks1 != null ? Ticks1 + Dense1 : null, Now), T2.At((nint)(Table2[Dense2 >> Shift2] + (Dense2 & Mask2) * Stride2), Ticks2 != null ? Ticks2 + Dense2 : null, Now));
            }
        }
        return Begin;
    }

    private sealed class RangeBody<T1, T2, TFunc> : ScriptClosure where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where TFunc : struct, IQueryFunc<T1, T2>
    {
        private QueryWalk Walk;
        private readonly TFunc Func;

        public RangeBody(QueryWalk Walk, TFunc Func)
        {
            this.Walk = Walk;
            this.Func = Func;
        }

        public override ulong Invoke(ulong Payload)
        {
            TFunc Local = Func;
            WalkRows<T1, T2, TFunc>(ref Walk, (int)(uint)Payload, (int)(Payload >> 32), true, ref Local);
            return 0;
        }
    }

    internal void Each<T1, T2, T3, TFunc>(ref TFunc Func) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where TFunc : struct, IQueryFunc<T1, T2, T3>
    {
        QueryWalk Walk = OpenWalk();
        try
        {
            WalkRows<T1, T2, T3, TFunc>(ref Walk, 0, Walk.Count, false, ref Func);
        }
        finally
        {
            CloseWalk(ref Walk);
        }
        CompleteRun();
    }

    // Each worker runs its slice of the pools as they stand on its own copy of Func, so nothing is gathered or copied first and a structural change mid-walk throws.
    internal void EachParallel<T1, T2, T3, TFunc>(TFunc Func, int MinRange) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where TFunc : struct, IQueryFunc<T1, T2, T3>
    {
        QueryWalk Walk = OpenWalk(bSnapshot: false);
        try
        {
            uint Range = (uint)Math.Max(MinRange, 1);
            if (Walk.Count <= Range)
            {
                WalkRows<T1, T2, T3, TFunc>(ref Walk, 0, Walk.Count, true, ref Func);
            }
            else
            {
                CTaskLibrary.ParallelFor((uint)Walk.Count, Range, ScriptCallback.Bind(new RangeBody<T1, T2, T3, TFunc>(Walk, Func)), 1);
            }
        }
        finally
        {
            CloseWalk(ref Walk);
        }
        CompleteRun();
    }

    private static void WalkRows<T1, T2, T3, TFunc>(ref QueryWalk Walk, int Begin, int End, bool bShared, ref TFunc Func) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where TFunc : struct, IQueryFunc<T1, T2, T3>
    {
        uint Seen = Walk.Seen;
        int InPlace = Walk.InPlaceInclude;
        for (int Slot = End; Slot > Begin;)
        {
            Slot = WalkSpan<T1, T2, T3, TFunc>(ref Walk, Begin, Slot, Seen, InPlace, ref Func);
            if (Slot > Begin)
            {
                if (bShared)
                {
                    Seen = Walk.CheckUnmoved();
                }
                else
                {
                    Walk.Revalidate();
                    Seen = Walk.Seen;
                    InPlace = Walk.InPlaceInclude;
                }
            }
        }
    }

    // The rows from End down to Begin, stopping early at the slot count left once any pool moved. Kept out of line and free of calls, so its state stays in registers.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int WalkSpan<T1, T2, T3, TFunc>(ref QueryWalk Walk, int Begin, int End, uint Seen, int InPlace, ref TFunc Func) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where TFunc : struct, IQueryFunc<T1, T2, T3>
    {
        uint* Snapshot = Walk.Snapshot;
        RowProbe* Probes = Walk.Probes;
        uint* Generation = Walk.GenerationSlot;
        uint Now = Walk.Now;
        bool bMembership = Walk.HasMembershipProbes;
        byte** Table1 = Probes[0].Table;
        int Shift1 = Probes[0].Shift;
        uint Mask1 = Probes[0].Mask;
        nuint Stride1 = Probes[0].Stride;
        uint* Ticks1 = Probes[0].Ticks;
        byte** Table2 = Probes[1].Table;
        int Shift2 = Probes[1].Shift;
        uint Mask2 = Probes[1].Mask;
        nuint Stride2 = Probes[1].Stride;
        uint* Ticks2 = Probes[1].Ticks;
        byte** Table3 = Probes[2].Table;
        int Shift3 = Probes[2].Shift;
        uint Mask3 = Probes[2].Mask;
        nuint Stride3 = Probes[2].Stride;
        uint* Ticks3 = Probes[2].Ticks;
        for (int Slot = End; Slot > Begin; --Slot)
        {
            if (*Generation != Seen)
            {
                return Slot;
            }
            uint Entity = Snapshot[Slot - 1];
            if (Entity >> EcsLayout.EntityIndexBits == EcsLayout.TombstoneVersion)
            {
                continue;
            }
            uint Dense1 = InPlace == 0 ? (uint)(Slot - 1) : Probes[0].FindLiveDense(Entity);
            if (Dense1 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Dense2 = InPlace == 1 ? (uint)(Slot - 1) : Probes[1].FindLiveDense(Entity);
            if (Dense2 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Dense3 = InPlace == 2 ? (uint)(Slot - 1) : Probes[2].FindLiveDense(Entity);
            if (Dense3 == EcsLayout.InvalidDense)
            {
                continue;
            }
            if (!bMembership || Walk.PassesMembership(Entity))
            {
                Func.Invoke(new FEntity(Entity), T1.At((nint)(Table1[Dense1 >> Shift1] + (Dense1 & Mask1) * Stride1), Ticks1 != null ? Ticks1 + Dense1 : null, Now), T2.At((nint)(Table2[Dense2 >> Shift2] + (Dense2 & Mask2) * Stride2), Ticks2 != null ? Ticks2 + Dense2 : null, Now), T3.At((nint)(Table3[Dense3 >> Shift3] + (Dense3 & Mask3) * Stride3), Ticks3 != null ? Ticks3 + Dense3 : null, Now));
            }
        }
        return Begin;
    }

    private sealed class RangeBody<T1, T2, T3, TFunc> : ScriptClosure where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where TFunc : struct, IQueryFunc<T1, T2, T3>
    {
        private QueryWalk Walk;
        private readonly TFunc Func;

        public RangeBody(QueryWalk Walk, TFunc Func)
        {
            this.Walk = Walk;
            this.Func = Func;
        }

        public override ulong Invoke(ulong Payload)
        {
            TFunc Local = Func;
            WalkRows<T1, T2, T3, TFunc>(ref Walk, (int)(uint)Payload, (int)(Payload >> 32), true, ref Local);
            return 0;
        }
    }

    internal void Each<T1, T2, T3, T4, TFunc>(ref TFunc Func) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
    {
        QueryWalk Walk = OpenWalk();
        try
        {
            WalkRows<T1, T2, T3, T4, TFunc>(ref Walk, 0, Walk.Count, false, ref Func);
        }
        finally
        {
            CloseWalk(ref Walk);
        }
        CompleteRun();
    }

    // Each worker runs its slice of the pools as they stand on its own copy of Func, so nothing is gathered or copied first and a structural change mid-walk throws.
    internal void EachParallel<T1, T2, T3, T4, TFunc>(TFunc Func, int MinRange) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
    {
        QueryWalk Walk = OpenWalk(bSnapshot: false);
        try
        {
            uint Range = (uint)Math.Max(MinRange, 1);
            if (Walk.Count <= Range)
            {
                WalkRows<T1, T2, T3, T4, TFunc>(ref Walk, 0, Walk.Count, true, ref Func);
            }
            else
            {
                CTaskLibrary.ParallelFor((uint)Walk.Count, Range, ScriptCallback.Bind(new RangeBody<T1, T2, T3, T4, TFunc>(Walk, Func)), 1);
            }
        }
        finally
        {
            CloseWalk(ref Walk);
        }
        CompleteRun();
    }

    private static void WalkRows<T1, T2, T3, T4, TFunc>(ref QueryWalk Walk, int Begin, int End, bool bShared, ref TFunc Func) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
    {
        uint Seen = Walk.Seen;
        int InPlace = Walk.InPlaceInclude;
        for (int Slot = End; Slot > Begin;)
        {
            Slot = WalkSpan<T1, T2, T3, T4, TFunc>(ref Walk, Begin, Slot, Seen, InPlace, ref Func);
            if (Slot > Begin)
            {
                if (bShared)
                {
                    Seen = Walk.CheckUnmoved();
                }
                else
                {
                    Walk.Revalidate();
                    Seen = Walk.Seen;
                    InPlace = Walk.InPlaceInclude;
                }
            }
        }
    }

    // The rows from End down to Begin, stopping early at the slot count left once any pool moved. Kept out of line and free of calls, so its state stays in registers.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int WalkSpan<T1, T2, T3, T4, TFunc>(ref QueryWalk Walk, int Begin, int End, uint Seen, int InPlace, ref TFunc Func) where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
    {
        uint* Snapshot = Walk.Snapshot;
        RowProbe* Probes = Walk.Probes;
        uint* Generation = Walk.GenerationSlot;
        uint Now = Walk.Now;
        bool bMembership = Walk.HasMembershipProbes;
        byte** Table1 = Probes[0].Table;
        int Shift1 = Probes[0].Shift;
        uint Mask1 = Probes[0].Mask;
        nuint Stride1 = Probes[0].Stride;
        uint* Ticks1 = Probes[0].Ticks;
        byte** Table2 = Probes[1].Table;
        int Shift2 = Probes[1].Shift;
        uint Mask2 = Probes[1].Mask;
        nuint Stride2 = Probes[1].Stride;
        uint* Ticks2 = Probes[1].Ticks;
        byte** Table3 = Probes[2].Table;
        int Shift3 = Probes[2].Shift;
        uint Mask3 = Probes[2].Mask;
        nuint Stride3 = Probes[2].Stride;
        uint* Ticks3 = Probes[2].Ticks;
        byte** Table4 = Probes[3].Table;
        int Shift4 = Probes[3].Shift;
        uint Mask4 = Probes[3].Mask;
        nuint Stride4 = Probes[3].Stride;
        uint* Ticks4 = Probes[3].Ticks;
        for (int Slot = End; Slot > Begin; --Slot)
        {
            if (*Generation != Seen)
            {
                return Slot;
            }
            uint Entity = Snapshot[Slot - 1];
            if (Entity >> EcsLayout.EntityIndexBits == EcsLayout.TombstoneVersion)
            {
                continue;
            }
            uint Dense1 = InPlace == 0 ? (uint)(Slot - 1) : Probes[0].FindLiveDense(Entity);
            if (Dense1 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Dense2 = InPlace == 1 ? (uint)(Slot - 1) : Probes[1].FindLiveDense(Entity);
            if (Dense2 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Dense3 = InPlace == 2 ? (uint)(Slot - 1) : Probes[2].FindLiveDense(Entity);
            if (Dense3 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Dense4 = InPlace == 3 ? (uint)(Slot - 1) : Probes[3].FindLiveDense(Entity);
            if (Dense4 == EcsLayout.InvalidDense)
            {
                continue;
            }
            if (!bMembership || Walk.PassesMembership(Entity))
            {
                Func.Invoke(new FEntity(Entity), T1.At((nint)(Table1[Dense1 >> Shift1] + (Dense1 & Mask1) * Stride1), Ticks1 != null ? Ticks1 + Dense1 : null, Now), T2.At((nint)(Table2[Dense2 >> Shift2] + (Dense2 & Mask2) * Stride2), Ticks2 != null ? Ticks2 + Dense2 : null, Now), T3.At((nint)(Table3[Dense3 >> Shift3] + (Dense3 & Mask3) * Stride3), Ticks3 != null ? Ticks3 + Dense3 : null, Now), T4.At((nint)(Table4[Dense4 >> Shift4] + (Dense4 & Mask4) * Stride4), Ticks4 != null ? Ticks4 + Dense4 : null, Now));
            }
        }
        return Begin;
    }

    private sealed class RangeBody<T1, T2, T3, T4, TFunc> : ScriptClosure where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
    {
        private QueryWalk Walk;
        private readonly TFunc Func;

        public RangeBody(QueryWalk Walk, TFunc Func)
        {
            this.Walk = Walk;
            this.Func = Func;
        }

        public override ulong Invoke(ulong Payload)
        {
            TFunc Local = Func;
            WalkRows<T1, T2, T3, T4, TFunc>(ref Walk, (int)(uint)Payload, (int)(Payload >> 32), true, ref Local);
            return 0;
        }
    }
}

// A system field over every entity holding the named components, for example TQuery<Write<SVelocity>, Read<STransformComponent>, With<SPlayerTag>>. Filters follow the terms and stay out of the callback, and disabled entities, and the descendants of disabled ones, are left out unless a term names SInheritedDisabledTag.
public sealed class TQuery<T1> : QueryParam where T1 : struct, IQueryArg<T1>
{
    private static readonly QueryArgInfo[] ArgList = { QueryArgInfo.Of<T1>() };

    private protected override QueryArgInfo[] Args => ArgList;
}

public sealed class TQuery<T1, T2> : QueryParam where T1 : struct, IQueryArg<T1> where T2 : struct, IQueryArg<T2>
{
    private static readonly QueryArgInfo[] ArgList = { QueryArgInfo.Of<T1>(), QueryArgInfo.Of<T2>() };

    private protected override QueryArgInfo[] Args => ArgList;
}

public sealed class TQuery<T1, T2, T3> : QueryParam where T1 : struct, IQueryArg<T1> where T2 : struct, IQueryArg<T2> where T3 : struct, IQueryArg<T3>
{
    private static readonly QueryArgInfo[] ArgList = { QueryArgInfo.Of<T1>(), QueryArgInfo.Of<T2>(), QueryArgInfo.Of<T3>() };

    private protected override QueryArgInfo[] Args => ArgList;
}

public sealed class TQuery<T1, T2, T3, T4> : QueryParam where T1 : struct, IQueryArg<T1> where T2 : struct, IQueryArg<T2> where T3 : struct, IQueryArg<T3> where T4 : struct, IQueryArg<T4>
{
    private static readonly QueryArgInfo[] ArgList = { QueryArgInfo.Of<T1>(), QueryArgInfo.Of<T2>(), QueryArgInfo.Of<T3>(), QueryArgInfo.Of<T4>() };

    private protected override QueryArgInfo[] Args => ArgList;
}

public sealed class TQuery<T1, T2, T3, T4, T5> : QueryParam where T1 : struct, IQueryArg<T1> where T2 : struct, IQueryArg<T2> where T3 : struct, IQueryArg<T3> where T4 : struct, IQueryArg<T4> where T5 : struct, IQueryArg<T5>
{
    private static readonly QueryArgInfo[] ArgList = { QueryArgInfo.Of<T1>(), QueryArgInfo.Of<T2>(), QueryArgInfo.Of<T3>(), QueryArgInfo.Of<T4>(), QueryArgInfo.Of<T5>() };

    private protected override QueryArgInfo[] Args => ArgList;
}

public sealed class TQuery<T1, T2, T3, T4, T5, T6> : QueryParam where T1 : struct, IQueryArg<T1> where T2 : struct, IQueryArg<T2> where T3 : struct, IQueryArg<T3> where T4 : struct, IQueryArg<T4> where T5 : struct, IQueryArg<T5> where T6 : struct, IQueryArg<T6>
{
    private static readonly QueryArgInfo[] ArgList = { QueryArgInfo.Of<T1>(), QueryArgInfo.Of<T2>(), QueryArgInfo.Of<T3>(), QueryArgInfo.Of<T4>(), QueryArgInfo.Of<T5>(), QueryArgInfo.Of<T6>() };

    private protected override QueryArgInfo[] Args => ArgList;
}

// ForEach, ParallelForEach and foreach for each split of a TQuery into terms then filters, the callback or row taking only the terms. One class per term count, since the struct overloads differ only in their constraints.
public static unsafe class QueryOneTermWalks
{
    public static void ForEach<T1>(this TQuery<T1> Query, QueryFunc<T1> Func)
        where T1 : struct, IQueryTerm<T1>
    {
        DelegateFunc<T1> Adapter = new(Func);
        Query.Each<T1, DelegateFunc<T1>>(ref Adapter);
    }

    public static void ForEach<T1, TFunc>(this TQuery<T1> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where TFunc : struct, IQueryFunc<T1>
        => Query.Each<T1, TFunc>(ref Func);

    public static void ParallelForEach<T1>(this TQuery<T1> Query, QueryFunc<T1> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1>
        => Query.EachParallel<T1, DelegateFunc<T1>>(new(Func), MinRange);

    public static void ParallelForEach<T1, TFunc>(this TQuery<T1> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where TFunc : struct, IQueryFunc<T1>
        => Query.EachParallel<T1, TFunc>(Func, MinRange);

    public static QueryRows<T1> GetEnumerator<T1>(this TQuery<T1> Query)
        where T1 : struct, IQueryTerm<T1>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, F1>(this TQuery<T1, F1> Query, QueryFunc<T1> Func)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1>
    {
        DelegateFunc<T1> Adapter = new(Func);
        Query.Each<T1, DelegateFunc<T1>>(ref Adapter);
    }

    public static void ForEach<T1, F1, TFunc>(this TQuery<T1, F1> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where TFunc : struct, IQueryFunc<T1>
        => Query.Each<T1, TFunc>(ref Func);

    public static void ParallelForEach<T1, F1>(this TQuery<T1, F1> Query, QueryFunc<T1> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1>
        => Query.EachParallel<T1, DelegateFunc<T1>>(new(Func), MinRange);

    public static void ParallelForEach<T1, F1, TFunc>(this TQuery<T1, F1> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where TFunc : struct, IQueryFunc<T1>
        => Query.EachParallel<T1, TFunc>(Func, MinRange);

    public static QueryRows<T1> GetEnumerator<T1, F1>(this TQuery<T1, F1> Query)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, F1, F2>(this TQuery<T1, F1, F2> Query, QueryFunc<T1> Func)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
    {
        DelegateFunc<T1> Adapter = new(Func);
        Query.Each<T1, DelegateFunc<T1>>(ref Adapter);
    }

    public static void ForEach<T1, F1, F2, TFunc>(this TQuery<T1, F1, F2> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where TFunc : struct, IQueryFunc<T1>
        => Query.Each<T1, TFunc>(ref Func);

    public static void ParallelForEach<T1, F1, F2>(this TQuery<T1, F1, F2> Query, QueryFunc<T1> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
        => Query.EachParallel<T1, DelegateFunc<T1>>(new(Func), MinRange);

    public static void ParallelForEach<T1, F1, F2, TFunc>(this TQuery<T1, F1, F2> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where TFunc : struct, IQueryFunc<T1>
        => Query.EachParallel<T1, TFunc>(Func, MinRange);

    public static QueryRows<T1> GetEnumerator<T1, F1, F2>(this TQuery<T1, F1, F2> Query)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, F1, F2, F3>(this TQuery<T1, F1, F2, F3> Query, QueryFunc<T1> Func)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3>
    {
        DelegateFunc<T1> Adapter = new(Func);
        Query.Each<T1, DelegateFunc<T1>>(ref Adapter);
    }

    public static void ForEach<T1, F1, F2, F3, TFunc>(this TQuery<T1, F1, F2, F3> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where TFunc : struct, IQueryFunc<T1>
        => Query.Each<T1, TFunc>(ref Func);

    public static void ParallelForEach<T1, F1, F2, F3>(this TQuery<T1, F1, F2, F3> Query, QueryFunc<T1> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3>
        => Query.EachParallel<T1, DelegateFunc<T1>>(new(Func), MinRange);

    public static void ParallelForEach<T1, F1, F2, F3, TFunc>(this TQuery<T1, F1, F2, F3> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where TFunc : struct, IQueryFunc<T1>
        => Query.EachParallel<T1, TFunc>(Func, MinRange);

    public static QueryRows<T1> GetEnumerator<T1, F1, F2, F3>(this TQuery<T1, F1, F2, F3> Query)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, F1, F2, F3, F4>(this TQuery<T1, F1, F2, F3, F4> Query, QueryFunc<T1> Func)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4>
    {
        DelegateFunc<T1> Adapter = new(Func);
        Query.Each<T1, DelegateFunc<T1>>(ref Adapter);
    }

    public static void ForEach<T1, F1, F2, F3, F4, TFunc>(this TQuery<T1, F1, F2, F3, F4> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4> where TFunc : struct, IQueryFunc<T1>
        => Query.Each<T1, TFunc>(ref Func);

    public static void ParallelForEach<T1, F1, F2, F3, F4>(this TQuery<T1, F1, F2, F3, F4> Query, QueryFunc<T1> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4>
        => Query.EachParallel<T1, DelegateFunc<T1>>(new(Func), MinRange);

    public static void ParallelForEach<T1, F1, F2, F3, F4, TFunc>(this TQuery<T1, F1, F2, F3, F4> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4> where TFunc : struct, IQueryFunc<T1>
        => Query.EachParallel<T1, TFunc>(Func, MinRange);

    public static QueryRows<T1> GetEnumerator<T1, F1, F2, F3, F4>(this TQuery<T1, F1, F2, F3, F4> Query)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, F1, F2, F3, F4, F5>(this TQuery<T1, F1, F2, F3, F4, F5> Query, QueryFunc<T1> Func)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4> where F5 : struct, IQueryFilter<F5>
    {
        DelegateFunc<T1> Adapter = new(Func);
        Query.Each<T1, DelegateFunc<T1>>(ref Adapter);
    }

    public static void ForEach<T1, F1, F2, F3, F4, F5, TFunc>(this TQuery<T1, F1, F2, F3, F4, F5> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4> where F5 : struct, IQueryFilter<F5> where TFunc : struct, IQueryFunc<T1>
        => Query.Each<T1, TFunc>(ref Func);

    public static void ParallelForEach<T1, F1, F2, F3, F4, F5>(this TQuery<T1, F1, F2, F3, F4, F5> Query, QueryFunc<T1> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4> where F5 : struct, IQueryFilter<F5>
        => Query.EachParallel<T1, DelegateFunc<T1>>(new(Func), MinRange);

    public static void ParallelForEach<T1, F1, F2, F3, F4, F5, TFunc>(this TQuery<T1, F1, F2, F3, F4, F5> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4> where F5 : struct, IQueryFilter<F5> where TFunc : struct, IQueryFunc<T1>
        => Query.EachParallel<T1, TFunc>(Func, MinRange);

    public static QueryRows<T1> GetEnumerator<T1, F1, F2, F3, F4, F5>(this TQuery<T1, F1, F2, F3, F4, F5> Query)
        where T1 : struct, IQueryTerm<T1> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4> where F5 : struct, IQueryFilter<F5>
        => new(Query, Query.OpenRows());
}

public static unsafe class QueryTwoTermWalks
{
    public static void ForEach<T1, T2>(this TQuery<T1, T2> Query, QueryFunc<T1, T2> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2>
    {
        DelegateFunc<T1, T2> Adapter = new(Func);
        Query.Each<T1, T2, DelegateFunc<T1, T2>>(ref Adapter);
    }

    public static void ForEach<T1, T2, TFunc>(this TQuery<T1, T2> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where TFunc : struct, IQueryFunc<T1, T2>
        => Query.Each<T1, T2, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2>(this TQuery<T1, T2> Query, QueryFunc<T1, T2> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2>
        => Query.EachParallel<T1, T2, DelegateFunc<T1, T2>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, TFunc>(this TQuery<T1, T2> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where TFunc : struct, IQueryFunc<T1, T2>
        => Query.EachParallel<T1, T2, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2> GetEnumerator<T1, T2>(this TQuery<T1, T2> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, T2, F1>(this TQuery<T1, T2, F1> Query, QueryFunc<T1, T2> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1>
    {
        DelegateFunc<T1, T2> Adapter = new(Func);
        Query.Each<T1, T2, DelegateFunc<T1, T2>>(ref Adapter);
    }

    public static void ForEach<T1, T2, F1, TFunc>(this TQuery<T1, T2, F1> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where TFunc : struct, IQueryFunc<T1, T2>
        => Query.Each<T1, T2, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, F1>(this TQuery<T1, T2, F1> Query, QueryFunc<T1, T2> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1>
        => Query.EachParallel<T1, T2, DelegateFunc<T1, T2>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, F1, TFunc>(this TQuery<T1, T2, F1> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where TFunc : struct, IQueryFunc<T1, T2>
        => Query.EachParallel<T1, T2, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2> GetEnumerator<T1, T2, F1>(this TQuery<T1, T2, F1> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, T2, F1, F2>(this TQuery<T1, T2, F1, F2> Query, QueryFunc<T1, T2> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
    {
        DelegateFunc<T1, T2> Adapter = new(Func);
        Query.Each<T1, T2, DelegateFunc<T1, T2>>(ref Adapter);
    }

    public static void ForEach<T1, T2, F1, F2, TFunc>(this TQuery<T1, T2, F1, F2> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where TFunc : struct, IQueryFunc<T1, T2>
        => Query.Each<T1, T2, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, F1, F2>(this TQuery<T1, T2, F1, F2> Query, QueryFunc<T1, T2> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
        => Query.EachParallel<T1, T2, DelegateFunc<T1, T2>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, F1, F2, TFunc>(this TQuery<T1, T2, F1, F2> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where TFunc : struct, IQueryFunc<T1, T2>
        => Query.EachParallel<T1, T2, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2> GetEnumerator<T1, T2, F1, F2>(this TQuery<T1, T2, F1, F2> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, T2, F1, F2, F3>(this TQuery<T1, T2, F1, F2, F3> Query, QueryFunc<T1, T2> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3>
    {
        DelegateFunc<T1, T2> Adapter = new(Func);
        Query.Each<T1, T2, DelegateFunc<T1, T2>>(ref Adapter);
    }

    public static void ForEach<T1, T2, F1, F2, F3, TFunc>(this TQuery<T1, T2, F1, F2, F3> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where TFunc : struct, IQueryFunc<T1, T2>
        => Query.Each<T1, T2, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, F1, F2, F3>(this TQuery<T1, T2, F1, F2, F3> Query, QueryFunc<T1, T2> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3>
        => Query.EachParallel<T1, T2, DelegateFunc<T1, T2>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, F1, F2, F3, TFunc>(this TQuery<T1, T2, F1, F2, F3> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where TFunc : struct, IQueryFunc<T1, T2>
        => Query.EachParallel<T1, T2, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2> GetEnumerator<T1, T2, F1, F2, F3>(this TQuery<T1, T2, F1, F2, F3> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, T2, F1, F2, F3, F4>(this TQuery<T1, T2, F1, F2, F3, F4> Query, QueryFunc<T1, T2> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4>
    {
        DelegateFunc<T1, T2> Adapter = new(Func);
        Query.Each<T1, T2, DelegateFunc<T1, T2>>(ref Adapter);
    }

    public static void ForEach<T1, T2, F1, F2, F3, F4, TFunc>(this TQuery<T1, T2, F1, F2, F3, F4> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4> where TFunc : struct, IQueryFunc<T1, T2>
        => Query.Each<T1, T2, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, F1, F2, F3, F4>(this TQuery<T1, T2, F1, F2, F3, F4> Query, QueryFunc<T1, T2> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4>
        => Query.EachParallel<T1, T2, DelegateFunc<T1, T2>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, F1, F2, F3, F4, TFunc>(this TQuery<T1, T2, F1, F2, F3, F4> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4> where TFunc : struct, IQueryFunc<T1, T2>
        => Query.EachParallel<T1, T2, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2> GetEnumerator<T1, T2, F1, F2, F3, F4>(this TQuery<T1, T2, F1, F2, F3, F4> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where F4 : struct, IQueryFilter<F4>
        => new(Query, Query.OpenRows());
}

public static unsafe class QueryThreeTermWalks
{
    public static void ForEach<T1, T2, T3>(this TQuery<T1, T2, T3> Query, QueryFunc<T1, T2, T3> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3>
    {
        DelegateFunc<T1, T2, T3> Adapter = new(Func);
        Query.Each<T1, T2, T3, DelegateFunc<T1, T2, T3>>(ref Adapter);
    }

    public static void ForEach<T1, T2, T3, TFunc>(this TQuery<T1, T2, T3> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where TFunc : struct, IQueryFunc<T1, T2, T3>
        => Query.Each<T1, T2, T3, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, T3>(this TQuery<T1, T2, T3> Query, QueryFunc<T1, T2, T3> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3>
        => Query.EachParallel<T1, T2, T3, DelegateFunc<T1, T2, T3>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, T3, TFunc>(this TQuery<T1, T2, T3> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where TFunc : struct, IQueryFunc<T1, T2, T3>
        => Query.EachParallel<T1, T2, T3, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2, T3> GetEnumerator<T1, T2, T3>(this TQuery<T1, T2, T3> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, T2, T3, F1>(this TQuery<T1, T2, T3, F1> Query, QueryFunc<T1, T2, T3> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1>
    {
        DelegateFunc<T1, T2, T3> Adapter = new(Func);
        Query.Each<T1, T2, T3, DelegateFunc<T1, T2, T3>>(ref Adapter);
    }

    public static void ForEach<T1, T2, T3, F1, TFunc>(this TQuery<T1, T2, T3, F1> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where TFunc : struct, IQueryFunc<T1, T2, T3>
        => Query.Each<T1, T2, T3, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, T3, F1>(this TQuery<T1, T2, T3, F1> Query, QueryFunc<T1, T2, T3> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1>
        => Query.EachParallel<T1, T2, T3, DelegateFunc<T1, T2, T3>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, T3, F1, TFunc>(this TQuery<T1, T2, T3, F1> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where TFunc : struct, IQueryFunc<T1, T2, T3>
        => Query.EachParallel<T1, T2, T3, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2, T3> GetEnumerator<T1, T2, T3, F1>(this TQuery<T1, T2, T3, F1> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, T2, T3, F1, F2>(this TQuery<T1, T2, T3, F1, F2> Query, QueryFunc<T1, T2, T3> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
    {
        DelegateFunc<T1, T2, T3> Adapter = new(Func);
        Query.Each<T1, T2, T3, DelegateFunc<T1, T2, T3>>(ref Adapter);
    }

    public static void ForEach<T1, T2, T3, F1, F2, TFunc>(this TQuery<T1, T2, T3, F1, F2> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where TFunc : struct, IQueryFunc<T1, T2, T3>
        => Query.Each<T1, T2, T3, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, T3, F1, F2>(this TQuery<T1, T2, T3, F1, F2> Query, QueryFunc<T1, T2, T3> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
        => Query.EachParallel<T1, T2, T3, DelegateFunc<T1, T2, T3>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, T3, F1, F2, TFunc>(this TQuery<T1, T2, T3, F1, F2> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where TFunc : struct, IQueryFunc<T1, T2, T3>
        => Query.EachParallel<T1, T2, T3, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2, T3> GetEnumerator<T1, T2, T3, F1, F2>(this TQuery<T1, T2, T3, F1, F2> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, T2, T3, F1, F2, F3>(this TQuery<T1, T2, T3, F1, F2, F3> Query, QueryFunc<T1, T2, T3> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3>
    {
        DelegateFunc<T1, T2, T3> Adapter = new(Func);
        Query.Each<T1, T2, T3, DelegateFunc<T1, T2, T3>>(ref Adapter);
    }

    public static void ForEach<T1, T2, T3, F1, F2, F3, TFunc>(this TQuery<T1, T2, T3, F1, F2, F3> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where TFunc : struct, IQueryFunc<T1, T2, T3>
        => Query.Each<T1, T2, T3, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, T3, F1, F2, F3>(this TQuery<T1, T2, T3, F1, F2, F3> Query, QueryFunc<T1, T2, T3> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3>
        => Query.EachParallel<T1, T2, T3, DelegateFunc<T1, T2, T3>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, T3, F1, F2, F3, TFunc>(this TQuery<T1, T2, T3, F1, F2, F3> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3> where TFunc : struct, IQueryFunc<T1, T2, T3>
        => Query.EachParallel<T1, T2, T3, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2, T3> GetEnumerator<T1, T2, T3, F1, F2, F3>(this TQuery<T1, T2, T3, F1, F2, F3> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where F3 : struct, IQueryFilter<F3>
        => new(Query, Query.OpenRows());
}

public static unsafe class QueryFourTermWalks
{
    public static void ForEach<T1, T2, T3, T4>(this TQuery<T1, T2, T3, T4> Query, QueryFunc<T1, T2, T3, T4> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4>
    {
        DelegateFunc<T1, T2, T3, T4> Adapter = new(Func);
        Query.Each<T1, T2, T3, T4, DelegateFunc<T1, T2, T3, T4>>(ref Adapter);
    }

    public static void ForEach<T1, T2, T3, T4, TFunc>(this TQuery<T1, T2, T3, T4> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
        => Query.Each<T1, T2, T3, T4, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, T3, T4>(this TQuery<T1, T2, T3, T4> Query, QueryFunc<T1, T2, T3, T4> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4>
        => Query.EachParallel<T1, T2, T3, T4, DelegateFunc<T1, T2, T3, T4>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, T3, T4, TFunc>(this TQuery<T1, T2, T3, T4> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
        => Query.EachParallel<T1, T2, T3, T4, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2, T3, T4> GetEnumerator<T1, T2, T3, T4>(this TQuery<T1, T2, T3, T4> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, T2, T3, T4, F1>(this TQuery<T1, T2, T3, T4, F1> Query, QueryFunc<T1, T2, T3, T4> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where F1 : struct, IQueryFilter<F1>
    {
        DelegateFunc<T1, T2, T3, T4> Adapter = new(Func);
        Query.Each<T1, T2, T3, T4, DelegateFunc<T1, T2, T3, T4>>(ref Adapter);
    }

    public static void ForEach<T1, T2, T3, T4, F1, TFunc>(this TQuery<T1, T2, T3, T4, F1> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where F1 : struct, IQueryFilter<F1> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
        => Query.Each<T1, T2, T3, T4, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, T3, T4, F1>(this TQuery<T1, T2, T3, T4, F1> Query, QueryFunc<T1, T2, T3, T4> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where F1 : struct, IQueryFilter<F1>
        => Query.EachParallel<T1, T2, T3, T4, DelegateFunc<T1, T2, T3, T4>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, T3, T4, F1, TFunc>(this TQuery<T1, T2, T3, T4, F1> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where F1 : struct, IQueryFilter<F1> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
        => Query.EachParallel<T1, T2, T3, T4, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2, T3, T4> GetEnumerator<T1, T2, T3, T4, F1>(this TQuery<T1, T2, T3, T4, F1> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where F1 : struct, IQueryFilter<F1>
        => new(Query, Query.OpenRows());

    public static void ForEach<T1, T2, T3, T4, F1, F2>(this TQuery<T1, T2, T3, T4, F1, F2> Query, QueryFunc<T1, T2, T3, T4> Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
    {
        DelegateFunc<T1, T2, T3, T4> Adapter = new(Func);
        Query.Each<T1, T2, T3, T4, DelegateFunc<T1, T2, T3, T4>>(ref Adapter);
    }

    public static void ForEach<T1, T2, T3, T4, F1, F2, TFunc>(this TQuery<T1, T2, T3, T4, F1, F2> Query, ref TFunc Func)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
        => Query.Each<T1, T2, T3, T4, TFunc>(ref Func);

    public static void ParallelForEach<T1, T2, T3, T4, F1, F2>(this TQuery<T1, T2, T3, T4, F1, F2> Query, QueryFunc<T1, T2, T3, T4> Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
        => Query.EachParallel<T1, T2, T3, T4, DelegateFunc<T1, T2, T3, T4>>(new(Func), MinRange);

    public static void ParallelForEach<T1, T2, T3, T4, F1, F2, TFunc>(this TQuery<T1, T2, T3, T4, F1, F2> Query, TFunc Func, int MinRange = 64)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2> where TFunc : struct, IQueryFunc<T1, T2, T3, T4>
        => Query.EachParallel<T1, T2, T3, T4, TFunc>(Func, MinRange);

    public static QueryRows<T1, T2, T3, T4> GetEnumerator<T1, T2, T3, T4, F1, F2>(this TQuery<T1, T2, T3, T4, F1, F2> Query)
        where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4> where F1 : struct, IQueryFilter<F1> where F2 : struct, IQueryFilter<F2>
        => new(Query, Query.OpenRows());
}

// One row of a foreach over a query, the entity and its terms, for example foreach (var (Entity, Transform, Velocity) in Movers). Breaking out early still ends the run, as a filtered query in Bevy does.
public readonly struct QueryRow<T1> where T1 : struct, IQueryTerm<T1>
{
    public readonly FEntity Entity;
    public readonly T1 First;

    internal QueryRow(FEntity Entity, T1 First)
    {
        this.Entity = Entity;
        this.First = First;
    }

    public void Deconstruct(out FEntity Entity, out T1 First)
    {
        Entity = this.Entity;
        First = this.First;
    }
}

public unsafe ref struct QueryRows<T1> where T1 : struct, IQueryTerm<T1>
{
    private readonly QueryParam Owner;
    private readonly QueryWalk* Walk;
    private readonly uint* Snapshot;
    private readonly uint* Generation;
    private readonly uint Now;
    private RowProbe* Probes;
    private uint Seen;
    private int InPlace;
    private int Slot;
    private bool bMembership;
    private uint Row;
    private byte** Table1;
    private nuint Stride1;
    private uint* Ticks1;
    private int Shift1;
    private uint Mask1;
    private uint Dense1;

    internal QueryRows(QueryParam Owner, QueryWalk* Walk)
    {
        this.Owner = Owner;
        this.Walk = Walk;
        if (Walk != null && Walk->Count > 0)
        {
            Snapshot = Walk->Snapshot;
            Generation = Walk->GenerationSlot;
            Now = Walk->Now;
            Slot = Walk->Count;
            Load();
        }
    }

    // Everything a pool move can change, read again from the walk after it revalidated.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    private void Load()
    {
        Probes = Walk->Probes;
        Seen = Walk->Seen;
        InPlace = Walk->InPlaceInclude;
        bMembership = Walk->HasMembershipProbes;
        Table1 = Probes[0].Table;
        Stride1 = Probes[0].Stride;
        Ticks1 = Probes[0].Ticks;
        Shift1 = Probes[0].Shift;
        Mask1 = Probes[0].Mask;
    }

    public QueryRow<T1> Current
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => new(new FEntity(Row), T1.At((nint)(Table1[Dense1 >> Shift1] + (Dense1 & Mask1) * Stride1), Ticks1 != null ? Ticks1 + Dense1 : null, Now));
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public bool MoveNext()
    {
        while (Slot > 0)
        {
            if (*Generation != Seen)
            {
                Walk->Revalidate();
                Load();
            }
            uint Entity = Snapshot[--Slot];
            if (Entity >> EcsLayout.EntityIndexBits == EcsLayout.TombstoneVersion)
            {
                continue;
            }
            uint Found1 = InPlace == 0 ? (uint)Slot : Probes[0].FindLiveDense(Entity);
            if (Found1 == EcsLayout.InvalidDense)
            {
                continue;
            }
            if (bMembership && !Walk->PassesMembership(Entity))
            {
                continue;
            }
            Row = Entity;
            Dense1 = Found1;
            return true;
        }
        return false;
    }

    public void Dispose() => Owner.CloseRows(Walk);
}

public readonly struct QueryRow<T1, T2> where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2>
{
    public readonly FEntity Entity;
    public readonly T1 First;
    public readonly T2 Second;

    internal QueryRow(FEntity Entity, T1 First, T2 Second)
    {
        this.Entity = Entity;
        this.First = First;
        this.Second = Second;
    }

    public void Deconstruct(out FEntity Entity, out T1 First, out T2 Second)
    {
        Entity = this.Entity;
        First = this.First;
        Second = this.Second;
    }
}

public unsafe ref struct QueryRows<T1, T2> where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2>
{
    private readonly QueryParam Owner;
    private readonly QueryWalk* Walk;
    private readonly uint* Snapshot;
    private readonly uint* Generation;
    private readonly uint Now;
    private RowProbe* Probes;
    private uint Seen;
    private int InPlace;
    private int Slot;
    private bool bMembership;
    private uint Row;
    private byte** Table1;
    private nuint Stride1;
    private uint* Ticks1;
    private int Shift1;
    private uint Mask1;
    private uint Dense1;
    private byte** Table2;
    private nuint Stride2;
    private uint* Ticks2;
    private int Shift2;
    private uint Mask2;
    private uint Dense2;

    internal QueryRows(QueryParam Owner, QueryWalk* Walk)
    {
        this.Owner = Owner;
        this.Walk = Walk;
        if (Walk != null && Walk->Count > 0)
        {
            Snapshot = Walk->Snapshot;
            Generation = Walk->GenerationSlot;
            Now = Walk->Now;
            Slot = Walk->Count;
            Load();
        }
    }

    // Everything a pool move can change, read again from the walk after it revalidated.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    private void Load()
    {
        Probes = Walk->Probes;
        Seen = Walk->Seen;
        InPlace = Walk->InPlaceInclude;
        bMembership = Walk->HasMembershipProbes;
        Table1 = Probes[0].Table;
        Stride1 = Probes[0].Stride;
        Ticks1 = Probes[0].Ticks;
        Shift1 = Probes[0].Shift;
        Mask1 = Probes[0].Mask;
        Table2 = Probes[1].Table;
        Stride2 = Probes[1].Stride;
        Ticks2 = Probes[1].Ticks;
        Shift2 = Probes[1].Shift;
        Mask2 = Probes[1].Mask;
    }

    public QueryRow<T1, T2> Current
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => new(new FEntity(Row), T1.At((nint)(Table1[Dense1 >> Shift1] + (Dense1 & Mask1) * Stride1), Ticks1 != null ? Ticks1 + Dense1 : null, Now), T2.At((nint)(Table2[Dense2 >> Shift2] + (Dense2 & Mask2) * Stride2), Ticks2 != null ? Ticks2 + Dense2 : null, Now));
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public bool MoveNext()
    {
        while (Slot > 0)
        {
            if (*Generation != Seen)
            {
                Walk->Revalidate();
                Load();
            }
            uint Entity = Snapshot[--Slot];
            if (Entity >> EcsLayout.EntityIndexBits == EcsLayout.TombstoneVersion)
            {
                continue;
            }
            uint Found1 = InPlace == 0 ? (uint)Slot : Probes[0].FindLiveDense(Entity);
            if (Found1 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Found2 = InPlace == 1 ? (uint)Slot : Probes[1].FindLiveDense(Entity);
            if (Found2 == EcsLayout.InvalidDense)
            {
                continue;
            }
            if (bMembership && !Walk->PassesMembership(Entity))
            {
                continue;
            }
            Row = Entity;
            Dense1 = Found1;
            Dense2 = Found2;
            return true;
        }
        return false;
    }

    public void Dispose() => Owner.CloseRows(Walk);
}

public readonly struct QueryRow<T1, T2, T3> where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3>
{
    public readonly FEntity Entity;
    public readonly T1 First;
    public readonly T2 Second;
    public readonly T3 Third;

    internal QueryRow(FEntity Entity, T1 First, T2 Second, T3 Third)
    {
        this.Entity = Entity;
        this.First = First;
        this.Second = Second;
        this.Third = Third;
    }

    public void Deconstruct(out FEntity Entity, out T1 First, out T2 Second, out T3 Third)
    {
        Entity = this.Entity;
        First = this.First;
        Second = this.Second;
        Third = this.Third;
    }
}

public unsafe ref struct QueryRows<T1, T2, T3> where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3>
{
    private readonly QueryParam Owner;
    private readonly QueryWalk* Walk;
    private readonly uint* Snapshot;
    private readonly uint* Generation;
    private readonly uint Now;
    private RowProbe* Probes;
    private uint Seen;
    private int InPlace;
    private int Slot;
    private bool bMembership;
    private uint Row;
    private byte** Table1;
    private nuint Stride1;
    private uint* Ticks1;
    private int Shift1;
    private uint Mask1;
    private uint Dense1;
    private byte** Table2;
    private nuint Stride2;
    private uint* Ticks2;
    private int Shift2;
    private uint Mask2;
    private uint Dense2;
    private byte** Table3;
    private nuint Stride3;
    private uint* Ticks3;
    private int Shift3;
    private uint Mask3;
    private uint Dense3;

    internal QueryRows(QueryParam Owner, QueryWalk* Walk)
    {
        this.Owner = Owner;
        this.Walk = Walk;
        if (Walk != null && Walk->Count > 0)
        {
            Snapshot = Walk->Snapshot;
            Generation = Walk->GenerationSlot;
            Now = Walk->Now;
            Slot = Walk->Count;
            Load();
        }
    }

    // Everything a pool move can change, read again from the walk after it revalidated.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    private void Load()
    {
        Probes = Walk->Probes;
        Seen = Walk->Seen;
        InPlace = Walk->InPlaceInclude;
        bMembership = Walk->HasMembershipProbes;
        Table1 = Probes[0].Table;
        Stride1 = Probes[0].Stride;
        Ticks1 = Probes[0].Ticks;
        Shift1 = Probes[0].Shift;
        Mask1 = Probes[0].Mask;
        Table2 = Probes[1].Table;
        Stride2 = Probes[1].Stride;
        Ticks2 = Probes[1].Ticks;
        Shift2 = Probes[1].Shift;
        Mask2 = Probes[1].Mask;
        Table3 = Probes[2].Table;
        Stride3 = Probes[2].Stride;
        Ticks3 = Probes[2].Ticks;
        Shift3 = Probes[2].Shift;
        Mask3 = Probes[2].Mask;
    }

    public QueryRow<T1, T2, T3> Current
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => new(new FEntity(Row), T1.At((nint)(Table1[Dense1 >> Shift1] + (Dense1 & Mask1) * Stride1), Ticks1 != null ? Ticks1 + Dense1 : null, Now), T2.At((nint)(Table2[Dense2 >> Shift2] + (Dense2 & Mask2) * Stride2), Ticks2 != null ? Ticks2 + Dense2 : null, Now), T3.At((nint)(Table3[Dense3 >> Shift3] + (Dense3 & Mask3) * Stride3), Ticks3 != null ? Ticks3 + Dense3 : null, Now));
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public bool MoveNext()
    {
        while (Slot > 0)
        {
            if (*Generation != Seen)
            {
                Walk->Revalidate();
                Load();
            }
            uint Entity = Snapshot[--Slot];
            if (Entity >> EcsLayout.EntityIndexBits == EcsLayout.TombstoneVersion)
            {
                continue;
            }
            uint Found1 = InPlace == 0 ? (uint)Slot : Probes[0].FindLiveDense(Entity);
            if (Found1 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Found2 = InPlace == 1 ? (uint)Slot : Probes[1].FindLiveDense(Entity);
            if (Found2 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Found3 = InPlace == 2 ? (uint)Slot : Probes[2].FindLiveDense(Entity);
            if (Found3 == EcsLayout.InvalidDense)
            {
                continue;
            }
            if (bMembership && !Walk->PassesMembership(Entity))
            {
                continue;
            }
            Row = Entity;
            Dense1 = Found1;
            Dense2 = Found2;
            Dense3 = Found3;
            return true;
        }
        return false;
    }

    public void Dispose() => Owner.CloseRows(Walk);
}

public readonly struct QueryRow<T1, T2, T3, T4> where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4>
{
    public readonly FEntity Entity;
    public readonly T1 First;
    public readonly T2 Second;
    public readonly T3 Third;
    public readonly T4 Fourth;

    internal QueryRow(FEntity Entity, T1 First, T2 Second, T3 Third, T4 Fourth)
    {
        this.Entity = Entity;
        this.First = First;
        this.Second = Second;
        this.Third = Third;
        this.Fourth = Fourth;
    }

    public void Deconstruct(out FEntity Entity, out T1 First, out T2 Second, out T3 Third, out T4 Fourth)
    {
        Entity = this.Entity;
        First = this.First;
        Second = this.Second;
        Third = this.Third;
        Fourth = this.Fourth;
    }
}

public unsafe ref struct QueryRows<T1, T2, T3, T4> where T1 : struct, IQueryTerm<T1> where T2 : struct, IQueryTerm<T2> where T3 : struct, IQueryTerm<T3> where T4 : struct, IQueryTerm<T4>
{
    private readonly QueryParam Owner;
    private readonly QueryWalk* Walk;
    private readonly uint* Snapshot;
    private readonly uint* Generation;
    private readonly uint Now;
    private RowProbe* Probes;
    private uint Seen;
    private int InPlace;
    private int Slot;
    private bool bMembership;
    private uint Row;
    private byte** Table1;
    private nuint Stride1;
    private uint* Ticks1;
    private int Shift1;
    private uint Mask1;
    private uint Dense1;
    private byte** Table2;
    private nuint Stride2;
    private uint* Ticks2;
    private int Shift2;
    private uint Mask2;
    private uint Dense2;
    private byte** Table3;
    private nuint Stride3;
    private uint* Ticks3;
    private int Shift3;
    private uint Mask3;
    private uint Dense3;
    private byte** Table4;
    private nuint Stride4;
    private uint* Ticks4;
    private int Shift4;
    private uint Mask4;
    private uint Dense4;

    internal QueryRows(QueryParam Owner, QueryWalk* Walk)
    {
        this.Owner = Owner;
        this.Walk = Walk;
        if (Walk != null && Walk->Count > 0)
        {
            Snapshot = Walk->Snapshot;
            Generation = Walk->GenerationSlot;
            Now = Walk->Now;
            Slot = Walk->Count;
            Load();
        }
    }

    // Everything a pool move can change, read again from the walk after it revalidated.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    private void Load()
    {
        Probes = Walk->Probes;
        Seen = Walk->Seen;
        InPlace = Walk->InPlaceInclude;
        bMembership = Walk->HasMembershipProbes;
        Table1 = Probes[0].Table;
        Stride1 = Probes[0].Stride;
        Ticks1 = Probes[0].Ticks;
        Shift1 = Probes[0].Shift;
        Mask1 = Probes[0].Mask;
        Table2 = Probes[1].Table;
        Stride2 = Probes[1].Stride;
        Ticks2 = Probes[1].Ticks;
        Shift2 = Probes[1].Shift;
        Mask2 = Probes[1].Mask;
        Table3 = Probes[2].Table;
        Stride3 = Probes[2].Stride;
        Ticks3 = Probes[2].Ticks;
        Shift3 = Probes[2].Shift;
        Mask3 = Probes[2].Mask;
        Table4 = Probes[3].Table;
        Stride4 = Probes[3].Stride;
        Ticks4 = Probes[3].Ticks;
        Shift4 = Probes[3].Shift;
        Mask4 = Probes[3].Mask;
    }

    public QueryRow<T1, T2, T3, T4> Current
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => new(new FEntity(Row), T1.At((nint)(Table1[Dense1 >> Shift1] + (Dense1 & Mask1) * Stride1), Ticks1 != null ? Ticks1 + Dense1 : null, Now), T2.At((nint)(Table2[Dense2 >> Shift2] + (Dense2 & Mask2) * Stride2), Ticks2 != null ? Ticks2 + Dense2 : null, Now), T3.At((nint)(Table3[Dense3 >> Shift3] + (Dense3 & Mask3) * Stride3), Ticks3 != null ? Ticks3 + Dense3 : null, Now), T4.At((nint)(Table4[Dense4 >> Shift4] + (Dense4 & Mask4) * Stride4), Ticks4 != null ? Ticks4 + Dense4 : null, Now));
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public bool MoveNext()
    {
        while (Slot > 0)
        {
            if (*Generation != Seen)
            {
                Walk->Revalidate();
                Load();
            }
            uint Entity = Snapshot[--Slot];
            if (Entity >> EcsLayout.EntityIndexBits == EcsLayout.TombstoneVersion)
            {
                continue;
            }
            uint Found1 = InPlace == 0 ? (uint)Slot : Probes[0].FindLiveDense(Entity);
            if (Found1 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Found2 = InPlace == 1 ? (uint)Slot : Probes[1].FindLiveDense(Entity);
            if (Found2 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Found3 = InPlace == 2 ? (uint)Slot : Probes[2].FindLiveDense(Entity);
            if (Found3 == EcsLayout.InvalidDense)
            {
                continue;
            }
            uint Found4 = InPlace == 3 ? (uint)Slot : Probes[3].FindLiveDense(Entity);
            if (Found4 == EcsLayout.InvalidDense)
            {
                continue;
            }
            if (bMembership && !Walk->PassesMembership(Entity))
            {
                continue;
            }
            Row = Entity;
            Dense1 = Found1;
            Dense2 = Found2;
            Dense3 = Found3;
            Dense4 = Found4;
            return true;
        }
        return false;
    }

    public void Dispose() => Owner.CloseRows(Walk);
}

// A system field that reads every T sent since it last read, like ECS::TEventReader. Read and ReadViews come from SystemEvents.
public sealed unsafe class TEventReader<T> : SystemParam where T : struct, IEvent
{
    private CMessageSubsystem? Bus;

    private protected override void Describe(SystemParamBlock* Into, FieldInfo Field)
    {
        Into->Kind = SystemParamBlock.KindEventReader;
        Into->EventType = EventType<T>.Id;
    }

    private protected override void OnBound() => Bus = BoundWorld?.MessageBus;

    private protected override void Declare(CEntitySystem System) => System.DeclareRead(EventType<T>.Name);

    public bool HasUnread() => Bus != null && Bus.NumUnreadEvents(EventType<T>.Id, Block->Cursor) != 0;

    internal EventRuns ReadRuns()
    {
        EventRuns Runs = default;
        RequireBus(Bus).ReadEvents(EventType<T>.Id, (IntPtr)(&Block->Cursor), (IntPtr)(&Runs));
        return Runs;
    }
}

// A system field that sends T, readable after the flush that follows this system's batch, like ECS::TEventWriter.
public sealed unsafe class TEventWriter<T> : SystemParam where T : unmanaged, IEvent
{
    private CMessageSubsystem? Bus;

    private protected override void Describe(SystemParamBlock* Into, FieldInfo Field)
    {
        Into->Kind = SystemParamBlock.KindBound;
    }

    private protected override void OnBound() => Bus = BoundWorld?.MessageBus;

    private protected override void Declare(CEntitySystem System) => System.DeclareWrite(EventType<T>.Name);

    public void Send(in T Event)
    {
        RequireValueEvent();
        fixed (T* Pointer = &Event)
        {
            RequireBus(Bus).SendEvents(EventType<T>.Id, (IntPtr)Pointer, 1);
        }
    }

    public void Send(ReadOnlySpan<T> Events)
    {
        RequireValueEvent();
        if (Events.IsEmpty)
        {
            return;
        }
        fixed (T* Pointer = Events)
        {
            RequireBus(Bus).SendEvents(EventType<T>.Id, (IntPtr)Pointer, (uint)Events.Length);
        }
    }

    private static void RequireValueEvent()
    {
        if (EventType<T>.bView)
        {
            throw new InvalidOperationException($"{typeof(T).Name} holds native memory, so send it from C++.");
        }
    }
}

public static unsafe class SystemEvents
{
    // Every T sent since Reader last read, oldest first, straight from native memory.
    public static EventSpan<T> Read<T>(this TEventReader<T> Reader) where T : unmanaged, IEvent
    {
        if (EventType<T>.bView)
        {
            throw new InvalidOperationException($"{typeof(T).Name} holds native memory, so read it with ReadViews.");
        }
        EventRuns Runs = Reader.ReadRuns();
        return new EventSpan<T>(new ReadOnlySpan<T>((void*)Runs.First.Data, (int)Runs.First.Count),
                                new ReadOnlySpan<T>((void*)Runs.Second.Data, (int)Runs.Second.Count));
    }

    // Read for an event that holds strings or object references, each one a view over the queued native value.
    public static EventViews<T> ReadViews<T>(this TEventReader<T> Reader) where T : struct, INativeStruct<T>, IEvent
        => new(Reader.ReadRuns());
}
