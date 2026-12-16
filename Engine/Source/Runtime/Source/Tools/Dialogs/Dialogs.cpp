#include "RuntimePCH.h"
#include "Dialogs.h"

#include "Core/CommandLine/CommandLine.h"
#include "Core/Engine/Engine.h"
#include "Log/Log.h"

namespace Lumina::Dialogs
{
    bool IsUnattended()
    {
        return Global::GIsHeadless || (Global::GCommandLine != nullptr && Global::GCommandLine->Has("unattended"));
    }

    EResult AnswerUnattended(ESeverity Severity, EType Type, const FString& Title, const FString& Message)
    {
        // Ok is the only answer a message offers, and every question takes the one that changes nothing.
        const EResult Answer = Type == EType::Ok ? EResult::Yes : (Type == EType::YesNo ? EResult::No : EResult::Cancel);
        if (Severity >= ESeverity::Error)
        {
            LOG_ERROR("Unattended dialog '{}' answered {}: {}", Title, Answer == EResult::Yes ? "Ok" : "No", Message);
        }
        else
        {
            LOG_WARN("Unattended dialog '{}' answered {}: {}", Title, Answer == EResult::Yes ? "Ok" : "No", Message);
        }
        return Answer;
    }
}
