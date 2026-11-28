#pragma once

#include "Agent/AgentToolset.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Threading/Sync.h"
#include "Core/Threading/Thread.h"
#include "Platform/Process/PlatformProcess.h"

#include <atomic>

#include "MCPPackageTools.generated.h"

namespace Lumina
{
    REFLECT()
    struct MCPEDITOR_API SPackageEmptyParams
    {
        GENERATED_BODY()
    };

    REFLECT()
    struct MCPEDITOR_API SPackageCookRootInfo
    {
        GENERATED_BODY()

        // An asset path, or a folder whose every asset is cooked.
        PROPERTY()
        FString Asset;

        PROPERTY()
        FString Chunk;
    };

    REFLECT()
    struct MCPEDITOR_API SPackageSettingsResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString ProjectName;

        PROPERTY()
        FString ProjectDirectory;

        // Where package.build writes when given no OutputDirectory.
        PROPERTY()
        FString DefaultOutputDirectory;

        PROPERTY()
        FString StartupMap;

        PROPERTY()
        TVector<SPackageCookRootInfo> CookRoots;
    };

    REFLECT()
    struct MCPEDITOR_API SPackageBuildParams
    {
        GENERATED_BODY()

        // Empty writes to <Project>/Build/<ProjectName>, or <ProjectName>Server for a server.
        PROPERTY()
        FString OutputDirectory;

        // Shipping, Development or Debug.
        PROPERTY()
        FString Configuration = "Development";

        // Off stops after the cook, leaving only the pak files.
        PROPERTY()
        bool bBuildExecutable = true;

        // Ship loose /Game files next to the exe rather than inside the pak.
        PROPERTY()
        bool bExtractScriptsAsLooseFiles = false;

        // Builds the headless dedicated server target, <ProjectName>Server, instead of the game.
        PROPERTY()
        bool bServer = false;

        // Windows64 or Linux64.
        PROPERTY()
        FString Platform = "Windows64";
    };

    REFLECT()
    struct MCPEDITOR_API SPackageChunkInfo
    {
        GENERATED_BODY()

        PROPERTY()
        FString Chunk;

        PROPERTY()
        FString PakPath;

        PROPERTY()
        int32 Assets = 0;

        PROPERTY()
        int64 Bytes = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SPackageStatusParams
    {
        GENERATED_BODY()

        // First log line to return, so a poll can ask only for what it has not seen.
        PROPERTY()
        int32 FromLine = 0;

        // Most log lines to return. The newest are kept when there are more.
        PROPERTY()
        int32 MaxLines = 60;

        // Only lines reporting an error or a warning.
        PROPERTY()
        bool bProblemsOnly = false;
    };

    REFLECT()
    struct MCPEDITOR_API SPackageStatusResult
    {
        GENERATED_BODY()

        // Idle, Cooking, Building, Succeeded or Failed.
        PROPERTY()
        FString Stage;

        PROPERTY()
        bool bFinished = false;

        PROPERTY()
        bool bSuccess = false;

        PROPERTY()
        FString Error;

        PROPERTY()
        FString Configuration;

        PROPERTY()
        FString OutputDirectory;

        // The packaged game, once the build has copied it.
        PROPERTY()
        FString Executable;

        PROPERTY()
        int32 AssetsCooked = 0;

        PROPERTY()
        TVector<SPackageChunkInfo> Chunks;

        PROPERTY()
        float ElapsedSeconds = 0.0f;

        PROPERTY()
        int32 LogLineCount = 0;

        PROPERTY()
        int32 Errors = 0;

        PROPERTY()
        int32 Warnings = 0;

        PROPERTY()
        TVector<FString> Log;
    };

    REFLECT()
    enum class EPackageRunAction : uint8
    {
        Launch,
        Stop,
        Status,
    };

    REFLECT()
    struct MCPEDITOR_API SPackageRunParams
    {
        GENERATED_BODY()

        PROPERTY()
        EPackageRunAction Action = EPackageRunAction::Status;

        // Launch only. Empty runs the executable the last package.build produced.
        PROPERTY()
        FString Executable;

        // Launch only. Game command line, such as -benchmark -frames=600 to run a timed pass and quit.
        PROPERTY()
        FString Arguments;

        // Most lines of the game's log to return, newest kept.
        PROPERTY()
        int32 MaxLines = 40;

        // Only lines reporting an error or a warning.
        PROPERTY()
        bool bProblemsOnly = false;
    };

    REFLECT()
    struct MCPEDITOR_API SPackageRunResult
    {
        GENERATED_BODY()

        PROPERTY()
        bool bRunning = false;

        PROPERTY()
        int32 ProcessId = 0;

        // Valid once bRunning is false.
        PROPERTY()
        int32 ExitCode = 0;

        PROPERTY()
        float ElapsedSeconds = 0.0f;

        PROPERTY()
        FString Executable;

        PROPERTY()
        FString LogPath;

        PROPERTY()
        int32 Errors = 0;

        PROPERTY()
        int32 Warnings = 0;

        PROPERTY()
        TVector<FString> Log;
    };

    namespace MCP
    {
        enum class EPackageStage : uint8
        {
            Idle,
            Cooking,
            Building,
            Succeeded,
            Failed,
        };

        struct MCPEDITOR_API FPackageSession
        {
            FMutex Mutex;
            TVector<FString> Lines;
            int32 Errors = 0;
            int32 Warnings = 0;

            std::atomic<EPackageStage> Stage{ EPackageStage::Idle };
            FString Error;
            FString Configuration;
            FString OutputDirectory;
            FString Executable;
            int32 AssetsCooked = 0;
            TVector<SPackageChunkInfo> Chunks;
            double StartSeconds = 0.0;
            std::atomic<double> EndSeconds{ 0.0 };

            FThread Worker;

            void Append(FStringView Line);
            void Finish(bool bSucceeded, const FString& InError);
        };

        struct MCPEDITOR_API FPackageGameSession
        {
            Platform::FProcessHandle Process;
            FString Executable;
            FString LogPath;
            double StartSeconds = 0.0;
            double EndSeconds = 0.0;
            int64 PreLaunchLogSize = -1;
            int64 PreLaunchLogModifyTime = 0;
            bool bLockedOntoLog = false;
            uint64 ScannedLogBytes = 0;
            int32 Errors = 0;
            int32 Warnings = 0;

            // Kills the game if it still runs and releases its handle, keeping the id and exit code Status reports. True when it killed a live game.
            bool Close();

            // Tallies new Errors/Warnings, ignoring a leftover log from the previous run and restarting the cursor if the file gets replaced.
            void ScanNewLogLines();
        };

        // Owned by FMCPEditorModule, which shuts it down before the DLL unloads.
        struct FPackageToolsState
        {
            FPackageSession Build;
            FPackageGameSession Game;

            void Shutdown();
        };
    }

    // Packaging the open project as a standalone game.
    REFLECT(NoCSharp)
    class MCPEDITOR_API CPackageToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // Report the open project's startup map and cook roots. Assets named in C# string literals, and every asset in a content folder a script names, are cooked too.
        FUNCTION(ReadOnly)
        static FString Settings(const SPackageEmptyParams& Params, SPackageSettingsResult& Result);

        // Package the open project as a standalone game, cooking to pak files now and building the executable in the background. Poll package.status until bFinished.
        FUNCTION()
        static FString Build(const SPackageBuildParams& Params, SPackageStatusResult& Result);

        // Report how the last package.build is going, with its log. Pass the last LogLineCount as FromLine to read only new lines.
        FUNCTION(ReadOnly)
        static FString Status(const SPackageStatusParams& Params, SPackageStatusResult& Result);

        // Launch a packaged game as its own process, replacing one launched earlier, Stop it, or report its Status, exit code and log tail. -benchmark -frames=600 in Arguments plays a timed pass and quits.
        FUNCTION()
        static FString Run(const SPackageRunParams& Params, SPackageRunResult& Result);
    };
}
