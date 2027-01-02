using System;
using System.Collections.Generic;
using System.Numerics;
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

    // How a field crosses, matching EScriptNetField in NetMessages.h.
    internal enum ENetFieldKind : uint
    {
        Bytes,
        Bits,
        Unsigned,
        Signed,
        Real,
        Entity,
        Name,
    }

    [StructLayout(LayoutKind.Sequential)]
    internal readonly record struct NetField(uint Offset, uint Size, ENetFieldKind Kind, uint Bits);

    // What native needs to pack an event, read off the struct's fields once per type.
    internal sealed class NetMessageLayout
    {
        private const BindingFlags InstanceFields = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;

        private readonly List<string> Path = new();
        private readonly List<NetField> Packed = new();
        private uint SenderOffset = uint.MaxValue;

        // Every field by name and type, which two peers' structs must share.
        private readonly StringBuilder Fields = new();

        internal static unsafe void Register<T>(uint TypeId) where T : struct
        {
            var Layout = new NetMessageLayout();
            if (typeof(T).GetField("Sender", InstanceFields) is FieldInfo SenderField && SenderField.FieldType == typeof(Connection))
            {
                Layout.SenderOffset = OffsetOf(typeof(T), SenderField);
            }
            if (Layout.Describe(typeof(T), 0) is string Refused)
            {
                Native.Log(ELogLevel.Error, $"[Net] {typeof(T).Name} cannot be sent, since {Refused}");
                return;
            }
            Layout.Fields.Append(Unsafe.SizeOf<T>());

            fixed (NetField* Packed = CollectionsMarshal.AsSpan(Layout.Packed))
            {
                Lumina.CNetSubsystem.RegisterScriptMessage(TypeId, Layout.SenderOffset, (IntPtr)Packed, (uint)Layout.Packed.Count, Layout.Fields.ToString());
            }
        }

        // Walks the fields of Type, which starts Base bytes into the message, and returns why one of them cannot cross, or null when they all can.
        private string? Describe(Type Type, uint Base)
        {
            foreach (FieldInfo Field in Type.GetFields(InstanceFields))
            {
                Type FieldType = Field.FieldType;
                Path.Add(Field.Name);
                Fields.Append(Field.Name).Append(':').Append(FieldType.Name);
                uint EnumBits = FieldType.IsEnum ? DescribeValues(FieldType) : 0u;
                Fields.Append(';');

                if (FieldType.IsPointer || FieldType.IsFunctionPointer || FieldType == typeof(IntPtr) || FieldType == typeof(UIntPtr))
                {
                    return $"'{string.Join('.', Path)}' is an address, which means nothing to another peer.";
                }

                uint Offset = Base + (IsArray(Type) ? 0u : OffsetOf(Type, Field));
                uint Size = SizeOf(FieldType);
                if (KindOf(FieldType) is ENetFieldKind Kind)
                {
                    // Native fills in who sent it, so that is not sent.
                    if (Offset != SenderOffset)
                    {
                        Packed.Add(new NetField(Offset, Size, Kind, FieldType == typeof(bool) ? 1u : EnumBits));
                    }
                }
                else
                {
                    int First = Packed.Count;
                    if (Describe(FieldType, Offset) is string Refused)
                    {
                        return Refused;
                    }
                    if (IsArray(FieldType))
                    {
                        Repeat(First, SizeOf(FieldType.GetFields(InstanceFields)[0].FieldType), Size);
                    }
                }
                Path.RemoveAt(Path.Count - 1);
            }
            return null;
        }

        // Null for a struct, whose own fields say.
        private static ENetFieldKind? KindOf(Type Type)
        {
            if (Type == typeof(FEntity))
            {
                return ENetFieldKind.Entity;
            }
            if (Type == typeof(Lumina.FName))
            {
                return ENetFieldKind.Name;
            }
            if (Type == typeof(bool) || Type.IsEnum)
            {
                return ENetFieldKind.Bits;
            }
            if (Type == typeof(float) || Type == typeof(double))
            {
                return ENetFieldKind.Real;
            }
            if (Type == typeof(short) || Type == typeof(int) || Type == typeof(long))
            {
                return ENetFieldKind.Signed;
            }
            if (Type == typeof(byte) || Type == typeof(sbyte))
            {
                return ENetFieldKind.Bytes;
            }
            return Type.IsPrimitive || Type == typeof(Connection) ? ENetFieldKind.Unsigned : null;
        }

        // An inline array or a fixed buffer, which reflection shows as its first element alone.
        private static bool IsArray(Type Type) => Type.IsDefined(typeof(InlineArrayAttribute)) || Type.IsDefined(typeof(UnsafeValueTypeAttribute));

        // Copies what the first element of an array took, from First on, to the elements after it.
        private void Repeat(int First, uint ElementSize, uint Size)
        {
            int PerElement = Packed.Count - First;
            if (PerElement == 1 && Packed[First].Kind == ENetFieldKind.Bytes)
            {
                Packed[First] = Packed[First] with { Size = Size };
                return;
            }
            for (uint At = ElementSize; At < Size; At += ElementSize)
            {
                for (int Index = First; Index < First + PerElement; ++Index)
                {
                    Packed.Add(Packed[Index] with { Offset = Packed[Index].Offset + At });
                }
            }
        }

        // Returns the bits the largest of them takes, where a negative one takes them all.
        private uint DescribeValues(Type Enum)
        {
            string[] ValueNames = Enum.GetEnumNames();
            Array Values = Enum.GetEnumValuesAsUnderlyingType();
            uint TypeBits = SizeOf(Enum) * 8;
            ulong Used = 0;
            for (int Index = 0; Index < ValueNames.Length; ++Index)
            {
                object Value = Values.GetValue(Index)!;
                Fields.Append(',').Append(ValueNames[Index]).Append('=').Append(Value);
                Used |= Value is ulong Large ? Large : unchecked((ulong)Convert.ToInt64(Value));
            }
            return ValueNames.Length == 0 ? TypeBits : Math.Min(64u - (uint)BitOperations.LeadingZeroCount(Used), TypeBits);
        }

        private static uint SizeOf(Type Type) => (uint)RuntimeHelpers.SizeOf(Type.TypeHandle);

        // Fills one field of an otherwise zeroed Type and finds the first byte that changed, which holds for any layout.
        private static uint OffsetOf(Type Type, FieldInfo Field)
        {
            Array Filled = Array.CreateInstance(Field.FieldType, 1);
            BytesOf(Filled).Fill(1);
            object Boxed = RuntimeHelpers.GetUninitializedObject(Type);
            Field.SetValue(Boxed, Filled.GetValue(0));

            Array Holder = Array.CreateInstance(Type, 1);
            Holder.SetValue(Boxed, 0);
            return (uint)BytesOf(Holder).IndexOf((byte)1);
        }

        private static Span<byte> BytesOf(Array Values)
        {
            return MemoryMarshal.CreateSpan(ref MemoryMarshal.GetArrayDataReference(Values), Values.Length * (int)SizeOf(Values.GetType().GetElementType()!));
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
