using LuminaBuildTool.Core;

namespace LuminaBuildTool.Modes;

public static class HelpMode
{
    public static void Print()
    {
        Log.Raw(
            """
            LuminaBuildTool - build and project generation for Lumina Engine

            Usage:
              LuminaBuildTool <Mode> [Target] [options] [-- <arguments for the target>]

            Modes:
              Setup                     Fetch external dependencies and configure the environment
              CreateProject <Name>      Start a game project from the template and write its solution
                                        (-Location=<dir>, -Description=<text>, -Build to compile it too)
              CreatePlugin <Name>       Add a plugin with a runtime and an editor module to -Project
                                        (-Description=<text>, -Build to compile it too)
              Build <Target>            Compile and link a target
              Run <Target>              Launch a target's executable, located from its own rules
              Open <File.lproject>      Build a project's editor target if stale, then open it in the editor
              Launch <File.lproject>    Build a project's game target if stale, then run it as a standalone game
              SwitchEngine <File.lproject>  Choose which engine checkout the project opens with (-Engine=<id or path>)
              Test [Module]             Build and run test suites; a module with a Tests or Benchmarks
                                        directory beside its Build.cs gets one binary per directory
              Profile <Target>          Run a target under Tracy and rank its zones by self time
              Clean [Target]            Delete a target's outputs, or all intermediates
              Query [Target]            List targets, modules and plugins, or describe one target
              Includes <Target>         Rank headers by how many translation units include them
              Deps <Target>             Compare declared module dependencies against reached ones
              UnityConflicts <Target>   Find file-scope names that collide when unity merges two sources
              Tidy [PathFilter]         Run clang-tidy with the workspace .clang-tidy over first-party sources
                                        (-Checks=<list>, -Jobs=<n>, -WarningsAsErrors, -ClangTidy=<path>)
              Headers <Target>          Parse every first-party header alone, without the precompiled header
                                        (-Module=<name>, -Jobs=<n>)
              GenerateProjectFiles      Write IDE project and solution files
                                        (-SolutionFormat=Slnx | Sln, default Slnx)
              Package                   Build and zip a prebuilt editor that runs without sources or a toolchain
              Editor <Command|tool.name> Call a tool in the editor holding -Project, starting a headless one
                                        when none does (Status, Start, Stop, Tools [toolset], or a tool name)
              Cook <File.lproject>      Cook a project to pak files, without building or staging the game
              PackageGame <File.lproject>  Build a project's standalone game, cook it, and check that it starts
              StageGame <Target>        Copy a built game's binaries into its package, as PackageGame does
                                        (-Executable=<file> to write, -Data=<dir> for its data folder)

            Editor options:
              Key=Value                 A tool argument, read as JSON when it parses (Path=/Game/M.lasset Limit=5)
              -Json=<object>            Tool arguments as one JSON object, or -JsonFile=<path>
              -Once                     Stop the headless editor afterward if this command started it
              -IdleExit=<n>             Seconds a started headless editor waits for a call before quitting (900)
              -NoBuild                  Start the editor as built, skipping the build check
              -Save | -Discard          With Stop, what to do with unsaved changes
              -Force                    With Stop, also close a windowed editor someone is working in

            Cook and PackageGame options (they run beside an open editor, from what is saved on disk):
              -Configuration=<c>        The package's configuration (Development)
              -Platform=<name>          The platform the package is for (this machine's)
              -OutputDirectory=<dir>    Where the package goes (<Project>/Build/<Name>)
              -Server                   The dedicated server instead of the game
              -NoBuild                  Use the editor as built, skipping the build check
              Key=Value                 Any other packaging option, such as CheckStart=false, LooseFiles=true,
                                        ExtraFiles=["C:/Notes.txt"] or ExtraDirectories=["C:/Maps"]

            For Editor, Cook and PackageGame, the result prints on stdout as JSON and progress on stderr, so a script can read one apart.

            Profile options:
              -Seconds=<n>              Capture window, default 15
              -Delay=<n>                Wait n seconds before connecting, to skip startup and load
              -Repeat=<n>               Capture n times and report the median, with a noise floor
              -Top=<n>                  Hotspots to print, default 25
              -Baseline                 Store this run as the one later runs are compared against
              -Gpu                      Rank GPU passes instead of CPU zones, nesting resolved
              -Filter=<pattern>         Only zones whose name matches
              -NoBuild                  Profile what is already built
              -Benchmark=<map>          Drive a deterministic run, capturing only measured frames
              -Warmup=<n>               Frames to settle before capturing, default 900
              -Frames=<n>               Measured frames, must outlive every capture, default 4000
              -ClearDerivedData         Delete compiled shaders and cooked assets first, so compiles are paid in warmup
            Traces and CSVs land in Intermediates/Profiling. Only instrumented zones are visible, so a
            path with no LUMINA_PROFILE_SCOPE will not appear however hot it is.

            Test options:
              -List                     List the discovered suites and where they live
              -Filter=<pattern>         Passed on as --gtest_filter
              -BuildOnly                Compile the suites without running them
              -SuiteTimeoutSeconds=<n>  Kill and fail a suite that runs longer (default: 1800, 0 for none)
              -Benchmarks               Run the Benchmarks suites instead of the Tests ones

            Includes options (reads the graph the last build recorded):
              -Top=<n>                  How many headers to list (default: 40)
              -Module=<name>            Rank within one module only
              -All                      Include toolchain and SDK headers

            Clean options (with no target, whole trees are cleaned rather than one target):
              -Full                     Also delete Binaries and solution files, and the engine tree
                                        alongside the project when -Project is given
              -Regenerate               Rewrite both IDE workspaces once every delete succeeded
            -DryRun lists what would go instead. A delete an open IDE is blocking fails the command,
            because a half-cleaned tree regenerates against stale output.

            Options:
              -Platform=<name>          Windows64 | Linux64 (default: host platform)
                                        A Windows host builds Linux64 inside WSL, see Package options
              -Configuration=<name>     Debug | Development | Shipping (default: Development)
              -TargetType=<name>        Editor | Game | Program (default: from the target rules)
              -EngineRoot=<path>        Engine installation root (default: the tree this tool lives in)
              -Project=<path>           Game project root, for building against an installed engine
              -MaxParallel=<n>          Concurrent actions (default: processor count minus one,
                                        lowered to fit available memory)
              -Clean                    Delete outputs before building
              -NoUnity                  Compile every source on its own, no unity files
              -NoAdaptiveUnity          Keep recently edited sources in their unity file
              -KeepGoing                Keep building after a failure
              -DryRun                   List the outdated actions without running them
              -MaxUnity                 Merge every module into one unity file, the worst case for name collisions
              -PhaseTimings             Print how long each step of planning the build took
              -EnablePlugin=<a,b>       Build plugins the project leaves off, or -DisablePlugin=<a,b> to leave some out
              -RecompileRules           Force the Target.cs and Build.cs assembly to rebuild
              -NoProjectFileUpdate      Do not refresh IDE project files when a Build.cs changed
              -Timeline                 Write a Perfetto / chrome://tracing trace of the build
              -Pgo=<mode>               off | instrument | optimize

            Profile guided optimization (two passes, Shipping is the one worth profiling):
              1. Build with -Pgo=instrument
              2. Run the binary through a representative workload, then exit it cleanly
              3. Build again with -Pgo=optimize
            On Windows the .pgd sits beside the binary, because that is the only place LINK looks for
            the .pgc run files, and pgort140.dll is staged next to it so the instrumented build starts.
            On Linux the raw profiles land in Intermediates/PGO/<Platform> and must be merged first:
              llvm-profdata merge -output=<name>.profdata <name>.raw/*.profraw
            A profile is stale once the source moves; rerun the cycle rather than trusting it.
              -Verbose / -Trace         More diagnostic output

            Environment variables:
              LUMINA_MSVC_VERSION       MSVC toolset to build with on Windows, such as 14.51
                                        (default: the one Visual Studio builds with)

            Feature switches (default in Engine/Build/BuildConfiguration.json):
              -Tracy=<mode>             auto | on | off
              -Validation=<mode>        auto | on | off
              -Aftermath=<mode>         auto | on | off   (NVIDIA crash dumps)
              -RadeonGpuDetective=<mode> auto | on | off  (AMD crash analysis)
              -VerboseLogging=<mode>    auto | on | off
              -ForceInlineHint=<mode>   auto | on | off   (off lets the optimizer decide)
              -HotPatch=<mode>          auto | on | off   (patchable images for runtime code reloading)

            Package options (output in Saved/Packages unless -Output is given):
              -Configuration=<name>     Development (default) or Shipping
              -Platform=<name>          Windows64 (zip) or Linux64 (.tar.gz), default is the host
                                        On Windows, Linux64 builds inside WSL's default distribution from a
                                        mirror under ~/.lumina/wsl, fetching the Linux dependencies on first use
              -Output=<dir>             Where the staged folder and the archive are written
              -NoBuild                  Package what is already built
              -NoGame                   Leave out the standalone game binaries that Play Standalone runs
              -NoZip                    Stage the folder without compressing it
              -Symbols                  Include .pdb or .debug symbol files beside the binaries

            Setup options:
              -Force                    Re-download the dependency bundle even if External/ exists
              -Yes                      Skip the download confirmation prompt
            """);
    }
}
