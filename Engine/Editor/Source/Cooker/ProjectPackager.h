#pragma once

#include "Containers/Vector.h"
#include "Containers/String.h"
#include "Scripting/DotNet/DotNetHost.h"

namespace Lumina
{
    class FPackageLog;
    class FThreadStop;

    enum class EPackagePlatform : uint8
    {
        Windows64,
        Linux64,
    };

    // How one target platform names the binaries the packager stages.
    struct EDITOR_API FPackagePlatformRules
    {
        FStringView Name;

        // The name a plugin descriptor lists under SupportedPlatforms.
        FStringView SystemName;
        FStringView ExecutableExtension;
        FStringView LibraryPrefix;
        FStringView LibraryExtension;

        // The .NET runtime folder DotNetHost::RuntimeRid resolves on this platform, under External/DotNet/runtime.
        FStringView DotNetRuntimeRid;

        // Linux has no delay-loading, so third-party libraries stay beside the executable on its $ORIGIN rpath.
        bool        bThirdPartyToDataPlugins = true;

        static FPackagePlatformRules For(EPackagePlatform Platform);

        FFixedString BinariesDirectory(FStringView Root) const;
        FString      ExecutableFileName(FStringView Stem) const;
        FString      LibraryFileName(FStringView Stem) const;
        bool         IsExecutable(FStringView FileName) const;
        bool         IsLibrary(FStringView FileName) const;

        // The file name without the library prefix or the extension, "Runtime-Development" for libRuntime-Development.so.
        FStringView  ModuleStem(FStringView FileName) const;

        // The Visual C++ runtime, which the executable imports, so it can never move out of the executable's folder.
        bool         IsCompilerRuntime(FStringView FileName) const;

        // A binary the build leaves beside the game's that belongs to another configuration, target or the editor alone.
        bool         IsSkippedBinary(FStringView FileName, FStringView BinaryTail) const;
    };

    // A plugin the packaged game loads, copied out of the plugin manager so a worker thread can stage it.
    struct FPackagedPlugin
    {
        FString          Name;
        FString          Directory;
        FString          DescriptorPath;

        // Runtime and Developer modules, each staged when the build produced its binary.
        TVector<FString> Modules;
    };

    struct FPackageBuildOptions
    {
        // Default: <ProjectDir>/Build/<ProjectName>/
        FString OutputDirectory;

        // True builds the project's Game target before copying, false stops after cook.
        bool    bBuildExecutable = true;

        // Ships loose files as a folder beside the pak, so they can be edited in place.
        bool    bExtractScriptsAsLooseFiles = false;

        // Runs the finished game hidden until its startup map is up, which fails a package that cannot start.
        bool    bCheckStart = true;

        // Build configuration ("Shipping" recommended; "Development" for debugging).
        FString BuildConfiguration = "Shipping";

        // Builds the Server target into <Project>Server, a headless dedicated server with its own data and pak.
        bool    bServer = false;

        EPackagePlatform Platform = EPackagePlatform::Windows64;

        // Carried in the options, since the build and staging run on a worker thread and must not touch engine state.
        FString ProjectDirectory;

        // Embedded under /Extras/ in the PAK.
        TVector<FString> ExtraFiles;
        TVector<FString> ExtraDirectories;

        // Both filled by GatherMainThreadInputs.
        TVector<DotNet::FPackagedScriptUnit> ScriptUnits;
        TVector<FPackagedPlugin>             Plugins;
    };

    // The steps of a package around its cook. FPackageJob runs them in order, and each reports what went wrong to the log.
    class EDITOR_API FProjectPackager
    {
    public:
        // The executable and data folder name, which a server package suffixes so it never mixes with the game's.
        static FString GetPackageName(FStringView ProjectName, bool bServer);

        // Everything a package holds besides its exe, <OutputDirectory>/<PackageName>_Data, which the runtime finds from the exe's own name.
        static FString GetDataDirectory(FStringView OutputDirectory, FStringView PackageName);

        static FString GetPakPath(FStringView OutputDirectory, FStringView PackageName);

        static FString GetExecutablePath(const FPackageBuildOptions& Options, FStringView PackageName);

        // Reads the script units and enabled plugins for Options.Platform, on the main thread since both come from live engine state.
        static bool GatherMainThreadInputs(FPackageBuildOptions& Options, FPackageLog& Log);

        // The rest is safe on a worker, where raising Stop kills whatever is running. Build compiles the C++ through LuminaBuildTool, as the IDE does.
        static bool Build(const FPackageBuildOptions& Options, FStringView ProjectName, FPackageLog& Log, const FThreadStop& Stop);

        // Puts everything the game needs beside its cooked pak.
        static bool Stage(const FPackageBuildOptions& Options, FStringView ProjectName, FPackageLog& Log, const FThreadStop& Stop);

        static bool CheckStart(const FPackageBuildOptions& Options, FStringView ProjectName, FPackageLog& Log, const FThreadStop& Stop);
    };
}
