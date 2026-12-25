#include "PackageLog.h"

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Log/Log.h"

namespace Lumina
{
    void FPackageLog::Add(FString Text, EPackageLineKind Kind)
    {
        FScopeLock Lock(Mutex);
        Lines.Add(FPackageLine{ Move(Text), Kind });
    }

    void FPackageLog::Info(FStringView Message)
    {
        LOG_INFO("[Package] {}", Message);
        Add(FString(Message), EPackageLineKind::Info);
    }

    void FPackageLog::Warn(FStringView Message)
    {
        LOG_WARN("[Package] {}", Message);
        Add(Format("[warn] {}", Message), EPackageLineKind::Warning);
        FScopeLock Lock(Mutex);
        ++NumWarnings;
    }

    void FPackageLog::Error(FStringView Message)
    {
        LOG_ERROR("[Package] {}", Message);
        Add(Format("[error] {}", Message), EPackageLineKind::Error);
        FScopeLock Lock(Mutex);
        ++NumErrors;
    }

    void FPackageLog::Output(FStringView Line)
    {
        LOG_INFO("[Package] | {}", Line);
        Add(Format("  | {}", Line), Classify(Line));
    }

    void FPackageLog::Clear()
    {
        FScopeLock Lock(Mutex);
        Lines.Reset();
        NumErrors = 0;
        NumWarnings = 0;
    }

    bool FPackageLog::HasErrors() const
    {
        FScopeLock Lock(Mutex);
        return NumErrors > 0;
    }

    int32 FPackageLog::GetNumWarnings() const
    {
        FScopeLock Lock(Mutex);
        return NumWarnings;
    }

    FString FPackageLog::SummarizeErrors(int32 MaxLines) const
    {
        FScopeLock Lock(Mutex);
        FString Summary;
        int32 Found = 0;
        for (const FPackageLine& Line : Lines)
        {
            if (Line.Kind == EPackageLineKind::Error && Found++ < MaxLines)
            {
                Summary += Summary.IsEmpty() ? "" : "\n";
                Summary += Line.Text;
            }
        }
        if (Found > MaxLines)
        {
            Summary += Format("\nand {} more, listed in the log", Found - MaxLines);
        }
        return Summary;
    }

    EPackageLineKind FPackageLog::Classify(FStringView Line)
    {
        FString Lower(Line);
        for (char& Character : Lower)
        {
            Character = Character >= 'A' && Character <= 'Z' ? static_cast<char>(Character - 'A' + 'a') : Character;
        }
        const auto HasAny = [&Lower](std::initializer_list<const char*> Phrases)
        {
            return Algo::AnyOf(Phrases, [&Lower](const char* Phrase) { return Lower.Find(Phrase) != Constants::kIndexNone; });
        };

        // Asked first, since a warning may well mention something that failed.
        if (HasAny({ "warning:", " warning c", " warning lnk", "[warn" }))
        {
            return EPackageLineKind::Warning;
        }
        if (HasAny({ "error:", " error c", " error lnk", "fatal error", "failed", "[error" }))
        {
            return EPackageLineKind::Error;
        }
        return EPackageLineKind::Info;
    }
}
