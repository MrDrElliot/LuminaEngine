#include "EditorPCH.h"

#include "Service/EditorService.h"

#include "Core/Application/Application.h"
#include "Core/CommandLine/CommandLine.h"
#include "Core/Engine/Engine.h"
#include "Core/Json/Json.h"
#include "Log/Log.h"
#include "Lumina.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Process/PlatformProcess.h"
#include "Platform/Socket/PlatformSocket.h"
#include "Platform/Time/PlatformTime.h"

namespace Lumina
{
    namespace EditorServiceInternal
    {
        constexpr FStringView kRecordName = "EditorService.json";
        constexpr int32       kRequestTimeoutMilliseconds = 10000;
        constexpr double      kIdleAfterSeconds = 5.0;
        constexpr int32       kIdleFrameRate = 4;

        bool ReadRecord(FStringView ProjectDirectory, FJsonValue& OutRecord)
        {
            FString Text;
            const FString Path = FEditorService::GetRecordPath(ProjectDirectory);
            return Filesystem::ReadFile(Text, Path.View()) && FJsonValue::Parse(Text.View(), OutRecord) && OutRecord.IsObject();
        }

        // A one shot JSON-RPC call over loopback, which is all a holder needs to be told to quit.
        bool PostToolCall(uint16 Port, FStringView Endpoint, FStringView Tool, FString& OutReply)
        {
            Platform::FSocketConnectionPtr Connection = Platform::ConnectSocket("127.0.0.1", Port, kRequestTimeoutMilliseconds);
            if (!Connection)
            {
                return false;
            }

            const FString Body = Lumina::Format(R"({{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{{"name":"{}","arguments":{{}}}}}})", Tool);
            const FString Request = Lumina::Format("POST {} HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                Endpoint, Port, Body.Len(), Body);

            const double Deadline = PlatformTime::Seconds() + kRequestTimeoutMilliseconds / 1000.0;
            int32 Sent = 0;
            while (Sent < Request.Len() && PlatformTime::Seconds() < Deadline)
            {
                Platform::ESocketResult Result = Platform::ESocketResult::Ok;
                Sent += Connection->Send(reinterpret_cast<const uint8*>(*Request) + Sent, Request.Len() - Sent, Result);
                if (Result == Platform::ESocketResult::Failed || Result == Platform::ESocketResult::Closed)
                {
                    return false;
                }
                if (Result == Platform::ESocketResult::WouldBlock)
                {
                    PlatformTime::SleepMilliseconds(1);
                }
            }

            uint8 Buffer[4096];
            while (PlatformTime::Seconds() < Deadline)
            {
                Platform::ESocketResult Result = Platform::ESocketResult::Ok;
                const int32 Read = Connection->Receive(Buffer, sizeof(Buffer), Result);
                if (Read > 0)
                {
                    OutReply.Append(FStringView(reinterpret_cast<const char*>(Buffer), Read));
                }
                if (Result == Platform::ESocketResult::Closed || Result == Platform::ESocketResult::Failed)
                {
                    break;
                }
                if (Result == Platform::ESocketResult::WouldBlock)
                {
                    PlatformTime::SleepMilliseconds(5);
                }
            }
            return !OutReply.IsEmpty();
        }
    }

    using namespace EditorServiceInternal;

    FString FEditorService::GetRecordPath(FStringView ProjectDirectory)
    {
        return FString(*Paths::Combine(ProjectDirectory, "Intermediates", kRecordName));
    }

    void FEditorService::Initialize()
    {
        IdleExitSeconds = (double)Global::GCommandLine->GetInt("idleexit").Get(0);
        MarkActivity();
    }

    void FEditorService::SetProjectDirectory(FStringView InProjectDirectory)
    {
        if (Paths::PathsEqual(InProjectDirectory, ProjectDirectory.View()))
        {
            return;
        }

        Retract();
        ProjectDirectory = FString(InProjectDirectory);
        WriteRecord();
    }

    void FEditorService::Publish(uint16 InPort, FStringView InEndpoint)
    {
        Port     = InPort;
        Endpoint = FString(InEndpoint);
        WriteRecord();
    }

    void FEditorService::Retract()
    {
        if (ProjectDirectory.IsEmpty())
        {
            return;
        }

        FJsonValue Record;
        if (ReadRecord(ProjectDirectory.View(), Record) && Record["ProcessId"].AsUInt32() == Platform::GetThisProcessId())
        {
            Filesystem::RemoveFile(GetRecordPath(ProjectDirectory.View()).View());
        }
    }

    void FEditorService::MarkActivity()
    {
        LastActivitySeconds.store(PlatformTime::Seconds(), std::memory_order_relaxed);
        if (Global::GEngine != nullptr)
        {
            Global::GEngine->WakeFrame();
        }
    }

    void FEditorService::Tick(double Now)
    {
        if (!Global::GIsHeadless)
        {
            return;
        }

        const double IdleSeconds = Now - LastActivitySeconds.load(std::memory_order_relaxed);
        Global::GEngine->SetIdleFrameRate(IdleSeconds >= kIdleAfterSeconds ? kIdleFrameRate : 0);

        if (IdleExitSeconds > 0.0 && !bIdleExitRequested && IdleSeconds >= IdleExitSeconds)
        {
            LOG_INFO("Editor service: no request in {} seconds, so the headless editor is quitting.", (int32)IdleExitSeconds);
            bIdleExitRequested = true;
            FApplication::RequestExit();
        }
    }

    bool FEditorService::AskHeadlessHolderToQuit(FStringView InProjectDirectory, uint32 OwnerId)
    {
        FJsonValue Record;
        if (!ReadRecord(InProjectDirectory, Record) || !Record["bHeadless"].AsBool() || Record["ProcessId"].AsUInt32() != OwnerId)
        {
            return false;
        }

        LOG_INFO("A headless editor (process {}) holds '{}', so it is asked to quit.", OwnerId, InProjectDirectory);

        FString Reply;
        if (!PostToolCall((uint16)Record["Port"].AsUInt32(), Record["Endpoint"].AsString("/mcp"), "editor.quit", Reply))
        {
            LOG_WARN("The headless editor did not answer on port {}.", Record["Port"].AsUInt32());
            return false;
        }

        // Unsaved changes keep it open, and its reply names them.
        if (Reply.Find("\"bQuitting\":true") == Constants::kIndexNone)
        {
            LOG_WARN("The headless editor refused to quit: {}", Reply);
            return false;
        }
        return true;
    }

    void FEditorService::WriteRecord() const
    {
        if (ProjectDirectory.IsEmpty() || Port == 0)
        {
            return;
        }

        const FJsonValue Record = FJsonValue::MakeObject(
        {
            { "ProcessId",     Platform::GetThisProcessId() },
            { "Port",          (uint32)Port },
            { "Endpoint",      Endpoint },
            { "bHeadless",     Global::GIsHeadless },
            { "Project",       ProjectDirectory },
            { "EngineVersion", LUMINA_VERSION },
            { "Executable",    Platform::GetCurrentProcessPath() },
        });

        const FString Path = GetRecordPath(ProjectDirectory.View());
        const FString Text = Record.ToString(2);
        if (!Filesystem::AtomicWriteFile(Path.View(), TSpan64<const uint8>(reinterpret_cast<const uint8*>(*Text), Text.Len())))
        {
            LOG_WARN("Editor service: could not write '{}', so a command line cannot find this editor.", Path);
        }
    }
}
