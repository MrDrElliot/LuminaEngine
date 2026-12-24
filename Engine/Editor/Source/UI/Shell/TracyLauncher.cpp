#include "TracyLauncher.h"

#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Process/PlatformProcess.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    void LaunchTracyProfiler()
    {
        const FString& EngineRoot = Paths::GetEngineInstallDirectory();
        if (EngineRoot.IsEmpty())
        {
            ImGuiX::Notifications::NotifyError("Cannot locate Tracy: the engine install directory is unresolved.");
            return;
        }

        const FString FullPath = EngineRoot + "/External/Tracy/tracy-profiler.exe";

        // ShellExecute on a missing exe reports nothing, which is how this looked like it worked.
        if (!Filesystem::Exists(FullPath))
        {
            LOG_ERROR("Tracy profiler not found at '{}'.", *FullPath);
            ImGuiX::Notifications::NotifyError("Tracy not found at {0}", FullPath);
            return;
        }

        // LaunchProcess returns the system error, so a failed launch can say why.
        const int Result = Platform::LaunchProcess(UTF8_TO_TCHAR(*FullPath));
        if (Result != 0)
        {
            LOG_ERROR("Failed to launch Tracy at '{}' (system error {}).", *FullPath, Result);
            ImGuiX::Notifications::NotifyError("Failed to launch Tracy (system error {0}).", Result);
            return;
        }

        ImGuiX::Notifications::NotifySuccess("Tracy profiler launched.");
    }
}
