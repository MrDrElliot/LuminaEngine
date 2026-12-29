#include "RuntimePCH.h"
#include "SaveStorage.h"

#include "SaveGameLibrary.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ProjectClass.h"
#include "Core/Object/ScriptClass.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Time/PlatformTime.h"
#include "Scripting/DotNet/DotNetHost.h"

namespace Lumina
{
    void CSaveStorage::OnWrite(const SSaveRequest& Request)
    {
        const FString Path = SaveGame::GetSlotFilePath(Request.SlotName, Request.UserIndex);
        Filesystem::MakeParentDirectoryTree(Path);

        // Through a temporary file, so a crash mid-save leaves the previous save intact.
        const bool bWritten = !Path.IsEmpty() && Filesystem::AtomicWriteFile(Path, Request.Bytes);
        if (bWritten)
        {
            LOG_INFO("Saved game slot '{}' to {} ({} bytes).", Request.SlotName, Path, Request.Bytes.Num());
        }
        else
        {
            LOG_ERROR("Could not write the save game to '{}'.", Path);
        }
        Finish(Request.Id, bWritten);
    }

    void CSaveStorage::OnRead(const SSaveRequest& Request)
    {
        const FString Path = SaveGame::GetSlotFilePath(Request.SlotName, Request.UserIndex);
        if (Path.IsEmpty() || !Filesystem::IsFile(Path))
        {
            Finish(Request.Id, false);
            return;
        }

        TVector<uint8> Bytes;
        if (!Filesystem::ReadFile(Bytes, Path))
        {
            LOG_ERROR("Could not read the save game at {}.", Path);
            Finish(Request.Id, false);
            return;
        }
        FinishRead(Request.Id, Bytes);
    }

    void CSaveStorage::OnDelete(const SSaveRequest& Request)
    {
        const FString Path = SaveGame::GetSlotFilePath(Request.SlotName, Request.UserIndex);
        Finish(Request.Id, !Path.IsEmpty() && Filesystem::IsFile(Path) && Filesystem::RemoveFile(Path));
    }

    void CSaveStorage::OnList(const SSaveRequest& Request)
    {
        TVector<TPair<int64, FString>> Found;
        const FString Directory = SaveGame::GetSaveGameDirectory(Request.UserIndex);
        if (Filesystem::IsDirectory(Directory))
        {
            Filesystem::IterateDirectory(Directory, [&Found](const Filesystem::FDirectoryEntry& Entry)
            {
                if (!Entry.IsDirectory() && Entry.Name.Len() > SaveGame::kSlotExtension.Len() && Entry.Name.EndsWith(SaveGame::kSlotExtension))
                {
                    Found.Add({ Entry.LastModifyTime, FString(Entry.Name.LeftChop(SaveGame::kSlotExtension.Len())) });
                }
            });
        }

        Algo::Sort(Found, [](const auto& A, const auto& B) { return A.Key > B.Key; });
        for (const auto& [ModifyTime, SlotName] : Found)
        {
            AddSlotName(Request.Id, SlotName);
        }
        Finish(Request.Id, true);
    }

    void CSaveStorage::Finish(uint32 Request, bool bSucceeded)
    {
        FScopeLock Lock(Mutex);
        if (const TSharedPtr<FSaveTicket>* Ticket = Waiting.Find(Request))
        {
            (*Ticket)->bSucceeded = bSucceeded;
            (*Ticket)->bAnswered.store(true, std::memory_order_release);
            Waiting.Remove(Request);
        }
    }

    void CSaveStorage::FinishRead(uint32 Request, const TVector<uint8>& Bytes)
    {
        {
            FScopeLock Lock(Mutex);
            if (const TSharedPtr<FSaveTicket>* Ticket = Waiting.Find(Request))
            {
                (*Ticket)->Bytes = Bytes;
            }
        }
        Finish(Request, true);
    }

    void CSaveStorage::AddSlotName(uint32 Request, const FString& SlotName)
    {
        FScopeLock Lock(Mutex);
        if (const TSharedPtr<FSaveTicket>* Ticket = Waiting.Find(Request))
        {
            (*Ticket)->SlotNames.Add(SlotName);
        }
    }

    TSharedPtr<const FSaveTicket> CSaveStorage::Ask(ESaveStorageAction Action, SSaveRequest Request)
    {
        const TSharedPtr<FSaveTicket> Ticket = MakeShared<FSaveTicket>();
        Ticket->Action = Action;
        {
            FScopeLock Lock(Mutex);
            Request.Id = ++LastId;
            Waiting.Add(Request.Id, Ticket);
        }

        const uint32 Outer = Current;
        Current = Request.Id;
        switch (Action)
        {
            case ESaveStorageAction::Write:  OnWrite(Request);  break;
            case ESaveStorageAction::Read:   OnRead(Request);   break;
            case ESaveStorageAction::Delete: OnDelete(Request); break;
            case ESaveStorageAction::List:   OnList(Request);   break;
        }
        Current = Outer;
        return Ticket;
    }

    bool CSaveStorage::IsWriting()
    {
        FScopeLock Lock(Mutex);
        return Algo::AnyOf(Waiting, [](const auto& Entry) { return Entry.Value->Action == ESaveStorageAction::Write; });
    }

    void CSaveStorage::FailAll()
    {
        TVector<uint32> Requests;
        {
            FScopeLock Lock(Mutex);
            Waiting.GenerateKeyArray(Requests);
        }
        for (const uint32 Request : Requests)
        {
            Finish(Request, false);
        }
    }

    TStrongObjectPtr<CSaveStorage> FSaveStorageOwner::Get()
    {
        if (Storage == nullptr)
        {
            CClass* const Class = FindProjectClass<CSaveStorage>();
            Storage = NewObject<CSaveStorage>(Class != nullptr ? Class : CSaveStorage::StaticClass());
        }
        return Storage;
    }

    void FSaveStorageOwner::Drop()
    {
        if (const TStrongObjectPtr<CSaveStorage> Dropped = Move(Storage))
        {
            Dropped->FailAll();
        }
        Storage = nullptr;
    }

    void FSaveStorageOwner::FinishWrites() const
    {
        constexpr double kLongestSeconds = 10.0;
        const double Start = PlatformTime::Seconds();
        while (Storage != nullptr && Storage->IsWriting())
        {
            if (PlatformTime::Seconds() - Start > kLongestSeconds)
            {
                LOG_ERROR("The save storage has not answered, so this quits without knowing whether the last save was kept.");
                return;
            }
            // A script that answers after an await needs its host to go on running.
            DotNet::Tick();
            Threading::Sleep(1);
        }
    }

    void FSaveStorageOwner::OnScriptsReloaded(const Scripting::FScriptReload& Reload)
    {
        // A C++ project's storage keeps its connection, since no script edit can replace it.
        const bool bNativeChoice = Storage != nullptr && Storage->GetClass() != CSaveStorage::StaticClass() && Cast<CScriptClass>(Storage->GetClass()) == nullptr;
        if (!bNativeChoice)
        {
            Drop();
        }
    }
}
