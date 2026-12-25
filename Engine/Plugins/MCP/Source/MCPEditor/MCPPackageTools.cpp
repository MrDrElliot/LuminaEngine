#include "MCPPackageTools.h"

#include "Agent/AgentToolRegistry.h"
#include "Assets/AssetRegistry/CookRoot.h"
#include "Config/EngineSettings.h"
#include "Containers/StringFormat.h"
#include "Cooker/PackageJob.h"
#include "Core/Engine/Engine.h"
#include "Core/Math/Math.h"
#include "Log/Log.h"
#include "LuminaEditor.h"
#include "MCPEditorModule.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Time/PlatformTime.h"

namespace Lumina::MCP
{
    namespace MCPPackageToolsInternal
    {
        bool IsPackageLogError(FStringView Line)
        {
            return Line.Find("] [error") != Constants::kIndexNone || Line.Find("] [critical") != Constants::kIndexNone
                || Line.Find("] [fatal") != Constants::kIndexNone;
        }

        bool IsPackageLogWarning(FStringView Line)
        {
            return Line.Find("] [warning") != Constants::kIndexNone;
        }

        // Package tools are registered only while the module's server runs, so the module is always there.
        FPackageGameSession& PackageGame()
        {
            return FMCPEditorModule::GetPackageTools()->Game;
        }

        FString PackageProjectName()
        {
            return Global::GEngine != nullptr ? FString(Global::GEngine->GetProjectName().GetData(), Global::GEngine->GetProjectName().Len()) : FString();
        }

        FString PackageDirectoryOf(const FString& Path)
        {
            const int32 Slash = Path.FindLastOf("/\\");
            return Slash == Constants::kIndexNone ? FString(".") : Path.Mid(0, Slash);
        }

        TVector<FString> TailPackageLog(const TVector<FString>& Lines, int32 From, int32 MaxLines, bool bProblemsOnly, bool (*IsProblem)(FStringView))
        {
            TVector<FString> Picked;
            for (int32 i = From; i < Lines.Num(); ++i)
            {
                if (!bProblemsOnly || IsProblem(FStringView(*Lines[i], Lines[i].Len())))
                {
                    Picked.Add(Lines[i]);
                }
            }
            if (MaxLines > 0 && Picked.Num() > MaxLines)
            {
                Picked.RemoveAt(0, Picked.Num() - MaxLines);
            }
            return Picked;
        }

        bool IsPackageLogProblem(FStringView Line)
        {
            return IsPackageLogError(Line) || IsPackageLogWarning(Line);
        }

        void FillPackageStatus(const SPackageStatusParams& In, SPackageStatusResult& Out)
        {
            const FPackageJob& Job = Global::GEditorEngine->GetPackageJob();
            const EPackageStage Stage = Job.GetStage();
            Out.Stage = LexToString(Stage);
            Out.bSuccess = Stage == EPackageStage::Succeeded;
            Out.bFinished = Out.bSuccess || Stage == EPackageStage::Failed;
            Out.Error = Job.GetError();
            Out.Configuration = Job.GetOptions().BuildConfiguration;
            Out.OutputDirectory = Job.GetOptions().OutputDirectory;
            Out.Executable = Job.GetExecutable();
            Out.AssetsCooked = Job.GetCookResult().NumAssetsCooked;
            Out.ElapsedSeconds = static_cast<float>(Job.GetElapsedSeconds());
            for (const FCookChunkResult& Chunk : Job.GetCookResult().Chunks)
            {
                SPackageChunkInfo Info;
                Info.Chunk = Chunk.Chunk.ToString();
                Info.PakPath = Chunk.PakPath;
                Info.Assets = Chunk.NumAssets;
                Info.Bytes = Chunk.Bytes;
                Out.Chunks.Add(Move(Info));
            }

            Job.GetLog().Read([&](const TVector<FPackageLine>& Lines)
            {
                Out.LogLineCount = Lines.Num();
                for (int32 i = 0; i < Lines.Num(); ++i)
                {
                    Out.Errors += Lines[i].Kind == EPackageLineKind::Error ? 1 : 0;
                    Out.Warnings += Lines[i].Kind == EPackageLineKind::Warning ? 1 : 0;
                    if (i >= In.FromLine && (!In.bProblemsOnly || Lines[i].Kind != EPackageLineKind::Info))
                    {
                        Out.Log.Add(Lines[i].Text);
                    }
                }
            });
            const int32 MaxLines = Math::Max(In.MaxLines, 0);
            if (MaxLines > 0 && Out.Log.Num() > MaxLines)
            {
                Out.Log.RemoveAt(0, Out.Log.Num() - MaxLines);
            }
        }

        FStringView StripTrailingCR(FStringView Line)
        {
            if (!Line.IsEmpty() && Line.Last() == '\r')
            {
                Line.RemoveSuffix(1);
            }
            return Line;
        }

        // Invokes Fn with each '\n'-terminated line in Text, in order. Returns the consumed prefix length, leaving an unterminated remainder for the caller.
        template <typename FFunc>
        int32 ForEachCompleteLogLine(FStringView Text, FFunc&& Fn)
        {
            int32 Start = 0;
            int32 Consumed = 0;
            while (Start < Text.Len())
            {
                const int32 End = Text.Find('\n', Start);
                if (End == Constants::kIndexNone)
                {
                    break;
                }
                Fn(StripTrailingCR(Text.Mid(Start, End - Start)));
                Start = End + 1;
                Consumed = Start;
            }
            return Consumed;
        }

        // Only the newest part of a long log is read, since a poll wants the tail and the file can reach many megabytes.
        TVector<FString> ReadPackageLogLines(const FString& Path)
        {
            TVector<FString> Lines;
            const FStringView View(*Path, Path.Len());
            if (Path.IsEmpty() || !Filesystem::IsFile(View))
            {
                return Lines;
            }

            constexpr uint64 MaxBytes = Constants::kMiB;
            const uint64 Size = Filesystem::FileSize(View);
            const uint64 Offset = Size > MaxBytes ? Size - MaxBytes : 0;

            TVector<uint8> Bytes;
            if (!Filesystem::ReadFileRange(Bytes, View, Offset, Size - Offset))
            {
                return Lines;
            }

            const FStringView Text(reinterpret_cast<const char*>(Bytes.GetData()), Bytes.Num());
            auto AddLine = [&Lines](FStringView Line)
            {
                if (!Line.IsEmpty())
                {
                    Lines.Emplace(Line.GetData(), Line.Len());
                }
            };
            const int32 Consumed = ForEachCompleteLogLine(Text, AddLine);
            if (Consumed < Text.Len())
            {
                AddLine(StripTrailingCR(Text.Mid(Consumed, Text.Len() - Consumed)));
            }

            // A partial first line from the cut is dropped rather than shown half.
            if (Offset > 0 && !Lines.IsEmpty())
            {
                Lines.RemoveAt(0);
            }
            return Lines;
        }

        void FillPackageRunStatus(const SPackageRunParams& In, SPackageRunResult& Out)
        {
            FPackageGameSession& G = PackageGame();
            Out.bRunning = Platform::IsProcessRunning(G.Process);
            if (!Out.bRunning && G.Process.IsValid() && G.EndSeconds == 0.0)
            {
                G.EndSeconds = PlatformTime::Seconds();
            }
            Out.ProcessId = (int32)G.Process.ProcessId;
            Out.ExitCode = G.Process.ExitCode;
            Out.Executable = G.Executable;
            Out.LogPath = G.LogPath;
            Out.ElapsedSeconds = G.Process.IsValid() ? (float)((Out.bRunning ? PlatformTime::Seconds() : G.EndSeconds) - G.StartSeconds) : 0.0f;

            G.ScanNewLogLines();
            Out.Errors = G.Errors;
            Out.Warnings = G.Warnings;

            const TVector<FString> Lines = ReadPackageLogLines(G.LogPath);
            Out.Log = TailPackageLog(Lines, 0, Math::Max(In.MaxLines, 0), In.bProblemsOnly, &IsPackageLogProblem);
        }

        FString LaunchPackagedGame(const SPackageRunParams& In, SPackageRunResult& Out)
        {
            const FString Executable = In.Executable.IsEmpty() ? Global::GEditorEngine->GetPackageJob().GetExecutable() : In.Executable;
            if (Executable.IsEmpty())
            {
                return "No packaged executable yet. Run package.build first, or pass Executable.";
            }
            if (!Filesystem::IsFile(FStringView(*Executable, Executable.Len())))
            {
                return Lumina::Format("{} does not exist.", Executable);
            }

            FPackageGameSession& G = PackageGame();
            G.Close();

            // A cooked game logs into its data folder, since it never loads a project directory to move the log into.
            const FString Directory = PackageDirectoryOf(Executable);
            FStringView ExeStem(*Executable, Executable.Len());
            ExeStem = ExeStem.Mid(ExeStem.FindLastOf("/\\") + 1);
            if (const int32 Dot = ExeStem.FindLastOf('.'); Dot != Constants::kIndexNone)
            {
                ExeStem = ExeStem.Left(Dot);
            }
            const FString DataDir = Directory + "/" + FString(ExeStem.GetData(), ExeStem.Len()) + "_Data";
            G.LogPath = (Filesystem::Exists(FStringView(*DataDir, DataDir.Len())) ? DataDir : Directory) + "/Logs/Lumina.log";

            // Recorded before the spawn, so ScanNewLogLines can tell a leftover log from this run's own once it changes.
            const Filesystem::FFileStat PreLaunchStat = Filesystem::Stat(FStringView(*G.LogPath, G.LogPath.Len()));
            G.PreLaunchLogSize = PreLaunchStat.IsFile() ? (int64)PreLaunchStat.Size : -1;
            G.PreLaunchLogModifyTime = PreLaunchStat.IsFile() ? PreLaunchStat.LastModifyTime : 0;
            G.bLockedOntoLog = false;
            G.ScannedLogBytes = 0;
            G.Errors = 0;
            G.Warnings = 0;

            G.Process = Platform::SpawnProcess(UTF8_TO_TCHAR(*Executable), UTF8_TO_TCHAR(*In.Arguments), UTF8_TO_TCHAR(*Directory));
            if (!G.Process.IsValid())
            {
                return Lumina::Format("Could not start {}.", Executable);
            }

            G.Executable = Executable;
            G.StartSeconds = PlatformTime::Seconds();
            G.EndSeconds = 0.0;

            FillPackageRunStatus(In, Out);
            return {};
        }

        FString StopPackagedGame(const SPackageRunParams& In, SPackageRunResult& Out)
        {
            PackageGame().Close();
            FillPackageRunStatus(In, Out);
            return {};
        }

        FString ReportPackagedGame(const SPackageRunParams& In, SPackageRunResult& Out)
        {
            FillPackageRunStatus(In, Out);
            return {};
        }
    }

    using namespace MCPPackageToolsInternal;

    bool FPackageGameSession::Close()
    {
        const bool bWasRunning = Platform::IsProcessRunning(Process);
        Platform::KillProcess(Process);
        if (Process.IsValid() && EndSeconds == 0.0)
        {
            EndSeconds = PlatformTime::Seconds();
        }

        const Platform::FProcessHandle Exited = Process;
        Platform::CloseProcess(Process);
        Process.ProcessId = Exited.ProcessId;
        Process.ExitCode = Exited.ExitCode;
        Process.bExited = Exited.bExited;
        return bWasRunning;
    }

    void FPackageGameSession::ScanNewLogLines()
    {
        const FStringView View(*LogPath, LogPath.Len());
        const Filesystem::FFileStat Stat = LogPath.IsEmpty() ? Filesystem::FFileStat() : Filesystem::Stat(View);
        if (!Stat.IsFile())
        {
            return;
        }

        if (!bLockedOntoLog)
        {
            // The previous run's log can still sit at this path until the game rotates it away; wait for it to visibly change.
            if ((int64)Stat.Size == PreLaunchLogSize && Stat.LastModifyTime == PreLaunchLogModifyTime)
            {
                return;
            }
            bLockedOntoLog = true;
            ScannedLogBytes = 0;
        }
        else if (Stat.Size < ScannedLogBytes)
        {
            // A rotation at the size cap replaces the file mid-run; keep the totals but restart the cursor.
            ScannedLogBytes = 0;
        }

        if (Stat.Size <= ScannedLogBytes)
        {
            return;
        }

        TVector<uint8> Bytes;
        if (!Filesystem::ReadFileRange(Bytes, View, ScannedLogBytes, Stat.Size - ScannedLogBytes))
        {
            return;
        }

        const FStringView Text(reinterpret_cast<const char*>(Bytes.GetData()), Bytes.Num());
        ScannedLogBytes += (uint64)ForEachCompleteLogLine(Text, [this](FStringView Line)
        {
            Errors += IsPackageLogError(Line) ? 1 : 0;
            Warnings += IsPackageLogWarning(Line) ? 1 : 0;
        });
    }

    void FPackageToolsState::Shutdown()
    {
        if (Game.Close())
        {
            LOG_WARN("[MCP] Killed the packaged game {} launched by package.run because the editor is quitting.", Game.Executable);
        }
    }
}

namespace Lumina
{
    FString CPackageToolset::Settings(const SPackageEmptyParams&, SPackageSettingsResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPPackageToolsInternal;
        if (PackageProjectName().IsEmpty())
        {
            return "No project is open.";
        }

        Out.ProjectName = PackageProjectName();
        Out.ProjectDirectory = FPackageJob::GetProjectDirectory();
        Out.DefaultOutputDirectory = FPackageJob::GetDefaultOutputDirectory(false);
        if (const CProjectSettings* Settings = GetDefault<CProjectSettings>())
        {
            Out.StartupMap = Settings->GameStartupMap.GetPath();
        }
        for (const FCookRoot& Root : Global::GEngine->GetCookRoots())
        {
            SPackageCookRootInfo Info;
            Info.Asset = Root.Asset;
            Info.Chunk = Root.Chunk.IsNone() ? FString("Main") : FString(*Root.Chunk.ToString());
            Out.CookRoots.Add(Info);
        }
        return {};
    }

    FString CPackageToolset::Build(const SPackageBuildParams& In, SPackageStatusResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPPackageToolsInternal;
        if (PackageProjectName().IsEmpty())
        {
            return "No project is open.";
        }
        if (In.Configuration != "Shipping" && In.Configuration != "Development" && In.Configuration != "Debug")
        {
            return Lumina::Format("Configuration must be Shipping, Development or Debug, not {}.", In.Configuration);
        }

        TOptional<EPackagePlatform> Platform;
        for (const EPackagePlatform Candidate : { EPackagePlatform::Windows64, EPackagePlatform::Linux64 })
        {
            if (FStringView(*In.Platform, In.Platform.Len()) == FPackagePlatformRules::For(Candidate).Name)
            {
                Platform = Candidate;
            }
        }
        if (!Platform)
        {
            return Lumina::Format("Platform must be Windows64 or Linux64, not {}.", In.Platform);
        }

        FPackageBuildOptions Options;
        Options.OutputDirectory = In.OutputDirectory;
        Options.BuildConfiguration = In.Configuration;
        Options.bBuildExecutable = In.bBuildExecutable;
        Options.bExtractScriptsAsLooseFiles = In.bExtractScriptsAsLooseFiles;
        Options.bServer = In.bServer;
        Options.Platform = Platform.GetValue();

        FString Error;
        Global::GEditorEngine->GetPackageJob().Start(Move(Options), Error);
        FillPackageStatus({}, Out);
        return Error;
    }

    FString CPackageToolset::Status(const SPackageStatusParams& In, SPackageStatusResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPPackageToolsInternal;
        FillPackageStatus(In, Out);
        if (Out.Stage == "Failed")
        {
            return Lumina::Format("Package failed after {:.0f}s. {}", Out.ElapsedSeconds, Out.Error);
        }
        return {};
    }

    FString CPackageToolset::Cancel(const SPackageEmptyParams&, SPackageStatusResult& Out)
    {
        FPackageJob& Job = Global::GEditorEngine->GetPackageJob();
        const bool bWasRunning = Job.IsRunning();
        Job.Cancel();
        MCP::MCPPackageToolsInternal::FillPackageStatus({}, Out);
        return bWasRunning ? FString() : FString("Nothing is being packaged.");
    }

    FString CPackageToolset::Run(const SPackageRunParams& In, SPackageRunResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPPackageToolsInternal;
        if (In.Action == EPackageRunAction::Launch)
        {
            return LaunchPackagedGame(In, Out);
        }
        if (!PackageGame().Process.IsValid())
        {
            return "No packaged game has been launched.";
        }
        return In.Action == EPackageRunAction::Stop ? StopPackagedGame(In, Out) : ReportPackagedGame(In, Out);
    }
}
