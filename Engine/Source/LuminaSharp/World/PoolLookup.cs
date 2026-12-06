using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace LuminaSharp;

// The entity handle and sparse page layout C# repeats, each checked against the native value at boot.
internal static unsafe class EcsLayout
{
    [NativeConstant("ECS.EntityIndexBits")] public const int EntityIndexBits = 20;
    [NativeConstant("ECS.TombstoneVersion")] public const uint TombstoneVersion = (1u << (32 - EntityIndexBits)) - 1u;
    [NativeConstant("ECS.InvalidDense")] public const uint InvalidDense = EntityIndexMask;
    [NativeConstant("ECS.SparsePageSize")] public const uint SparsePageSize = 1u << SparsePageShift;
    [NativeConstant("ECS.DeadLayoutEpoch")] public const uint DeadLayoutEpoch = uint.MaxValue;

    public const uint EntityIndexMask = (1u << EntityIndexBits) - 1u;

    private const int SparsePageShift = 12;
    private const uint SparsePageMask = SparsePageSize - 1u;

    // The same test as FSparseSet::FindLiveDense, a slot whose version differs reading as absent.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public static uint FindLiveDense(uint** Pages, ulong PageCount, uint Entity)
    {
        uint Index = Entity & EntityIndexMask;
        uint Page = Index >> SparsePageShift;
        if (Page >= PageCount)
        {
            return InvalidDense;
        }
        uint* Slots = Pages[Page];
        if (Slots == null)
        {
            return InvalidDense;
        }
        uint Slot = Slots[Index & SparsePageMask];
        return (Slot >> EntityIndexBits) == (Entity >> EntityIndexBits) ? Slot & EntityIndexMask : InvalidDense;
    }
}

// Mirrors ECS::FMembershipProbe, a pool's sparse pages.
[NativeLayout("ECS.MembershipProbe")]
[StructLayout(LayoutKind.Sequential)]
internal readonly unsafe struct MembershipView
{
    public readonly uint** Pages;
    public readonly ulong PageCount;
}

// Mirrors ECS::FRowProbe, a pool's sparse pages and where its payload sits.
[NativeLayout("ECS.RowLookup")]
[StructLayout(LayoutKind.Sequential)]
internal readonly unsafe struct RowView
{
    public readonly MembershipView Membership;
    public readonly byte** PayloadPages;
    public readonly byte* Packed;
    public readonly uint ElementSize;
    public readonly int PageShift;
    public readonly uint PageMask;
    public readonly byte bPaged;
}

// Mirrors ECS::FPoolLookup, the block a pool keeps current for whoever reads it in place.
[NativeLayout("ECS.PoolLookup")]
[StructLayout(LayoutKind.Sequential)]
internal readonly unsafe struct PoolView
{
    public readonly RowView Row;
    public readonly uint* LayoutEpoch;
    public readonly byte bTracksChanges;

    // A write to a tracked pool stamps the row, which native does.
    public bool Stamps
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => bTracksChanges != 0;
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public uint FindLiveDense(uint Entity) => EcsLayout.FindLiveDense(Row.Membership.Pages, Row.Membership.PageCount, Entity);

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public bool Contains(uint Entity) => FindLiveDense(Entity) != EcsLayout.InvalidDense;

    // Null for a tag, whose rows hold nothing.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public nint PayloadAt(uint Dense)
    {
        return Row.bPaged != 0
            ? (nint)(Row.PayloadPages[Dense >> Row.PageShift] + (nuint)(Dense & Row.PageMask) * Row.ElementSize)
            : (nint)(Row.Packed + (nuint)Dense * Row.ElementSize);
    }

    // The entity's payload, or null when it has none.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public nint Find(uint Entity)
    {
        uint Dense = FindLiveDense(Entity);
        return Dense != EcsLayout.InvalidDense ? PayloadAt(Dense) : 0;
    }
}

// One pool resolved for lookups that stay in C#. It reads the pool's own block, so only a moved layout epoch sends a lookup back to native.
internal sealed unsafe class PoolLookup
{
    public readonly PoolView* View;
    private readonly uint* EpochSlot;

    // Rewritten by any thread that finds the same pool again, which is harmless since each writes an epoch it read.
    private uint Seen;

    private PoolLookup(PoolView* View, uint Seen)
    {
        this.View = View;
        EpochSlot = View->LayoutEpoch;
        this.Seen = Seen;
    }

    public uint* Epoch => EpochSlot;

    public bool IsCurrent
    {
        [MethodImpl(MethodImplOptions.AggressiveInlining)]
        get => *EpochSlot == Seen;
    }

    // The pool of Ops in World as it stands, which is Existing when that still names it, or null before any entity held the component.
    public static PoolLookup? Resolve(ulong World, IntPtr Ops, PoolLookup? Existing)
    {
        // Read before crossing, so a move during the crossing still reads as one.
        uint Epoch = Existing != null ? *Existing.EpochSlot : 0;
        PoolView* Found = (PoolView*)Native.FindPoolLookup(World, Ops);
        if (Found == null)
        {
            return null;
        }
        if (Existing != null && Existing.View == Found && Existing.EpochSlot == Found->LayoutEpoch)
        {
            Existing.Seen = Epoch;
            return Existing;
        }
        return new PoolLookup(Found, *Found->LayoutEpoch);
    }
}
