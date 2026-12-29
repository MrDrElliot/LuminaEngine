#pragma once

#include <atomic>

#include "Containers/Function.h"
#include "Containers/String.h"
#include "Core/Threading/Thread.h"

namespace Lumina
{
    // Runs the build tool's commands one at a time on a thread of their own, with what they print going to the log.
    class EDITOR_API FBuildTool
    {
    public:

        FBuildTool() = default;
        ~FBuildTool() { Stop(); }
        LE_NO_COPYMOVE(FBuildTool);

        // Text as one argument, since a batch file cannot take a quote inside one and a last backslash would escape the closing one.
        NODISCARD static FString Quote(FStringView Text);

        // What to build for a project, which without C++ of its own runs on the engine's target.
        NODISCARD static FString GetTargetName(FStringView ProjectDirectory, FStringView ProjectName);

        // Waits for the command and gives its exit code. An installed engine's tool can only start new projects.
        static int32 Run(const FString& Arguments, const TFunction<void(FStringView)>& OnLine, const FThreadStop& Stop);

        void Start(FString Title, FString Arguments);
        void Stop();

        NODISCARD bool IsRunning() const { return bRunning.load(std::memory_order_acquire); }

        // Why the last command failed, or nothing if it worked. Read once it is no longer running.
        NODISCARD const FString& GetProblem() const { return Problem; }

    private:

        FThread             Worker;
        std::atomic<bool>   bRunning{ false };
        FString             Problem;
    };
}
