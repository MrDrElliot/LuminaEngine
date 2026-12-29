#include "ProjectPackager.h"

#include "Platform/Filesystem/PlatformFilesystem.h"

#include "AssetCooker.h"
#include "ExecutableIconStamp.h"
#include "PackageLog.h"
#include "Containers/Algorithm.h"
#include "Core/Json/Json.h"
#include "Core/Windows/Window.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Module/BuildTool.h"
#include "Paths/Paths.h"
#include "Platform/Process/PlatformProcess.h"
#include "Scripting/DotNet/DotNetHost.h"

#include "Containers/StringFormat.h"

namespace Lumina
{
    namespace
    {
        bool CopyFileTo(FStringView Src, FStringView Dst)
        {
            Filesystem::MakeParentDirectoryTree(Dst);
            return Filesystem::Copy(Src, Dst, true);
        }

        // The cook leaves no record when the project sets no icon or one it already warned about.
        void StampProjectIcon(FStringView ExePath, FStringView IconRecordPath, FPackageLog& Log)
        {
            if (!Filesystem::Exists(IconRecordPath))
            {
                return;
            }

            Windowing::FWindowIcon Icon;
            FString Error;
            if (Windowing::LoadWindowIcon(IconRecordPath, Icon) && ExecutableIconStamp::Stamp(ExePath, Icon, Error))
            {
                Log.Info(Format("Stamped the project icon into {}", VFS::FileName(ExePath)));
                return;
            }
            Log.Warn(Format("{} keeps the Lumina icon, since {}", VFS::FileName(ExePath), Error.IsEmpty() ? FString("the cooked icon is unreadable") : Error));
        }

        // Restaged into the data folder each time, so what an earlier package put there would only linger.
        void RemoveOldPayload(FStringView OutDir, FStringView DataDir, FPackageLog& Log)
        {
            const FFixedString OldDirectories[] = { Paths::Combine(OutDir, "DotNet"), Paths::Combine(OutDir, "External"),
                Paths::Combine(DataDir, "Managed"), Paths::Combine(DataDir, "Runtime") };
            for (const FFixedString& Directory : OldDirectories)
            {
                if (Filesystem::Exists(Directory) && !Filesystem::RemoveTree(Directory))
                {
                    Log.Warn(Format("{} from an earlier package could not be deleted", Directory));
                }
            }
        }

        // Recursively copies a directory tree (overwriting existing files). Returns the file count copied.
        size_t CopyDirectoryRecursive(FStringView Src, FStringView Dst)
        {
            uint32 Count = 0;
            Filesystem::CopyTree(Src, Dst, &Count);
            return Count;
        }

        // Mirrors the data-folder layout DotNetHost::Initialize and DotNet::LoadCookedScripts probe.
        void CopyDotNetPayload(const FPackagePlatformRules& Rules,
                               FStringView EngineInstallDir,
                               FStringView BinariesDir,
                               FStringView DataDir,
                               bool bStageSymbols,
                               const TVector<DotNet::FPackagedScriptUnit>& Units,
                               FPackageLog& Log)
        {
            if (Units.IsEmpty())
            {
                Log.Info("DotNet: left out, since the project has no C# scripts of its own.");
                return;
            }

            // 1. The managed bootstrap alone, since scripts arrive prebuilt and the script compiler and its generators never run in a game.
            const FFixedString ManagedSrc = Paths::Combine(BinariesDir, "DotNet/Managed");
            const FFixedString ManagedDst = Paths::Combine(DataDir, "Managed");
            const FStringView BootstrapFiles[] = { "LuminaSharp.dll", "LuminaSharp.runtimeconfig.json" };
            size_t BootstrapCopied = 0;
            for (const FStringView File : BootstrapFiles)
            {
                BootstrapCopied += CopyFileTo(Paths::Combine(ManagedSrc, File), Paths::Combine(ManagedDst, File)) ? 1 : 0;
            }
            if (bStageSymbols)
            {
                CopyFileTo(Paths::Combine(ManagedSrc, "LuminaSharp.pdb"), Paths::Combine(ManagedDst, "LuminaSharp.pdb"));
            }
            if (BootstrapCopied == std::size(BootstrapFiles))
            {
                Log.Info("DotNet: staged the managed bootstrap.");
            }
            else
            {
                Log.Error(Format("LuminaSharp is missing from {}, so the game's C# would not run", ManagedSrc));
            }

            // 2. The bundled .NET runtime for the target platform, which the host resolves as Runtime/<rid>.
            FFixedString RuntimeSrc = Paths::Combine(EngineInstallDir, "External/DotNet/runtime", Rules.DotNetRuntimeRid);
            if (!Filesystem::Exists(RuntimeSrc))
            {
                // A Linux build in WSL brings its runtime back beside the binaries, since External may be another checkout's.
                RuntimeSrc = Paths::Combine(BinariesDir, "DotNet/runtime", Rules.DotNetRuntimeRid);
            }
            if (Filesystem::Exists(RuntimeSrc))
            {
                Log.Info("DotNet: copying bundled .NET runtime (this can take a moment)...");
                const size_t N = CopyDirectoryRecursive(RuntimeSrc, Paths::Combine(DataDir, "Runtime", Rules.DotNetRuntimeRid));
                Log.Info(Format("DotNet: staged .NET runtime ({} file(s)).", N));
            }
            else
            {
                Log.Error(Format("the .NET runtime is missing from {}, so the game's C# would not run", RuntimeSrc));
            }

            // 3. Prebuilt script assemblies + the manifest the cooked loader reads, beside the bootstrap that loads them.

            const FFixedString& ScriptsDst = ManagedDst;
            FString Manifest = "{\n  \"Units\": [\n";
            size_t Staged = 0;
            for (const DotNet::FPackagedScriptUnit& Unit : Units)
            {
                const FString DllName = Unit.Name + ".dll";
                if (Unit.Assembly.IsEmpty() || !Filesystem::WriteFile(Paths::Combine(ScriptsDst, DllName), TSpan<const uint8>(Unit.Assembly.GetData(), Unit.Assembly.Num())))
                {
                    Log.Error(Format("the script assembly {} could not be written", DllName));
                    continue;
                }

                // Without these a script exception in a dev package reports no file or line.
                if (bStageSymbols && !Unit.Symbols.IsEmpty())
                {
                    Filesystem::WriteFile(Paths::Combine(ScriptsDst, Unit.Name + ".pdb"), TSpan<const uint8>(Unit.Symbols.GetData(), Unit.Symbols.Num()));
                }

                // Flattened beside the unit DLLs so the cooked game resolves them without the NuGet cache.
                TVector<FString> StagedReferences;
                for (const FString& Reference : Unit.References)
                {
                    const FString FileName(VFS::FileName(Reference));
                    if (!CopyFileTo(Reference, Paths::Combine(ScriptsDst, FileName)))
                    {
                        Log.Error(Format("{}, which {} references, could not be copied", Reference, Unit.Name));
                        continue;
                    }
                    StagedReferences.Add(FileName);
                }

                if (Staged > 0)
                {
                    Manifest += ",\n";
                }
                AppendFormat(Manifest, "    {{ \"Name\": \"{}\", \"Dll\": \"{}\", \"Deps\": [",
                    *Unit.Name, *DllName);
                for (int32 i = 0; i < Unit.Deps.Num(); ++i)
                {
                    AppendFormat(Manifest, "{}\"{}\"", (i == 0 ? "" : ", "), *Unit.Deps[i]);
                }
                Manifest += "], \"References\": [";
                for (int32 i = 0; i < StagedReferences.Num(); ++i)
                {
                    AppendFormat(Manifest, "{}\"{}\"", (i == 0 ? "" : ", "), *StagedReferences[i]);
                }
                Manifest += "] }";
                ++Staged;
            }
            Manifest += "\n  ]\n}\n";

            if (Staged > 0)
            {
                const TSpan<const uint8> ManifestBytes(reinterpret_cast<const uint8*>(Manifest.GetData()), Manifest.Len());
                Filesystem::WriteFile(Paths::Combine(ScriptsDst, "scripts.manifest.json"), ManifestBytes);
                Log.Info(Format("DotNet: staged {} prebuilt script assembly(ies) + manifest.", Staged));
            }
        }
    }

    namespace
    {
        bool RunBuildTool(const FString& Arguments, FPackageLog& Log, const FThreadStop& Stop)
        {
            if (Paths::IsInstalledBuild())
            {
                Log.Error("this engine was installed without its source, so it cannot build a game");
                return false;
            }

            Log.Info(Format("LuminaBuild {}", Arguments));
            const int32 ExitCode = FBuildTool::Run(Arguments, [&Log](FStringView Line)
            {
                if (!Line.IsEmpty())
                {
                    Log.Output(Line);
                }
            }, Stop);
            if (ExitCode != 0)
            {
                Log.Error(Format("LuminaBuild {} left with exit code {}", FStringView(Arguments).Left(FStringView(Arguments).Find(' ')), ExitCode));
            }
            return ExitCode == 0;
        }

        // The game's errors and last words, which say more about a failed start than its exit code.
        void ReportFailedStart(FStringView Path, FPackageLog& Log)
        {
            constexpr int32 kLastLines = 25;
            FString Text;
            if (!Filesystem::ReadFile(Text, Path))
            {
                Log.Info(Format("The game wrote no log at {}.", Path));
                return;
            }

            TVector<FStringView> Lines;
            StringUtils::ForEachPart(FStringView(Text).TrimEnd(), '\n', [&Lines](FStringView Line) { Lines.Add(Line.TrimEnd()); return true; });
            for (int32 i = 0; i < Lines.Num(); ++i)
            {
                if (i >= Lines.Num() - kLastLines || FPackageLog::Classify(Lines[i]) == EPackageLineKind::Error)
                {
                    Log.Output(Lines[i]);
                }
            }
        }

        // Which build of the project a package is made from, the same for compiling it and for collecting what that left.
        FString GetTargetArguments(const FPackageBuildOptions& Options, FStringView ProjectName)
        {
            return Format("{} -TargetType={} -Configuration={} -Platform={} -Project={}", FBuildTool::GetTargetName(Options.ProjectDirectory, ProjectName),
                Options.bServer ? "Server" : "Game", Options.BuildConfiguration, FPackagePlatformRules::For(Options.Platform).Name, FBuildTool::Quote(Options.ProjectDirectory));
        }
    }

    bool FProjectPackager::Build(const FPackageBuildOptions& Options, FStringView ProjectName, FPackageLog& Log, const FThreadStop& Stop)
    {
        return RunBuildTool("Build " + GetTargetArguments(Options, ProjectName), Log, Stop);
    }

    bool FProjectPackager::Stage(const FPackageBuildOptions& Options, FStringView ProjectName, const TVector<DotNet::FPackagedScriptUnit>& Scripts, FPackageLog& Log, const FThreadStop& Stop)
    {
        const FPackagePlatformRules Rules = FPackagePlatformRules::For(Options.Platform);
        const FString& OutputDirectory = Options.OutputDirectory;
        const FString PackageName = GetPackageName(ProjectName, Options.bServer);
        const FString DataDirectory = GetDataDirectory(OutputDirectory, PackageName);
        const FString Executable = GetExecutablePath(Options, PackageName);

        // An older package kept its paks, runtime and managed code beside the exe.
        RemoveStalePaks(OutputDirectory, PackageName, {}, Log);
        RemoveOldPayload(OutputDirectory, DataDirectory, Log);

        // The game's target knows which libraries and plugins it needs, and the shared Binaries folder holds every other project's too.
        if (!RunBuildTool(Format("StageGame {} -Executable={} -Data={}", GetTargetArguments(Options, ProjectName), FBuildTool::Quote(Executable), FBuildTool::Quote(DataDirectory)), Log, Stop))
        {
            return false;
        }

        if (Options.Platform == EPackagePlatform::Windows64)
        {
            StampProjectIcon(Executable, GetCookRecordPath(Options.ProjectDirectory, GetPakPath(OutputDirectory, PackageName), ProjectIconRecordSuffix), Log);
        }

        // Lets the cooked game boot CoreCLR and load its scripts without the editor or dev tree.
        const FStringView EngineDirectory = Paths::GetEngineInstallDirectory();
        CopyDotNetPayload(Rules, EngineDirectory, Rules.BinariesDirectory(EngineDirectory), DataDirectory, Options.BuildConfiguration != "Shipping", Scripts, Log);
        return !Log.HasErrors();
    }

    bool FProjectPackager::CheckStart(const FPackageBuildOptions& Options, FStringView ProjectName, FPackageLog& Log, const FThreadStop& Stop)
    {
        const FStringView Platform = FPackagePlatformRules::For(Options.Platform).Name;
        if (Platform != LUMINA_PLATFORM_NAME)
        {
            Log.Info(Format("Skipped the start check, since this computer cannot run a {} game.", Platform));
            return true;
        }

        constexpr uint32 kTimeoutMinutes = 5;
        const FString PackageName = GetPackageName(ProjectName, Options.bServer);
        const FString LogDirectory = GetDataDirectory(Options.OutputDirectory, PackageName) + "/Logs";
        const FString LogPath = LogDirectory + "/StartCheck.log";

        // Its own folder, so the check neither reads nor writes the settings and saves of whoever is packaging.
        const FString UserDirectory = Options.ProjectDirectory + "/Saved/Cook/StartCheck";
        Filesystem::RemoveTree(UserDirectory);
        Filesystem::MakeDirectoryTree(UserDirectory);

        Log.Info("Starting the packaged game to check that it loads its startup map...");
        const FString Arguments = Format("-packagecheck -unattended -logfile=StartCheck.log -userdir=\"{}\"", UserDirectory);
        const int32 ExitCode = Platform::RunProcessAndWaitCapture(UTF8_TO_TCHAR(*GetExecutablePath(Options, PackageName)), UTF8_TO_TCHAR(*Arguments),
            UTF8_TO_TCHAR(*Options.OutputDirectory), [](FStringView) {}, kTimeoutMinutes * 60 * 1000, &Stop);

        if (ExitCode == 0)
        {
            Log.Info("The packaged game started and loaded its startup map.");
        }
        else
        {
            ReportFailedStart(LogPath, Log);
            Log.Error(ExitCode == Platform::ProcessTimedOutExitCode
                ? Format("the packaged game had not loaded its startup map after {} minutes", kTimeoutMinutes)
                : Format("the packaged game did not load its startup map and left with exit code {}", ExitCode));
        }

        Filesystem::RemoveTree(UserDirectory);
        Filesystem::RemoveFile(LogPath);
        if (Filesystem::IsDirectoryEmpty(LogDirectory))
        {
            Filesystem::DeleteDirectory(LogDirectory);
        }
        return ExitCode == 0;
    }

    FPackagePlatformRules FPackagePlatformRules::For(EPackagePlatform Platform)
    {
        if (Platform == EPackagePlatform::Linux64)
        {
            return { "Linux64", "", "linux-x64" };
        }
        return { "Windows64", ".exe", "win-x64" };
    }

    FFixedString FPackagePlatformRules::BinariesDirectory(FStringView Root) const
    {
        return Paths::Combine(Root, "Binaries", Name);
    }

    FString FPackagePlatformRules::ExecutableFileName(FStringView Stem) const
    {
        FString FileName(Stem.GetData(), Stem.Len());
        FileName.Append(ExecutableExtension.GetData(), ExecutableExtension.Len());
        return FileName;
    }

    TOptional<EPackagePlatform> FPackagePlatformRules::Find(FStringView Name)
    {
        for (const EPackagePlatform Platform : kPackagePlatforms)
        {
            if (Name == For(Platform).Name)
            {
                return Platform;
            }
        }
        return {};
    }

    FJsonValue FPackageBuildOptions::ToJson() const
    {
        const auto ToArray = [](const TVector<FString>& Paths)
        {
            FJsonValue Array = FJsonValue::MakeArray(Paths.Num());
            for (const FString& Path : Paths)
            {
                Array.Add(Path);
            }
            return Array;
        };
        return FJsonValue::MakeObject(
        {
            { "OutputDirectory",  OutputDirectory },
            { "Configuration",    BuildConfiguration },
            { "Platform",         FPackagePlatformRules::For(Platform).Name },
            { "BuildExecutable",  bBuildExecutable },
            { "Server",           bServer },
            { "LooseFiles",       bExtractScriptsAsLooseFiles },
            { "CheckStart",       bCheckStart },
            { "ExtraFiles",       ToArray(ExtraFiles) },
            { "ExtraDirectories", ToArray(ExtraDirectories) },
        });
    }

    bool FPackageBuildOptions::Parse(FStringView Text, FPackageBuildOptions& Out, FString& OutError)
    {
        FJsonValue Json;
        FJsonParseError ParseError;
        if (!FJsonValue::Parse(Text, Json, &ParseError) || !Json.IsObject())
        {
            OutError = Format("it is no JSON object {}", ParseError.Message);
            return false;
        }

        const auto ReadPaths = [](const FJsonValue& Value, TVector<FString>& OutPaths)
        {
            return Value.IsArray() && Algo::AllOf(Value.AsArray(), [&OutPaths](const FJsonValue& Path) { return Path.TryGet(OutPaths.AddDefaultedGetRef()); });
        };
        const auto ReadPlatform = [&Out](const FJsonValue& Value)
        {
            const TOptional<EPackagePlatform> Found = FPackagePlatformRules::Find(Value.AsString());
            Out.Platform = Found.Get(Out.Platform);
            return Found.IsSet();
        };

        for (const auto& [Key, Value] : Json.Members())
        {
            const FStringView Name = Key;
            const bool bRead = Name == "OutputDirectory" ? Value.TryGet(Out.OutputDirectory)
                : Name == "Configuration"    ? Value.TryGet(Out.BuildConfiguration) && Algo::Contains(kPackageConfigurations, FStringView(Out.BuildConfiguration))
                : Name == "Platform"         ? ReadPlatform(Value)
                : Name == "BuildExecutable"  ? Value.TryGet(Out.bBuildExecutable)
                : Name == "Server"           ? Value.TryGet(Out.bServer)
                : Name == "LooseFiles"       ? Value.TryGet(Out.bExtractScriptsAsLooseFiles)
                : Name == "CheckStart"       ? Value.TryGet(Out.bCheckStart)
                : Name == "ExtraFiles"       ? ReadPaths(Value, Out.ExtraFiles)
                : Name == "ExtraDirectories" ? ReadPaths(Value, Out.ExtraDirectories)
                : false;
            if (!bRead)
            {
                OutError = Format("{} is not an option, or cannot be {}", Name, Value.ToString());
                return false;
            }
        }
        return true;
    }

    FString FProjectPackager::GetPackageName(FStringView ProjectName, bool bServer)
    {
        FString Name(ProjectName.GetData(), ProjectName.Len());
        if (bServer)
        {
            Name += "Server";
        }
        return Name;
    }

    FString FProjectPackager::GetDataDirectory(FStringView OutputDirectory, FStringView PackageName)
    {
        return Format("{}/{}_Data", OutputDirectory, PackageName);
    }

    FString FProjectPackager::GetPakPath(FStringView OutputDirectory, FStringView PackageName)
    {
        return Format("{}/{}.pak", GetDataDirectory(OutputDirectory, PackageName), PackageName);
    }

    FString FProjectPackager::GetExecutablePath(const FPackageBuildOptions& Options, FStringView PackageName)
    {
        return FString(*Paths::Combine(Options.OutputDirectory, FPackagePlatformRules::For(Options.Platform).ExecutableFileName(PackageName)));
    }
}
