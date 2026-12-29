#pragma once

#include "SaveGame.h"
#include "SaveStorage.h"
#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "Scripting/EntityScript.h"
#include "World/ECS/Entity.h"
#include "World/Entity/Systems/EntitySystem.h"
#include "World/World.h"
#include "SaveGameTestTypes.generated.h"

namespace Lumina
{
    // Throwaway types the save game tests read and write, since no engine type flags a SaveGame field yet.

    REFLECT()
    class RUNTIME_API CSaveGameTestObject : public CObject
    {
        GENERATED_BODY()

    public:

        PROPERTY(Hidden)
        FString Label;

        PROPERTY(Hidden)
        int32 Count = 0;

        PROPERTY(Hidden)
        TStrongObjectPtr<CSaveGameTestObject> Next;
    };

    REFLECT(Component, HideInComponentList)
    struct RUNTIME_API SSaveGameTestComponent
    {
        GENERATED_BODY()

        PROPERTY(Hidden, SaveGame)
        int32 Coins = 0;

        PROPERTY(Hidden, SaveGame)
        ECS::FEntity Target = ECS::NullEntity;

        PROPERTY(Hidden, SaveGame)
        TVector<int32> History;

        PROPERTY(Hidden, SaveGame)
        TStrongObjectPtr<CSaveGameTestObject> Inventory;

        PROPERTY(Hidden, SaveGame, NoSerialize)
        float RuntimeOnly = 0.0f;

        PROPERTY(Hidden)
        int32 NotSaved = 0;
    };

    REFLECT()
    class RUNTIME_API CSaveGameTestScript : public CEntityScript
    {
        GENERATED_BODY()

    public:

        void OnAttach() override
        {
            if (CWorld* World = GetWorld())
            {
                World->GetSaveGames()->OnRestored.AddMember(this, &CSaveGameTestScript::CountRestored);
                World->GetSaveGames()->OnSaving.AddMember(this, &CSaveGameTestScript::CountSaving);
            }
        }

        void CountRestored() { ++RestoredCount; }
        void CountSaving() { ++SavingCount; }

        PROPERTY(Hidden, SaveGame)
        int32 Level = 0;

        PROPERTY(Hidden)
        int32 NotSaved = 0;

        int32 RestoredCount = 0;
        int32 SavingCount = 0;
    };

    // Gated off, so discovery never puts one in a real world.
    REFLECT()
    class RUNTIME_API CSaveGameTestSystem : public CEntitySystem
    {
        GENERATED_BODY()

    public:

        bool ShouldCreate() override { return false; }
        void OnWorldSaving(CSaveGame* SaveGame) override { ++SavingCount; LastSaveGame = SaveGame; }
        void OnWorldRestored(CSaveGame* SaveGame) override { ++RestoredCount; LastSaveGame = SaveGame; }

        int32      SavingCount = 0;
        int32      RestoredCount = 0;
        CSaveGame* LastSaveGame = nullptr;
    };

    REFLECT()
    class RUNTIME_API CSaveGameTest : public CSaveGame
    {
        GENERATED_BODY()

    public:

        void OnBeforeSave() override { ++BeforeSaveCount; }
        void OnAfterLoad() override { ++AfterLoadCount; }

        PROPERTY(Hidden)
        int32 Score = 0;

        PROPERTY(Hidden)
        FString PlayerName;

        PROPERTY(Hidden)
        TStrongObjectPtr<CSaveGameTestObject> Item;

        PROPERTY(Hidden, SaveGame, NoSerialize)
        int32 SessionOnly = 0;

        int32 BeforeSaveCount = 0;
        int32 AfterLoadCount = 0;
    };

    // Keeps saves in memory, and answers at once or when a test says so.
    REFLECT()
    class RUNTIME_API CSaveStorageTest : public CSaveStorage
    {
        GENERATED_BODY()

    public:

        struct FHeld
        {
            ESaveStorageAction Action;
            SSaveRequest       Request;
        };

        bool ShouldCreate() override { return bCreate; }
        void OnWrite(const SSaveRequest& Request) override { Take(ESaveStorageAction::Write, Request); }
        void OnRead(const SSaveRequest& Request) override { Take(ESaveStorageAction::Read, Request); }
        void OnDelete(const SSaveRequest& Request) override { Take(ESaveStorageAction::Delete, Request); }
        void OnList(const SSaveRequest& Request) override { Take(ESaveStorageAction::List, Request); }

        void Take(ESaveStorageAction Action, const SSaveRequest& Request)
        {
            LastUserIndex = Request.UserIndex;
            Held.Add({ Action, Request });
            if (bAnswersNow)
            {
                AnswerFirst();
            }
        }

        void AnswerFirst() { Answer(0); }

        void Answer(int32 Index)
        {
            const FHeld Next = Held[Index];
            Held.RemoveAt(Index);
            const FString& Slot = Next.Request.SlotName;
            switch (Next.Action)
            {
                case ESaveStorageAction::Write:
                    Slots.Add(Slot, Next.Request.Bytes);
                    Finish(Next.Request.Id, true);
                    break;
                case ESaveStorageAction::Read:
                    Slots.Contains(Slot) ? FinishRead(Next.Request.Id, Slots[Slot]) : Finish(Next.Request.Id, false);
                    break;
                case ESaveStorageAction::Delete:
                    Finish(Next.Request.Id, Slots.Remove(Slot) > 0);
                    break;
                case ESaveStorageAction::List:
                    for (const auto& [Name, Bytes] : Slots)
                    {
                        AddSlotName(Next.Request.Id, Name);
                    }
                    Finish(Next.Request.Id, true);
                    break;
            }
        }

        // Set on the default object by a test that wants its saves here, and off for every other.
        bool bCreate = false;
        bool bAnswersNow = true;

        THashMap<FString, TVector<uint8>> Slots;
        TVector<FHeld>                    Held;
        int32                             LastUserIndex = 0;
    };
}
