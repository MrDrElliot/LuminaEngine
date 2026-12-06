using System;
using System.Runtime.CompilerServices;

namespace LuminaSharp;

// Readers over a native FString or TVector in place, whose views alias native storage and must not be retained.
public static unsafe class NativeMarshal
{
    // The union of an inline buffer and a heap header that FString is, whose last byte holds the mode and the inline slack.
    [NativeConstant("FString.ModeByte")] private const int FStringModeByte = 15;
    [NativeConstant("FString.HeapFlag")] private const byte FStringHeapFlag = 0x80;
    [NativeConstant("FString.InlineCapacity")] private const int FStringInlineCapacity = 15;
    [NativeConstant("FString.HeapData")] private const int FStringHeapData = 0;
    [NativeConstant("FString.HeapSize")] private const int FStringHeapSize = 8;

    [NativeConstant("TVector.Data")] private const int VectorData = 0;
    [NativeConstant("TVector.Count")] private const int VectorCount = 8;

    /// <summary>Transcodes a native FString to a managed string in place (no crossing); decodes the SSO/heap union.</summary>
    public static string ReadString(nint FStringPtr)
    {
        if (FStringPtr == 0)
        {
            return string.Empty;
        }

        byte* Base = (byte*)FStringPtr;
        byte Mode = Base[FStringModeByte];
        byte* Data;
        long Length;
        if ((Mode & FStringHeapFlag) != 0)
        {
            Data = *(byte**)(Base + FStringHeapData);
            Length = *(uint*)(Base + FStringHeapSize);
        }
        else
        {
            // The inline buffer starts the union, and its mode byte counts the slack left in it.
            Data = Base;
            Length = FStringInlineCapacity - Mode;
        }

        return Interop.GetString(Data, (int)Math.Min(Length, int.MaxValue));
    }

    /// <summary>A zero-copy span over a native TVector&lt;T&gt; embedded at Container+Offset (blittable element).</summary>
    public static ReadOnlySpan<T> ReadVector<T>(nint Container, nint Offset) where T : unmanaged
    {
        return DecodeVector<T>((byte*)NativeBindings.FieldAt(Container, Offset));
    }

    // The one place that reads a TVector's header, shared by ReadVector and TVector.
    internal static Span<T> DecodeVector<T>(byte* Header) where T : unmanaged
    {
        DecodeVectorRaw(Header, out byte* Data, out int Count);
        return Count == 0 ? Span<T>.Empty : new Span<T>(Data, Count);
    }

    // Only a real TVector counts elements here, so a script array takes its length from the ops table instead.
    internal static void DecodeVectorRaw(byte* Header, out byte* Data, out int Count)
    {
        Data = null;
        Count = 0;
        if (Header == null)
        {
            return;
        }
        byte* Begin = *(byte**)(Header + VectorData);
        uint Elements = *(uint*)(Header + VectorCount);
        if (Begin == null || Elements == 0)
        {
            return;
        }
        Data = Begin;
        Count = (int)Elements;
    }
}
