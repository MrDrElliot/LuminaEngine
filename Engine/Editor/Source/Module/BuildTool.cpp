#include "Module/BuildTool.h"

#include "Containers/StringFormat.h"
#include "Core/Progress/SlowTask.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Platform/Process/PlatformProcess.h"

namespace Lumina
{
    FString FBuildTool::Quote(FStringView Text)
    {
        FString Quoted = "\"";
        Quoted.Append(FString(Text).Replace("\"", "'"));
        if (Quoted.EndsWith("\\"))
        {
            Quoted.AppendChar(' ');
        }
        Quoted.AppendChar('"');
        return Quoted;
    }

    FString FBuildTool::GetTargetName(FStringView ProjectDirectory, FStringView ProjectName)
    {
        return Paths::Exists(Paths::Combine(ProjectDirectory, "Source", Format("{}.Target.cs", ProjectName))) ? FString(ProjectName) : FString("Lumina");
    }

    int32 FBuildTool::Run(const FString& Arguments, const TFunction<void(FStringView)>& OnLine, const FThreadStop& Stop)
    {
        FString Program = Paths::GetBuildToolScript();
        if (Program.IsEmpty())
        {
            Program = Paths::GetEngineInstallDirectory() + "/Binaries/DotNet/BuildTool/LuminaBuildTool" LUMINA_EXECUTABLE_EXT_NAME;
        }
        return Platform::RunProcessAndWaitCapture(UTF8_TO_TCHAR(*Program), UTF8_TO_TCHAR(*Arguments), UTF8_TO_TCHAR(*Paths::GetEngineInstallDirectory()), OnLine, 0, &Stop);
    }

    void FBuildTool::Start(FString Title, FString Arguments)
    {
        Stop();
        Problem.Reset();
        bRunning.store(true, std::memory_order_release);

        Worker = FThread([this, Title = Move(Title), Arguments = Move(Arguments)](const FThreadStop& Stop)
        {
            FScopedSlowTask Task(1.0f, *Title, *Arguments);
            LOG_INFO("[BuildTool] {}", Arguments);

            const int32 ExitCode = Run(Arguments, [this](FStringView Line)
            {
                constexpr FStringView kError = "error: ";
                if (Line.StartsWith(kError))
                {
                    LOG_ERROR("[BuildTool] {}", Line);
                    Problem.Append(Problem.IsEmpty() ? "" : "\n").Append(Line.Mid(kError.Len()));
                }
                else if (!Line.IsEmpty())
                {
                    LOG_INFO("[BuildTool] {}", Line);
                }
            }, Stop);

            if (ExitCode == 0)
            {
                Problem.Reset();
            }
            else if (Problem.IsEmpty())
            {
                Problem = ExitCode < 0 ? FString("The build tool could not be started.")
                    : Format("The build tool stopped with exit code {}. The log has what it printed.", ExitCode);
            }
            bRunning.store(false, std::memory_order_release);
        });
    }

    void FBuildTool::Stop()
    {
        if (Worker.Joinable())
        {
            Worker.RequestStop();
            Worker.Join();
        }
    }
}
