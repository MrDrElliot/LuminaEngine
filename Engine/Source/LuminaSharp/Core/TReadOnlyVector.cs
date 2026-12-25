using System.Collections;
using System.Collections.Generic;

namespace Lumina;

// A TVector nothing can be added to, removed from or assigned into, for a list C# only has read access to.
public readonly struct TReadOnlyVector<T> : IReadOnlyList<T>
{
    private readonly TVector<T> List;

    public TReadOnlyVector(nint vector, nint ops)
    {
        List = new TVector<T>(vector, ops);
    }

    public bool IsValid => List.IsValid;

    public int Count => List.Count;

    public T this[int index] => List.Get(index);

    public int IndexOf(T item) => List.IndexOf(item);

    public bool Contains(T item) => List.Contains(item);

    public TVector<T>.Enumerator GetEnumerator() => List.GetEnumerator();

    IEnumerator<T> IEnumerable<T>.GetEnumerator() => GetEnumerator();

    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
}
