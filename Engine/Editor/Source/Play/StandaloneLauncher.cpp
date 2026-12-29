#include "StandaloneLauncher.h"

#include "Core/Engine/Engine.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Process/PlatformProcess.h"
#include "Containers/StringFormat.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    namespace
    {
        FFixedString GameExecutablePath()
        {
            return Paths::Combine(Paths::GetEngineInstallDirectory(), "Binaries", LUMINA_PLATFORM_NAME, Paths::MakeGameApplicationName());
        }

        FString ProjectDirectory()
        {
            const FStringView Path = Global::GEngine != nullptr ? Global::GEngine->GetProjectPath() : FStringView();
            return FString(Path.GetData(), Path.Len());
        }

        FString ProjectName()
        {
            const FStringView Name = Global::GEngine != nullptr ? Global::GEngine->GetProjectName() : FStringView();
            return FString(Name.GetData(), Name.Len());
        }

        FFixedString ProjectBinaryPath(const FFixedString& FileName)
        {
            const FString Directory = ProjectDirectory();
            if (Directory.IsEmpty())
            {
                return {};
            }
            return Paths::Combine(Directory, "Binaries", LUMINA_PLATFORM_NAME, FileName);
        }

        // A project with no editor-flavor module has no C++ at all, so a game build would produce nothing.
        bool ProjectHasNativeModule()
        {
            const FFixedString EditorModule = ProjectBinaryPath(Paths::MakeModuleFileName(ProjectName()));
            return !EditorModule.IsEmpty() && Filesystem::Exists(EditorModule);
        }

        FFixedString ProjectGameModulePath()
        {
            return ProjectBinaryPath(Paths::MakeGameModuleFileName(ProjectName()));
        }

        void AppendQuoted(FString& Out, FStringView Value)
        {
            Out += "\"";
            Out += Value;
            Out += "\"";
        }

        FString BuildArguments()
        {
            const FString Directory = ProjectDirectory();
            return Format("Build {} -TargetType=Game -Configuration={} -Project={}",
                FBuildTool::GetTargetName(Directory, ProjectName()), LUMINA_CONFIGURATION_NAME, FBuildTool::Quote(Directory));
        }

        bool StartGameProcess(const FStandaloneLaunchOptions& Options, FString& OutError)
        {
            const FFixedString Executable = GameExecutablePath();
            if (!Filesystem::Exists(Executable))
            {
                OutError = Format("The game application is missing at {}. Build the Game target first.",
                                  *Executable);
                return false;
            }

            const FStringView ProjectFile = Global::GEngine->GetProjectFile();
            if (ProjectFile.IsEmpty())
            {
                OutError = "No .lproject file for the loaded project, so the game has nothing to open.";
                return false;
            }

            FString Params = "--Project=";
            AppendQuoted(Params, ProjectFile);

            if (!Options.MapPath.IsEmpty())
            {
                Params += " --map=";
                AppendQuoted(Params, *Options.MapPath);
            }

            // Its own log, or its startup rotates the file this editor is still writing.
            Params += " --logfile=Standalone";

            FString Quoted;
            AppendQuoted(Quoted, *Executable);

            const int Error = Platform::LaunchProcess(UTF8_TO_TCHAR(*Quoted), UTF8_TO_TCHAR(*Params));
            if (Error != 0)
            {
                OutError = Format("Could not start {} (system error {}).", *Executable, Error);
                return false;
            }

            LOG_DISPLAY("Standalone: launched {} {}", *Executable, *Params);
            return true;
        }

        void LaunchOrReport(const FStandaloneLaunchOptions& Options)
        {
            FString Error;
            if (StartGameProcess(Options, Error))
            {
                ImGuiX::Notifications::NotifySuccess("Standalone game launched.");
                return;
            }

            LOG_ERROR("Standalone: {}", *Error);
            ImGuiX::Notifications::NotifyError("{}", *Error);
        }
    }

    bool FStandaloneLauncher::HasGameBinaries()
    {
        if (!Filesystem::Exists(GameExecutablePath()))
        {
            return false;
        }

        if (ProjectHasNativeModule() && !Filesystem::Exists(ProjectGameModulePath()))
        {
            return false;
        }

        return true;
    }

    FString FStandaloneLauncher::GetBuildCommandLine()
    {
        return Paths::GetBuildToolScript() + " " + BuildArguments();
    }

    void FStandaloneLauncher::Request(const FStandaloneLaunchOptions& Options)
    {
        if (Global::GEngine == nullptr || !Global::GEngine->HasLoadedProject())
        {
            ImGuiX::Notifications::NotifyError("Open a project before launching standalone.");
            return;
        }

        if (IsBuilding())
        {
            return;
        }

        // An existence check cannot tell a stale project module from a current one, and LBT is incremental.
        if (!Options.bBuildIfMissing)
        {
            if (HasGameBinaries())
            {
                LaunchOrReport(Options);
                return;
            }

            const FString Command = GetBuildCommandLine();
            LOG_ERROR("Standalone: the project's Game binaries are missing. Run: {}", *Command);
            ImGuiX::Notifications::NotifyError("Game binaries are missing. Run: {}", *Command);
            return;
        }

        ImGuiX::Notifications::NotifyInfo("Building the Game target for standalone play.");

        PendingOptions = Options;
        bLaunchWhenBuilt = true;
        BuildTool.Start("Building the game", BuildArguments());
    }

    void FStandaloneLauncher::Tick()
    {
        if (!bLaunchWhenBuilt || BuildTool.IsRunning())
        {
            return;
        }

        bLaunchWhenBuilt = false;
        if (const FString& Problem = BuildTool.GetProblem(); !Problem.IsEmpty())
        {
            LOG_ERROR("Standalone: the game did not build. {}", Problem);
            ImGuiX::Notifications::NotifyError("The game did not build. {}", Problem);
            return;
        }

        LaunchOrReport(PendingOptions);
    }

    void FStandaloneLauncher::Shutdown()
    {
        if (BuildTool.IsRunning())
        {
            LOG_WARN("Standalone: stopping the game build because the editor is shutting down.");
        }
        bLaunchWhenBuilt = false;
        BuildTool.Stop();
    }
}
