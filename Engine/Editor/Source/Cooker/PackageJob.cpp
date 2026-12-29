#include "PackageJob.h"

#include "Containers/StringFormat.h"
#include "Core/Engine/Engine.h"
#include "Core/Json/Json.h"
#include "Core/Object/Package/Package.h"
#include "LuminaEditor.h"
#include "Module/BuildTool.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Process/PlatformProcess.h"
#include "Platform/Time/PlatformTime.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/EditorToolHost.h"

namespace Lumina
{
    namespace
    {
        constexpr FStringView kProcessLogName = "Package";

        // The process reads assets from disk, so it cannot see what is only changed in memory here.
        void WarnAboutUnsavedAssets(FPackageLog& Log)
        {
            const FEditorToolHost* Host = Global::GEditorEngine->GetToolHost();
            for (const CPackage* Package : Host != nullptr ? Host->GatherUnsavedPackages() : FEditorEngine::GatherDirtyPackages())
            {
                Log.Warn(Format("{} has unsaved changes, so it is packaged as it was last saved", Package->GetName()));
            }
        }
    }

    FPackageJob::~FPackageJob()
    {
        if (Worker.Joinable())
        {
            Worker.RequestStop();
            Worker.Join();
            Filesystem::RemoveFile(RequestPath);
        }
    }

    FString FPackageJob::GetProjectDirectory()
    {
        return FString(Paths::TrimTrailingSeparators(Global::GEngine->GetProjectPath()));
    }

    FString FPackageJob::GetDefaultOutputDirectory(bool bServer)
    {
        return Format("{}/Build/{}", GetProjectDirectory(), FProjectPackager::GetPackageName(Global::GEngine->GetProjectName(), bServer));
    }

    FPackageStatus FPackageJob::GetStatus() const
    {
        FScopeLock Lock(StatusMutex);
        return Status;
    }

    double FPackageJob::GetElapsedSeconds() const
    {
        return (IsRunning() ? PlatformTime::Seconds() : EndSeconds) - StartSeconds;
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
        if (Options.OutputDirectory.IsEmpty())
        {
            Options.OutputDirectory = GetDefaultOutputDirectory(Options.bServer);
        }

        const FString Request = Options.ToJson().ToString(2);
        RequestPath = Format("{}/Intermediates/Package-{}.json", GetProjectDirectory(), Platform::GetThisProcessId());
        if (!Filesystem::AtomicWriteFile(RequestPath, TSpan64<const uint8>(reinterpret_cast<const uint8*>(*Request), Request.Len())))
        {
            OutError = Format("{} could not be written.", RequestPath);
            return false;
        }

        Log.Clear();
        WarnAboutUnsavedAssets(Log);
        Status = {};
        Status.Stage = EPackageStage::Opening;
        bCanceled = false;
        bProcessEnded = false;
        StartSeconds = PlatformTime::Seconds();

        // This editor's own program, so what makes the package always matches what is open.
        const FString Arguments = Format("--Project={} --package={} --headless --logfile={}",
            FBuildTool::Quote(Global::GEngine->GetProjectFile()), FBuildTool::Quote(RequestPath), kProcessLogName);
        Worker = FThread([this, Program = Platform::GetCurrentProcessPath(), Arguments](const FThreadStop& Stop)
        {
            ExitCode = Platform::RunProcessAndWaitCapture(UTF8_TO_TCHAR(*Program), UTF8_TO_TCHAR(*Arguments), UTF8_TO_TCHAR(*Paths::GetEngineInstallDirectory()),
                [this](FStringView Output)
                {
                    FScopeLock Lock(StatusMutex);
                    PackageMessages::Read(Output, Log, Status);
                }, 0, &Stop);
            bProcessEnded = true;
        });
        return true;
    }

    void FPackageJob::Cancel()
    {
        if (IsRunning())
        {
            bCanceled = true;
            Worker.RequestStop();
        }
    }

    FPackageStatus FPackageJob::Conclude(FPackageStatus Last, int32 ExitCode, bool bCanceled, FStringView LogPath)
    {
        if (bCanceled)
        {
            Last.Error = "Canceled.";
        }
        else if (Last.Stage != EPackageStage::Failed && (Last.Stage != EPackageStage::Succeeded || ExitCode != 0))
        {
            Last.Error = Format("The packaging process stopped with exit code {} while it was {}. {} has its last words.", ExitCode, LexToString(Last.Stage), LogPath);
        }
        else
        {
            return Last;
        }
        Last.Stage = EPackageStage::Failed;
        Last.Executable.Reset();
        return Last;
    }

    void FPackageJob::Tick()
    {
        if (!IsRunning() || !bProcessEnded.load())
        {
            return;
        }

        Worker.Join();
        Filesystem::RemoveFile(RequestPath);
        EndSeconds = PlatformTime::Seconds();
        Status = Conclude(Move(Status), ExitCode, bCanceled, Format("{}/Logs/{}.log", GetProjectDirectory(), kProcessLogName));

        const FString Name = FProjectPackager::GetPackageName(Global::GEngine->GetProjectName(), Options.bServer);
        if (Status.Stage == EPackageStage::Succeeded)
        {
            ImGuiX::Notifications::NotifySuccess("Packaged {} in {:.0f} s.", Name, GetElapsedSeconds());
        }
        else if (!bCanceled)
        {
            ImGuiX::Notifications::NotifyError("Packaging {} failed. The packager window lists why.", Name);
        }
    }
}
