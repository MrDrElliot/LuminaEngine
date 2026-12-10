using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Threading;
using Lumina;

namespace LuminaSharp;

internal struct TestSystemPing : IEvent
{
    public int Value;
}

internal struct CountMovers : IQueryFunc<Write<STransformComponent>, Read<SNameComponent>>
{
    public int Count;

    public void Invoke(FEntity Entity, Write<STransformComponent> Transform, Read<SNameComponent> Name) => ++Count;
}

internal unsafe struct CountMoversShared : IQueryFunc<Write<STransformComponent>, Read<SNameComponent>>
{
    public int* Count;

    public void Invoke(FEntity Entity, Write<STransformComponent> Transform, Read<SNameComponent> Name) => Interlocked.Increment(ref *Count);
}

// No script assembly runs in the tests, so the system is paired with its native object by hand the way a minted one would be.
#pragma warning disable LUM0112
internal sealed class FieldDeclaredTestSystem : CEntitySystem
#pragma warning restore LUM0112
{
    public TQuery<Write<STransformComponent>, Read<SNameComponent>> Movers = new();

    public TQuery<Read<SNameComponent>, Allow<SInheritedDisabledTag>> AllNamed = new();

    public TQuery<Read<SNameComponent>, With<SLifetimeComponent>> Expiring = new();

    public TEventReader<SCharacterJumpedEvent> Jumps = new();

    public TEventWriter<TestSystemPing> Pings = new();
}

#pragma warning disable LUM0112
internal sealed class MidWalkTestSystem : CEntitySystem
#pragma warning restore LUM0112
{
    public TQuery<Write<STransformComponent>, Read<SBuoyancyComponent>> Floaters = new();
}

internal static unsafe class SystemParamTestHooks
{
    // On its first row the walk drops the doomed rows' buoyancy, gives the joiners one, and grows the written pool by spawning transforms; every later row writes through its Write term.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_QueryMutatesMidWalk(IntPtr NativeSystem, IntPtr World, uint* Doomed, int DoomedCount, uint* Joiners, int JoinerCount, uint* Spawned, int SpawnCount,
                                               uint* OutFirst, double* OutSum)
    {
        var Tested = new MidWalkTestSystem();
        Tested.BindNativeHandle(NativeSystem);
        Tested.BindSystemParams();
        var Registry = new Lumina.CWorld(World);

        int Visited = 0;
        uint First = 0;
        double Sum = 0.0;
        Tested.Floaters.ForEach((FEntity Entity, Write<STransformComponent> Transform, Read<SBuoyancyComponent> Buoyancy) =>
        {
            Sum += Buoyancy.Value.Buoyancy;
            if (Visited == 0)
            {
                First = Entity.Id;
                for (int i = 0; i < DoomedCount; ++i)
                {
                    if (Doomed[i] != Entity.Id)
                    {
                        Registry.RemoveComponent<SBuoyancyComponent>(new FEntity(Doomed[i]));
                    }
                }
                for (int i = 0; i < JoinerCount; ++i)
                {
                    Registry.GetOrEmplaceComponent<SBuoyancyComponent>(new FEntity(Joiners[i])).Buoyancy = -1000.0f;
                }
                for (int i = 0; i < SpawnCount; ++i)
                {
                    Registry.GetOrEmplaceComponent<STransformComponent>(new FEntity(Spawned[i]));
                }
            }
            else
            {
                Transform.Value.Transform.Location.X = 7.0f;
            }
            ++Visited;
        });

        *OutFirst = First;
        *OutSum = Sum;
        return Visited;
    }

    // Random access keeps its pools' probes between calls, so each step changes what they describe and asks again.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static void Test_QueryLookupFollowsItsPools(IntPtr NativeSystem, IntPtr World, uint Probe, uint* Spawned, int SpawnCount, int* OutResults)
    {
        var Tested = new FieldDeclaredTestSystem();
        Tested.BindNativeHandle(NativeSystem);
        Tested.BindSystemParams();
        var Registry = new Lumina.CWorld(World);
        var Entity = new FEntity(Probe);

        OutResults[0] = Tested.Expiring.Contains(Entity) ? 1 : 0;
        OutResults[1] = Tested.Movers.TryGet(Entity, out Read<STransformComponent> Before) ? (int)Before.Value.Transform.Location.X : -1;

        Registry.GetOrEmplaceComponent<SLifetimeComponent>(Entity);
        OutResults[2] = Tested.Expiring.Contains(Entity) ? 1 : 0;

        for (int i = 0; i < SpawnCount; ++i)
        {
            Registry.GetOrEmplaceComponent<STransformComponent>(new FEntity(Spawned[i]));
        }
        OutResults[3] = Tested.Movers.TryGet(Entity, out Read<STransformComponent> Grown) ? (int)Grown.Value.Transform.Location.X : -1;

        Registry.RemoveComponent<SNameComponent>(Entity);
        OutResults[4] = Tested.Movers.Contains(Entity) ? 1 : 0;
        OutResults[5] = Tested.Movers.TryGet(Entity, out Read<STransformComponent> _) ? 1 : 0;

        Registry.GetOrEmplaceComponent<SNameComponent>(Entity);
        OutResults[6] = Tested.Movers.Contains(Entity) ? 1 : 0;
        Registry.GetOrEmplaceComponent<SDisabledTag>(Entity);
        OutResults[7] = Tested.Movers.Contains(Entity) ? 1 : 0;
        OutResults[8] = Tested.AllNamed.Contains(Entity) ? 1 : 0;

        Tested.Movers.Get<Write<STransformComponent>>(new FEntity(Spawned[0])).Value.Transform.Location.X = 9.0f;
    }

    // A world reads a pool in place once it has resolved it, so each phase changes the pool under a lookup already made.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static void Test_WorldLookupsFollowTheirPools(IntPtr World, uint Probe, uint* Spawned, int SpawnCount, int Phase, int* OutResults)
    {
        var Registry = new Lumina.CWorld(World);
        var Entity = new FEntity(Probe);
        if (Phase != 0)
        {
            if (Phase == 1)
            {
                Registry.GetComponent<STransformComponent>(Entity).Transform.Location.X = 5.0f;
            }
            OutResults[0] = (int)Registry.ReadComponent<STransformComponent>(Entity).Transform.Location.X;
            return;
        }

        OutResults[0] = Registry.HasComponent<SLifetimeComponent>(Entity) ? 1 : 0;
        OutResults[1] = (int)Registry.ReadComponent<STransformComponent>(Entity).Transform.Location.X;
        TComponentRef<STransformComponent> Kept = Registry.TryGetComponent<STransformComponent>(Entity) ?? default;

        Registry.GetOrEmplaceComponent<SLifetimeComponent>(Entity);
        OutResults[2] = Registry.HasComponent<SLifetimeComponent>(Entity) ? 1 : 0;

        for (int i = 0; i < SpawnCount; ++i)
        {
            Registry.GetOrEmplaceComponent<STransformComponent>(new FEntity(Spawned[i]));
        }
        OutResults[3] = (int)Registry.ReadComponent<STransformComponent>(Entity).Transform.Location.X;
        OutResults[4] = Kept.IsValid ? (int)Kept.Get().Transform.Location.X : -1;

        Registry.RemoveComponent<SNameComponent>(Entity);
        OutResults[5] = Registry.HasComponent<SNameComponent>(Entity) ? 1 : 0;
        OutResults[6] = Registry.TryGetComponent<SNameComponent>(Entity) is null ? 0 : 1;

        Registry.GetComponent<STransformComponent>(new FEntity(Spawned[0])).Transform.Location.X = 9.0f;

        OutResults[7] = Registry.HasComponent<SDisabledTag>(Entity) ? 1 : 0;
        Registry.GetOrEmplaceComponent<SDisabledTag>(Entity);
        OutResults[8] = Registry.HasComponent<SDisabledTag>(Entity) ? 1 : 0;
    }

    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static IntPtr Test_SystemParamsBind(IntPtr NativeSystem)
    {
        var Tested = new FieldDeclaredTestSystem();
        Tested.BindNativeHandle(NativeSystem);
        Tested.BindSystemParams();
        return GCHandle.ToIntPtr(GCHandle.Alloc(Tested));
    }

    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_SystemParamsRun(IntPtr Handle, uint Probe, uint Excluded, int* OutResults)
    {
        if (GCHandle.FromIntPtr(Handle).Target is not FieldDeclaredTestSystem Tested)
        {
            return 0;
        }

        int Serial = 0;
        Tested.Movers.ForEach((FEntity Entity, Write<STransformComponent> Transform, Read<SNameComponent> Name) =>
        {
            Transform.Value.Transform.Location.X += 1.0f;
            ++Serial;
        });

        int Parallel = 0;
        Tested.Movers.ParallelForEach((FEntity Entity, Write<STransformComponent> Transform, Read<SNameComponent> Name) => Interlocked.Increment(ref Parallel), 1);

        int JumpSum = 0;
        foreach (ref readonly SCharacterJumpedEvent Jump in Tested.Jumps.Read())
        {
            JumpSum += Jump.JumpCount;
        }

        int RejectedWrite = 0;
        try
        {
            Tested.Movers.TryGet(new FEntity(Probe), out Write<SNameComponent> _);
        }
        catch (InvalidOperationException)
        {
            RejectedWrite = 1;
        }

        Tested.Pings.Send(new TestSystemPing { Value = 7 });

        OutResults[0] = Serial;
        OutResults[1] = Parallel;
        OutResults[2] = JumpSum;
        OutResults[3] = Tested.Jumps.HasUnread() ? 1 : 0;
        OutResults[4] = Tested.Movers.TryGet(new FEntity(Probe), out Read<SNameComponent> _) ? 1 : 0;
        OutResults[5] = Tested.Movers.Contains(new FEntity(Excluded)) ? 1 : 0;
        OutResults[6] = RejectedWrite;
        OutResults[7] = Tested.Movers.IsEmpty ? 1 : 0;

        int WithSeen = 0;
        Tested.Expiring.ForEach((FEntity Entity, Read<SNameComponent> Name) => WithSeen += Entity.Id == Probe ? 1 : 100);
        OutResults[8] = WithSeen;
        OutResults[9] = Tested.Expiring.Contains(new FEntity(Excluded)) ? 1 : 0;

        CountMovers Counter = default;
        Tested.Movers.ForEach(ref Counter);
        OutResults[10] = Counter.Count;

        int Named = 0;
        Tested.AllNamed.ForEach((FEntity Entity, Read<SNameComponent> Name) => ++Named);
        OutResults[11] = Named;

        int Rows = 0;
        foreach (var (Entity, Transform, Name) in Tested.Movers)
        {
            Transform.Value.Transform.Location.Y += 2.0f;
            Rows += Entity.Id == Probe ? 1 : 100;
        }
        OutResults[12] = Rows;

        int Shared = 0;
        Tested.Movers.ParallelForEach(new CountMoversShared { Count = &Shared }, 1);
        OutResults[13] = Shared;

        int Broken = 0;
        foreach (var Row in Tested.AllNamed)
        {
            ++Broken;
            break;
        }
        OutResults[14] = Broken;
        OutResults[15] = Tested.Expiring.IsEmpty ? 1 : 0;
        OutResults[16] = Tested.Movers.TryGet(new FEntity(Excluded), out Read<SNameComponent> _) ? 1 : 0;
        return 1;
    }

    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static void Test_SystemParamsRelease(IntPtr Handle)
    {
        GCHandle.FromIntPtr(Handle).Free();
    }
}
