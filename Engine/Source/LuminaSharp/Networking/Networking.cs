using System;
using JetBrains.Annotations;
using System.Collections.Generic;

namespace LuminaSharp;

// The host is always connection 0, which is also what a standalone world answers as.
public readonly struct Connection : IEquatable<Connection>
{
    public readonly uint Id;

    public Connection(uint Id)
    {
        this.Id = Id;
    }

    public static Connection Host => default;

    public static Connection Local => new(Engine.World.Net.GetLocalConnection());

    public bool IsHost => Id == 0;

    public bool IsLocal => this == Local;

    public bool Equals(Connection Other) => Id == Other.Id;
    public override bool Equals(object? Obj) => Obj is Connection Other && Equals(Other);
    public override int GetHashCode() => (int)Id;
    public static bool operator ==(Connection A, Connection B) => A.Id == B.Id;
    public static bool operator !=(Connection A, Connection B) => A.Id != B.Id;
    public override string ToString() => IsHost ? "Host" : $"Connection {Id}";
}

// The session of the current world. A standalone world counts as its own host.
public static class Networking
{
    public static bool IsActive => Engine.World.IsNetworked;

    public static bool IsHost => !Engine.World.IsClient;

    public static bool IsClient => Engine.World.IsClient;

    public static bool IsDedicatedServer => Engine.World.NetMode == Lumina.ENetMode.DedicatedServer;

    // A load-test client from -bots, which gameplay should drive itself and never draw for.
    public static bool IsBot => Engine.World.IsBotWorld();

    // Remote connections that finished joining, which a client has no view of.
    public static IReadOnlyList<Connection> Connections => Array.ConvertAll(Engine.World.Net.GetConnections(), Id => new Connection(Id));

    // A host and a standalone world are always in session, and a client is once it has joined.
    public static bool IsConnected => Engine.World.Net.IsJoined();

    // The entity Connection owns, preferring one with a character controller, or FEntity.Null.
    public static FEntity PawnOf(Connection Connection) => Engine.World.Net.GetOwnedPawn(Connection.Id);

    // Host only. The SNetworkComponent layers a client is sent, as a mask, which is all of them until this narrows it.
    public static bool SetVisibleLayers(Connection Connection, uint Layers) => Engine.World.Net.SetVisibleLayers(Connection.Id, Layers);

    // This peer's own pawn, found by ownership.
    public static FEntity LocalPawn => PawnOf(Connection.Local);
}

// Who controls an entity, and whether this peer does.
public readonly struct EntityNetwork
{
    private readonly Lumina.CWorld World;
    private readonly FEntity Entity;

    public EntityNetwork(Lumina.CWorld World, FEntity Entity)
    {
        this.World = World;
        this.Entity = Entity;
    }

    public static EntityNetwork Of(FEntity Entity) => new(Engine.World, Entity);

    // Needs a networked world, and an SNetworkComponent on the entity or a CNetBackend that bound it.
    public bool IsNetworked => World.Net.IsEntityNetworked(Entity);

    public Connection Owner => new(World.Net.GetOwner(Entity));

    // Always true in a standalone world, where nothing else could control it.
    public bool IsOwner => World.Net.IsOwner(Entity);

    // Another peer controls the entity, so this one only mirrors it.
    public bool IsProxy => World.Net.IsProxy(Entity);

    // Host only, a client asking is refused.
    public bool AssignOwnership(Connection Connection) => World.Net.SetOwner(Entity, Connection.Id);

    public bool DropOwnership() => AssignOwnership(Connection.Host);

    // Host only. Hides the entity from one client, or shows it again. A map entity stays where the level put it and only stops updating.
    public bool SetVisibleTo(Connection Connection, bool bVisible) => World.Net.SetVisibleTo(Entity, Connection.Id, bVisible);

    public uint NetId => World.Net.EntityToNetId(Entity);

    // Resends replicated component fields. A [Property(Sync)] field marks itself when written.
    public void MarkDirty() => World.Net.MarkEntityDirty(Entity);
}

// Mark a void method on an CEntityScript with one of these and calling it routes the call.
public static class Rpc
{
    public abstract class RpcAttribute : Attribute
    {
        protected RpcAttribute(Lumina.ENetFlags Flags)
        {
            this.Flags = Flags;
        }

        public Lumina.ENetFlags Flags { get; }
    }

    // Runs on the host and every client.
    [MeansImplicitUse]
    [AttributeUsage(AttributeTargets.Method, AllowMultiple = false)]
    public sealed class BroadcastAttribute : RpcAttribute
    {
        public BroadcastAttribute(Lumina.ENetFlags Flags = Lumina.ENetFlags.None) : base(Flags) { }
    }

    [MeansImplicitUse]
    [AttributeUsage(AttributeTargets.Method, AllowMultiple = false)]
    public sealed class HostAttribute : RpcAttribute
    {
        public HostAttribute(Lumina.ENetFlags Flags = Lumina.ENetFlags.None) : base(Flags) { }
    }

    // Runs on whichever peer owns the entity.
    [MeansImplicitUse]
    [AttributeUsage(AttributeTargets.Method, AllowMultiple = false)]
    public sealed class OwnerAttribute : RpcAttribute
    {
        public OwnerAttribute(Lumina.ENetFlags Flags = Lumina.ENetFlags.None) : base(Flags) { }
    }

    // The local connection when the call did not arrive from the network.
    public static Connection Caller => new(Engine.World.Net.GetRpcCaller());

    public static bool IsRemote => Lumina.ScriptNet.IsReceiving();
}
