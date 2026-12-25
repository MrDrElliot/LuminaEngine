#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Platform/GenericPlatform.h"

namespace Lumina::DotNet
{
    struct FScriptPackageRef
    {
        FString Name;
        FString Version;
    };

    // What a .lplugin or .lproject declares under "ScriptReferences".
    struct FScriptReferenceSet
    {
        TVector<FScriptPackageRef> Packages;
        TVector<FString>           Assemblies;
        TVector<FString>           Analyzers;  // Roslyn generators and analyzers the compile runs, never part of a package

        bool IsEmpty() const { return Packages.IsEmpty() && Assemblies.IsEmpty() && Analyzers.IsEmpty(); }
    };

    // Reads the "ScriptReferences" object from a descriptor. Paths resolve against RootDir when relative.
    RUNTIME_API bool ParseScriptReferences(FStringView DescriptorPath, FStringView RootDir, FScriptReferenceSet& Out);

    // Restores declared packages into RestoreDir and returns every assembly and analyzer the unit references, as absolute paths.
    RUNTIME_API bool ResolveScriptReferences(FStringView UnitName, FStringView RestoreDir,
        const FScriptReferenceSet& Declared, TVector<FString>& OutAssemblyPaths, TVector<FString>& OutAnalyzerPaths);
}
