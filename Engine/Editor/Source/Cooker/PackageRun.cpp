#include "PackageRun.h"

#include "Containers/StringFormat.h"
#include "Core/Application/Application.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/ProjectClass.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Time/PlatformTime.h"

namespace Lumina
{
    FPackageRun::FPackageRun(FString Request)
        : RequestPath(Move(Request))
        , StartSeconds(PlatformTime::Seconds())
    {
    }

    FPackageRun::~FPackageRun()
    {
        // The cook uses the steps, so it goes first.
        Cook = {};
        if (Worker.Joinable())
        {
            Worker.RequestStop();
            Worker.Join();
        }
    }

    void FPackageRun::Tick()
    {
        switch (Stage.load())
        {
            case EPackageStage::Opening:   Start(); break;
            case EPackageStage::Cooking:   StepCook(); break;
            case EPackageStage::Succeeded:
            case EPackageStage::Failed:    return;
            default:                       FinishWorker(); break;
        }
        Report();

        // Only the cook works in the frame loop, and the rest merely waits for a worker.
        constexpr int32 kWaitingFrameRate = 20;
        Global::GEngine->SetIdleFrameRate(Stage.load() == EPackageStage::Cooking ? 0 : kWaitingFrameRate);
    }

    void FPackageRun::Start()
    {
        FString Request;
        FString Problem;
        if (!Filesystem::ReadFile(Request, RequestPath))
        {
            Problem = Format("the request {} could not be read", RequestPath);
        }
        else if (!FPackageBuildOptions::Parse(Request, Options, Problem))
        {
            Problem = Format("the request {} was refused, since {}", RequestPath, Problem);
        }
        else if (Global::GEngine->GetProjectName().IsEmpty())
        {
            Problem = "the project could not be opened";
        }
        if (!Problem.IsEmpty())
        {
            Log.Error(Problem);
            Finish(false);
            return;
        }

        Options.ProjectDirectory = FString(Paths::TrimTrailingSeparators(Global::GEngine->GetProjectPath()));
        ProjectName = FString(Global::GEngine->GetProjectName());
        PackageName = FProjectPackager::GetPackageName(ProjectName, Options.bServer);
        if (Options.OutputDirectory.IsEmpty())
        {
            Options.OutputDirectory = Format("{}/Build/{}", Options.ProjectDirectory, PackageName);
        }

        if (!Filesystem::MakeDirectoryTree(Options.OutputDirectory))
        {
            Log.Error(Format("the output folder {} could not be created", Options.OutputDirectory));
        }
        // Known before a long build, unless a packaging step may still add assets of its own.
        else if (Global::GEngine->GetCookRoots().IsEmpty() && FindProjectClasses<CPackageStep>().IsEmpty())
        {
            Log.Error(kNothingToCook);
        }
        else if (Options.bBuildExecutable && !DotNet::GatherScriptUnitsForPackaging(Scripts))
        {
            const Logging::FLogQueue& Messages = Logging::GetConsoleLogQueue();
            for (int32 i = 0; i < Messages.Num(); ++i)
            {
                if (Messages[i].Level >= ELogLevel::Error)
                {
                    Log.Output(Messages[i].Message);
                }
            }
            Log.Error("the project's C# scripts do not compile");
        }
        if (Log.HasErrors())
        {
            Finish(false);
            return;
        }

        Log.Info(Format("Packaging {} into {}", ProjectName, Options.OutputDirectory));
        if (Options.bBuildExecutable)
        {
            StartWorker(EPackageStage::Building, [this](const FThreadStop& Stop) { return FProjectPackager::Build(Options, ProjectName, Log, Stop); });
        }
        else
        {
            StartCook();
        }
    }

    void FPackageRun::StartWorker(EPackageStage FirstStage, TFunction<bool(const FThreadStop&)> Work)
    {
        Stage = FirstStage;
        bWorkerDone = false;
        Worker = FThread([this, Work = Move(Work)](const FThreadStop& Stop)
        {
            bWorkerSucceeded = Work(Stop);
            bWorkerDone = true;
        });
    }

    void FPackageRun::FinishWorker()
    {
        if (!bWorkerDone.load())
        {
            return;
        }

        Worker.Join();
        if (!bWorkerSucceeded)
        {
            Finish(false);
        }
        else if (Stage.load() == EPackageStage::Building)
        {
            StartCook();
        }
        else
        {
            Complete();
        }
    }

    void FPackageRun::StartCook()
    {
        Stage = EPackageStage::Cooking;

        SPackageInfo Package;
        Package.OutputDirectory = Options.OutputDirectory;
        Package.Executable      = Options.bBuildExecutable ? FProjectPackager::GetExecutablePath(Options, PackageName) : FString();
        Package.Platform        = FString(FPackagePlatformRules::For(Options.Platform).Name);
        Package.Configuration   = Options.BuildConfiguration;
        Package.bServer         = Options.bServer;
        Steps = MakeUnique<FPackageSteps>(Move(Package), Log);

        FCookOptions CookOptions;
        CookOptions.Steps                       = Steps.Get();
        CookOptions.bExtractScriptsAsLooseFiles = Options.bExtractScriptsAsLooseFiles;
        CookOptions.ExtraFiles                  = Options.ExtraFiles;
        CookOptions.ExtraDirectories            = Options.ExtraDirectories;
        Cook = FAssetCooker::Cook(FProjectPackager::GetPakPath(Options.OutputDirectory, PackageName), Move(CookOptions), Log, CookResult);
    }

    void FPackageRun::StepCook()
    {
        constexpr double kFrameSeconds = 0.25;
        const double Deadline = PlatformTime::Seconds() + kFrameSeconds;
        do
        {
            if (!Cook.Resume())
            {
                Cook = {};
                if (!CookResult.bSuccess)
                {
                    Finish(false);
                }
                else if (Options.bBuildExecutable)
                {
                    StartStaging();
                }
                else
                {
                    Complete();
                }
                return;
            }
            CookStep = Cook.Current();
        }
        while (!CookStep.bWaiting && PlatformTime::Seconds() < Deadline);
    }

    void FPackageRun::StartStaging()
    {
        StartWorker(EPackageStage::Staging, [this](const FThreadStop& Stop)
        {
            if (!FProjectPackager::Stage(Options, ProjectName, Scripts, Log, Stop) || Stop.ShouldStop())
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

    void FPackageRun::Complete()
    {
        Steps->Packaged();
        Finish(!Log.HasErrors());
    }

    void FPackageRun::Finish(bool bSucceeded)
    {
        Cook = {};
        Steps.Reset();
        Stage = bSucceeded ? EPackageStage::Succeeded : EPackageStage::Failed;
        Log.Info(bSucceeded ? Format("Packaged {} in {:.0f} s.", PackageName, PlatformTime::Seconds() - StartSeconds) : Format("Packaging {} failed.", PackageName));
        FApplication::RequestExit(bSucceeded ? 0 : 1);
    }

    void FPackageRun::Report()
    {
        Log.Read([this](const TVector<FPackageLine>& Lines)
        {
            for (; LinesSent < Lines.Num(); ++LinesSent)
            {
                PackageMessages::Send(PackageMessages::Write(Lines[LinesSent]));
            }
        });

        FPackageStatus Status;
        Status.Stage        = Stage.load();
        Status.AssetsDone   = CookStep.AssetsDone;
        Status.AssetsTotal  = CookStep.AssetsTotal;
        Status.AssetsCooked = CookResult.NumAssetsCooked;
        Status.Chunks       = CookResult.Chunks;
        if (Status.Stage == EPackageStage::Failed)
        {
            Status.Error = Log.SummarizeErrors();
        }
        else if (Status.Stage == EPackageStage::Succeeded && Options.bBuildExecutable)
        {
            Status.Executable = FProjectPackager::GetExecutablePath(Options, PackageName);
        }

        if (FString Message = PackageMessages::Write(Status); Message != StatusSent)
        {
            PackageMessages::Send(Message);
            StatusSent = Move(Message);
        }
    }
}
