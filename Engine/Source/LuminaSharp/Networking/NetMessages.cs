using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using LuminaSharp;

namespace LuminaSharp
{
    // An event that may cross the network. A field "public Connection Sender;" is filled in on arrival with where it came from.
    public interface INetMessage : IEvent
    {
    }

    // What native needs to carry an event by its bytes, read off the struct's fields once per type.
    internal sealed class NetMessageLayout
    {
        private const uint Marker = 0x9E3779B9u;
        private const BindingFlags InstanceFields = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;

        private readonly List<FieldInfo> Path = new();
        private readonly List<FieldInfo[]> Entities = new();
        private readonly List<FieldInfo[]> Names = new();

        // Every field by name and type, which two peers' structs must share.
        private readonly StringBuilder Fields = new();

        internal static unsafe void Register<T>(uint TypeId) where T : struct
        {
            var Layout = new NetMessageLayout();
            if (Layout.Describe(typeof(T)) is string Refused)
            {
                Native.Log(ELogLevel.Error, $"[Net] {typeof(T).Name} cannot be sent, since {Refused}");
                return;
            }
            Layout.Fields.Append(Unsafe.SizeOf<T>());

            FieldInfo? SenderField = typeof(T).GetField("Sender", InstanceFields);
            uint SenderOffset = SenderField != null && SenderField.FieldType == typeof(Connection)
                ? OffsetOf<T>([SenderField, FirstFieldOf(typeof(Connection))])
                : uint.MaxValue;

            uint[] EntityOffsets = Layout.Entities.ConvertAll(OffsetOf<T>).ToArray();
            uint[] NameOffsets = Layout.Names.ConvertAll(OffsetOf<T>).ToArray();
            fixed (uint* EntityData = EntityOffsets, NameData = NameOffsets)
            {
                Lumina.CNetSubsystem.RegisterScriptMessage(TypeId, SenderOffset, (IntPtr)EntityData, (uint)EntityOffsets.Length,
                    (IntPtr)NameData, (uint)NameOffsets.Length, Layout.Fields.ToString());
            }
        }

        private static FieldInfo FirstFieldOf(Type Wrapper) => Wrapper.GetFields(InstanceFields)[0];

        // Walks Type's fields into the lists above, and returns why one of them cannot cross, or null when they all can.
        private string? Describe(Type Type)
        {
            foreach (FieldInfo Field in Type.GetFields(InstanceFields))
            {
                Type FieldType = Field.FieldType;
                Path.Add(Field);
                Fields.Append(Field.Name).Append(':').Append(FieldType.Name);
                if (FieldType.IsEnum)
                {
                    DescribeValues(FieldType);
                }
                Fields.Append(';');

                if (FieldType.IsPointer || FieldType.IsFunctionPointer || FieldType == typeof(IntPtr) || FieldType == typeof(UIntPtr))
                {
                    return $"'{string.Join('.', Path.ConvertAll(Step => Step.Name))}' is an address, which means nothing to another peer.";
                }
                if (FieldType == typeof(FEntity))
                {
                    Entities.Add([.. Path, FirstFieldOf(FieldType)]);
                }
                else if (FieldType == typeof(Lumina.FName))
                {
                    Names.Add([.. Path, FirstFieldOf(FieldType)]);
                }
                else if (!FieldType.IsPrimitive && !FieldType.IsEnum && FieldType != typeof(Connection))
                {
                    int Translated = Entities.Count + Names.Count;
                    if (Describe(FieldType) is string Refused)
                    {
                        return Refused;
                    }
                    if (Entities.Count + Names.Count != Translated && FieldType.IsDefined(typeof(InlineArrayAttribute)))
                    {
                        return $"'{Field.Name}' is an inline array of entities or names, and each of those needs a field of its own.";
                    }
                }
                Path.RemoveAt(Path.Count - 1);
            }
            return null;
        }

        private void DescribeValues(Type Enum)
        {
            string[] ValueNames = Enum.GetEnumNames();
            Array Values = Enum.GetEnumValuesAsUnderlyingType();
            for (int Index = 0; Index < ValueNames.Length; ++Index)
            {
                Fields.Append(',').Append(ValueNames[Index]).Append('=').Append(Values.GetValue(Index));
            }
        }

        // Writes a marker through the field path of an otherwise zeroed T and finds where it landed, which holds for any layout.
        private static uint OffsetOf<T>(FieldInfo[] Path) where T : struct
        {
            object Boxed = default(T);
            FieldInfo Leaf = Path[^1];
            TypedReference Reference = TypedReference.MakeTypedReference(Boxed, Path[..^1]);
            Leaf.SetValueDirect(Reference, Marker);

            T Value = (T)Boxed;
            ReadOnlySpan<byte> Bytes = MemoryMarshal.CreateReadOnlySpan(ref Unsafe.As<T, byte>(ref Value), Unsafe.SizeOf<T>());
            for (int Offset = 0; Offset + sizeof(uint) <= Bytes.Length; ++Offset)
            {
                if (MemoryMarshal.Read<uint>(Bytes[Offset..]) == Marker)
                {
                    return (uint)Offset;
                }
            }
            return uint.MaxValue;
        }
    }
}

namespace Lumina
{
    public unsafe partial class CNetSubsystem
    {
        // Raised as an event of T where Target says, read like any other event. Client names the connection for ENetMessageTarget.Client.
        public bool Send<T>(ENetMessageTarget Target, in T Message, Connection Client = default, ENetFlags Flags = ENetFlags.None) where T : unmanaged, INetMessage
        {
            fixed (T* Pointer = &Message)
            {
                return SendScriptMessage((uint)Target, Client.Id, EventType<T>.Id, (IntPtr)Pointer, Flags, default, 0.0f);
            }
        }

        // Host only. The same for the clients whose own character is within Range meters of Location, such as a shot only they could hear.
        public bool SendNear<T>(in T Message, FVector3 Location, float Range, ENetFlags Flags = ENetFlags.None) where T : unmanaged, INetMessage
        {
            fixed (T* Pointer = &Message)
            {
                return SendScriptMessage((uint)ENetMessageTarget.Clients, 0, EventType<T>.Id, (IntPtr)Pointer, Flags, Location, Range);
            }
        }

        // Host only. Sends to every client, and to each that joins later until a message with the same Key takes its place or Forget drops it.
        public bool Keep<T>(in T Message, ulong Key = 0) where T : unmanaged, INetMessage
        {
            fixed (T* Pointer = &Message)
            {
                return KeepScriptMessage(EventType<T>.Id, Key, (IntPtr)Pointer);
            }
        }

        // Host only. Clients that join from now on are not told, and false when nothing was kept under Key.
        public bool Forget<T>(ulong Key = 0) where T : unmanaged, INetMessage
        {
            return ForgetScriptMessage(EventType<T>.Id, Key);
        }

        // Host only. The same for every message of T, such as when another save is loaded into the world.
        public void ForgetAll<T>() where T : unmanaged, INetMessage
        {
            ForgetScriptMessages(EventType<T>.Id);
        }
    }
}
