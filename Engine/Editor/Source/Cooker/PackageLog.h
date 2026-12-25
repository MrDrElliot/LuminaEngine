#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Threading/Thread.h"

namespace Lumina
{
    enum class EPackageLineKind : uint8
    {
        Info,
        Warning,
        Error,
    };

    struct FPackageLine
    {
        FString          Text;
        EPackageLineKind Kind = EPackageLineKind::Info;
    };

    // What a package run reports as it goes, from any thread. An error means the result is missing something, so the run fails once it has listed them all.
    class EDITOR_API FPackageLog
    {
    public:
        FPackageLog() = default;
        FPackageLog(const FPackageLog&) = delete;
        FPackageLog& operator=(const FPackageLog&) = delete;

        void Info(FStringView Message);
        void Warn(FStringView Message);
        void Error(FStringView Message);

        // A line another program printed, colored by how it reads. Only that program's exit code says whether it failed.
        void Output(FStringView Line);

        void Clear();

        NODISCARD bool HasErrors() const;
        NODISCARD int32 GetNumWarnings() const;

        // Every error line so far, or just the first few with a count of the rest.
        NODISCARD FString SummarizeErrors(int32 MaxLines = 8) const;

        // Hands Func the lines with the log held, so copy out anything needed afterward.
        template<typename TFunc>
        void Read(TFunc&& Func) const
        {
            FScopeLock Lock(Mutex);
            Func(Lines);
        }

        static EPackageLineKind Classify(FStringView Line);

    private:
        void Add(FString Text, EPackageLineKind Kind);

        mutable FMutex        Mutex;
        TVector<FPackageLine> Lines;
        int32                 NumErrors = 0;
        int32                 NumWarnings = 0;
    };
}
