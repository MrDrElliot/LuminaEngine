#pragma once

#include "AssetCooker.h"
#include "PackageLog.h"

namespace Lumina
{
    class FJsonValue;

    enum class EPackageStage : uint8
    {
        Idle,
        Opening,
        Building,
        Cooking,
        Staging,
        Starting,
        Succeeded,
        Failed,
    };

    EDITOR_API const char* LexToString(EPackageStage Stage);

    // How far a package is and what it made.
    struct EDITOR_API FPackageStatus
    {
        EPackageStage             Stage        = EPackageStage::Idle;
        int32                     AssetsDone   = 0;
        int32                     AssetsTotal  = 0;
        int32                     AssetsCooked = 0;

        // Empty until a package that builds one has succeeded.
        FString                   Executable;

        // Why it failed, and empty until it has.
        FString                   Error;
        TVector<FCookChunkResult> Chunks;

        NODISCARD bool IsFinished() const { return Stage == EPackageStage::Succeeded || Stage == EPackageStage::Failed; }
        NODISCARD bool IsRunning() const { return Stage != EPackageStage::Idle && !IsFinished(); }
    };

    // What the packaging process prints for whoever started it, a line each, told from the engine's own log by how it begins.
    namespace PackageMessages
    {
        EDITOR_API FString Write(const FPackageLine& Line);
        EDITOR_API FString Write(const FPackageStatus& Status);

        // Adds a reported line to Log or replaces Status. False for output that is no message.
        EDITOR_API bool Read(FStringView Output, FPackageLog& Log, FPackageStatus& Status);

        EDITOR_API void Send(const FString& Message);
    }
}
