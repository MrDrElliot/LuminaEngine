using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.CompilerServices;
using Lumina;

namespace LuminaSharp;

// One per world, read through a TRes<T> field and written through a TResMut<T> one: a C# struct, or the view of a reflected C++ FResource.
public interface IResource
{
}

internal static unsafe partial class ResourceNatives
{
    [NativeCall] public static partial IntPtr FindResourceType(string Name);
    [NativeCall] public static partial IntPtr GetOrEmplaceResource(ulong World, IntPtr Type);
    [NativeCall(SuppressGCTransition = true)] public static partial IntPtr FindResource(ulong World, IntPtr Type);
    [NativeCall] public static partial uint GetNamedAccessToken(string Name);
    [NativeCall(SuppressGCTransition = true)] public static partial void MarkResourceChanged(ulong World, IntPtr Type);
    [NativeCall(SuppressGCTransition = true)] public static partial int ResourceChangedSince(ulong World, IntPtr Type, uint Since, int bAdded);
    [NativeCall(SuppressGCTransition = true)] public static partial uint GetChangeTick();
    [NativeCall(SuppressGCTransition = true)] public static partial int IsChangeTickNewer(uint Stamp, uint Since);
}

// A C# struct resource with the ticks a native one keeps in the registry context.
internal sealed class ManagedResource(object Value)
{
    public readonly object Value = Value;
    public uint AddedTick = ResourceNatives.GetChangeTick();
    public uint ChangeTick = ResourceNatives.GetChangeTick();
}

internal static class ResourceType<T> where T : struct, IResource
{
    public static readonly bool bNative = typeof(INativeStruct).IsAssignableFrom(typeof(T));
    public static readonly string Name = bNative ? NativeTypeName.Of(typeof(T)) : "res:" + typeof(T).FullName;

    private static IntPtr Native;

    public static IntPtr RequireNative()
    {
        if (Native == IntPtr.Zero)
        {
            IntPtr Found = ResourceNatives.FindResourceType(Name);
            if (Found == IntPtr.Zero)
            {
                throw new InvalidOperationException($"{typeof(T).Name} is not a reflected C++ resource; it has to derive ECS::FResource and be REFLECT()ed.");
            }
            Native = Found;
        }
        return Native;
    }
}

// Every world's managed resources, kept apart from the world wrapper since that is weakly cached and the store must not pin a reloading script context.
internal static class WorldResources
{
    private static readonly Dictionary<ulong, Dictionary<Type, ManagedResource>> ByWorld = new();

    internal static ManagedResource GetOrAdd(ulong World, Type Type)
    {
        lock (ByWorld)
        {
            if (!ByWorld.TryGetValue(World, out Dictionary<Type, ManagedResource>? Resources))
            {
                Resources = new Dictionary<Type, ManagedResource>();
                ByWorld.Add(World, Resources);
            }
            if (!Resources.TryGetValue(Type, out ManagedResource? Resource))
            {
                Resource = new ManagedResource(Activator.CreateInstance(Type)!);
                Resources.Add(Type, Resource);
            }
            return Resource;
        }
    }

    internal static ManagedResource? Find(ulong World, Type Type)
    {
        lock (ByWorld)
        {
            return ByWorld.TryGetValue(World, out Dictionary<Type, ManagedResource>? Resources) && Resources.TryGetValue(Type, out ManagedResource? Resource) ? Resource : null;
        }
    }

    internal static void RemoveForWorld(ulong World)
    {
        lock (ByWorld)
        {
            ByWorld.Remove(World);
        }
    }

    internal static void Clear()
    {
        lock (ByWorld)
        {
            ByWorld.Clear();
        }
    }
}

// One test for a resource field and a run condition alike, whichever kind of resource T is.
internal static class ResourceTicks<T> where T : struct, IResource
{
    public static bool Since(ulong World, uint Since, bool bAdded)
    {
        if (World == 0)
        {
            return false;
        }
        if (ResourceType<T>.bNative)
        {
            return ResourceNatives.ResourceChangedSince(World, ResourceType<T>.RequireNative(), Since, bAdded ? 1 : 0) != 0;
        }
        ManagedResource? Managed = WorldResources.Find(World, typeof(T));
        return Managed != null && ResourceNatives.IsChangeTickNewer(bAdded ? Managed.AddedTick : Managed.ChangeTick, Since) != 0;
    }

    public static bool Exists(ulong World)
    {
        if (World == 0)
        {
            return false;
        }
        return ResourceType<T>.bNative ? ResourceNatives.FindResource(World, ResourceType<T>.RequireNative()) != 0 : WorldResources.Find(World, typeof(T)) != null;
    }
}

// The world's instance, created on the main thread at bind, and the access it declares. Value is an extension: generated per native view, ResourceAccess for a C# struct.
public abstract unsafe class ResourceParam<T> : SystemParam where T : struct, IResource
{
    private ManagedResource? Managed;

    private protected ResourceParam()
    {
    }

    private protected abstract bool bWrite { get; }

    private protected override void Describe(SystemParamBlock* Into, FieldInfo Field)
    {
        Into->Kind = SystemParamBlock.KindBound;
        if (ResourceType<T>.bNative)
        {
            ResourceType<T>.RequireNative();
        }
        else
        {
            ResourceNatives.GetNamedAccessToken(ResourceType<T>.Name);
        }
    }

    private protected override void OnBound()
    {
        ulong World = WorldHandle;
        if (World == 0)
        {
            return;
        }
        if (ResourceType<T>.bNative)
        {
            ResourceNatives.GetOrEmplaceResource(World, ResourceType<T>.RequireNative());
        }
        else
        {
            Managed = WorldResources.GetOrAdd(World, typeof(T));
        }
    }

    private protected override void Declare(CEntitySystem System)
    {
        if (bWrite)
        {
            System.DeclareWrite(ResourceType<T>.Name);
        }
        else
        {
            System.DeclareRead(ResourceType<T>.Name);
        }
    }

    internal ref T ManagedValue
    {
        get
        {
            if (ResourceType<T>.bNative || Managed == null)
            {
                throw Unbound();
            }
            return ref Unsafe.Unbox<T>(Managed.Value);
        }
    }

    // A TResMut hands out a writable view, so taking one is the change, as Bevy's ResMut deref is.
    internal nint Address
    {
        get
        {
            ulong World = WorldHandle;
            nint Found = World != 0 && ResourceType<T>.bNative ? ResourceNatives.FindResource(World, ResourceType<T>.RequireNative()) : 0;
            if (Found == 0)
            {
                throw Unbound();
            }
            if (bWrite)
            {
                ResourceNatives.MarkResourceChanged(World, ResourceType<T>.RequireNative());
            }
            return Found;
        }
    }

    internal void MarkChanged()
    {
        if (ResourceType<T>.bNative)
        {
            ResourceNatives.MarkResourceChanged(WorldHandle, ResourceType<T>.RequireNative());
        }
        else if (Managed != null)
        {
            Managed.ChangeTick = ResourceNatives.GetChangeTick();
        }
    }

    // Bevy's Res::is_changed and is_added, against the end of this system's last run.
    public bool IsChanged => ResourceTicks<T>.Since(WorldHandle, Block != null ? Block->LastRunTick : 0u, bAdded: false);
    public bool IsAdded => ResourceTicks<T>.Since(WorldHandle, Block != null ? Block->LastRunTick : 0u, bAdded: true);

    private static InvalidOperationException Unbound()
        => new($"{typeof(T).Name} is reachable only once its system is configured in a world that still holds it.");
}

// A system field reading the world's T, so the system runs beside every other reader of it, like the C++ TRes.
public sealed class TRes<T> : ResourceParam<T> where T : struct, IResource
{
    private protected override bool bWrite => false;
}

// A system field writing the world's T, so no other system touching T runs beside it, like the C++ TResMut.
public sealed class TResMut<T> : ResourceParam<T> where T : struct, IResource
{
    private protected override bool bWrite => true;
}

// A C# struct resource's Value; a native view's generated extension is not generic, so it wins for that type.
public static class ResourceAccess
{
    extension<T>(TRes<T> Param) where T : struct, IResource
    {
        public ref readonly T Value => ref Param.ManagedValue;
    }

    extension<T>(TResMut<T> Param) where T : struct, IResource
    {
        // Mutable access is the change, as in C++; Read is the plain deref that is not.
        public ref T Value
        {
            get
            {
                Param.MarkChanged();
                return ref Param.ManagedValue;
            }
        }

        public ref readonly T Read() => ref Param.ManagedValue;
    }
}

// What a C# run condition reads, as the C++ FRunConditionContext does, which is the system's world and the tick it last finished at.
public readonly struct RunConditionContext
{
    internal readonly ulong World;
    public readonly uint LastRun;

    internal RunConditionContext(ulong World, uint LastRun)
    {
        this.World = World;
        this.LastRun = LastRun;
    }
}

// Bevy's run conditions for CEntitySystem.RunIf, mirroring the C++ RunConditions.
public static class RunConditions
{
    public static Func<RunConditionContext, bool> ResourceChanged<T>() where T : struct, IResource => Context => ResourceTicks<T>.Since(Context.World, Context.LastRun, bAdded: false);
    public static Func<RunConditionContext, bool> ResourceAdded<T>() where T : struct, IResource => Context => ResourceTicks<T>.Since(Context.World, Context.LastRun, bAdded: true);
    public static Func<RunConditionContext, bool> ResourceExists<T>() where T : struct, IResource => Context => ResourceTicks<T>.Exists(Context.World);

    public static Func<RunConditionContext, bool> Not(Func<RunConditionContext, bool> Inner) => Context => !Inner(Context);
    public static Func<RunConditionContext, bool> And(Func<RunConditionContext, bool> A, Func<RunConditionContext, bool> B) => Context => A(Context) && B(Context);
    public static Func<RunConditionContext, bool> Or(Func<RunConditionContext, bool> A, Func<RunConditionContext, bool> B) => Context => A(Context) || B(Context);
}

// Answers a run condition for native, which hands over the system's last run tick as the payload.
internal sealed class RunConditionClosure(ulong World, Func<RunConditionContext, bool> Condition) : ScriptClosure
{
    public override ulong Invoke(ulong Payload) => Condition(new RunConditionContext(World, (uint)Payload)) ? 1ul : 0ul;
}
