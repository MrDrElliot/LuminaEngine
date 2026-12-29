#pragma once

#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"
#include "Memory/SmartPtr.h"
#include "Scripting/ManagedTypeRegistry.h"
#include "SaveStorage.generated.h"

namespace Lumina
{
    enum class ESaveStorageAction : uint8
    {
        Write,
        Read,
        Delete,
        List,
    };

    // One thing asked of a CSaveStorage, which answers it by Id.
    REFLECT()
    struct RUNTIME_API SSaveRequest
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        uint32 Id = 0;

        // Only ever holds what a file name can, and is empty when asked for the list of slots.
        PROPERTY(Hidden)
        FString SlotName;

        PROPERTY(Hidden)
        int32 UserIndex = 0;

        // What to write, and empty for everything else.
        PROPERTY(Hidden)
        TVector<uint8> Bytes;
    };

    // What a storage answered. Nothing else in it may be read before bAnswered.
    struct FSaveTicket
    {
        ESaveStorageAction Action = ESaveStorageAction::Write;
        TVector<uint8>     Bytes;
        TVector<FString>   SlotNames;
        bool               bSucceeded = false;
        TAtomic<bool>      bAnswered{false};
    };

    // Where save slots are kept, which is a file each unless a project derives one class, in C++ or C#, to keep them in a cloud or database.
    REFLECT(Scriptable)
    class RUNTIME_API CSaveStorage : public CObject
    {
        GENERATED_BODY()

    public:

        // Answered on the default object before an instance exists, so a project can keep more than one storage and choose.
        FUNCTION()
        virtual bool ShouldCreate() { return true; }

        // Replaces what the slot held. A request is only valid during the call, so one answered later copies what it needs first.
        FUNCTION()
        virtual void OnWrite(const SSaveRequest& Request);

        // Answered with FinishRead, or with Finish and false when the slot is empty or unreadable.
        FUNCTION()
        virtual void OnRead(const SSaveRequest& Request);

        FUNCTION()
        virtual void OnDelete(const SSaveRequest& Request);

        // Answered with an AddSlotName for each slot, newest first, and then Finish. Only names given here count as existing.
        FUNCTION()
        virtual void OnList(const SSaveRequest& Request);

        // Answers a request from any thread, now or later. World.SaveGames waits for it, and SaveSystem.Save and the rest need it during the call.
        FUNCTION()
        void Finish(uint32 Request, bool bSucceeded);

        FUNCTION()
        void FinishRead(uint32 Request, const TVector<uint8>& Bytes);

        FUNCTION()
        void AddSlotName(uint32 Request, const FString& SlotName);

        // Fails the request a callback was handling when it threw.
        FUNCTION(ScriptInternal)
        void FailCurrent() { Finish(Current, false); }

        // Hands the request to its callback and returns the ticket its answer lands in.
        TSharedPtr<const FSaveTicket> Ask(ESaveStorageAction Action, SSaveRequest Request);

        // Whether anything handed to it to keep is still unanswered.
        NODISCARD bool IsWriting();

        // Answers everything still waiting with a failure, for a storage about to be dropped.
        void FailAll();

    private:

        FMutex                                   Mutex;
        THashMap<uint32, TSharedPtr<FSaveTicket>> Waiting;
        uint32                                   LastId = 0;
        uint32                                   Current = 0;
    };

    // The storage the engine runs on, made when first needed and made again when a script reload may have changed the choice.
    class RUNTIME_API FSaveStorageOwner final : public Scripting::IScriptReloadListener
    {
    public:

        ~FSaveStorageOwner() override { Drop(); }

        TStrongObjectPtr<CSaveStorage> Get();
        void Drop();

        // Waits a while for the last saves to be kept, for a player who saves and quits at once.
        void FinishWrites() const;

        void OnScriptsReloaded(const Scripting::FScriptReload& Reload) override;

    private:

        TStrongObjectPtr<CSaveStorage> Storage;
    };
}
