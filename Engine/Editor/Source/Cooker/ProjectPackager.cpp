#include "ProjectPackager.h"

#include "Platform/Filesystem/PlatformFilesystem.h"

#include "AssetCooker.h"
#include "ExecutableIconStamp.h"
#include "PackageLog.h"
#include "Core/Plugin/Plugin.h"
#include "Core/Plugin/PluginManager.h"
#include "Core/Windows/Window.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Platform/Process/PlatformProcess.h"
#include "Scripting/DotNet/DotNetHost.h"

#include "Containers/StringFormat.h"
#include "Containers/HashTable.h"

namespace Lumina
{
    namespace
    {
        FString FileNameOf(FStringView Path)
        {
            const int32 Slash = Path.FindLastOf("/\\");
            const size_t Start = Slash == Constants::kIndexNone ? 0 : Slash + 1;
            return FString(Path.GetData() + Start, IntCastChecked<int32>(Path.Len() - Start));
        }

        bool CopyFileTo(FStringView Src, FStringView Dst)
        {
            Filesystem::MakeParentDirectoryTree(Dst);
            return Filesystem::Copy(Src, Dst, true);
        }

        FStringView WithoutLibraryPrefix(const FPackagePlatformRules& Rules, FStringView FileName)
        {
            const bool bPrefixed = !Rules.LibraryPrefix.IsEmpty() && FileName.StartsWith(Rules.LibraryPrefix);
            return bPrefixed ? FileName.Mid(IntCastChecked<int32>(Rules.LibraryPrefix.Len())) : FileName;
        }

        // The tail every binary of this package ends in, "Development" for a game and "Server-Development" for a server.
        FString BinaryTail(const FString& Config, bool bServer)
        {
            return bServer ? FString("Server-") + Config : Config;
        }

        // A suffixed binary that does not end in this package's tail belongs to another configuration or target.
        bool HasOtherConfigSuffix(FStringView Stem, FStringView MyTail)
        {
            FString Mine = "-";
            Mine.Append(MyTail.GetData(), MyTail.Len());
            if (Stem.EndsWith(FStringView(*Mine, Mine.Len())))
            {
                return false;
            }

            for (const char* Cfg : { "-Debug", "-Development", "-Shipping" })
            {
                if (Stem.EndsWith(Cfg))
                {
                    return true;
                }
            }
            return false;
        }

        // A game binary ends in exactly "-<Config>", while every other target type names itself first.
        bool HasForeignTargetElement(FStringView Stem, FStringView MyConfig)
        {
            FString ConfigTail = "-";
            ConfigTail.Append(MyConfig.GetData(), MyConfig.Len());

            if (!Stem.EndsWith(FStringView(*ConfigTail, ConfigTail.Len())))
            {
                return false;
            }

            const FStringView Base = Stem.Mid(0, Stem.Len() - ConfigTail.Len());

            for (const char* Type : { "Editor", "Program", "Server" })
            {
                FString TypeTail = "-";
                TypeTail.Append(Type);

                if (Base.EndsWith(FStringView(*TypeTail, TypeTail.Len())))
                {
                    return true;
                }
            }

            return false;
        }

        // True if SourceDir has a "<Stem>-<Config>" library sibling; identifies stale pre-targetsuffix dupes.
        bool HasSuffixedSibling(const FPackagePlatformRules& Rules, FStringView SourceDir, FStringView Stem)
        {
            for (const char* Cfg : { "Debug", "Development", "Shipping" })
            {
                FString Suffixed(Stem.GetData(), Stem.Len());
                Suffixed.AppendChar('-');
                Suffixed.Append(Cfg);

                if (Filesystem::Exists(Paths::Combine(SourceDir, Rules.LibraryFileName(Suffixed))))
                {
                    return true;
                }
            }
            return false;
        }

        constexpr const char* BuildRulesSuffix = ".Build.cs";

        // Every module the engine can build, so a game module another project left in the shared Binaries is never shipped.
        THashSet<FString> CollectEngineModuleNames(FStringView EngineDir)
        {
            THashSet<FString> Names;
            for (const char* Root : { "Engine/Source", "Engine/Plugins", "Engine/Editor" })
            {
                Filesystem::IterateDirectoryRecursive(Paths::Combine(EngineDir, Root), [&Names](const Filesystem::FDirectoryEntry& Entry)
                {
                    const FStringView FileName = Entry.Name;
                    if (!Entry.IsDirectory() && FileName.EndsWith(BuildRulesSuffix))
                    {
                        Names.Emplace(FileName.GetData(), IntCastChecked<int32>(FileName.Len() - strlen(BuildRulesSuffix)));
                    }
                });
            }
            return Names;
        }

        // The module a "<Module>-<Config>" or "<Module>-Server-<Config>" binary belongs to, or empty for one without the suffix.
        FStringView ModuleOfSuffixedBinary(FStringView Stem)
        {
            for (const char* Cfg : { "-Debug", "-Development", "-Shipping" })
            {
                if (Stem.EndsWith(Cfg))
                {
                    FStringView Module = Stem.Mid(0, IntCastChecked<int32>(Stem.Len() - strlen(Cfg)));
                    if (Module.EndsWith("-Server"))
                    {
                        Module = Module.Mid(0, IntCastChecked<int32>(Module.Len() - strlen("-Server")));
                    }
                    return Module;
                }
            }
            return {};
        }

        // Removes binaries an earlier package wrote, plus what only the editor and the Reflector load.
        bool IsUnusedByGameDll(const FPackagePlatformRules& Rules, FStringView FileName, FStringView ConfigSuffix)
        {
            const FStringView Unprefixed = WithoutLibraryPrefix(Rules, FileName);
            if (Rules.IsLibrary(FileName) && (VFS::RemoveExtension(FileName) == FStringView("libclang")
                || VFS::RemoveExtension(Unprefixed) == FStringView("ReflectorTestGenerator") || VFS::RemoveExtension(Unprefixed) == FStringView("nvperf_grfx_host")))
            {
                return true;
            }
            if (Unprefixed.StartsWith("BugSplat"))
            {
                return true;
            }
            return ConfigSuffix.EndsWith("Shipping") && Unprefixed.StartsWith("GFSDK_Aftermath");
        }

        void RemoveStaleBinaries(const FPackagePlatformRules& Rules, FStringView DestDir, const THashSet<FString>& WrittenStems, FStringView ConfigSuffix,
                                 FPackageLog& Log)
        {
            TVector<FString> Stale;
            Filesystem::IterateDirectory(DestDir, [&](const Filesystem::FDirectoryEntry& Entry)
            {
                if (Entry.IsDirectory() || (!Rules.IsLibrary(Entry.Name) && Entry.GetExtension() != FStringView(".pdb")))
                {
                    return;
                }
                const FStringView Stem = VFS::RemoveExtension(Entry.Name);
                const bool bUnwritten = !WrittenStems.Contains(FString(Stem.GetData(), Stem.Len()));
                if (bUnwritten && (!ModuleOfSuffixedBinary(Rules.ModuleStem(Entry.Name)).IsEmpty() || IsUnusedByGameDll(Rules, Entry.Name, ConfigSuffix)))
                {
                    Stale.Emplace(Entry.FullPath.GetData(), Entry.FullPath.Len());
                }
            });

            for (const FString& Path : Stale)
            {
                if (Filesystem::RemoveFile(FStringView(*Path, Path.Len())))
                {
                    Log.Info(Format("  - removed stale {}", FileNameOf(Path)));
                }
            }
        }

        // In a monolithic build the engine, plugin and game modules are inside the executable, and the exe to ship is the project's.
        struct FMonolithicCopy
        {
            bool                     bEnabled = false;
            bool                     bCopyExecutable = true;
            const THashSet<FString>* LinkedModules = nullptr;

            // Where third-party DLLs go, since the monolithic exe imports none of them at startup.
            FString                  PluginsDirectory;
        };

        size_t CopyRuntimePayload(const FPackagePlatformRules& Rules,
                                  FStringView SourceDir,
                                  FStringView DestDir,
                                  const FString& ConfigSuffix,
                                  FStringView ProjectName,
                                  FStringView ExecutableName,
                                  const THashSet<FString>* AllowedModules,
                                  THashSet<FString>& WrittenStems,
                                  FPackageLog& Log,
                                  const FMonolithicCopy& Monolithic = {})
        {
            size_t Copied = 0;
            size_t Skipped = 0;

            const FString MyExeName = Rules.ExecutableFileName(*(FString("Lumina-") + ConfigSuffix));

            Filesystem::IterateDirectory(SourceDir, [&](const Filesystem::FDirectoryEntry& Entry)
            {
                if (Entry.IsDirectory())
                {
                    return;
                }

                const FStringView FileName = Entry.Name;
                const FStringView Stem     = Rules.ModuleStem(FileName);

                const bool bExe = Rules.IsExecutable(FileName);
                const bool bDll = Rules.IsLibrary(FileName);

                // Skip tools / wrong-config exes.
                if (bExe && (FileName != FStringView(*MyExeName, MyExeName.Len()) || !Monolithic.bCopyExecutable))
                {
                    return;
                }

                // A stale module DLL here would load beside the executable's own copy of the same code.
                if (bDll && Monolithic.bEnabled)
                {
                    const FStringView Linked = ModuleOfSuffixedBinary(Stem);
                    if (!Linked.IsEmpty() && (Linked == ProjectName
                        || (Monolithic.LinkedModules != nullptr && Monolithic.LinkedModules->Contains(FString(Linked.GetData(), Linked.Len())))))
                    {
                        ++Skipped;
                        return;
                    }
                }

                if (!bDll && !bExe)
                {
                    return;
                }

                if (Rules.IsSkippedBinary(FileName, FStringView(*ConfigSuffix, ConfigSuffix.Len())))
                {
                    ++Skipped;
                    return;
                }

                // Stale unsuffixed dupe of a now-suffixed DLL (pre-targetsuffix builds).
                if (bDll
                    && Stem.Find("-Debug") == Constants::kIndexNone
                    && Stem.Find("-Development") == Constants::kIndexNone
                    && Stem.Find("-Shipping") == Constants::kIndexNone
                    && HasSuffixedSibling(Rules, SourceDir, Stem))
                {
                    ++Skipped;
                    return;
                }

                // Another project's game module, built into the shared engine Binaries and never loaded by this game.
                const FStringView Module = ModuleOfSuffixedBinary(Stem);
                if (AllowedModules != nullptr && bDll && !Module.IsEmpty() && Module != ProjectName
                    && !AllowedModules->Contains(FString(Module.GetData(), Module.Len())))
                {
                    ++Skipped;
                    Log.Info(Format("  (skipped {}, not an engine module)", FileName));
                    return;
                }

                // Renamed to the package name, which is also how the executable finds its <Name>_Data folder.
                FString DstName(FileName.GetData(), FileName.Len());
                if (bExe && !ExecutableName.IsEmpty())
                {
                    DstName = Rules.ExecutableFileName(ExecutableName);
                }

                // Only a monolithic exe is free of startup imports, so only there do third-party DLLs leave the exe's folder.
                const bool bToPlugins = bDll && Monolithic.bEnabled && !Monolithic.PluginsDirectory.IsEmpty() && ModuleOfSuffixedBinary(Stem).IsEmpty()
                    && !Rules.IsCompilerRuntime(FileName);
                const FString DstDir = bToPlugins ? Monolithic.PluginsDirectory : FString(DestDir.GetData(), DestDir.Len());

                if (CopyFileTo(Entry.FullPath, Paths::Combine(DstDir, DstName)))
                {
                    ++Copied;
                    const FStringView DstStem = VFS::RemoveExtension(FStringView(*DstName, DstName.Len()));
                    WrittenStems.Emplace(DstStem.GetData(), DstStem.Len());
                    Log.Info(Format("  + {} -> {}{}",
                        FileName, bToPlugins ? "Plugins/" : "", DstName));
                }
                else
                {
                    Log.Error(Format("failed to copy {}, so the package is missing it", FileName));
                }
            });

            if (Skipped > 0)
            {
                Log.Info(Format("  (skipped {} wrong-config / editor-only / stale files)", Skipped));
            }
            return Copied;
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
                Log.Info(Format("Stamped the project icon into {}", FileNameOf(ExePath)));
                return;
            }
            Log.Warn(Format("{} keeps the Lumina icon, since {}", FileNameOf(ExePath), Error.IsEmpty() ? FString("the cooked icon is unreadable") : Error));
        }

        // The runtime, managed code and third-party DLLs are restaged into the data folder, so earlier copies would only shadow them.
        void RemoveOldPayload(const FPackagePlatformRules& Rules, FStringView OutDir, FStringView DataDir, FPackageLog& Log)
        {
            const FStringView OldDirectories[] = { "DotNet", "External" };
            for (const FStringView Directory : OldDirectories)
            {
                const FFixedString Path = Paths::Combine(OutDir, Directory);
                if (Filesystem::Exists(Path) && Filesystem::RemoveTree(Path))
                {
                    Log.Info(Format("  - removed {}/ from the old layout", FString(Directory.GetData(), Directory.Len())));
                }
            }

            const FStringView StagedDirectories[] = { "Managed", "Runtime", "Plugins", "Engine/Plugins", "Game" };
            for (const FStringView Directory : StagedDirectories)
            {
                const FFixedString Path = Paths::Combine(DataDir, Directory);
                if (Filesystem::Exists(Path))
                {
                    Filesystem::RemoveTree(Path);
                }
            }

            TVector<FString> ThirdParty;
            Filesystem::IterateDirectory(OutDir, [&ThirdParty, &Rules](const Filesystem::FDirectoryEntry& Entry)
            {
                if (!Entry.IsDirectory() && Rules.IsLibrary(Entry.Name) && ModuleOfSuffixedBinary(Rules.ModuleStem(Entry.Name)).IsEmpty())
                {
                    ThirdParty.Emplace(Entry.FullPath.GetData(), Entry.FullPath.Len());
                }
            });
            for (const FString& Path : ThirdParty)
            {
                Filesystem::RemoveFile(FStringView(*Path, Path.Len()));
            }
        }

        // Descriptors go where the packaged game looks for engine plugins, and module binaries beside them unless the exe links them in.
        void StagePlugins(const FPackagePlatformRules& Rules, const TVector<FPackagedPlugin>& Plugins, FStringView DataDir, const FString& BinaryTail,
                          bool bMonolithic, FPackageLog& Log)
        {
            for (const FPackagedPlugin& Plugin : Plugins)
            {
                const FFixedString StagedDir = Paths::Combine(DataDir, "Engine/Plugins", Plugin.Name);
                if (!CopyFileTo(Plugin.DescriptorPath, Paths::Combine(StagedDir, Plugin.Name + ".lplugin")))
                {
                    Log.Error(Format("failed to copy the descriptor of plugin {}, so the game would run without it", Plugin.Name));
                    continue;
                }
                Log.Info(Format("  + plugin {}", Plugin.Name));

                for (const FString& Module : Plugin.Modules)
                {
                    if (bMonolithic)
                    {
                        break;
                    }

                    const FString FileName = Rules.LibraryFileName(Module + "-" + BinaryTail);
                    const FFixedString Source = Paths::Combine(Rules.BinariesDirectory(Plugin.Directory), FileName);
                    if (Filesystem::Exists(Source) && CopyFileTo(Source, Paths::Combine(Rules.BinariesDirectory(StagedDir), FileName)))
                    {
                        Log.Info(Format("  + {} -> Engine/Plugins/{}", FileName, Plugin.Name));
                    }
                    else
                    {
                        Log.Error(Format("plugin {} has no {}, so the game would run without that module", Plugin.Name, FileName));
                    }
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
                    const FString FileName = FileNameOf(Reference);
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
            const FString Script = Paths::GetBuildToolScript();
            if (Script.IsEmpty())
            {
                Log.Error("this engine was installed without its build tool, so it cannot build a game");
                return false;
            }

            Log.Info(Format("LuminaBuild {}", Arguments));
            const int32 ExitCode = Platform::RunProcessAndWaitCapture(UTF8_TO_TCHAR(*Script), UTF8_TO_TCHAR(*Arguments), UTF8_TO_TCHAR(*Paths::GetEngineInstallDirectory()),
                [&Log](FStringView Line)
                {
                    if (!Line.IsEmpty())
                    {
                        Log.Output(Line);
                    }
                }, 0, &Stop);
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
            for (FStringView Rest = Text; !Rest.IsEmpty();)
            {
                const int32 End = Rest.Find('\n');
                Lines.Add(End == Constants::kIndexNone ? Rest : Rest.Left(End));
                Rest = End == Constants::kIndexNone ? FStringView() : Rest.Mid(End + 1);
            }
            for (int32 i = 0; i < Lines.Num(); ++i)
            {
                if (i >= Lines.Num() - kLastLines || FPackageLog::Classify(Lines[i]) == EPackageLineKind::Error)
                {
                    Log.Output(Lines[i].EndsWith("\r") ? Lines[i].LeftChop(1) : Lines[i]);
                }
            }
        }
    }

    bool FProjectPackager::Build(const FPackageBuildOptions& Options, FStringView ProjectName, FPackageLog& Log, const FThreadStop& Stop)
    {
        // A project without C++ of its own has no target, so it runs on the engine's, built into the project's folder either way.
        const bool bHasTarget = Paths::Exists(Paths::Combine(Options.ProjectDirectory, "Source", Format("{}.Target.cs", ProjectName)));
        return RunBuildTool(Format("Build {} -TargetType={} -Configuration={} -Platform={} -Project=\"{}\"", bHasTarget ? ProjectName : "Lumina", Options.bServer ? "Server" : "Game",
            Options.BuildConfiguration, FPackagePlatformRules::For(Options.Platform).Name, Options.ProjectDirectory), Log, Stop);
    }

    bool FProjectPackager::Stage(const FPackageBuildOptions& Options, FStringView ProjectName, FPackageLog& Log, const FThreadStop& Stop)
    {
        const FString& Config = Options.BuildConfiguration;
        const FString& ProjectDir = Options.ProjectDirectory;
        const FString Tail = BinaryTail(Config, Options.bServer);
        const FString PackageName = GetPackageName(ProjectName, Options.bServer);
        const FPackagePlatformRules Rules = FPackagePlatformRules::For(Options.Platform);

        const FFixedString BinariesDir = Rules.BinariesDirectory(Paths::GetEngineInstallDirectory());
        const FString& DestDir    = Options.OutputDirectory;

        Log.Info(Format("Copying {} binaries from {}",
            Config, BinariesDir));

        const THashSet<FString> EngineModules = CollectEngineModuleNames(Paths::GetEngineInstallDirectory());
        const FFixedString ProjectBinaries = Rules.BinariesDirectory(ProjectDir);

        // Shipping links the game into the engine application, which the build leaves in the project's Binaries.
        FMonolithicCopy Monolithic;
        Monolithic.bEnabled = Config == "Shipping";
        Monolithic.LinkedModules = &EngineModules;

        FMonolithicCopy EngineCopy = Monolithic;
        EngineCopy.bCopyExecutable = !Monolithic.bEnabled;

        const FString DataDir = GetDataDirectory(DestDir, PackageName);
        if (Rules.bThirdPartyToDataPlugins)
        {
            Monolithic.PluginsDirectory = FString(*Paths::Combine(DataDir, "Plugins"));
            EngineCopy.PluginsDirectory = Monolithic.PluginsDirectory;
        }

        // Staged fresh each build, and an older package kept its paks, DLLs, runtime and managed code beside the exe.
        RemoveStalePaks(DestDir, PackageName, {}, Log);
        RemoveOldPayload(Rules, DestDir, DataDir, Log);

        THashSet<FString> WrittenStems;
        const FStringView ExecutableName(*PackageName, PackageName.Len());
        size_t Copied = CopyRuntimePayload(Rules, BinariesDir, DestDir, Tail, ProjectName, ExecutableName, &EngineModules, WrittenStems, Log, EngineCopy);

        // Project modules link into the project tree, while engine binaries stay shared where they are.
        if (Filesystem::Exists(ProjectBinaries))
        {
            Log.Info(Format("Copying project binaries from {}",
                ProjectBinaries));

            Copied += CopyRuntimePayload(Rules, ProjectBinaries, DestDir, Tail, ProjectName, ExecutableName, nullptr, WrittenStems, Log, Monolithic);
        }

        if (Copied == 0)
        {
            Log.Error("the build left no binaries to copy");
            return false;
        }
        Log.Info(Format("Copied {} runtime files.", Copied));
        RemoveStaleBinaries(Rules, DestDir, WrittenStems, FStringView(*Tail, Tail.Len()), Log);
        StagePlugins(Rules, Options.Plugins, DataDir, Tail, Monolithic.bEnabled, Log);

        const FString Executable = GetExecutablePath(Options, PackageName);
        if (!Filesystem::Exists(Executable))
        {
            Log.Error(Format("the build left no executable to copy to {}", Executable));
        }
        if (Options.Platform == EPackagePlatform::Windows64)
        {
            StampProjectIcon(Executable, GetCookRecordPath(ProjectDir, GetPakPath(DestDir, PackageName), ProjectIconRecordSuffix), Log);

            // Windows does not come with it, and the game cannot start on a computer without it.
            RunBuildTool(Format("StageRuntime -Output=\"{}\"", DestDir), Log, Stop);
        }

        // Lets the cooked game boot CoreCLR and load its scripts without the editor or dev tree.
        CopyDotNetPayload(Rules, Paths::GetEngineInstallDirectory(), BinariesDir, DataDir, Config != "Shipping", Options.ScriptUnits, Log);
        return !Log.HasErrors();
    }

    bool FProjectPackager::CheckStart(const FPackageBuildOptions& Options, FStringView ProjectName, FPackageLog& Log, const FThreadStop& Stop)
    {
        #if defined(LE_PLATFORM_WINDOWS)
        constexpr EPackagePlatform Host = EPackagePlatform::Windows64;
        #else
        constexpr EPackagePlatform Host = EPackagePlatform::Linux64;
        #endif
        if (Options.Platform != Host)
        {
            Log.Info(Format("Skipped the start check, since this computer cannot run a {} game.", FPackagePlatformRules::For(Options.Platform).Name));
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
            return { "Linux64", "Linux", "", "lib", ".so", "linux-x64", false };
        }
        return { "Windows64", "Windows", ".exe", "", ".dll", "win-x64", true };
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

    FString FPackagePlatformRules::LibraryFileName(FStringView Stem) const
    {
        FString FileName(LibraryPrefix.GetData(), LibraryPrefix.Len());
        FileName.Append(Stem.GetData(), Stem.Len());
        FileName.Append(LibraryExtension.GetData(), LibraryExtension.Len());
        return FileName;
    }

    bool FPackagePlatformRules::IsExecutable(FStringView FileName) const
    {
        return EqualsIgnoreCase(VFS::Extension(FileName), ExecutableExtension);
    }

    bool FPackagePlatformRules::IsLibrary(FStringView FileName) const
    {
        if (EqualsIgnoreCase(VFS::Extension(FileName), LibraryExtension))
        {
            return true;
        }

        // A versioned soname such as libslang-rt.so.0.2026.3.1 keeps its version after the extension.
        FString Versioned(LibraryExtension.GetData(), LibraryExtension.Len());
        Versioned.AppendChar('.');
        return FileName.Find(*Versioned) != Constants::kIndexNone;
    }

    FStringView FPackagePlatformRules::ModuleStem(FStringView FileName) const
    {
        return VFS::RemoveExtension(WithoutLibraryPrefix(*this, FileName));
    }

    bool FPackagePlatformRules::IsCompilerRuntime(FStringView FileName) const
    {
        return IsLibrary(FileName) && Algo::AnyOf(std::initializer_list<FStringView>{ "msvcp140", "vcruntime140", "concrt140" }, [FileName](FStringView Name) { return EqualsIgnoreCase(FileName.Left(Name.Len()), Name); });
    }

    bool FPackagePlatformRules::IsSkippedBinary(FStringView FileName, FStringView BinaryTail) const
    {
        const FStringView Stem = ModuleStem(FileName);

        // An editor or program build of the same module exports a different surface, and no game build names a module Editor.
        return HasOtherConfigSuffix(Stem, BinaryTail) || HasForeignTargetElement(Stem, BinaryTail) || Stem.StartsWith("Editor-")
            || IsUnusedByGameDll(*this, FileName, BinaryTail);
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

    bool FProjectPackager::GatherMainThreadInputs(FPackageBuildOptions& Options, FPackageLog& Log)
    {
        if (!DotNet::GatherScriptUnitsForPackaging(Options.ScriptUnits))
        {
            Log.Error("the project's C# scripts do not compile, so fix the errors in the editor's log first");
            return false;
        }

        const FStringView SystemName = FPackagePlatformRules::For(Options.Platform).SystemName;
        const auto Supports = [SystemName](const TVector<FString>& Platforms)
        {
            return Platforms.IsEmpty() || Algo::AnyOf(Platforms, [SystemName](const FString& Platform) { return FStringView(Platform) == SystemName; });
        };

        Options.Plugins.Reset();
        for (const FPlugin* Plugin : FPluginManager::Get().GetAllPlugins())
        {
            const FPluginDescriptor& Descriptor = Plugin->GetDescriptor();
            if (!Plugin->IsEnabled() || Descriptor.bEditorOnly || !Supports(Descriptor.SupportedPlatforms))
            {
                continue;
            }

            const auto ToString = [](FStringView Text) { return FString(Text.GetData(), Text.Len()); };
            FPackagedPlugin& Packaged = Options.Plugins.AddDefaultedGetRef();
            Packaged.Name           = ToString(Plugin->GetName());
            Packaged.Directory      = ToString(Plugin->GetDirectory());
            Packaged.DescriptorPath = ToString(Plugin->GetDescriptorPath());
            for (const FPluginModuleDescriptor& Module : Descriptor.Modules)
            {
                const bool bGameModule = Module.Type == EPluginModuleType::Runtime || Module.Type == EPluginModuleType::Developer;
                if (bGameModule && Supports(Module.SupportedPlatforms))
                {
                    Packaged.Modules.Add(Module.Name);
                }
            }
        }
        return true;
    }
}
