using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Lumina;

namespace LuminaSharp;

// Drives the C# FNetArchive against the native one, so a C++ test proves the C# packing reads back what it wrote.
internal static unsafe class NetArchiveTestHooks
{
    private static readonly FVector3 Position = new(1.5f, -2.25f, 1000.0f);

    private static int Pack(FNetArchive Archive, bool bAlive, int Ammo, float Charge, uint Score, string Name, FVector3 At, FEntity Target, out (bool, int, float, uint, string, FVector3, FEntity) Read)
    {
        bool  ReadAlive  = Archive.Serialize(bAlive);
        int   ReadAmmo   = Archive.SerializeRange(Ammo, 0, 200);
        float ReadCharge = Archive.SerializeQuantized(Charge, 0.0f, 1.0f, 8);
        uint  ReadScore  = Archive.SerializeVarUInt(Score);
        string ReadName  = Archive.Serialize(Name);
        FVector3 ReadAt  = Archive.Serialize(At);
        FEntity ReadTarget = Archive.Serialize(Target);
        Read = (ReadAlive, ReadAmmo, ReadCharge, ReadScore, ReadName, ReadAt, ReadTarget);
        return Archive.HasError ? 1 : 0;
    }

    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_NetArchiveWrite(IntPtr Archive)
    {
        var Net = new FNetArchive(Archive);
        int Failures = Net.IsWriting ? 0 : 1;
        Failures |= Pack(Net, true, 137, 0.5f, 300u, "Kokiri", Position, new FEntity(42u), out _) << 1;
        return Failures;
    }

    // Bits are a wrong mode, an archive error, then each field in the order Pack writes it.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_NetArchiveRead(IntPtr Archive)
    {
        var Net = new FNetArchive(Archive);
        int Failures = Net.IsReading ? 0 : 1;
        Failures |= Pack(Net, false, 0, 0.0f, 0u, "", default, FEntity.Null, out var Read) << 1;
        Failures |= Read.Item1 ? 0 : 1 << 2;
        Failures |= Read.Item2 == 137 ? 0 : 1 << 3;
        Failures |= Math.Abs(Read.Item3 - 0.5f) <= 1.0f / 255.0f ? 0 : 1 << 4;
        Failures |= Read.Item4 == 300u ? 0 : 1 << 5;
        Failures |= Read.Item5 == "Kokiri" ? 0 : 1 << 6;
        Failures |= Read.Item6.Equals(Position) ? 0 : 1 << 7;
        Failures |= Read.Item7.Id == 42u ? 0 : 1 << 8;
        return Failures;
    }

    private enum ENetProbeKind : byte
    {
        Quiet,
        Loud = 4,
    }

#pragma warning disable CS0649 // filled in by native or only ever described
    private struct FLabelMessage : INetMessage
    {
        public Connection Sender;
        public ENetProbeKind Kind;
        public FName Label;
        public FEntity Target;
        public bool bArmed;
        public short Turn;
        public uint Serial;
        public float Charge;
        public FThreeEntities Crowd;
    }

    private struct FAddressMessage : INetMessage
    {
        public Connection Sender;
        public IntPtr Address;
    }

    [InlineArray(3)]
    private struct FThreeEntities
    {
        private FEntity First;
    }
#pragma warning restore CS0649

    // Writes one message into OutMessage and returns its size, with the event types of it and of one that cannot cross in OutTypes.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_NetMessageTypes(uint* OutTypes, byte* OutMessage, int Capacity)
    {
        OutTypes[0] = EventType<FLabelMessage>.Id;
        OutTypes[1] = EventType<FAddressMessage>.Id;
        if (Capacity < sizeof(FLabelMessage))
        {
            return 0;
        }
        var Sent = new FLabelMessage { Kind = ENetProbeKind.Loud, Label = "NetProbe.Label", Target = new FEntity(42u), bArmed = true, Turn = -3, Serial = 300u, Charge = 0.5f };
        Sent.Crowd[2] = new FEntity(9u);
        *(FLabelMessage*)OutMessage = Sent;
        return sizeof(FLabelMessage);
    }

    // Failure bits for a message that arrived, in the order of its fields.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_NetMessageArrived(byte* Message, uint Sender, FName* Label)
    {
        FLabelMessage Arrived = *(FLabelMessage*)Message;
        int Failures = Arrived.Sender.Id == Sender ? 0 : 1;
        Failures |= Arrived.Kind == ENetProbeKind.Loud ? 0 : 2;
        Failures |= Arrived.Label == *Label ? 0 : 4;
        Failures |= Arrived.Target.Id == 42u ? 0 : 8;
        Failures |= Arrived is { bArmed: true, Turn: -3, Serial: 300u, Charge: 0.5f } ? 0 : 16;
        Failures |= Arrived.Crowd[2].Id == 9u ? 0 : 32;
        return Failures;
    }

    // Whether a C# backend's callbacks see the world they run for, the same as a script's do.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_BackendSeesItsWorld(IntPtr BackendAddress, IntPtr WorldAddress)
    {
        CNetBackend Backend = NativeObjectMarshal.FromHandle<CNetBackend>(BackendAddress)!;
        using var Scope = Engine.EnterScriptEvent(Backend);
        return Engine.InWorld && Equals(Engine.World, NativeObjectMarshal.FromHandle<CWorld>(WorldAddress)) ? 1 : 0;
    }

    // Bits are a struct with NetSerialize that is not found, one without it that is, and one of the wrong shape that is.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_DetectNetSerialize()
    {
        const string Source = """
            using Lumina;
            using LuminaSharp;
            [Reflect]
            public partial struct PackedProbe : INativeStruct<PackedProbe>
            {
                [Property] public int Ammo;
                public void NetSerialize(FNetArchive Archive) { Ammo = Archive.SerializeRange(Ammo, 0, 200); }
            }
            [Reflect]
            public partial struct PlainProbe : INativeStruct<PlainProbe>
            {
                [Property] public int Ammo;
            }
            [Reflect]
            public partial struct MisdeclaredProbe : INativeStruct<MisdeclaredProbe>
            {
                [Property] public int Ammo;
                public int NetSerialize(FNetArchive Archive) => Ammo;
            }
            """;
        return ScriptProbe.Run("NetSerializeProbe", Source, Types =>
        {
            var Library = new TypeLibrary(Types);
            int Failures = Library.FindNetSerializer("PackedProbe") != null ? 0 : 1;
            Failures |= Library.FindNetSerializer("PlainProbe") == null ? 0 : 2;
            Failures |= Library.FindNetSerializer("MisdeclaredProbe") == null ? 0 : 4;
            return Failures;
        });
    }
}
