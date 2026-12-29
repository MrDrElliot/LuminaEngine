#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Templates/Optional.h"
#include "Scripting/DotNet/DotNetHost.h"

namespace Lumina
{
    class FJsonValue;
    class FPackageLog;
    class FThreadStop;

    enum class EPackagePlatform : uint8
    {
        Windows64,
        Linux64,
    };

    // How one target platform names what the packager looks for.
    struct EDITOR_API FPackagePlatformRules
    {
        FStringView Name;
        FStringView ExecutableExtension;

        // The .NET runtime folder DotNetHost::RuntimeRid resolves on this platform, under External/DotNet/runtime.
        FStringView DotNetRuntimeRid;

        static FPackagePlatformRules For(EPackagePlatform Platform);
        static TOptional<EPackagePlatform> Find(FStringView Name);

        FFixedString BinariesDirectory(FStringView Root) const;
        FString      ExecutableFileName(FStringView Stem) const;
    };

    inline constexpr EPackagePlatform kPackagePlatforms[] = { EPackagePlatform::Windows64, EPackagePlatform::Linux64 };
    inline constexpr FStringView kPackageConfigurations[] = { "Shipping", "Development", "Debug" };

    // What to package, which goes to the packaging process as a JSON file.
    struct EDITOR_API FPackageBuildOptions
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

        // Embedded under /Extras/ in the PAK.
        TVector<FString> ExtraFiles;
        TVector<FString> ExtraDirectories;

        // Set by the run rather than the request, since its workers must not touch engine state.
        FString ProjectDirectory;

        NODISCARD FJsonValue ToJson() const;

        // Refuses a name or a value it does not know, so whoever wrote the request cannot fall out of step unnoticed.
        static bool Parse(FStringView Text, FPackageBuildOptions& Out, FString& OutError);
    };

    // The steps of a package around its cook. FPackageRun takes them in order, and each reports what went wrong to the log.
    class EDITOR_API FProjectPackager
    {
    public:
        // The executable and data folder name, which a server package suffixes so it never mixes with the game's.
        static FString GetPackageName(FStringView ProjectName, bool bServer);

        // Everything a package holds besides its exe, <OutputDirectory>/<PackageName>_Data, which the runtime finds from the exe's own name.
        static FString GetDataDirectory(FStringView OutputDirectory, FStringView PackageName);

        static FString GetPakPath(FStringView OutputDirectory, FStringView PackageName);

        static FString GetExecutablePath(const FPackageBuildOptions& Options, FStringView PackageName);

        // Safe on a worker, where raising Stop kills whatever is running. Build compiles the C++ through LuminaBuildTool, as the IDE does.
        static bool Build(const FPackageBuildOptions& Options, FStringView ProjectName, FPackageLog& Log, const FThreadStop& Stop);

        // Puts everything the game needs beside its cooked pak.
        static bool Stage(const FPackageBuildOptions& Options, FStringView ProjectName, const TVector<DotNet::FPackagedScriptUnit>& Scripts, FPackageLog& Log, const FThreadStop& Stop);

        static bool CheckStart(const FPackageBuildOptions& Options, FStringView ProjectName, FPackageLog& Log, const FThreadStop& Stop);
    };
}
