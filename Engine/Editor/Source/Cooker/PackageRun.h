#pragma once

#include "Containers/Function.h"
#include "Core/LuminaMacros.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"
#include "PackageStatus.h"
#include "PackageSteps.h"
#include "ProjectPackager.h"

namespace Lumina
{
    // Makes one package and ends the process it runs in, an editor with no window that LuminaBuildTool or another editor started for it.
    class EDITOR_API FPackageRun
    {
    public:
        LE_NO_COPYMOVE(FPackageRun);

        // Request is a file holding the options, as FPackageBuildOptions writes them.
        explicit FPackageRun(FString Request);
        ~FPackageRun();

        // Once a frame on the main thread, where the cook does its work.
        void Tick();

    private:
        void Start();
        void StartWorker(EPackageStage FirstStage, TFunction<bool(const FThreadStop&)> Work);
        void FinishWorker();
        void StartCook();
        void StepCook();
        void StartStaging();
        void Complete();
        void Finish(bool bSucceeded);

        // Sends what is new since the last frame.
        void Report();

        FString                RequestPath;
        FPackageBuildOptions   Options;
        TVector<DotNet::FPackagedScriptUnit> Scripts;
        FString                ProjectName;
        FString                PackageName;
        FPackageLog            Log;
        double                 StartSeconds = 0.0;

        // Held for the whole run, so a step can keep what it learned while cooking until the package is finished.
        TUniquePtr<FPackageSteps> Steps;

        TGenerator<FCookStep>  Cook;
        FCookResult            CookResult;
        FCookStep              CookStep;

        FThread                Worker;
        TAtomic<bool>          bWorkerDone{false};
        bool                   bWorkerSucceeded = false;

        // Written by the worker too, as it moves from staging to the start check.
        TAtomic<EPackageStage> Stage{EPackageStage::Opening};

        int32                  LinesSent = 0;
        FString                StatusSent;
    };
}
