using System;
using System.Collections.Generic;
using System.Linq;
using Microsoft.CodeAnalysis.CSharp;

namespace LuminaSharp;

// One assembly the engine compiles from script sources, as a tool sees it.
public sealed class ScriptUnitInfo
{
    internal ScriptUnitInfo(ScriptAssemblyUnit Unit)
    {
        Name = Unit.Name;
        Dependencies = Unit.Dependencies;
        SourcePaths = Unit.Sources.Select(Source => Source.Path).ToArray();
    }

    public string Name { get; }

    public IReadOnlyList<string> Dependencies { get; }

    public IReadOnlyList<string> SourcePaths { get; }

    // The folder the unit compiles, where a tool writes the scripts it generates.
    public string SourceDirectory => Lumina.CScriptInteropLibrary.GetScriptUnitDirectory(Name);
}

// The script sources as the engine compiles them, for tools that read or write C#. Editor units alone may use it, since a package ships no compiler.
public static class ScriptWorkspace
{
    public static IReadOnlyList<ScriptUnitInfo> Units
        => Host.Manager?.Units.Select(Unit => new ScriptUnitInfo(Unit)).ToArray() ?? Array.Empty<ScriptUnitInfo>();

    // The unit's compilation with the code editor's unsaved text and every generated source, or null for a unit with no sources. The first call for a unit takes seconds.
    public static CSharpCompilation? GetCompilation(string UnitName) => Host.Manager?.Language.CompilationOf(UnitName);

    // Raised on the game thread after scripts reload. A handler lasts until the next reload unloads its assembly, so add it from a module initializer.
    public static event Action Reloaded
    {
        add
        {
            if (Host.Manager is { } Manager)
            {
                Manager.Reloaded += value;
            }
        }
        remove
        {
            if (Host.Manager is { } Manager)
            {
                Manager.Reloaded -= value;
            }
        }
    }

    // Asks for a reload after a tool wrote Path, as saving it in the code editor would.
    public static void NotifySourceChanged(string Path) => Lumina.CScriptInteropLibrary.NotifyScriptSourceChanged(Path);
}
