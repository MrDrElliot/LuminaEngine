#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Scripting/DotNet/ScriptReferences.h"

// Which assemblies the engine compiles from which sources, and the IDE projects that mirror them.
namespace Lumina::DotNet
{
    // Keeps each source file's text alive while it is marshaled to managed.
    struct FGatheredSource
    {
        FString Path;
        FString Text;

        bool operator==(const FGatheredSource&) const = default;
    };

    // One assembly the engine compiles, the single description both the compile and the IDE projects are built from.
    struct FScriptUnit
    {
        FString          Name;            // assembly label, which becomes the managed assembly name
        FString          DiskDir;         // absolute Scripts dir on disk, the source root and .csproj location
        FString          BinaryDir;       // <root>/Binaries/DotNet, where this unit's compiled DLL is emitted
        FString          IntermediateDir; // <root>/Intermediates/DotNet/<Name>, the IDE obj dir
        FString          AssemblyPath;    // <BinaryDir>/<Name>.dll, the emit target with sources and the load source without
        TVector<FString> Deps;            // sibling unit names this one references
        TVector<FString> References;      // absolute paths to third-party assemblies, packages and declared DLLs
        TVector<FString> Analyzers;       // absolute paths to the generators and analyzers its compile runs, from packages and declared DLLs
        FScriptReferenceSet Declared;     // kept so the generated project can name the packages rather than their DLLs
        FString          ExcludedDir;     // a folder under DiskDir that another unit compiles, the editor half's
        bool             bEditorOnly = false; // built in the editor alone, never packaged, free to use the compiler the engine ships
    };

    // A unit's Scripts/Editor folder compiles into a second assembly named with this suffix, as does every script of an EditorOnly plugin.
    inline constexpr const char* kEditorScriptFolder = "Editor";
    inline constexpr const char* kEditorUnitSuffix   = ".Editor";

    // The engine's example scripts, which a game without scripts of its own never ships.
    inline constexpr const char* kEngineScriptUnitName = "Engine";

    // A path the OS accepts, with native separators.
    FString NativePath(FStringView Path);

    RUNTIME_API void GatherSources(const FScriptUnit& Unit, TVector<FGatheredSource>& Out);

    // A hand-written script or an authored prebuilt assembly, which generated bindings alone are not.
    bool HasAuthoredScripts(const FScriptUnit& Unit);

    // Tells a stale emitted artifact apart from an authored prebuilt assembly at the same path.
    FString CompiledMarkerPath(const FString& DllPath);

    RUNTIME_API TVector<FScriptUnit> BuildScriptUnits();
    TVector<FScriptUnit> BuildCookedScriptUnits();
    FString CookedScriptManifestPath();
}
