#pragma once

#include "AssetCooker.h"
#include "Containers/Function.h"
#include "Core/LuminaMacros.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"
#include "PackageLog.h"
#include "ProjectPackager.h"

namespace Lumina
{
    enum class EPackageStage : uint8
    {
        Idle,
        Building,
        Cooking,
        Staging,
        Starting,
        Succeeded,
        Failed,
    };

    EDITOR_API const char* LexToString(EPackageStage Stage);

    // The one package run an editor has going, which the packager window and MCP both start and watch.
    class EDITOR_API FPackageJob
    {
    public:
        LE_NO_COPYMOVE(FPackageJob);
        FPackageJob() = default;
        ~FPackageJob();

        // False with the reason when a run is already going or this project cannot be packaged.
        bool Start(FPackageBuildOptions InOptions, FString& OutError);

        // Kills the build tool or the game being checked, and drops the cook where it is.
        void Cancel();

        // The open project's folder without a trailing slash, and where its packages go unless told otherwise.
        static FString GetProjectDirectory();
        static FString GetDefaultOutputDirectory(bool bServer);

        // Once a frame on the main thread, where the cook does its work.
        void Tick();

        NODISCARD EPackageStage GetStage() const { return Stage.load(); }
        NODISCARD bool IsRunning() const;

        NODISCARD const FPackageLog& GetLog() const { return Log; }
        NODISCARD const FPackageBuildOptions& GetOptions() const { return Options; }
        NODISCARD const FCookResult& GetCookResult() const { return CookResult; }
        NODISCARD const FCookStep& GetCookStep() const { return CookStep; }

        // Empty until a run that builds one has succeeded.
        NODISCARD const FString& GetExecutable() const { return Executable; }

        // Why the last run failed, and empty while it is going or after it succeeded.
        NODISCARD FString GetError() const;
        NODISCARD double GetElapsedSeconds() const;

    private:
        void StartWorker(EPackageStage FirstStage, TFunction<bool(const FThreadStop&)> Work);
        void StartCook();
        void StepCook();
        void StartStaging();
        void Finish(bool bSucceeded);

        FPackageBuildOptions   Options;
        FString                ProjectName;
        FString                PackageName;
        FString                Executable;
        FPackageLog            Log;

        TGenerator<FCookStep>  Cook;
        FCookResult            CookResult;
        FCookStep              CookStep;

        FThread                Worker;
        TAtomic<bool>          bWorkerDone{false};
        bool                   bWorkerSucceeded = false;

        // Written by the worker too, as it moves from staging to the start check.
        TAtomic<EPackageStage> Stage{EPackageStage::Idle};
        bool                   bCanceled = false;
        double                 StartSeconds = 0.0;
        double                 EndSeconds = 0.0;
    };
}
