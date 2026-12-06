using System;
using System.Diagnostics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Lumina;

namespace LuminaSharp;

#pragma warning disable LUM0112
internal sealed class QueryBenchSystem : CEntitySystem
#pragma warning restore LUM0112
{
    public TQuery<Write<STransformComponent>> One = new();
    public TQuery<Write<STransformComponent>, Read<SBuoyancyComponent>> Two = new();
    public TQuery<Write<STransformComponent>, Read<SBuoyancyComponent>, Read<SLifetimeComponent>> Three = new();
    public TQuery<Write<STransformComponent>, Read<SLifetimeComponent>, Without<SDisabledTag>> TwoWithout = new();
}

internal struct MoveOne : IQueryFunc<Write<STransformComponent>>
{
    public void Invoke(FEntity Entity, Write<STransformComponent> Transform) => Transform.Value.Transform.Location.X += 1.0f;
}

internal struct MoveByBuoyancy : IQueryFunc<Write<STransformComponent>, Read<SBuoyancyComponent>>
{
    public void Invoke(FEntity Entity, Write<STransformComponent> Transform, Read<SBuoyancyComponent> Buoyancy) => Transform.Value.Transform.Location.X += Buoyancy.Value.Buoyancy;
}

internal struct MoveByBoth : IQueryFunc<Write<STransformComponent>, Read<SBuoyancyComponent>, Read<SLifetimeComponent>>
{
    public void Invoke(FEntity Entity, Write<STransformComponent> Transform, Read<SBuoyancyComponent> Buoyancy, Read<SLifetimeComponent> Lifetime)
        => Transform.Value.Transform.Location.X += Buoyancy.Value.Buoyancy * Lifetime.Value.Lifetime;
}

internal struct MoveByLifetime : IQueryFunc<Write<STransformComponent>, Read<SLifetimeComponent>>
{
    public void Invoke(FEntity Entity, Write<STransformComponent> Transform, Read<SLifetimeComponent> Lifetime) => Transform.Value.Transform.Location.X += Lifetime.Value.Lifetime;
}

// The C# half of FInteropBench.QueryForEachScaling, each case the same per-entity write as its C++ twin, as a lambda from 0, a struct callback from 4, foreach from 8 and a parallel struct callback from 12.
internal static unsafe class QueryBenchHooks
{
    private const int ParallelGrain = 4096;

    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static IntPtr Bench_QueryBind(IntPtr NativeSystem)
    {
        var Bench = new QueryBenchSystem();
        Bench.BindNativeHandle(NativeSystem);
        Bench.BindSystemParams();
        return GCHandle.ToIntPtr(GCHandle.Alloc(Bench));
    }

    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static double Bench_QueryForEach(IntPtr Handle, int Which, int Ticks, int Entities)
    {
        if (GCHandle.FromIntPtr(Handle).Target is not QueryBenchSystem Bench)
        {
            return -1.0;
        }

        long Start = Stopwatch.GetTimestamp();
        for (int Tick = 0; Tick < Ticks; ++Tick)
        {
            switch (Which)
            {
                case 0:
                    Bench.One.ForEach(static (FEntity Entity, Write<STransformComponent> Transform) => Transform.Value.Transform.Location.X += 1.0f);
                    break;
                case 1:
                    Bench.Two.ForEach(static (FEntity Entity, Write<STransformComponent> Transform, Read<SBuoyancyComponent> Buoyancy) =>
                        Transform.Value.Transform.Location.X += Buoyancy.Value.Buoyancy);
                    break;
                case 2:
                    Bench.Three.ForEach(static (FEntity Entity, Write<STransformComponent> Transform, Read<SBuoyancyComponent> Buoyancy, Read<SLifetimeComponent> Lifetime) =>
                        Transform.Value.Transform.Location.X += Buoyancy.Value.Buoyancy * Lifetime.Value.Lifetime);
                    break;
                case 4:
                {
                    MoveOne Func = default;
                    Bench.One.ForEach(ref Func);
                    break;
                }
                case 5:
                {
                    MoveByBuoyancy Func = default;
                    Bench.Two.ForEach(ref Func);
                    break;
                }
                case 6:
                {
                    MoveByBoth Func = default;
                    Bench.Three.ForEach(ref Func);
                    break;
                }
                case 7:
                {
                    MoveByLifetime Func = default;
                    Bench.TwoWithout.ForEach(ref Func);
                    break;
                }
                case 8:
                    RowsOne(Bench);
                    break;
                case 9:
                    RowsTwo(Bench);
                    break;
                case 10:
                    RowsThree(Bench);
                    break;
                case 11:
                    RowsTwoWithout(Bench);
                    break;
                case 12:
                    Bench.One.ParallelForEach(default(MoveOne), ParallelGrain);
                    break;
                case 13:
                    Bench.Two.ParallelForEach(default(MoveByBuoyancy), ParallelGrain);
                    break;
                case 14:
                    Bench.Three.ParallelForEach(default(MoveByBoth), ParallelGrain);
                    break;
                case 15:
                    Bench.TwoWithout.ParallelForEach(default(MoveByLifetime), ParallelGrain);
                    break;
                default:
                    Bench.TwoWithout.ForEach(static (FEntity Entity, Write<STransformComponent> Transform, Read<SLifetimeComponent> Lifetime) =>
                        Transform.Value.Transform.Location.X += Lifetime.Value.Lifetime);
                    break;
            }
        }
        long Elapsed = Stopwatch.GetTimestamp() - Start;
        return Elapsed * 1e9 / Stopwatch.Frequency / ((double)Ticks * Entities);
    }

    // One method per foreach, since a loop inlined beside seven others is compiled worse than a system's own would be.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void RowsOne(QueryBenchSystem Bench)
    {
        foreach (var (Entity, Transform) in Bench.One)
        {
            Transform.Value.Transform.Location.X += 1.0f;
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void RowsTwo(QueryBenchSystem Bench)
    {
        foreach (var (Entity, Transform, Buoyancy) in Bench.Two)
        {
            Transform.Value.Transform.Location.X += Buoyancy.Value.Buoyancy;
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void RowsThree(QueryBenchSystem Bench)
    {
        foreach (var (Entity, Transform, Buoyancy, Lifetime) in Bench.Three)
        {
            Transform.Value.Transform.Location.X += Buoyancy.Value.Buoyancy * Lifetime.Value.Lifetime;
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void RowsTwoWithout(QueryBenchSystem Bench)
    {
        foreach (var (Entity, Transform, Lifetime) in Bench.TwoWithout)
        {
            Transform.Value.Transform.Location.X += Lifetime.Value.Lifetime;
        }
    }

    // Random access through a query, one read lookup per entity, in nanoseconds per lookup.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static double Bench_QueryTryGet(IntPtr Handle, uint* Entities, int Count, int Ticks)
    {
        if (GCHandle.FromIntPtr(Handle).Target is not QueryBenchSystem Bench)
        {
            return -1.0;
        }

        float Sum = 0.0f;
        long Start = Stopwatch.GetTimestamp();
        for (int Tick = 0; Tick < Ticks; ++Tick)
        {
            for (int Index = 0; Index < Count; ++Index)
            {
                if (Bench.Two.TryGet(new FEntity(Entities[Index]), out Read<SBuoyancyComponent> Buoyancy))
                {
                    Sum += Buoyancy.Value.Buoyancy;
                }
            }
        }
        long Elapsed = Stopwatch.GetTimestamp() - Start;
        GC.KeepAlive(Sum);
        return Elapsed * 1e9 / Stopwatch.Frequency / ((double)Ticks * Count);
    }

    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static void Bench_QueryRelease(IntPtr Handle)
    {
        GCHandle.FromIntPtr(Handle).Free();
    }
}
