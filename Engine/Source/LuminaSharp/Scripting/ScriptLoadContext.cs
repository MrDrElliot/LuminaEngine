using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.Loader;

namespace LuminaSharp;

/// Collectible load context for one generation of user scripts; only compiled script assemblies live here (so Unload reclaims the generation), referenced framework/engine assemblies defer to Default. Cross-unit references resolve in-ALC.
internal sealed class ScriptLoadContext : AssemblyLoadContext
{
    // hostfxr loads LuminaSharp into its own context (NOT Default), so a script referencing CEntityScript must be pointed at that exact assembly.
    private static readonly Assembly EngineAssembly = typeof(Host).Assembly;
    private static readonly string EngineAssemblyName = EngineAssembly.GetName().Name!;
    private static readonly AssemblyLoadContext EngineContext = GetLoadContext(EngineAssembly) ?? Default;
    private static readonly string EngineDirectory = Path.GetDirectoryName(EngineAssembly.Location) ?? string.Empty;

    // Script units in THIS generation, keyed by simple name; lets a dependent unit resolve a sibling dependency to the in-ALC assembly.
    private readonly Dictionary<string, Assembly> ScriptAssemblies = new(StringComparer.OrdinalIgnoreCase);

    // Third-party assemblies and native libraries the units reference, keyed by simple name, loaded on first bind.
    private readonly Dictionary<string, string> ReferencePaths = new(StringComparer.OrdinalIgnoreCase);

    // Reads references into memory, leaving their files free to be rebuilt while this context holds them.
    private readonly bool bReferencesFromMemory;

    public ScriptLoadContext(string Name, bool bReferencesFromMemory = false) : base(Name, isCollectible: true)
    {
        this.bReferencesFromMemory = bReferencesFromMemory;
    }

    /// Loads one unit's PE image into this context and registers it under UnitName so siblings resolve here; image is copied out of the caller's buffer.
    public Assembly LoadScriptAssembly(string UnitName, FScriptImage Image)
    {
        var PeStream = new MemoryStream(Image.Pe);
        Assembly Loaded;
        // Handing the symbols over here is the only thing that gets line numbers into a script stack trace.
        if (Image.Pdb != null)
        {
            Loaded = LoadFromStream(PeStream, new MemoryStream(Image.Pdb));
        }
        else
        {
            Loaded = LoadFromStream(PeStream);
        }
        ScriptAssemblies[UnitName] = Loaded;
        return Loaded;
    }

    /// Registers a third-party assembly or native library path so a script binding to it resolves here instead of falling through to the framework.
    public void RegisterReference(string Path)
    {
        string Simple = System.IO.Path.GetFileNameWithoutExtension(Path);
        if (Simple.Length != 0)
        {
            ReferencePaths.TryAdd(Simple, Path);
        }
    }

    // A script's generated P/Invokes name engine modules the same way the engine assembly's do. A package's own name a library that came with it.
    protected override IntPtr LoadUnmanagedDll(string UnmanagedDllName)
    {
        IntPtr Module = Host.ModuleHandle(UnmanagedDllName);
        if (Module != IntPtr.Zero)
        {
            return Module;
        }

        string Simple = UnmanagedDllName.EndsWith(".dll", StringComparison.OrdinalIgnoreCase) || UnmanagedDllName.EndsWith(".so", StringComparison.Ordinal)
            ? Path.GetFileNameWithoutExtension(UnmanagedDllName) : UnmanagedDllName;
        return ReferencePaths.TryGetValue(Simple, out string? Library) || ReferencePaths.TryGetValue("lib" + Simple, out Library)
            ? LoadUnmanagedDllFromPath(Library) : IntPtr.Zero;
    }

    protected override Assembly? Load(AssemblyName Name)
    {
        if (Name.Name == EngineAssemblyName)
        {
            return EngineAssembly;
        }
        if (Name.Name is not { } Simple)
        {
            return null;
        }
        if (ScriptAssemblies.TryGetValue(Simple, out Assembly? Sibling))
        {
            return Sibling;
        }

        // What LuminaSharp ships beside itself is shared, the compiler above all, so a type an engine API hands out is the type a script names.
        if (EngineDirectory.Length != 0 && File.Exists(Path.Combine(EngineDirectory, Simple + ".dll")))
        {
            return EngineContext.LoadFromAssemblyName(Name);
        }
        if (ReferencePaths.TryGetValue(Simple, out string? ReferencePath))
        {
            return bReferencesFromMemory ? LoadFromStream(new MemoryStream(File.ReadAllBytes(ReferencePath))) : LoadFromAssemblyPath(ReferencePath);
        }
        return null;
    }
}
