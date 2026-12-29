#include <gtest/gtest.h>

#include "Containers/StringFormat.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/ObjectCore.h"
#include "EngineStandInTestUtil.h"
#include "LogCountTestHelpers.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "SaveGame/SaveGameEvents.h"
#include "SaveGame/SaveGameLibrary.h"
#include "SaveGame/SaveGameSystem.h"
#include "SaveGame/SaveGameTestTypes.h"
#include "SaveGame/SaveStorage.h"
#include "WorldTestAccess.h"

#include <thread>

using namespace Lumina;

namespace
{
    // A project whose saves go to a CSaveStorageTest, picked up the way a game's own class is.
    struct FProjectWithStorage
    {
        explicit FProjectWithStorage(bool bAnswersNow)
        {
            RegisterPendingTypes();
            Defaults().bCreate = true;
            Storage = static_cast<CSaveStorageTest*>(Engine.GetSaveStorage().Get().Get());
            Storage->bAnswersNow = bAnswersNow;
        }

        ~FProjectWithStorage() { Defaults().bCreate = false; }

        static CSaveStorageTest& Defaults() { return *CSaveStorageTest::StaticClass()->GetDefaultObject<CSaveStorageTest>(); }

        TestUtil::FEngineStandIn           Engine;
        TStrongObjectPtr<CSaveStorageTest> Storage;
    };

    TStrongObjectPtr<CSaveGameTest> MakeSave(int32 Score)
    {
        TStrongObjectPtr<CSaveGameTest> Game = NewObject<CSaveGameTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        Game->Score = Score;
        return Game;
    }

    // A world with only the save system running, whose requests go to whatever storage the project has.
    struct FSavingWorld
    {
        FSavingWorld()
        {
            World = NewObjectUnowned<CWorld>(nullptr, FName("SaveStorageTestLevel"), FGuid::New(), OF_Transient);
            World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World);
            System = NewObjectUnowned<CSaveGameSystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            System->SetOwningWorld(World);
            System->ConfigureSystem();
            System->OnStartup(SExclusiveContext(FWorldTestAccess::SystemContext(*World)));
        }

        ~FSavingWorld() { System->OnTeardown(SExclusiveContext(FWorldTestAccess::SystemContext(*World))); }

        void EndFrame()
        {
            World->FlushCommands();
            if (System->HasWork(FWorldTestAccess::SystemContext(*World)))
            {
                System->OnUpdate(FWorldTestAccess::SystemContext(*World));
            }
            World->FlushCommands();
            for (const SSaveGameCompletedEvent& Event : ECS::ReadEvents(World->GetEvents(), Reader))
            {
                Completed.Add(Event);
            }
        }

        CWorld*                                    World = nullptr;
        CSaveGameSystem*                           System = nullptr;
        ECS::TEventReader<SSaveGameCompletedEvent> Reader;
        TVector<SSaveGameCompletedEvent>           Completed;
    };
}

TEST(SaveStorage, AProjectsStorageTakesOverEverySlotFunction)
{
    FProjectWithStorage Project(true);
    const FString Slot = Format("LuminaStorageTest_{}", FGuid::New());

    EXPECT_FALSE(SaveGame::DoesSaveGameExist(Slot, 3));
    ASSERT_TRUE(SaveGame::SaveGameToSlot(MakeSave(41).Get(), Slot, 3));
    EXPECT_FALSE(Filesystem::IsFile(SaveGame::GetSlotFilePath(Slot, 3))) << "the storage alone decides where a save goes";
    EXPECT_EQ(Project.Storage->LastUserIndex, 3);

    EXPECT_TRUE(SaveGame::DoesSaveGameExist(Slot, 3));
    FString Shouted = Slot;
    Shouted.ToUpper();
    EXPECT_TRUE(SaveGame::DoesSaveGameExist(Shouted, 3)) << "two names one file system calls equal are one slot everywhere";
    EXPECT_EQ(SaveGame::GetSlotNames(3), (TVector<FString>{ Slot }));

    const TStrongObjectPtr<CSaveGame> Loaded = SaveGame::LoadGameFromSlot(Slot, 3);
    ASSERT_NE(Loaded, nullptr);
    EXPECT_EQ(static_cast<CSaveGameTest*>(Loaded.Get())->Score, 41);

    EXPECT_TRUE(SaveGame::DeleteGameInSlot(Slot, 3));
    EXPECT_FALSE(SaveGame::DeleteGameInSlot(Slot, 3));
    EXPECT_EQ(SaveGame::LoadGameFromSlot(Slot, 3), nullptr);
}

TEST(SaveStorage, OnlyASafeNameReachesIt)
{
    FProjectWithStorage Project(true);
    ASSERT_TRUE(SaveGame::SaveGameToSlot(MakeSave(1).Get(), "../evil:name", 0));
    ASSERT_EQ(Project.Storage->Slots.Num(), 1);
    for (const auto& [Name, Bytes] : Project.Storage->Slots)
    {
        for (const char Unsafe : { '/', '\\', ':' })
        {
            EXPECT_EQ(Name.Find(Unsafe), Constants::kIndexNone);
        }
    }
    EXPECT_FALSE(SaveGame::SaveGameToSlot(MakeSave(1).Get(), "...", 0));
    EXPECT_EQ(Project.Storage->Slots.Num(), 1);
}

TEST(SaveStorage, ACallThatCannotWaitSaysSo)
{
    FProjectWithStorage Project(false);
    const int32 Before = CountLoggedMessages(ELogLevel::Error, "has not answered yet");
    EXPECT_FALSE(SaveGame::SaveGameToSlot(MakeSave(5).Get(), "Late", 0));
    EXPECT_EQ(CountLoggedMessages(ELogLevel::Error, "has not answered yet"), Before + 1);

    // The save still lands, and nobody is left to hear of it.
    std::thread([&Project] { Project.Storage->AnswerFirst(); }).join();
    EXPECT_EQ(Project.Storage->Slots.Num(), 1);
}

TEST(SaveStorage, SavesRunTogetherAndALoadWaitsForThem)
{
    FProjectWithStorage Project(false);
    CSaveStorageTest& Storage = *Project.Storage;
    FSavingWorld Session;
    const TStrongObjectPtr<CSaveGameTest> First = MakeSave(1);
    const TStrongObjectPtr<CSaveGameTest> Second = MakeSave(2);

    Session.World->GetSaveGames()->RequestSaveGame(First.Get(), "One", 0);
    Session.World->GetSaveGames()->RequestSaveGame(Second.Get(), "Two", 0);
    Session.World->GetSaveGames()->RequestLoadGame("One", 0);
    Session.EndFrame();
    ASSERT_EQ(Storage.Held.Num(), 2) << "both saves capture the frame they were asked in, and the load waits";
    EXPECT_FALSE(Session.System->HasWork(FWorldTestAccess::SystemContext(*Session.World))) << "waiting on an answer must cost nothing";

    // The second answers first, and is still reported second.
    Storage.Answer(1);
    Session.EndFrame();
    EXPECT_TRUE(Session.Completed.IsEmpty());

    std::thread([&Storage] { Storage.AnswerFirst(); }).join();
    Session.EndFrame();
    ASSERT_EQ(Session.Completed.Num(), 2);
    EXPECT_EQ(Session.Completed[0].SlotName, "One");
    EXPECT_EQ(Session.Completed[1].SlotName, "Two");
    EXPECT_TRUE(Session.Completed[0].bSucceeded && Session.Completed[1].bSucceeded);

    ASSERT_EQ(Storage.Held.Num(), 1);
    Storage.AnswerFirst();
    Session.EndFrame();
    ASSERT_EQ(Session.Completed.Num(), 3);
    EXPECT_TRUE(Session.Completed[2].bSucceeded);
    EXPECT_EQ(static_cast<CSaveGameTest*>(Session.Completed[2].SaveGame.Get())->Score, 1);
}

TEST(SaveStorage, QuittingWaitsForASaveButNotForALoad)
{
    FProjectWithStorage Project(false);
    const TSharedPtr<const FSaveTicket> Save = SaveGame::BeginSaveToSlot(MakeSave(1).Get(), "Last", 0);
    const TSharedPtr<const FSaveTicket> Load = SaveGame::BeginLoadFromSlot("Last", 0);
    std::thread Server([&Project]
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        Project.Storage->AnswerFirst();
    });
    Project.Engine.GetSaveStorage().FinishWrites();
    EXPECT_TRUE(Save->bAnswered.load());
    EXPECT_FALSE(Load->bAnswered.load());
    Server.join();
}

TEST(SaveStorage, DroppingItFailsWhatIsStillWaiting)
{
    FProjectWithStorage Project(false);
    FSavingWorld Session;
    const TStrongObjectPtr<CSaveGameTest> Game = MakeSave(1);
    Session.World->GetSaveGames()->RequestSaveGame(Game.Get(), "Lost", 0);
    Session.EndFrame();
    ASSERT_TRUE(Session.Completed.IsEmpty());

    Project.Engine.GetSaveStorage().Drop();
    Session.EndFrame();
    ASSERT_EQ(Session.Completed.Num(), 1);
    EXPECT_FALSE(Session.Completed[0].bSucceeded);
}
