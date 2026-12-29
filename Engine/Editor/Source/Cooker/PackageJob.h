#pragma once

#include "Core/LuminaMacros.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"
#include "PackageStatus.h"
#include "ProjectPackager.h"

namespace Lumina
{
    // The one package an editor has going, which the packager window and MCP both start and watch. A process of its own makes it, so the editor stays free and outlives a cook that crashes.
    class EDITOR_API FPackageJob
    {
    public:
        LE_NO_COPYMOVE(FPackageJob);
        FPackageJob() = default;
        ~FPackageJob();

        // False with the reason when a package is already being made or there is no project to make one of.
        bool Start(FPackageBuildOptions InOptions, FString& OutError);

        // Kills the process with everything it started.
        void Cancel();

        // Once a frame on the main thread, where a package that ended is reported.
        void Tick();

        // The open project's folder without a trailing slash, and where its packages go unless told otherwise.
        static FString GetProjectDirectory();
        static FString GetDefaultOutputDirectory(bool bServer);

        NODISCARD bool IsRunning() const { return Worker.Joinable(); }
        NODISCARD FPackageStatus GetStatus() const;
        NODISCARD const FPackageLog& GetLog() const { return Log; }
        NODISCARD const FPackageBuildOptions& GetOptions() const { return Options; }
        NODISCARD double GetElapsedSeconds() const;

        // What a package comes to once its process has ended, which may have been before it finished.
        static FPackageStatus Conclude(FPackageStatus Last, int32 ExitCode, bool bCanceled, FStringView LogPath);

    private:
        FPackageBuildOptions Options;
        FString              RequestPath;
        FPackageLog          Log;

        // Replaced by the worker as messages arrive.
        mutable FMutex       StatusMutex;
        FPackageStatus       Status;

        FThread              Worker;
        TAtomic<bool>        bProcessEnded{false};
        int32                ExitCode = 0;
        bool                 bCanceled = false;
        double               StartSeconds = 0.0;
        double               EndSeconds = 0.0;
    };
}
