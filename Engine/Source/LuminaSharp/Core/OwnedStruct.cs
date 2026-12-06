using System;
using System.Threading;

namespace LuminaSharp;

// A reflected struct the script owns, built with its native defaults. Every other handle views memory the engine owns, which leaves nothing to fill in and pass to a call.
public sealed class TOwnedStruct<T> : IDisposable where T : struct, INativeStruct<T>
{
    private nint Address;
    private T Handle;

    public TOwnedStruct()
    {
        Address = Native.StructNew(T.NativeName);
        Handle = NativeStructs.FromAddress<T>(Address);
    }

    ~TOwnedStruct()
    {
        if (!ObjectReference.HostShutDown)
        {
            Free();
        }
    }

    // The struct itself, edited in place and passed wherever a T goes. Invalid once this is disposed.
    public ref readonly T Value => ref Handle;

    public static implicit operator T(TOwnedStruct<T> Owner) => Owner.Handle;

    public void Dispose()
    {
        Free();
        GC.SuppressFinalize(this);
    }

    private void Free()
    {
        nint Owned = Interlocked.Exchange(ref Address, 0);
        if (Owned != 0)
        {
            Handle = default;
            Native.StructDelete(Owned, T.NativeName);
        }
    }
}
