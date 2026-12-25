using System;
using System.Collections.Concurrent;
using System.Threading;

namespace LuminaSharp;

// The managed side of a TStrongObjectPtr, counting every reference the canonical wrapper of a CObject has handed out.
internal sealed class ObjectReference
{
    // Dropping the last reference can destroy the object, which only the game thread may do.
    private static readonly ConcurrentQueue<IntPtr> PendingReleases = new();
    private static volatile bool bHostShutDown;

    // A finalizer that would call native checks this first, since the host may already be gone.
    internal static bool HostShutDown => bHostShutDown;

    private IntPtr Object;
    private IntPtr Pin;
    private long Count;
    private bool bOwnerReleased;

    public ObjectReference(IntPtr InObject)
    {
        Object = InObject;
    }

    ~ObjectReference()
    {
        if (Pin != IntPtr.Zero && !bHostShutDown)
        {
            PendingReleases.Enqueue(Pin);
        }
    }

    public void Add()
    {
        // Every pin and unpin crosses zero under the lock, so a count already above it can rise without one.
        long Seen = Volatile.Read(ref Count);
        if (Seen > 0 && Interlocked.CompareExchange(ref Count, Seen + 1, Seen) == Seen)
        {
            return;
        }

        lock (this)
        {
            if (!bOwnerReleased && Interlocked.Increment(ref Count) == 1)
            {
                Pin = Native.PinObject(Object);
            }
        }
    }

    public void Release()
    {
        lock (this)
        {
            if (Volatile.Read(ref Count) > 0 && Interlocked.Decrement(ref Count) == 0)
            {
                Unpin();
            }
        }
    }

    // The owner is destroying the object, so nothing managed may hold it from here on.
    public void ReleaseAll()
    {
        lock (this)
        {
            bOwnerReleased = true;
            Interlocked.Exchange(ref Count, 0);
            Unpin();
        }
    }

    // A reinstance moves the object, so the held reference moves with it; the old one is freed next tick.
    public void Redirect(IntPtr NewObject)
    {
        lock (this)
        {
            Object = NewObject;
            if (Pin != IntPtr.Zero)
            {
                PendingReleases.Enqueue(Pin);
                Pin = Native.PinObject(NewObject);
            }
        }
    }

    private void Unpin()
    {
        if (Pin == IntPtr.Zero)
        {
            return;
        }
        if (GameThreadContext.OnGameThread)
        {
            Native.UnpinObject(Pin);
        }
        else
        {
            PendingReleases.Enqueue(Pin);
        }
        Pin = IntPtr.Zero;
    }

    internal static void DrainReleases()
    {
        while (PendingReleases.TryDequeue(out IntPtr Pending))
        {
            Native.UnpinObject(Pending);
        }
    }

    // Past this point the object array may already be gone, so a late finalizer leaves its pin alone.
    internal static void OnHostShutdown()
    {
        DrainReleases();
        bHostShutDown = true;
    }
}
