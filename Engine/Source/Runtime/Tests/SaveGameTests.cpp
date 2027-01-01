#include <gtest/gtest.h>

#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Log/Log.h"
#include "LogCountTestHelpers.h"
#include "Memory/Memcpy.h"
#include "SaveGame/SaveGameArchive.h"
#include "SaveGame/SaveGameComponent.h"
#include "SaveGame/SaveGameEvents.h"
#include "SaveGame/SaveGameSystem.h"
#include "SaveGame/SaveGameLibrary.h"
#include "SaveGame/SaveGameTestTypes.h"
#include "SaveGame/WorldSaveState.h"
#include "Scripting/EntityScript.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/World.h"
#include "WorldTestAccess.h"

// Namespaced because the unity build merges this file with others that do "using namespace Lumina".
namespace LuminaSaveGameTests
{
    using namespace Lumina;

    struct FLevel
    {
        CWorld*        World = nullptr;
        ECS::FEntity   Chest;
        ECS::FEntity   Door;
        ECS::FEntity   Crate;
        ECS::FEntity   Statue;
        ECS::FEntity   Wizard;
        ECS::FEntity   Machine;

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
    };

    ECS::FEntity Spawn(ECS::FRegistry& Registry, const char* Name, ECS::FEntity Parent = ECS::NullEntity)
    {
        const ECS::FEntity Entity = Registry.Create();
        Registry.Emplace<SNameComponent>(Entity, FName(Name));
        Registry.Emplace<STransformComponent>(Entity);
        if (!Parent.IsNull())
        {
            Registry.AttachChild(Entity, Parent);
        }
        return Entity;
    }

    // Built the same way every time, which is what loading one level file twice amounts to.
    FLevel LoadLevel()
    {
        RegisterPendingTypes();
        FLevel Level;
        // One name for every load, since a save game keys a world's state by its level name.
        Level.World = NewObjectUnowned<CWorld>(nullptr, FName("SaveGameTestLevel"), FGuid::New(), OF_Transient);
        ECS::FRegistry& R = Level.Registry();

        // What InitializeWorld gives a real world, so scripts find it and the save events reach them.
        R.Ctx().Emplace<CWorld*>(Level.World);

        Level.Chest = Spawn(R, "Chest");
        R.Emplace<SSaveGameTestComponent>(Level.Chest).Coins = 1;
        Level.Door   = Spawn(R, "Door");
        Level.Crate  = Spawn(R, "Crate");
        Level.Statue = Spawn(R, "Statue");
        R.Emplace<SSaveGameComponent>(Level.Statue);
        Level.Wizard = Spawn(R, "Wizard");
        EntityScripts::Attach(R, Level.Wizard, CSaveGameTestScript::StaticClass());

        SaveGame::RecordLevelEntities(R);

        // What a game builds at runtime, every run, which a save finds by its name path.
        const ECS::FEntity Arcade = Spawn(R, "Arcade");
        Level.Machine = Spawn(R, "Machine", Arcade);
        Spawn(R, "Machine", Arcade);
        R.Emplace<SSaveGameTestComponent>(Level.Machine);
        return Level;
    }

    CSaveGameTestScript* WizardScript(const FLevel& Level)
    {
        return static_cast<CSaveGameTestScript*>(EntityScripts::Find(Level.Registry(), Level.Wizard, CSaveGameTestScript::StaticClass()));
    }

    TVector<uint8> Capture(ECS::FRegistry& Registry)
    {
        TVector<uint8> Bytes;
        FMemoryWriter Writer(Bytes);
        EXPECT_TRUE(SaveGame::SerializeRegistry(Writer, Registry));
        return Bytes;
    }

    bool Restore(ECS::FRegistry& Registry, const TVector<uint8>& Bytes)
    {
        FMemoryReader Reader(Bytes);
        return SaveGame::SerializeRegistry(Reader, Registry);
    }

    TVector<ECS::FEntity> Respawned(ECS::FRegistry& Registry)
    {
        TVector<ECS::FEntity> Out;
        for (ECS::FEntity Entity : Registry.View<SSaveGameComponent>())
        {
            if (!SaveGame::IsLevelEntity(Registry, Entity))
            {
                Out.Add(Entity);
            }
        }
        return Out;
    }

    // Plays a session on Level, which every round trip test then saves.
    ECS::FEntity Play(FLevel& Level)
    {
        ECS::FRegistry& R = Level.Registry();

        SSaveGameTestComponent& Chest = R.Get<SSaveGameTestComponent>(Level.Chest);
        Chest.Coins       = 50;
        Chest.Target      = Level.Door;
        Chest.History     = { 1, 2, 3 };
        Chest.RuntimeOnly = 7.5f;
        Chest.NotSaved    = 99;

        // Two objects that point at each other, so the inline writer has a cycle to keep.
        TStrongObjectPtr<CSaveGameTestObject> Sword = NewObject<CSaveGameTestObject>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        TStrongObjectPtr<CSaveGameTestObject> Sheath = NewObject<CSaveGameTestObject>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        Sword->Label = "Sword";
        Sword->Count = 2;
        Sword->Next = Sheath;
        Sheath->Label = "Sheath";
        Sheath->Next = Sword;
        Chest.Inventory = Sword;

        R.Destroy(Level.Crate);
        R.Get<STransformComponent>(Level.Statue).SetLocation(FVector3(4.0f, 5.0f, 6.0f));

        WizardScript(Level)->Level = 12;
        WizardScript(Level)->NotSaved = 3;

        R.Get<SSaveGameTestComponent>(Level.Machine).Coins = 5;

        // A pickup the player dropped, with a child, pointing back at a level entity.
        const ECS::FEntity Pickup = Spawn(R, "Pickup");
        R.Emplace<SSaveGameComponent>(Pickup);
        R.Emplace<SSaveGameTestComponent>(Pickup).Target = Level.Chest;
        R.Get<STransformComponent>(Pickup).SetLocation(FVector3(9.0f, 0.0f, 0.0f));
        const ECS::FEntity Gem = Spawn(R, "Gem", Pickup);
        R.Emplace<SSaveGameTestComponent>(Gem).Target = Pickup;
        return Pickup;
    }
}

using namespace LuminaSaveGameTests;

TEST(SaveGame, FlagsReachRuntimeProperties)
{
    const CStruct* Struct = SSaveGameTestComponent::StaticStruct();
    EXPECT_TRUE(Struct->GetProperty(FName("Coins"))->IsSaveGame());
    EXPECT_TRUE(Struct->GetProperty(FName("RuntimeOnly"))->IsSaveGame());
    EXPECT_FALSE(Struct->GetProperty(FName("RuntimeOnly"))->ShouldSerialize());
    EXPECT_FALSE(Struct->GetProperty(FName("NotSaved"))->IsSaveGame());
    EXPECT_TRUE(SaveGame::HasSaveGameProperties(Struct));
    EXPECT_FALSE(SaveGame::HasSaveGameProperties(SNameComponent::StaticStruct()));
}

TEST(SaveGame, WorldRoundTripIntoAFreshLevel)
{
    FLevel Session = LoadLevel();
    Play(Session);
    const TVector<uint8> Bytes = Capture(Session.Registry());

    FLevel Loaded = LoadLevel();
    ECS::FRegistry& R = Loaded.Registry();
    ASSERT_TRUE(Restore(R, Bytes));

    const SSaveGameTestComponent& Chest = R.Get<SSaveGameTestComponent>(Loaded.Chest);
    EXPECT_EQ(Chest.Coins, 50);
    EXPECT_EQ(Chest.Target, Loaded.Door);
    EXPECT_EQ(Chest.History, (TVector<int32>{ 1, 2, 3 }));
    EXPECT_FLOAT_EQ(Chest.RuntimeOnly, 7.5f);
    EXPECT_EQ(Chest.NotSaved, 0);

    ASSERT_NE(Chest.Inventory.Get(), nullptr);
    EXPECT_EQ(Chest.Inventory->Label, "Sword");
    EXPECT_EQ(Chest.Inventory->Count, 2);
    ASSERT_NE(Chest.Inventory->Next.Get(), nullptr);
    EXPECT_EQ(Chest.Inventory->Next->Label, "Sheath");
    EXPECT_EQ(Chest.Inventory->Next->Next.Get(), Chest.Inventory.Get());

    EXPECT_FALSE(R.IsValid(Loaded.Crate));
    EXPECT_EQ(R.Get<ECS::Read<STransformComponent>>(Loaded.Statue).GetLocation(), FVector3(4.0f, 5.0f, 6.0f));

    CSaveGameTestScript* Wizard = WizardScript(Loaded);
    ASSERT_NE(Wizard, nullptr);
    EXPECT_EQ(Wizard->Level, 12);
    EXPECT_EQ(Wizard->NotSaved, 0);
    EXPECT_EQ(Wizard->RestoredCount, 1);

    EXPECT_EQ(R.Get<SSaveGameTestComponent>(Loaded.Machine).Coins, 5);

    const TVector<ECS::FEntity> Pickups = Respawned(R);
    ASSERT_EQ(Pickups.Num(), 1);
    const ECS::FEntity Pickup = Pickups[0];
    EXPECT_EQ(R.Get<SNameComponent>(Pickup).Name, FName("Pickup"));
    EXPECT_EQ(R.Get<SSaveGameTestComponent>(Pickup).Target, Loaded.Chest);
    EXPECT_EQ(R.Get<ECS::Read<STransformComponent>>(Pickup).GetLocation(), FVector3(9.0f, 0.0f, 0.0f));

    const ECS::FEntity Gem = R.GetHierarchy().GetFirstChild(Pickup);
    ASSERT_FALSE(Gem.IsNull());
    EXPECT_EQ(R.Get<SNameComponent>(Gem).Name, FName("Gem"));
    EXPECT_EQ(R.Get<SSaveGameTestComponent>(Gem).Target, Pickup);
}

TEST(SaveGame, RestoringInPlaceReplacesRuntimeSpawnsInsteadOfDoublingThem)
{
    FLevel Session = LoadLevel();
    Play(Session);
    ECS::FRegistry& R = Session.Registry();
    const TVector<uint8> Bytes = Capture(R);

    R.Get<SSaveGameTestComponent>(Session.Chest).Coins = 1000;
    ASSERT_TRUE(Restore(R, Bytes));
    ASSERT_TRUE(Restore(R, Bytes));

    EXPECT_EQ(R.Get<SSaveGameTestComponent>(Session.Chest).Coins, 50);
    EXPECT_EQ(Respawned(R).Num(), 1);

    uint32 Gems = 0;
    for (ECS::FEntity Entity : R.View<SNameComponent>())
    {
        Gems += R.Get<SNameComponent>(Entity).Name == FName("Gem") ? 1u : 0u;
    }
    EXPECT_EQ(Gems, 1u);
}

TEST(SaveGame, TransientEntitiesStayOutOfSavesAndCopies)
{
    FLevel Session = LoadLevel();
    const ECS::FEntity Pickup = Play(Session);
    ECS::FRegistry& R = Session.Registry();
    const auto CountNamed = [](ECS::FRegistry& In, const char* Name)
    {
        int32 Count = 0;
        In.View<SNameComponent>().ForEach([&](ECS::FEntity, const SNameComponent& Named) { Count += Named.Name == FName(Name) ? 1 : 0; });
        return Count;
    };

    const ECS::FEntity Glow = Spawn(R, "Glow", Pickup);
    const ECS::FEntity Spark = Spawn(R, "Spark", Glow);
    R.Emplace<SSaveGameTestComponent>(Spark).Coins = 3;
    const ECS::FEntity Swarm = Spawn(R, "Swarm");
    R.Emplace<SSaveGameComponent>(Swarm);
    Session.World->SetEntityTransient(Glow);
    Session.World->SetEntityTransient(Swarm);
    Session.World->SetEntityTransient(Session.Machine);

    FLevel Loaded = LoadLevel();
    ASSERT_TRUE(Restore(Loaded.Registry(), Capture(R)));
    EXPECT_EQ(CountNamed(Loaded.Registry(), "Gem"), 1);
    EXPECT_EQ(CountNamed(Loaded.Registry(), "Glow"), 0);
    EXPECT_EQ(CountNamed(Loaded.Registry(), "Spark"), 0) << "what is under a transient entity is transient too";
    EXPECT_EQ(CountNamed(Loaded.Registry(), "Swarm"), 0);
    EXPECT_NE(Loaded.Registry().Get<SSaveGameTestComponent>(Loaded.Machine).Coins, 5);

    const ECS::FEntity Copy = Session.World->DuplicateEntity(Pickup);
    EXPECT_EQ(Session.World->FindChild(Copy, FName("Glow")), ECS::NullEntity);
    EXPECT_NE(Session.World->FindChild(Copy, FName("Gem")), ECS::NullEntity);
    const ECS::FEntity GlowCopy = Session.World->DuplicateEntity(Glow);
    EXPECT_NE(Session.World->FindChild(GlowCopy, FName("Spark")), ECS::NullEntity) << "copying it by name copies all of it";

    TVector<uint8> Level;
    FMemoryWriter Writer(Level);
    ASSERT_TRUE(ECS::Utils::SerializeRegistry(Writer, R));
    ECS::FRegistry Reopened;
    FMemoryReader Reader(Level);
    ASSERT_TRUE(ECS::Utils::SerializeRegistry(Reader, Reopened));
    EXPECT_EQ(CountNamed(Reopened, "Gem"), 2);
    EXPECT_EQ(CountNamed(Reopened, "Spark"), 0) << "a child written without its parent would load as a stray root";

    Session.World->SetEntityTransient(Glow, false);
    EXPECT_FALSE(Session.World->HasComponent<FTransientEntityTag>(Spark));
}

TEST(SaveGame, SameNamedRuntimeRootsKeepTheirDataWhenALaterOneReusesAnEarlierSlot)
{
    FLevel Session = LoadLevel();
    ECS::FRegistry& R = Session.Registry();
    const ECS::FEntity Doomed = Spawn(R, "Barrel");
    const ECS::FEntity First  = Spawn(R, "Barrel");
    R.Destroy(Doomed);
    const ECS::FEntity Second = Spawn(R, "Barrel");
    ASSERT_LT(Second.GetIndex(), First.GetIndex());
    R.Emplace<SSaveGameTestComponent>(First).Coins  = 1;
    R.Emplace<SSaveGameTestComponent>(Second).Coins = 2;
    const TVector<uint8> Bytes = Capture(R);

    FLevel Loaded = LoadLevel();
    ECS::FRegistry& L = Loaded.Registry();
    const ECS::FEntity LoadedFirst  = Spawn(L, "Barrel");
    const ECS::FEntity LoadedSecond = Spawn(L, "Barrel");
    ASSERT_TRUE(Restore(L, Bytes));

    EXPECT_EQ(L.Get<SSaveGameTestComponent>(LoadedFirst).Coins, 1);
    EXPECT_EQ(L.Get<SSaveGameTestComponent>(LoadedSecond).Coins, 2);
}

TEST(SaveGame, ManySameNamedRuntimeRootsEachRestoreIntoTheirOwnOriginal)
{
    constexpr int32 CrowdSize = 300;
    FLevel Session = LoadLevel();
    ECS::FRegistry& R = Session.Registry();
    TVector<ECS::FEntity> Crowd;
    for (int32 Index = 0; Index < CrowdSize; ++Index)
    {
        Crowd.Add(Spawn(R, "Zombie"));
    }
    // Freed slots are reused by later spawns, so index order no longer matches creation order.
    for (int32 Index = 0; Index < CrowdSize; Index += 3)
    {
        R.Destroy(Crowd[Index]);
    }
    TVector<ECS::FEntity> Survivors;
    for (int32 Index = 0; Index < CrowdSize; ++Index)
    {
        if (Index % 3 != 0)
        {
            Survivors.Add(Crowd[Index]);
        }
    }
    for (int32 Index = 0; Index < CrowdSize / 3; ++Index)
    {
        Survivors.Add(Spawn(R, "Zombie"));
    }
    for (int32 Index = 0; Index < Survivors.Num(); ++Index)
    {
        R.Emplace<SSaveGameTestComponent>(Survivors[Index]).Coins = Index + 1;
    }
    const TVector<uint8> Bytes = Capture(R);

    FLevel Loaded = LoadLevel();
    ECS::FRegistry& L = Loaded.Registry();
    TVector<ECS::FEntity> LoadedCrowd;
    for (int32 Index = 0; Index < Survivors.Num(); ++Index)
    {
        LoadedCrowd.Add(Spawn(L, "Zombie"));
    }
    ASSERT_TRUE(Restore(L, Bytes));

    for (int32 Index = 0; Index < LoadedCrowd.Num(); ++Index)
    {
        const SSaveGameTestComponent* Restored = L.TryGet<SSaveGameTestComponent>(LoadedCrowd[Index]);
        ASSERT_NE(Restored, nullptr) << "Zombie " << Index;
        EXPECT_EQ(Restored->Coins, Index + 1) << "Zombie " << Index;
    }
}

TEST(SaveGame, ADamagedWorldStateFailsWithoutTouchingTheWorld)
{
    FLevel Session = LoadLevel();
    Play(Session);
    TVector<uint8> Bytes = Capture(Session.Registry());
    Bytes[0] ^= 0xFF;

    FLevel Loaded = LoadLevel();
    EXPECT_FALSE(Restore(Loaded.Registry(), Bytes));
    EXPECT_TRUE(Loaded.Registry().IsValid(Loaded.Crate));
    EXPECT_EQ(Loaded.Registry().Get<SSaveGameTestComponent>(Loaded.Chest).Coins, 1);
}

TEST(SaveGame, ARespawnedComponentThatNoLongerExistsWarnsAndTheRestOfTheRecordStillReads)
{
    RegisterPendingTypes();
    CWorld* World = NewObjectUnowned<CWorld>(nullptr, FName("SaveGameRespawnMissingComponentTest"), FGuid::New(), OF_Transient);
    ECS::FRegistry& R = World->GetEntityRegistry();

    const ECS::FEntity Orphan = Spawn(R, "Orphan");
    R.Emplace<SSaveGameComponent>(Orphan);
    R.Emplace<SSaveGameTestComponent>(Orphan).Coins = 42;

    TVector<uint8> Bytes = Capture(R);

    // The struct name appears twice for a respawn root, so only the first occurrence is renamed.
    const FString Needle("SSaveGameTestComponent");
    const FString Replacement("SSaveGameGoneComponent");
    ASSERT_EQ(Needle.Len(), Replacement.Len());
    int32 FoundAt = Constants::kIndexNone;
    for (int32 Index = 0; Index + Needle.Len() <= Bytes.Num(); ++Index)
    {
        if (Memory::Memcmp(Bytes.GetData() + Index, Needle.GetData(), Needle.Len()) == 0)
        {
            FoundAt = Index;
            break;
        }
    }
    ASSERT_NE(FoundAt, Constants::kIndexNone);
    Memory::Memcpy(Bytes.GetData() + FoundAt, Replacement.GetData(), Replacement.Len());

    TStrongObjectPtr<CWorld> Fresh = NewObject<CWorld>(nullptr, FName("SaveGameRespawnMissingComponentTestFresh"), FGuid::New(), OF_Transient);
    ECS::FRegistry& FR = Fresh->GetEntityRegistry();

    Logging::ClearLogQueue();
    ASSERT_TRUE(Restore(FR, Bytes));
    EXPECT_EQ(CountLoggedMessages(ELogLevel::Warn, "SSaveGameGoneComponent", "is gone"), 1);

    const TVector<ECS::FEntity> Pickups = Respawned(FR);
    ASSERT_EQ(Pickups.Num(), 1);
    const ECS::FEntity Restored = Pickups[0];
    EXPECT_EQ(FR.Get<SNameComponent>(Restored).Name, FName("Orphan"));
    EXPECT_NE(FR.TryGet<ECS::Read<STransformComponent>>(Restored), nullptr);
    const SSaveGameTestComponent* Recreated = FR.TryGet<SSaveGameTestComponent>(Restored);
    ASSERT_NE(Recreated, nullptr);
    EXPECT_EQ(Recreated->Coins, 0) << "the coin count was in the corrupted dump, not the SaveGameOnly block that recreated the component";
}

TEST(SaveGame, SaveGameObjectRoundTripsWithItsWorlds)
{
    FLevel Session = LoadLevel();
    Play(Session);

    CSaveGameTest* Game = NewObjectUnowned<CSaveGameTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    Game->Score = 4200;
    Game->PlayerName = "Ada";
    Game->SessionOnly = 9;
    Game->Item = NewObject<CSaveGameTestObject>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    Game->Item->Label = "Lamp";
    ASSERT_TRUE(Game->CaptureRegistry("Level", Session.Registry()));

    TVector<uint8> Bytes = SaveGame::SaveGameToBytes(Game);
    ASSERT_FALSE(Bytes.IsEmpty());
    EXPECT_EQ(Game->BeforeSaveCount, 1);
    EXPECT_GT(Game->SavedUnixTime, 0);

    TStrongObjectPtr<CSaveGame> LoadedBase = SaveGame::LoadGameFromBytes(Bytes);
    ASSERT_NE(LoadedBase, nullptr);
    ASSERT_EQ(LoadedBase->GetClass(), CSaveGameTest::StaticClass());
    CSaveGameTest* Loaded = static_cast<CSaveGameTest*>(LoadedBase.Get());
    EXPECT_EQ(Loaded->Score, 4200);
    EXPECT_EQ(Loaded->PlayerName, "Ada");
    EXPECT_EQ(Loaded->SessionOnly, 9);
    EXPECT_EQ(Loaded->SavedUnixTime, Game->SavedUnixTime);
    EXPECT_EQ(Loaded->AfterLoadCount, 1);
    ASSERT_NE(Loaded->Item.Get(), nullptr);
    EXPECT_NE(Loaded->Item.Get(), Game->Item.Get());
    EXPECT_EQ(Loaded->Item->Label, "Lamp");

    FLevel Fresh = LoadLevel();
    EXPECT_FALSE(Loaded->RestoreRegistry("Elsewhere", Fresh.Registry()));
    ASSERT_TRUE(Loaded->RestoreRegistry("Level", Fresh.Registry()));
    EXPECT_EQ(Fresh.Registry().Get<SSaveGameTestComponent>(Fresh.Chest).Coins, 50);
    EXPECT_FALSE(Fresh.Registry().IsValid(Fresh.Crate));
}

TEST(SaveGame, BytesThatAreNotASaveAreRefused)
{
    TVector<uint8> Garbage(64, 0xAB);
    EXPECT_EQ(SaveGame::LoadGameFromBytes(Garbage), nullptr);
    EXPECT_EQ(SaveGame::LoadGameFromBytes(TVector<uint8>()), nullptr);

    CSaveGameTest* Game = NewObjectUnowned<CSaveGameTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    TVector<uint8> Bytes = SaveGame::SaveGameToBytes(Game);
    ASSERT_FALSE(Bytes.IsEmpty());
    Bytes.SetNum(Bytes.Num() / 2);
    EXPECT_EQ(SaveGame::LoadGameFromBytes(Bytes), nullptr);
}

TEST(SaveGame, ABlankedOrAlteredSaveDoesNotLoadAsWrongValues)
{
    CSaveGameTest* Game = NewObjectUnowned<CSaveGameTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    Game->Score = 7;
    const TVector<uint8> Good = SaveGame::SaveGameToBytes(Game);

    TVector<uint8> Altered = Good;
    Altered.Last() ^= 0x01;
    EXPECT_EQ(SaveGame::LoadGameFromBytes(Altered), nullptr);

    TVector<uint8> Blanked = Good;
    Memory::Memset(Blanked.GetData() + Blanked.Num() / 2, 0, size_t(Blanked.Num() - Blanked.Num() / 2));
    EXPECT_EQ(SaveGame::LoadGameFromBytes(Blanked), nullptr);

    EXPECT_NE(SaveGame::LoadGameFromBytes(Good), nullptr);
}

TEST(SaveGame, ASaveFromBeforeTheContentHashStillLoads)
{
    CSaveGameTest* Game = NewObjectUnowned<CSaveGameTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    Game->Score = 7;
    TVector<uint8> Bytes = SaveGame::SaveGameToBytes(Game);

    constexpr int32 kVersionAt = sizeof(uint32);
    constexpr int32 kHashAt = 2 * sizeof(uint32);
    Bytes[kVersionAt] = 1;
    Bytes.RemoveAt(kHashAt, sizeof(uint64));

    const TStrongObjectPtr<CSaveGame> Loaded = SaveGame::LoadGameFromBytes(Bytes);
    ASSERT_NE(Loaded, nullptr);
    EXPECT_EQ(static_cast<CSaveGameTest*>(Loaded.Get())->Score, 7);

    Bytes.SetNum(Bytes.Num() + 64, uint8(0));
    EXPECT_EQ(SaveGame::LoadGameFromBytes(Bytes), nullptr) << "a blanked tail has to be refused even without a hash";
}

TEST(SaveGame, SlotNamesStayInsideTheSaveDirectory)
{
    const FString Directory = SaveGame::GetSaveGameDirectory(0);
    const FString Path = SaveGame::GetSlotFilePath("../../Windows/evil:name", 0);
    ASSERT_GT(Path.Len(), Directory.Len() + 1);
    EXPECT_EQ(Path.Mid(0, Directory.Len() + 1), Directory + "/");
    const FString FileName = Path.Mid(Directory.Len() + 1);
    EXPECT_EQ(FileName.Find('/'), Constants::kIndexNone);
    EXPECT_EQ(FileName.Find('\\'), Constants::kIndexNone);
    EXPECT_EQ(FileName.Find(':'), Constants::kIndexNone);
    EXPECT_TRUE(SaveGame::GetSlotFilePath("...", 0).IsEmpty());
    EXPECT_NE(SaveGame::GetSaveGameDirectory(2), Directory);
}

namespace LuminaSaveGameTests
{
    struct FEventLog
    {
        ECS::TEventReader<SSaveGameCompletedEvent> Reader;
        TVector<SSaveGameCompletedEvent> Completed;
    };

    // The parts of InitializeWorld the save path leans on, its event queues and running systems.
    struct FRunningWorld
    {
        FLevel                 Level = LoadLevel();
        FEventLog              Log;
        CSaveGameTestSystem*   Listener = nullptr;
        CSaveGameSystem*       Saver = nullptr;

        FRunningWorld()
        {
            Listener = NewObjectUnowned<CSaveGameTestSystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            Saver = NewObjectUnowned<CSaveGameSystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            for (CEntitySystem* System : { (CEntitySystem*)Listener, (CEntitySystem*)Saver })
            {
                System->SetOwningWorld(Level.World);
                System->ConfigureSystem();
                Level.World->Systems.Add(System);
                System->OnStartup(SExclusiveContext(FWorldTestAccess::SystemContext(*Level.World)));
            }
        }

        ~FRunningWorld()
        {
            Saver->OnTeardown(SExclusiveContext(FWorldTestAccess::SystemContext(*Level.World)));
        }

        // Requests commit at a sync point before the system can see them, and the completions it sends at the next.
        void EndFrame()
        {
            Level.World->FlushCommands();
            if (Saver->HasWork(FWorldTestAccess::SystemContext(*Level.World)))
            {
                Saver->OnUpdate(FWorldTestAccess::SystemContext(*Level.World));
            }
            Level.World->FlushCommands();
            for (const SSaveGameCompletedEvent& Event : ECS::ReadEvents(Level.World->GetEvents(), Log.Reader))
            {
                Log.Completed.Add(Event);
            }
        }
    };
}

TEST(SaveGame, RequestsRunAtTheSystemUpdateAndReportThroughEventsAndSystems)
{
    const FString Slot = Format("LuminaUnitTest_{}", FGuid::New().ToString());

    FRunningWorld Session;
    Play(Session.Level);
    CSaveGameTest* Game = NewObjectUnowned<CSaveGameTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    Game->Score = 77;

    Session.Level.World->GetSaveGames()->RequestSaveGame(Game, Slot, 0);
    EXPECT_EQ(Session.Listener->SavingCount, 0);
    Session.Level.World->FlushCommands();
    EXPECT_TRUE(Session.Saver->HasWork(FWorldTestAccess::SystemContext(*Session.Level.World)));
    Session.EndFrame();
    EXPECT_FALSE(Session.Saver->HasWork(FWorldTestAccess::SystemContext(*Session.Level.World)));

    EXPECT_EQ(Session.Listener->SavingCount, 1);
    EXPECT_EQ(Session.Listener->LastSaveGame, Game);
    EXPECT_EQ(WizardScript(Session.Level)->SavingCount, 1);
    ASSERT_EQ(Session.Log.Completed.Num(), 1);
    EXPECT_TRUE(Session.Log.Completed[0].bSucceeded);
    EXPECT_EQ(Session.Log.Completed[0].Action, ESaveGameAction::Save);
    EXPECT_TRUE(SaveGame::DoesSaveGameExist(Slot, 0));

    FRunningWorld Fresh;
    Fresh.Level.World->GetSaveGames()->RequestLoadGame(Slot, 0);
    Fresh.EndFrame();
    ASSERT_EQ(Fresh.Log.Completed.Num(), 1);
    const SSaveGameCompletedEvent& Loaded = Fresh.Log.Completed[0];
    EXPECT_TRUE(Loaded.bSucceeded);
    EXPECT_EQ(Loaded.Action, ESaveGameAction::Load);
    ASSERT_NE(Loaded.SaveGame.Get(), nullptr);
    EXPECT_EQ(static_cast<CSaveGameTest*>(Loaded.SaveGame.Get())->Score, 77);
    EXPECT_EQ(Fresh.Listener->RestoredCount, 1);
    EXPECT_EQ(Fresh.Listener->LastSaveGame, Loaded.SaveGame.Get());
    EXPECT_EQ(Fresh.Level.Registry().Get<SSaveGameTestComponent>(Fresh.Level.Chest).Coins, 50);

    EXPECT_TRUE(SaveGame::DeleteGameInSlot(Slot, 0));
    EXPECT_FALSE(SaveGame::DoesSaveGameExist(Slot, 0));

    Fresh.Level.World->GetSaveGames()->RequestLoadGame(Slot, 0);
    Fresh.EndFrame();
    ASSERT_EQ(Fresh.Log.Completed.Num(), 2);
    EXPECT_FALSE(Fresh.Log.Completed[1].bSucceeded);
}
