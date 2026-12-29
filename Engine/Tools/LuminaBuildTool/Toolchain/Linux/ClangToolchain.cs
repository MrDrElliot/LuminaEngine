using LuminaBuildTool.Configuration;
using LuminaBuildTool.Core;
using LuminaBuildTool.Graph;

namespace LuminaBuildTool.Toolchain.Linux;

public sealed class ClangToolchain : CppToolchain
{
    private readonly UnixToolchainInstallation Installation;

    public ClangToolchain(UnixToolchainInstallation Installation)
    {
        this.Installation = Installation;
    }

    public override string Name => Installation.Name;

    public override string Description => Installation.ToString();

    public override string VersionKey => $"{Installation.Name}-{Installation.Version}-{Installation.LinkerName ?? "default"}";

    public override string ProjectToolsetName => "Linux";

    private bool bSupportsPrecompiledHeaders => Installation.Family == CompilerFamily.Clang;


    protected override string ObjectExtension => ".o";

    protected override BuildAction CreateSourceAction(BuildTarget Target, BuildModule Module, FileItem Source, bool bIsC, string? PchFile)
    {
        return CreateCompileAction(Target, Module, Source, bIsC, PchFile);
    }

    // The header itself, since these compilers precompile it directly rather than through a source file.
    protected override FileItem? FindPrecompiledHeaderSource(BuildModule Module)
    {
        if (Module.Rules.PrecompiledHeader is null || Module.Rules.bCompileAsC || !bSupportsPrecompiledHeaders)
        {
            return null;
        }

        string Header = Module.Rules.PrecompiledHeader.Header;
        FileItem InModule = FileItem.Get(Module.Rules.ModulePath(Header));

        return InModule.Exists
            ? InModule
            : ResolveHeaderOnIncludePaths(Module, Header)
                ?? throw new BuildException($"Module '{Module.Name}' declares precompiled header '{Header}', which was not found on its include paths.");
    }

    private static FileItem? ResolveHeaderOnIncludePaths(BuildModule Module, string Header)
    {
        foreach (string IncludePath in Module.AllIncludePaths)
        {
            FileItem Candidate = FileItem.Get(Path.Combine(IncludePath, Header));

            if (Candidate.Exists)
            {
                return Candidate;
            }
        }

        return null;
    }

    protected override BuildAction CreatePrecompiledHeaderAction(
        BuildTarget Target,
        BuildModule Module,
        FileItem Header,
        string PchFile)
    {
        string DependencyFile = PchFile + ".d";
        string ResponseFile = PchFile + ".rsp";

        List<string> Arguments = new()
        {
            "-x",
            "c++-header",
            "-c",
            "-o",
            PathUtils.QuoteUnix(PchFile),
            "-MD",
            "-MF",
            PathUtils.QuoteUnix(DependencyFile),
        };

        AddLanguageFlags(Target, Module, Arguments, bIsC: false);
        AddConfigurationFlags(Target, Arguments);
        AddEnvironmentFlags(Target, Module, Arguments);
        AddWarningFlags(Target, Module, Arguments);

        Arguments.AddRange(Target.Rules.GlobalCompilerOptions);
        Arguments.AddRange(Module.Rules.PrivateCompilerOptions);
        Arguments.Add(PathUtils.QuoteUnix(Header.Location));

        BuildAction Action = new(ActionType.Compile, Module.Name)
        {
            StatusText = Header.Name,
            EchoedInputName = Header.Name,
            ToolPath = Installation.CompilerPath,

            Arguments = "@" + PathUtils.Quote(ResponseFile),
            WorkingDirectory = Module.IntermediateDirectory,
            ResponseFilePath = ResponseFile,
            ResponseFileContents = string.Join(Environment.NewLine, Arguments),
            DependencyListFile = DependencyFile,
            DependencyListFormat = DependencyListFormat.Makefile,
            ToolchainIdentity = VersionKey,
        };

        Action.PrerequisiteItems.Add(Header);
        AddProfilePrerequisite(Target, Action);
        Action.ProducedItems.Add(FileItem.Get(PchFile));

        return Action;
    }

    public override BuildAction CreateSyntaxCheckAction(BuildTarget Target, BuildModule Module, FileItem Source)
    {
        BuildAction Action = CreateCompileAction(Target, Module, Source, bIsC: false, null, bUsePch: false);
        Action.ResponseFileContents += Environment.NewLine + "-fsyntax-only";
        return Action;
    }

    private BuildAction CreateCompileAction(
        BuildTarget Target,
        BuildModule Module,
        FileItem Source,
        bool bIsC,
        string? PchFile,
        bool bUsePch = true)
    {
        string ObjectFile = GetObjectFilePath(Module, Source);
        string DependencyFile = ObjectFile + ".d";
        string ResponseFile = ObjectFile + ".rsp";

        List<string> Arguments = new()
        {
            "-c",
            "-o",
            PathUtils.QuoteUnix(ObjectFile),

            "-MD",
            "-MF",
            PathUtils.QuoteUnix(DependencyFile),
        };

        AddLanguageFlags(Target, Module, Arguments, bIsC);
        AddConfigurationFlags(Target, Arguments);
        AddEnvironmentFlags(Target, Module, Arguments);

        if (PchFile is not null)
        {
            Arguments.Add("-include-pch");
            Arguments.Add(PathUtils.QuoteUnix(PchFile));
        }
        else if (bUsePch && !bIsC && Module.Rules.PrecompiledHeader is not null && !Module.Rules.bCompileAsC)
        {
            Arguments.Add("-include");
            Arguments.Add(PathUtils.QuoteUnix(Module.Rules.PrecompiledHeader.Header));
        }

        foreach (string ForceInclude in Module.ForceIncludeFiles)
        {
            Arguments.Add("-include");
            Arguments.Add(PathUtils.QuoteUnix(ForceInclude));
        }

        AddWarningFlags(Target, Module, Arguments);

        Arguments.AddRange(Target.Rules.GlobalCompilerOptions);
        Arguments.AddRange(Module.Rules.PrivateCompilerOptions);

        if (Module.Rules.PerFileCompilerOptions.TryGetValue(Source.Name, out List<string>? PerFile))
        {
            Arguments.AddRange(PerFile);
        }

        Arguments.Add(PathUtils.QuoteUnix(Source.Location));

        BuildAction Action = new(ActionType.Compile, Module.Name)
        {
            StatusText = Source.Name,
            EchoedInputName = Source.Name,
            ToolPath = bIsC ? Installation.CCompilerPath : Installation.CompilerPath,
            Arguments = "@" + PathUtils.Quote(ResponseFile),
            WorkingDirectory = Module.IntermediateDirectory,
            ResponseFilePath = ResponseFile,
            ResponseFileContents = string.Join(Environment.NewLine, Arguments),
            DependencyListFile = DependencyFile,
            DependencyListFormat = DependencyListFormat.Makefile,
            ToolchainIdentity = VersionKey,
        };

        Action.PrerequisiteItems.Add(Source);
        AddProfilePrerequisite(Target, Action);
        Action.ProducedItems.Add(FileItem.Get(ObjectFile));

        return Action;
    }

    /// <summary>Language standard, front end selection, exceptions and RTTI.</summary>
    private static void AddLanguageFlags(BuildTarget Target, BuildModule Module, List<string> Arguments, bool bIsC)
    {
        if (bIsC || Module.Rules.bCompileAsC)
        {
            Arguments.Add("-x");
            Arguments.Add("c");
            return;
        }

        bool bExceptions = Module.Rules.bEnableExceptions ?? Target.Rules.bEnableExceptions;
        bool bRtti = Module.Rules.bEnableRtti ?? Target.Rules.bEnableRtti;

        Arguments.Add($"-std={TranslateCppStandard(Module.Rules.CppStandardOverride ?? Target.Rules.CppStandard)}");
        Arguments.Add(bExceptions ? "-fexceptions" : "-fno-exceptions");
        Arguments.Add(bRtti ? "-frtti" : "-fno-rtti");
    }

    private static string TranslateCppStandard(string Standard)
    {
        return Standard.ToLowerInvariant() switch
        {
            "c++latest" => "c++23",
            "c++23" or "c++2b" => "c++23",
            "c++20" or "c++2a" => "c++20",
            "c++17" => "c++17",
            "c++14" => "c++14",
            _ => Standard,
        };
    }

    private const string TargetTriple = "x86_64-unknown-linux-gnu";

    private void AddConfigurationFlags(BuildTarget Target, List<string> Arguments)
    {
        if (Installation.Family == CompilerFamily.Clang)
        {
            Arguments.Add($"--target={TargetTriple}");
        }

        Arguments.Add("-fPIC");

        // Classes whose vtable crosses a module boundary carry LUMINA_VISIBLE_TYPE, which -fvisibility-ms-compat misses.
        Arguments.Add("-fvisibility=hidden");
        Arguments.Add("-fvisibility-inlines-hidden");

        if (Target.Rules.VectorExtensions.Length > 0)
        {
            Arguments.Add(TranslateVectorExtensions(Target.Rules.VectorExtensions));
        }

        if (Target.Rules.bDebugSymbols)
        {
            Arguments.Add("-g");
        }

        switch (Target.Info.Configuration)
        {
            case BuildConfiguration.Debug:
                Arguments.Add("-O0");
                Arguments.Add("-fno-inline");
                break;

            case BuildConfiguration.Development:
                Arguments.Add("-O2");
                break;

            case BuildConfiguration.Shipping:
                Arguments.Add("-O3");

                Arguments.Add("-ffunction-sections");
                Arguments.Add("-fdata-sections");

                if (Target.Rules.bLinkTimeCodeGeneration)
                {
                    Arguments.Add(GetLinkTimeOptimizationFlag());
                }

                break;
        }

        AddProfileGuidedArguments(Target, Arguments, bCompiling: true);
    }

    /// <summary>The profile flags, which have to appear on both the compile and the link line.</summary>
    private static void AddProfileGuidedArguments(BuildTarget Target, List<string> Arguments, bool bCompiling)
    {
        if (Target.Rules.Pgo == PgoMode.Off)
        {
            return;
        }

        if (Target.Rules.Pgo == PgoMode.Instrument)
        {
            Directory.CreateDirectory(Target.ClangRawProfileDirectory);

            // A directory rather than a file, so the raw profiles of concurrent runs do not collide.
            Arguments.Add("-fprofile-generate=" + PathUtils.QuoteUnix(Target.ClangRawProfileDirectory));
            return;
        }

        if (!File.Exists(Target.ClangProfileFile))
        {
            throw new BuildException(
                $"No profile at '{Target.ClangProfileFile}'. Build with -Pgo=instrument, run the binary, then "
                + $"merge with: llvm-profdata merge -output={Target.ClangProfileFile} {Target.ClangRawProfileDirectory}/*.profraw");
        }

        Arguments.Add("-fprofile-use=" + PathUtils.QuoteUnix(Target.ClangProfileFile));

        // A profile goes stale as the source moves, and the warning is per function across the whole build.
        if (bCompiling)
        {
            Arguments.Add("-Wno-profile-instr-out-of-date");
            Arguments.Add("-Wno-profile-instr-unprofiled");
        }
    }

    // The compiler reads the profile without listing it, so a newly merged one would otherwise change nothing.
    private static void AddProfilePrerequisite(BuildTarget Target, BuildAction Action)
    {
        if (Target.Rules.Pgo == PgoMode.Optimize)
        {
            Action.PrerequisiteItems.Add(FileItem.Get(Target.ClangProfileFile));
        }
    }

    private string GetLinkTimeOptimizationFlag()
    {
        return Installation.Family == CompilerFamily.Clang ? "-flto=thin" : "-flto";
    }

    private static string TranslateVectorExtensions(string Extensions)
    {
        return Extensions.ToUpperInvariant() switch
        {
            "AVX" => "-mavx",
            // MSVC's AVX2 switch also allows FMA, BMI1/2, LZCNT, F16C and MOVBE, which is exactly this level.
            "AVX2" => "-march=x86-64-v3",
            "AVX512" => "-mavx512f",
            "SSE2" => "-msse2",
            "SSE4.2" or "SSE42" => "-msse4.2",
            _ => "-m" + Extensions.ToLowerInvariant(),
        };
    }

    private static void AddEnvironmentFlags(BuildTarget Target, BuildModule Module, List<string> Arguments)
    {
        foreach (string Definition in Module.CompileDefinitions)
        {
            Arguments.Add("-D" + PathUtils.QuoteUnix(Definition));
        }

        foreach (string IncludePath in Module.CompileIncludePaths)
        {
            Arguments.Add("-I" + PathUtils.QuoteUnix(IncludePath));
        }

        // Third-party headers reach first-party units through these, and -isystem stops their diagnostics being ours.
        foreach (string IncludePath in Module.SystemIncludePaths)
        {
            Arguments.Add("-isystem");
            Arguments.Add(PathUtils.QuoteUnix(IncludePath));
        }
    }

    private void AddWarningFlags(BuildTarget Target, BuildModule Module, List<string> Arguments)
    {
        if (Module.Rules.bIsThirdParty)
        {
            Arguments.Add("-w");
            return;
        }

        Arguments.Add(Target.Rules.WarningLevel switch
        {
            <= 0 => "-w",
            1 or 2 => "-Wall",
            _ => "-Wall",
        });

        if (Target.Rules.WarningLevel >= 4)
        {
            Arguments.Add("-Wextra");
        }

        foreach (string Warning in Target.Rules.GlobalDisabledWarnings.Concat(Module.Rules.DisabledWarnings))
        {
            if (TranslateWarningName(Warning) is string Name)
            {
                Arguments.Add("-Wno-" + Name);
            }
        }

        foreach (string Warning in Target.Rules.GlobalFatalWarnings.Concat(Module.Rules.FatalWarnings))
        {
            if (TranslateWarningName(Warning) is string Name)
            {
                Arguments.Add("-Werror=" + Name);
            }
        }

        AddNamedWarningFlags(Target, Module, Arguments);

        if (Target.Rules.bWarningsAsErrors)
        {
            Arguments.Add("-Werror");
        }

        Arguments.Add("-Wno-unknown-warning-option");
        Arguments.Add("-Wno-unknown-pragmas");
    }

    protected override string? GetWarningFlag(CompilerWarningInfo Warning, WarningSeverity Severity)
    {
        return Warning.GccName is not string Name ? null : Severity switch
        {
            WarningSeverity.Off => "-Wno-" + Name,
            WarningSeverity.Warning => "-W" + Name,
            WarningSeverity.Fatal => "-Werror=" + Name,
            _ => null,
        };
    }

    private static string? TranslateWarningName(string Warning)
    {
        string Trimmed = Warning.TrimStart('C', 'c');

        if (Trimmed.Length > 0 && Trimmed.All(char.IsDigit))
        {
            return null;
        }

        return Warning.StartsWith("-W", StringComparison.Ordinal) ? Warning[2..] : Warning;
    }

    protected override BuildAction CreateArchiveAction(
        BuildTarget Target,
        BuildModule Module,
        IReadOnlyList<FileItem> ObjectFiles,
        IReadOnlyList<BuildAction> CompileActions)
    {
        List<string> Arguments = new()
        {
            "rcs",
            PathUtils.Quote(Module.OutputFile),
        };

        Arguments.AddRange(ObjectFiles.Select(F => PathUtils.Quote(F.Location)));

        BuildAction Action = new(ActionType.Archive, Module.Name)
        {
            StatusText = Path.GetFileName(Module.OutputFile),
            ToolPath = Installation.ArchiverPath,
            Arguments = string.Join(' ', Arguments),
            WorkingDirectory = Module.IntermediateDirectory,
            ToolchainIdentity = VersionKey,
            bCanExecuteInParallel = true,
            bDeleteOutputsBeforeRun = true,
        };

        Action.PrerequisiteItems.AddRange(ObjectFiles);
        Action.ProducedItems.Add(FileItem.Get(Module.OutputFile));
        Action.OrderDependencies.AddRange(CompileActions);

        return Action;
    }

    protected override BuildAction CreateBinaryLinkAction(
        BuildTarget Target,
        BuildModule Module,
        IReadOnlyList<FileItem> ObjectFiles,
        IReadOnlyList<BuildAction> CompileActions)
    {
        bool bIsSharedLibrary = Module.BinaryType == ModuleBinaryType.SharedLibrary;

        List<string> Arguments = new()
        {
            "-o",
            PathUtils.QuoteUnix(Module.OutputFile),
        };

        if (Installation.Family == CompilerFamily.Clang)
        {
            Arguments.Add($"--target={TargetTriple}");
        }

        if (Installation.LinkerName is not null)
        {
            Arguments.Add($"-fuse-ld={Installation.LinkerName}");
        }

        if (bIsSharedLibrary)
        {
            Arguments.Add("-shared");

            Arguments.Add($"-Wl,-soname,{Path.GetFileName(Module.OutputFile)}");
        }

        Arguments.Add("-Wl,-rpath,$ORIGIN");
        Arguments.Add("-Wl,-rpath,$ORIGIN/../lib");
        Arguments.Add("-Wl,-z,origin");

        if (Target.Rules.bDebugSymbols)
        {
            Arguments.Add("-g");
        }

        if (Target.Info.Configuration == BuildConfiguration.Shipping)
        {
            Arguments.Add("-Wl,--gc-sections");

            if (Target.Rules.bLinkTimeCodeGeneration)
            {
                Arguments.Add(GetLinkTimeOptimizationFlag());
            }
        }

        // The instrumented runtime that writes the profile is pulled in by the same flag at link time.
        AddProfileGuidedArguments(Target, Arguments, bCompiling: false);

        foreach (string LibraryPath in Module.LinkLibraryPaths)
        {
            Arguments.Add("-L" + PathUtils.QuoteUnix(LibraryPath));
        }

        Arguments.AddRange(Target.Rules.GlobalLinkerOptions);
        Arguments.AddRange(Module.Rules.PrivateLinkerOptions);
        Arguments.AddRange(ObjectFiles.Select(F => PathUtils.QuoteUnix(F.Location)));

        AddWholeArchiveLibraries(Module, Arguments);
        AddLinkLibraries(Module, Arguments);

        Arguments.Add("-pthread");
        Arguments.Add("-ldl");
        Arguments.Add("-lm");
        Arguments.Add("-lrt");

        string ResponseFile = Path.Combine(Module.IntermediateDirectory, Module.Name + ".link.rsp");

        BuildAction Action = new(ActionType.Link, Module.Name)
        {
            StatusText = Path.GetFileName(Module.OutputFile),
            ToolPath = Installation.CompilerPath,
            Arguments = "@" + PathUtils.Quote(ResponseFile),
            WorkingDirectory = Module.IntermediateDirectory,
            ResponseFilePath = ResponseFile,
            ResponseFileContents = string.Join(Environment.NewLine, Arguments),
            ToolchainIdentity = VersionKey,
        };

        Action.PrerequisiteItems.AddRange(ObjectFiles);

        foreach (string Library in Module.LinkLibraries.Where(Path.IsPathRooted))
        {
            Action.PrerequisiteItems.Add(FileItem.Get(Library));
        }

        Action.ProducedItems.Add(FileItem.Get(Module.OutputFile));
        Action.OrderDependencies.AddRange(CompileActions);

        return Action;
    }

    private static void AddWholeArchiveLibraries(BuildModule Module, List<string> Arguments)
    {
        List<string> Libraries = Module.EnumerateDependencyClosure()
            .Where(D => D.bRequiresWholeArchive && D.OutputFile.Length > 0)
            .Select(D => D.OutputFile)
            .ToList();

        if (Libraries.Count == 0)
        {
            return;
        }

        Arguments.Add("-Wl,--whole-archive");
        Arguments.AddRange(Libraries.Select(PathUtils.Quote));
        Arguments.Add("-Wl,--no-whole-archive");
    }

    /// <summary>Names a module may use to ask for the backtrace implementation behind std::stacktrace.</summary>
    private static readonly string[] StacktraceLibraryAliases =
    {
        "stdc++exp",
        "stdc++_libbacktrace",
    };

    private void AddLinkLibraries(BuildModule Module, List<string> Arguments)
    {
        List<string> Resolved = new();

        foreach (string Library in Module.LinkLibraries)
        {
            string? Substituted = Array.IndexOf(StacktraceLibraryAliases, Library) >= 0
                ? Installation.StacktraceLibrary
                : Library;

            // Null is the libc++ case, where the header saw no __cpp_lib_stacktrace, so there is nothing to link.
            if (Substituted is null || Resolved.Contains(Substituted))
            {
                continue;
            }

            Resolved.Add(Substituted);
        }

        if (Resolved.Count == 0)
        {
            return;
        }

        Arguments.Add("-Wl,--start-group");

        foreach (string Library in Resolved)
        {
            Arguments.Add(TranslateLibraryReference(Library));
        }

        Arguments.Add("-Wl,--end-group");
    }

    private static string TranslateLibraryReference(string Library)
    {
        if (Path.IsPathRooted(Library))
        {
            return PathUtils.QuoteUnix(Library);
        }

        string Name = Library;

        if (Name.EndsWith(".so", StringComparison.Ordinal))
        {
            Name = Name[..^3];
        }
        else if (Name.EndsWith(".a", StringComparison.Ordinal))
        {
            Name = Name[..^2];
        }

        if (Name.StartsWith("lib", StringComparison.Ordinal))
        {
            Name = Name[3..];
        }

        return "-l" + PathUtils.QuoteUnix(Name);
    }
}
