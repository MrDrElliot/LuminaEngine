#include "PackageJob.h"

#include "Containers/StringFormat.h"
#include "Core/Engine/Engine.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Process/PlatformProcess.h"
#include "Platform/Time/PlatformTime.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    const char* LexToString(EPackageStage Stage)
    {
        switch (Stage)
        {
            case EPackageStage::Idle:      return "Idle";
            case EPackageStage::Building:  return "Building";
            case EPackageStage::Cooking:   return "Cooking";
            case EPackageStage::Staging:   return "Staging";
            case EPackageStage::Starting:  return "Starting";
            case EPackageStage::Succeeded: return "Succeeded";
            case EPackageStage::Failed:    return "Failed";
        }
        return "Idle";
    }

    FPackageJob::~FPackageJob()
    {
        Cook = {};
        if (Worker.Joinable())
        {
            Worker.RequestStop();
            Worker.Join();
        }
    }

    bool FPackageJob::IsRunning() const
    {
        const EPackageStage Now = GetStage();
        return Now != EPackageStage::Idle && Now != EPackageStage::Succeeded && Now != EPackageStage::Failed;
    }

    FString FPackageJob::GetError() const
    {
        if (GetStage() != EPackageStage::Failed)
        {
            return {};
        }
        return bCanceled ? FString("Canceled.") : Log.SummarizeErrors();
    }

    double FPackageJob::GetElapsedSeconds() const
    {
        return GetStage() == EPackageStage::Idle ? 0.0 : (IsRunning() ? PlatformTime::Seconds() : EndSeconds) - StartSeconds;
    }

    FString FPackageJob::GetProjectDirectory()
    {
        FStringView Directory = Global::GEngine->GetProjectPath();
        while (Directory.EndsWith("/"))
        {
            Directory = Directory.LeftChop(1);
        }
        return FString(Directory);
    }

    FString FPackageJob::GetDefaultOutputDirectory(bool bServer)
    {
        return Format("{}/Build/{}", GetProjectDirectory(), FProjectPackager::GetPackageName(Global::GEngine->GetProjectName(), bServer));
    }

    bool FPackageJob::Start(FPackageBuildOptions InOptions, FString& OutError)
    {
        if (IsRunning())
        {
            OutError = "A package is already being made.";
            return false;
        }
        if (Global::GEngine == nullptr || Global::GEngine->GetProjectName().IsEmpty())
        {
            OutError = "No project is open.";
            return false;
        }

        Options = Move(InOptions);
        Options.ProjectDirectory = GetProjectDirectory();
        ProjectName = FString(Global::GEngine->GetProjectName());
        PackageName = FProjectPackager::GetPackageName(ProjectName, Options.bServer);
        if (Options.OutputDirectory.IsEmpty())
        {
            Options.OutputDirectory = GetDefaultOutputDirectory(Options.bServer);
        }

        Executable.Reset();
        Log.Clear();
        CookResult = {};
        CookStep = {};
        bCanceled = false;
        StartSeconds = PlatformTime::Seconds();

        if (!Filesystem::MakeDirectoryTree(Options.OutputDirectory))
        {
            Log.Error(Format("the output folder {} could not be created", Options.OutputDirectory));
        }
        else if (!Options.bBuildExecutable || FProjectPackager::GatherMainThreadInputs(Options, Log))
        {
            Log.Info(Format("Packaging {} into {}", ProjectName, Options.OutputDirectory));
        }
        if (Log.HasErrors())
        {
            Finish(false);
            OutError = GetError();
            return false;
        }

        if (Options.bBuildExecutable)
        {
            StartWorker(EPackageStage::Building, [this](const FThreadStop& Stop) { return FProjectPackager::Build(Options, ProjectName, Log, Stop); });
        }
        else
        {
            StartCook();
        }
        return true;
    }

    void FPackageJob::Cancel()
    {
        if (!IsRunning())
        {
            return;
        }
        bCanceled = true;
        if (Worker.Joinable())
        {
            Worker.RequestStop();
            return;
        }
        Finish(false);
    }

    void FPackageJob::Tick()
    {
        if (GetStage() == EPackageStage::Cooking)
        {
            StepCook();
            return;
        }
        if (!Worker.Joinable() || !bWorkerDone.load())
        {
            return;
        }

        Worker.Join();
        if (bCanceled || !bWorkerSucceeded)
        {
            Finish(false);
        }
        else if (GetStage() == EPackageStage::Building)
        {
            StartCook();
        }
        else
        {
            Executable = FProjectPackager::GetExecutablePath(Options, PackageName);
            Finish(true);
        }
    }

    void FPackageJob::StartWorker(EPackageStage FirstStage, TFunction<bool(const FThreadStop&)> Work)
    {
        Stage = FirstStage;
        bWorkerDone = false;
        Worker = FThread([this, Work = Move(Work)](const FThreadStop& Stop)
        {
            bWorkerSucceeded = Work(Stop);
            bWorkerDone = true;
        });
    }

    void FPackageJob::StartCook()
    {
        Stage = EPackageStage::Cooking;
        FCookOptions CookOptions;
        CookOptions.bExtractScriptsAsLooseFiles = Options.bExtractScriptsAsLooseFiles;
        CookOptions.ExtraFiles                  = Options.ExtraFiles;
        CookOptions.ExtraDirectories            = Options.ExtraDirectories;
        Cook = FAssetCooker::Cook(FProjectPackager::GetPakPath(Options.OutputDirectory, PackageName), Move(CookOptions), Log, CookResult);
    }

    void FPackageJob::StepCook()
    {
        // Short enough to keep a focused editor usable, and long when nobody is looking, since those frames are throttled.
        constexpr double kFocusedSeconds = 0.012;
        constexpr double kUnwatchedSeconds = 0.25;
        const double Budget = Global::GIsHeadless || !Platform::IsProcessForeground() ? kUnwatchedSeconds : kFocusedSeconds;

        const double Deadline = PlatformTime::Seconds() + Budget;
        do
        {
            if (!Cook.Resume())
            {
                Cook = {};
                if (!CookResult.bSuccess || !Options.bBuildExecutable)
                {
                    Finish(CookResult.bSuccess);
                }
                else
                {
                    StartStaging();
                }
                return;
            }
            CookStep = Cook.Current();
        }
        while (!CookStep.bWaiting && PlatformTime::Seconds() < Deadline);
    }

    void FPackageJob::StartStaging()
    {
        StartWorker(EPackageStage::Staging, [this](const FThreadStop& Stop)
        {
            if (!FProjectPackager::Stage(Options, ProjectName, Log, Stop) || Stop.ShouldStop())
            {
                return false;
            }
            if (!Options.bCheckStart)
            {
                return true;
            }
            Stage = EPackageStage::Starting;
            return FProjectPackager::CheckStart(Options, ProjectName, Log, Stop);
        });
    }

    void FPackageJob::Finish(bool bSucceeded)
    {
        Cook = {};
        EndSeconds = PlatformTime::Seconds();
        Stage = bSucceeded ? EPackageStage::Succeeded : EPackageStage::Failed;

        const FString Outcome = bSucceeded ? Format("Packaged {} in {:.0f} s.", PackageName, GetElapsedSeconds())
            : bCanceled ? FString("Packaging was canceled.") : Format("Packaging {} failed.", PackageName);
        Log.Info(Outcome);
        if (Global::GIsHeadless)
        {
            return;
        }
        if (bSucceeded)
        {
            ImGuiX::Notifications::NotifySuccess("{}", Outcome);
        }
        else if (!bCanceled)
        {
            ImGuiX::Notifications::NotifyError("{} The packager window lists why.", Outcome);
        }
    }
}
