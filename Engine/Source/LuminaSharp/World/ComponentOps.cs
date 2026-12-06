using System;

namespace LuminaSharp;

internal static class ComponentOps<T> where T : struct, IComponent<T>
{
    public static readonly IntPtr Token = Native.FindComponentOps(T.NativeName);

    // The index a world keys its pools by, or -1 for a type native does not know.
    public static readonly int TypeId = Native.ComponentTypeId(Token);
}
