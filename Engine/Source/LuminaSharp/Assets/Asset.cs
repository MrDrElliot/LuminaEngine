using System;
using LuminaSharp;

namespace Lumina;

// Typed extension lookup added to the generated CAsset wrapper.
public unsafe partial class CAsset
{
    // The first extension that is T or derives from it, throwing when the asset carries none.
    public T GetExtension<T>() where T : struct, INativeStruct<T>
        => TryGetExtension<T>() ?? throw new InvalidOperationException($"Asset carries no {T.NativeName} extension.");

    public T? TryGetExtension<T>() where T : struct, INativeStruct<T>
    {
        int Count = GetExtensionCount();
        for (int Index = 0; Index < Count; ++Index)
        {
            if (new FInstancedStruct(GetExtensionAt(Index)).TryGet<T>() is { } Found)
            {
                return Found;
            }
        }
        return null;
    }

    // An existing extension that is exactly T, or a new default one appended for it.
    public T FindOrAddExtension<T>() where T : struct, INativeStruct<T>
    {
        IntPtr Slot = FindOrAddExtensionNamed(T.NativeName);
        if (Slot == IntPtr.Zero)
        {
            throw new InvalidOperationException($"{T.NativeName} does not derive from SAssetExtension.");
        }
        return new FInstancedStruct(Slot).Get<T>();
    }
}
