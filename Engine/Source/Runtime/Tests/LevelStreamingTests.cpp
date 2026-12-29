#include <gtest/gtest.h>

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "NavWorldTestUtil.h"
#include "Networking/INetworkRuntime.h"
#include "SaveGame/SaveGameComponent.h"
#include "SaveGame/SaveGameTestTypes.h"
#include "SaveGame/WorldSaveState.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptableTest.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/EntityGuidComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/LevelInstanceComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Systems/SystemSingletons.h"
#include "World/Entity/TransformUtils.h"
#include "World/Subsystems/CameraSubsystem.h"
#include "World/Subsystems/LevelStreamingSubsystem.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    TStrongObjectPtr<CWorld> NewBareWorld()
    {
        TStrongObjectPtr<CWorld> World(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
        World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World.Get());
        return World;
    }

    // A level as it sits loaded and never started, its entities still pending like any world read from disk.
    struct FTemplateLevel
    {
        TStrongObjectPtr<CWorld> World = NewBareWorld();

        ECS::FRegistry& Registry() const { return FWorldTestAccess::PendingRegistry(*World); }

        ECS::FEntity Add(const FVector3& Location, ECS::FEntity Parent = ECS::NullEntity) const
        {
            const ECS::FEntity Entity = Registry().Create();
            Registry().Emplace<STransformComponent>(Entity, FTransform(Location));
            if (!Parent.IsNull())
            {
                Registry().AttachChild(Entity, Parent);
            }
            return Entity;
        }

        ECS::FEntity AddInstanceOf(const CWorld* Level) const
        {
            const ECS::FEntity Entity = Add(FVector3(0.0f));
            Registry().Emplace<SLevelInstanceComponent>(Entity).Level = Level;
            return Entity;
        }

        // Ids come from the load, so a template built by hand takes them here.
        void Finish() const
        {
            ECS::Utils::AssignMissingEntityGuids(Registry(), World->GetName().ToString().View());
        }
    };

    struct FHost
    {
        TStrongObjectPtr<CWorld> World = NewBareWorld();
        CLevelStreamingSubsystem* Streaming = nullptr;

        explicit FHost(EWorldType Type = EWorldType::Editor)
        {
            RegisterPendingTypes();
            FWorldTestAccess::SetWorldType(*World, Type);
            Registry().SetDestroyDescendantsWithParent(true);
            ECS::FComponentTypeRegistry::Get().RegisterDisablingComponent(ECS::GetComponentTypeID<SInheritedDisabledTag>(), ECS::GetComponentTypeID<SDisabledTag>());
            Streaming = Cast<CLevelStreamingSubsystem>(FWorldTestAccess::CreateSubsystem(*World, CLevelStreamingSubsystem::StaticClass()));
        }

        ~FHost() { FWorldTestAccess::DestroySubsystems(*World); }

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }

        ECS::FEntity PlaceInstance(const CWorld* Level, const FVector3& Location = FVector3(0.0f)) const
        {
            const ECS::FEntity Instance = Registry().Create();
            Registry().Emplace<STransformComponent>(Instance, FTransform(Location));
            SLevelInstanceComponent& Component = Registry().Emplace<SLevelInstanceComponent>(Instance);
            Component.Level = Level;
            Component.bLoadOnStart = false;
            return Instance;
        }

        // A left out or destroyed entity keeps its slot in the level's list, so only the live ones count.
        uint32 NumLive(ECS::FEntity Instance) const
        {
            uint32 Live = 0;
            for (ECS::FEntity Entity : Streaming->GetLevelEntities(Instance))
            {
                Live += Registry().IsValid(Entity) ? 1 : 0;
            }
            return Live;
        }

        // The level index of the entity the level placed at Location, or none.
        uint32 IndexAt(ECS::FEntity Instance, const FVector3& Location) const
        {
            for (ECS::FEntity Entity : Streaming->GetLevelEntities(Instance))
            {
                const STransformComponent* Transform = Registry().IsValid(Entity) ? Registry().TryGet<STransformComponent>(Entity) : nullptr;
                if (Transform != nullptr && Transform->Transform.GetLocation() == Location)
                {
                    return Registry().Get<SStreamedEntityComponent>(Entity).LevelIndex;
                }
            }
            return ~0u;
        }
    };
}

TEST(LevelStreaming, ALoadCopiesTheLevelUnderItsInstanceAndAnUnloadTakesItAllBack)
{
    FHost Host;
    FTemplateLevel Level;
    const ECS::FEntity Root = Level.Add(FVector3(1.0f, 0.0f, 0.0f));
    Level.Add(FVector3(0.0f, 2.0f, 0.0f), Root);
    const ECS::FEntity Settings = Level.Registry().Create();
    Level.Registry().Emplace<SDefaultWorldSettings>(Settings);
    const ECS::FEntity Editor = Level.Registry().Create();
    Level.Registry().Emplace<FEditorComponent>(Editor);
    Level.Finish();

    const ECS::FEntity Instance = Host.PlaceInstance(Level.World.Get());
    const uint32 Before = Host.Registry().NumEntities();

    ASSERT_TRUE(Host.Streaming->LoadLevel(Instance));
    ASSERT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Loaded) << "a resident level streams in at once";

    const TSpan<const ECS::FEntity> Entities = Host.Streaming->GetLevelEntities(Instance);
    ASSERT_EQ(Entities.Num(), 2u) << "the settings and editor entities stay with their own level";
    EXPECT_EQ(Host.Registry().NumEntities(), Before + 2);

    const ECS::FHierarchy& Hierarchy = Host.Registry().GetHierarchy();
    uint32 Roots = 0;
    for (uint32 Index = 0; Index < (uint32)Entities.Num(); ++Index)
    {
        const ECS::FEntity Entity = Entities[Index];
        EXPECT_TRUE(Host.Registry().HasAll<FTransientEntityTag>(Entity)) << "a streamed entity is never saved into the host";
        const SStreamedEntityComponent& Streamed = Host.Registry().Get<SStreamedEntityComponent>(Entity);
        EXPECT_EQ(Streamed.Instance, Instance);
        EXPECT_EQ(Streamed.LevelIndex, Index);
        Roots += Hierarchy.GetParent(Entity) == Instance ? 1 : 0;
    }
    EXPECT_EQ(Roots, 1u) << "only the level's root hangs off the instance, and its child keeps its own parent";

    Host.Streaming->UnloadLevel(Instance);
    EXPECT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Unloaded);
    EXPECT_EQ(Host.Streaming->GetLevelEntities(Instance).Num(), 0u);
    EXPECT_EQ(Host.Registry().NumEntities(), Before) << "an unload leaves the registry as it was";
    EXPECT_TRUE(Host.Registry().IsValid(Instance)) << "the instance itself stays, ready to load again";
}

TEST(LevelStreaming, AnEntityKeepsItsLevelIndexAcrossInstancesAndReloads)
{
    FHost Host;
    FTemplateLevel Level;
    const FVector3 Spot(3.0f, 0.0f, 0.0f);
    Level.Add(FVector3(0.0f));
    Level.Add(Spot);
    Level.Finish();

    const ECS::FEntity First = Host.PlaceInstance(Level.World.Get());
    const ECS::FEntity Second = Host.PlaceInstance(Level.World.Get());
    Host.Streaming->LoadLevel(First);
    Host.Streaming->LoadLevel(Second);
    const uint32 Index = Host.IndexAt(First, Spot);
    ASSERT_NE(Index, ~0u);
    EXPECT_EQ(Host.IndexAt(Second, Spot), Index) << "the index is the entity's place in the level, whichever copy it is in";

    Host.Streaming->UnloadLevel(First);
    Host.Streaming->LoadLevel(First);
    EXPECT_EQ(Host.IndexAt(First, Spot), Index) << "a reload gives the same entity the same index";
}

TEST(LevelStreaming, AWorldSingletonTheHostAlreadyHasIsLeftOutWithItsChildren)
{
    FHost Host;
    FTemplateLevel Level;
    const ECS::FEntity Sky = Level.Add(FVector3(0.0f));
    Level.Registry().Emplace<SEnvironmentComponent>(Sky);
    Level.Add(FVector3(1.0f), Sky);
    Level.Add(FVector3(2.0f));
    Level.Finish();

    const ECS::FEntity Alone = Host.PlaceInstance(Level.World.Get());
    Host.Streaming->LoadLevel(Alone);
    EXPECT_EQ(Host.NumLive(Alone), 3u) << "a host without a sky takes the level's";
    const uint32 Index = Host.IndexAt(Alone, FVector3(2.0f));
    Host.Streaming->UnloadLevel(Alone);

    Host.Registry().Emplace<SEnvironmentComponent>(Host.Registry().Create());
    const ECS::FEntity Instance = Host.PlaceInstance(Level.World.Get());
    Host.Streaming->LoadLevel(Instance);
    EXPECT_EQ(Host.NumLive(Instance), 1u) << "the level's sky and what hangs off it stay out";
    EXPECT_EQ(Host.IndexAt(Instance, FVector3(2.0f)), Index) << "and what is left keeps its number, which is how a server and a client name it";
}

TEST(LevelStreaming, MovingOrDisablingTheInstanceCarriesItsLevel)
{
    FHost Host;
    FTemplateLevel Level;
    Level.Add(FVector3(1.0f, 0.0f, 0.0f));
    Level.Finish();

    const ECS::FEntity Instance = Host.PlaceInstance(Level.World.Get(), FVector3(10.0f, 0.0f, 0.0f));
    Host.Streaming->LoadLevel(Instance);
    const ECS::FEntity Streamed = Host.Streaming->GetLevelEntities(Instance)[0];

    EXPECT_EQ(ECS::Utils::ComputeWorldTransform(Host.Registry(), Streamed).GetLocation(), FVector3(11.0f, 0.0f, 0.0f))
        << "the level sits where its instance is";

    Host.Registry().Get<STransformComponent>(Instance).SetTransform(FTransform(FVector3(-5.0f, 0.0f, 0.0f)));
    EXPECT_EQ(ECS::Utils::ComputeWorldTransform(Host.Registry(), Streamed).GetLocation(), FVector3(-4.0f, 0.0f, 0.0f));

    Host.Registry().Emplace<SDisabledTag>(Instance);
    EXPECT_TRUE(Host.Registry().HasAll<SInheritedDisabledTag>(Streamed)) << "disabling the instance switches its whole level off";
    Host.Registry().Remove<SDisabledTag>(Instance);
    EXPECT_FALSE(Host.Registry().HasAll<SInheritedDisabledTag>(Streamed));
}

TEST(LevelStreaming, RemovingOrDestroyingTheInstanceUnloadsItsLevel)
{
    FHost Host;
    FTemplateLevel Level;
    Level.Add(FVector3(0.0f));
    Level.Finish();

    const ECS::FEntity Removed = Host.PlaceInstance(Level.World.Get());
    const ECS::FEntity Destroyed = Host.PlaceInstance(Level.World.Get());
    const uint32 Before = Host.Registry().NumEntities();
    Host.Streaming->LoadLevel(Removed);
    Host.Streaming->LoadLevel(Destroyed);

    // A component may not leave mid-signal, so the drop waits for the next update.
    Host.Registry().Remove<SLevelInstanceComponent>(Removed);
    Host.World->DestroyEntity(Destroyed);
    Host.Streaming->OnUpdate(0.0f);

    EXPECT_EQ(Host.Streaming->GetLevelState(Removed), ELevelState::Unloaded);
    EXPECT_EQ(Host.Streaming->GetLevelState(Destroyed), ELevelState::Unloaded);
    EXPECT_EQ(Host.Registry().NumEntities(), Before - 1) << "only the destroyed instance itself is gone besides both levels";
}

TEST(LevelStreaming, ANestedLevelStreamsInWithItsParentAndACycleIsRefused)
{
    FHost Host;
    FTemplateLevel Inner;
    FTemplateLevel Outer;
    Outer.AddInstanceOf(Inner.World.Get());
    Inner.Add(FVector3(0.0f));
    Inner.Finish();
    Outer.Finish();

    const ECS::FEntity Instance = Host.PlaceInstance(Outer.World.Get());
    Host.Streaming->LoadLevel(Instance);
    const ECS::FEntity NestedInstance = Host.Streaming->GetLevelEntities(Instance)[0];
    EXPECT_EQ(Host.Streaming->GetLevelState(NestedInstance), ELevelState::Loaded) << "a level's own instances load with it";
    EXPECT_EQ(Host.Streaming->GetLevelEntities(NestedInstance).Num(), 1u);

    Host.Streaming->UnloadLevel(Instance);
    Host.Streaming->OnUpdate(0.0f);
    EXPECT_EQ(Host.Streaming->GetLevelState(NestedInstance), ELevelState::Unloaded) << "unloading the outer level drops the nested one";

    FTemplateLevel Loop;
    Loop.AddInstanceOf(Loop.World.Get());
    Loop.Finish();
    const ECS::FEntity LoopInstance = Host.PlaceInstance(Loop.World.Get());
    Host.Streaming->LoadLevel(LoopInstance);
    EXPECT_EQ(Host.Streaming->GetLevelState(LoopInstance), ELevelState::Loaded);
    const ECS::FEntity Inside = Host.Streaming->GetLevelEntities(LoopInstance)[0];
    EXPECT_EQ(Host.Streaming->GetLevelState(Inside), ELevelState::Unloaded) << "a level that contains itself stops one deep";
}

namespace
{
    // A level with a chest holding coins and a vase a player can break, placed once in a game world.
    struct FSavedLevelScene
    {
        FTemplateLevel Level;
        ECS::FEntity ChestTemplate;

        FSavedLevelScene()
        {
            ChestTemplate = Level.Add(FVector3(1.0f, 0.0f, 0.0f));
            Level.Registry().Emplace<SSaveGameTestComponent>(ChestTemplate).Coins = 1;
            const ECS::FEntity Vase = Level.Add(FVector3(2.0f, 0.0f, 0.0f));
            Level.Registry().Emplace<SSaveGameComponent>(Vase).bRespawn = false;
            Level.Finish();
        }

        // The instance is placed before the level ids are recorded, as an authored one would be.
        ECS::FEntity Place(FHost& Host) const
        {
            const ECS::FEntity Instance = Host.PlaceInstance(Level.World.Get());
            SaveGame::RecordLevelEntities(Host.Registry());
            return Instance;
        }

        static ECS::FEntity Find(FHost& Host, ECS::FEntity Instance, const FVector3& Location)
        {
            for (ECS::FEntity Entity : Host.Streaming->GetLevelEntities(Instance))
            {
                const STransformComponent* Transform = Host.Registry().TryGet<STransformComponent>(Entity);
                if (Host.Registry().IsValid(Entity) && Transform != nullptr && Transform->Transform.GetLocation() == Location)
                {
                    return Entity;
                }
            }
            return ECS::NullEntity;
        }
    };

    const FVector3 ChestSpot(1.0f, 0.0f, 0.0f);
    const FVector3 VaseSpot(2.0f, 0.0f, 0.0f);
}

TEST(LevelStreaming, ALevelStreamedOutAndBackInIsAsThePlayerLeftIt)
{
    FHost Host(EWorldType::Game);
    FSavedLevelScene Scene;
    const ECS::FEntity Instance = Scene.Place(Host);

    Host.Streaming->LoadLevel(Instance);
    Host.Registry().Get<SSaveGameTestComponent>(FSavedLevelScene::Find(Host, Instance, ChestSpot)).Coins = 7;
    Host.World->DestroyEntity(FSavedLevelScene::Find(Host, Instance, VaseSpot));

    Host.Streaming->UnloadLevel(Instance);
    Host.Streaming->LoadLevel(Instance);

    const ECS::FEntity Chest = FSavedLevelScene::Find(Host, Instance, ChestSpot);
    ASSERT_FALSE(Chest.IsNull());
    EXPECT_EQ(Host.Registry().Get<SSaveGameTestComponent>(Chest).Coins, 7);
    EXPECT_TRUE(FSavedLevelScene::Find(Host, Instance, VaseSpot).IsNull()) << "the broken vase stays broken";
}

TEST(LevelStreaming, ASaveCarriesALevelsStateIntoAWorldThatLoadsItLater)
{
    // One level read by both sessions, as both would read the same file.
    FSavedLevelScene Scene;
    TVector<uint8> Bytes;
    {
        FHost Session(EWorldType::Game);
        const ECS::FEntity Instance = Scene.Place(Session);
        Session.Streaming->LoadLevel(Instance);
        Session.Registry().Get<SSaveGameTestComponent>(FSavedLevelScene::Find(Session, Instance, ChestSpot)).Coins = 9;
        Session.World->DestroyEntity(FSavedLevelScene::Find(Session, Instance, VaseSpot));

        FMemoryWriter Writer(Bytes);
        ASSERT_TRUE(SaveGame::SerializeRegistry(Writer, Session.Registry()));
    }

    FHost Fresh(EWorldType::Game);
    const ECS::FEntity Instance = Scene.Place(Fresh);
    FMemoryReader Reader(Bytes);
    ASSERT_TRUE(SaveGame::SerializeRegistry(Reader, Fresh.Registry()));
    EXPECT_EQ(Fresh.Streaming->GetLevelState(Instance), ELevelState::Unloaded) << "a restore leaves streaming to the game";

    Fresh.Streaming->LoadLevel(Instance);
    const ECS::FEntity Chest = FSavedLevelScene::Find(Fresh, Instance, ChestSpot);
    ASSERT_FALSE(Chest.IsNull());
    EXPECT_EQ(Fresh.Registry().Get<SSaveGameTestComponent>(Chest).Coins, 9);
    EXPECT_TRUE(FSavedLevelScene::Find(Fresh, Instance, VaseSpot).IsNull());

    FMemoryReader Again(Bytes);
    Fresh.Registry().Get<SSaveGameTestComponent>(Chest).Coins = 100;
    ASSERT_TRUE(SaveGame::SerializeRegistry(Again, Fresh.Registry()));
    EXPECT_EQ(Fresh.Registry().Get<SSaveGameTestComponent>(Chest).Coins, 9) << "a restore reaches a level that is already loaded";
}

TEST(LevelStreaming, NamingALevelAfterPlacingTheInstanceLoadsItAndNamingAnotherRestreamsIt)
{
    FHost Host;
    FTemplateLevel First;
    First.Add(FVector3(1.0f, 0.0f, 0.0f));
    First.Finish();
    FTemplateLevel Second;
    Second.Add(FVector3(2.0f, 0.0f, 0.0f));
    Second.Add(FVector3(3.0f, 0.0f, 0.0f));
    Second.Finish();

    // Placed the way the editor does, the level picked afterwards.
    const ECS::FEntity Instance = Host.Registry().Create();
    Host.Registry().Emplace<SLevelInstanceComponent>(Instance);
    Host.Streaming->OnUpdate(0.0f);
    EXPECT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Unloaded);

    Host.Registry().Get<SLevelInstanceComponent>(Instance).Level = First.World.Get();
    Host.Streaming->OnUpdate(0.0f);
    ASSERT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Loaded);
    EXPECT_EQ(Host.Streaming->GetLevelEntities(Instance).Num(), 1);

    Host.Registry().Get<SLevelInstanceComponent>(Instance).Level = Second.World.Get();
    Host.Streaming->OnUpdate(0.0f);
    ASSERT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Loaded);
    EXPECT_EQ(Host.Streaming->GetLevelEntities(Instance).Num(), 2);
    EXPECT_EQ(Host.IndexAt(Instance, FVector3(1.0f, 0.0f, 0.0f)), ~0u) << "the first level went with the swap";

    Host.Streaming->UnloadLevel(Instance);
    Host.Streaming->OnUpdate(0.0f);
    EXPECT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Unloaded) << "an unload gameplay asked for holds";
}

namespace
{
    TStrongObjectPtr<CPrefab> NewPrefab()
    {
        return TStrongObjectPtr<CPrefab>(NewObject<CPrefab>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    }

    ECS::FEntity AddPrefabNode(ECS::FRegistry& Registry, const char* StableID, ECS::FEntity Parent = ECS::NullEntity)
    {
        const ECS::FEntity Entity = Registry.Create();
        Registry.Emplace<SPrefabComponent>(Entity).StableID = FName(StableID);
        Registry.Emplace<STransformComponent>(Entity);
        if (!Parent.IsNull())
        {
            Registry.AttachChild(Entity, Parent);
        }
        return Entity;
    }

    // A placed node of Prefab, stamped the way Instantiate stamps one.
    ECS::FEntity AddPlacedNode(ECS::FRegistry& Registry, CPrefab* Prefab, const char* StableID, bool bIsRoot, ECS::FEntity Parent = ECS::NullEntity)
    {
        const ECS::FEntity Entity = Registry.Create();
        Registry.Emplace<STransformComponent>(Entity);
        SPrefabInstanceComponent& Placed = Registry.Emplace<SPrefabInstanceComponent>(Entity);
        Placed.SourcePrefab = Prefab;
        Placed.StableID = FName(StableID);
        Placed.bIsRoot = bIsRoot;
        if (!Parent.IsNull())
        {
            Registry.AttachChild(Entity, Parent);
        }
        return Entity;
    }

    ECS::FEntity FindPlacedNode(FHost& Host, ECS::FEntity Instance, const char* StableID)
    {
        for (ECS::FEntity Entity : Host.Streaming->GetLevelEntities(Instance))
        {
            const SPrefabInstanceComponent* Placed = Host.Registry().IsValid(Entity) ? Host.Registry().TryGet<SPrefabInstanceComponent>(Entity) : nullptr;
            if (Placed != nullptr && Placed->StableID == FName(StableID))
            {
                return Entity;
            }
        }
        return ECS::NullEntity;
    }

    // Counts the entities under Instance that lack the marks its level gives each one it owns.
    int32 CountUnmarked(FHost& Host, ECS::FEntity Instance)
    {
        int32 Unmarked = 0;
        Host.Registry().GetHierarchy().ForEachDescendant(Instance, [&](ECS::FEntity Entity)
        {
            const SStreamedEntityComponent* Streamed = Host.Registry().TryGet<SStreamedEntityComponent>(Entity);
            if (Streamed == nullptr || Streamed->Instance != Instance || !Host.Registry().HasAll<FTransientEntityTag>(Entity))
            {
                ++Unmarked;
            }
        });
        return Unmarked;
    }

    // A prefab of a root and one child, placed once in a level.
    struct FPrefabLevel
    {
        TStrongObjectPtr<CPrefab> Prefab = NewPrefab();
        ECS::FEntity PrefabRoot;
        FTemplateLevel Level;

        FPrefabLevel()
        {
            PrefabRoot = AddPrefabNode(Prefab->Registry, "root");
            AddPrefabNode(Prefab->Registry, "child", PrefabRoot);

            const ECS::FEntity Placed = AddPlacedNode(Level.Registry(), Prefab.Get(), "root", true);
            AddPlacedNode(Level.Registry(), Prefab.Get(), "child", false, Placed);
            Level.Finish();
        }
    };
}

TEST(LevelStreaming, APrefabPlacedInALevelKeepsItsLevelMarksAndBringsTheNodesItGainedSince)
{
    FHost Host;
    FPrefabLevel Scene;
    AddPrefabNode(Scene.Prefab->Registry, "extra", Scene.PrefabRoot);

    const ECS::FEntity Instance = Host.PlaceInstance(Scene.Level.World.Get());
    const uint32 Before = Host.Registry().NumEntities();
    ASSERT_TRUE(Host.Streaming->LoadLevel(Instance));

    ASSERT_EQ(Host.Streaming->GetLevelEntities(Instance).Num(), 3) << "the node the prefab gained since the level was saved joins the level";
    const ECS::FEntity Extra = FindPlacedNode(Host, Instance, "extra");
    ASSERT_FALSE(Extra.IsNull());
    EXPECT_EQ(Host.Registry().Get<SStreamedEntityComponent>(Extra).LevelIndex, 2u);
    EXPECT_EQ(CountUnmarked(Host, Instance), 0) << "the refresh keeps the marks of the nodes the level copied";

    Host.Streaming->UnloadLevel(Instance);
    EXPECT_EQ(Host.Registry().NumEntities(), Before) << "the node the refresh added leaves with the level";

    ASSERT_TRUE(Host.Streaming->LoadLevel(Instance));
    EXPECT_EQ(Host.Registry().Get<SStreamedEntityComponent>(FindPlacedNode(Host, Instance, "extra")).LevelIndex, 2u) << "and comes back under the same index";
}

TEST(LevelStreaming, APrefabEditedWhileItsLevelIsLoadedHandsItsNewNodesToTheLevel)
{
    FHost Host;
    FPrefabLevel Scene;
    const ECS::FEntity Instance = Host.PlaceInstance(Scene.Level.World.Get());
    const uint32 Before = Host.Registry().NumEntities();
    ASSERT_TRUE(Host.Streaming->LoadLevel(Instance));

    AddPrefabNode(Scene.Prefab->Registry, "late", Scene.PrefabRoot);
    Scene.Prefab->RefreshInstance(Host.World.Get(), FindPlacedNode(Host, Instance, "root"));

    const ECS::FEntity Late = FindPlacedNode(Host, Instance, "late");
    ASSERT_FALSE(Late.IsNull());
    EXPECT_TRUE(Host.Registry().HasAll<FHideInSceneOutliner>(Late)) << "an editor world never lists or saves it";
    EXPECT_EQ(CountUnmarked(Host, Instance), 0);

    Host.Streaming->UnloadLevel(Instance);
    EXPECT_EQ(Host.Registry().NumEntities(), Before);
}

TEST(LevelStreaming, APrefabHoldingALevelInstanceStreamsItAndItsRefreshLeavesTheLevelAlone)
{
    FHost Host;
    FTemplateLevel Level;
    Level.Add(FVector3(1.0f, 0.0f, 0.0f));
    Level.Add(FVector3(2.0f, 0.0f, 0.0f));
    Level.Finish();

    TStrongObjectPtr<CPrefab> Prefab = NewPrefab();
    const ECS::FEntity PrefabRoot = AddPrefabNode(Prefab->Registry, "root");
    const ECS::FEntity PrefabDoor = AddPrefabNode(Prefab->Registry, "door", PrefabRoot);
    Prefab->Registry.Emplace<SLevelInstanceComponent>(PrefabDoor).Level = Level.World.Get();

    const ECS::FEntity Root = AddPlacedNode(Host.Registry(), Prefab.Get(), "root", true);
    const ECS::FEntity Door = AddPlacedNode(Host.Registry(), Prefab.Get(), "door", false, Root);
    Host.Registry().Emplace<SLevelInstanceComponent>(Door).Level = Level.World.Get();
    const uint32 Placed = Host.Registry().NumEntities();

    Host.Streaming->OnUpdate(0.0f);
    ASSERT_EQ(Host.Streaming->GetLevelState(Door), ELevelState::Loaded);
    EXPECT_EQ(Host.Registry().NumEntities(), Placed + 2);

    Prefab->RefreshInstance(Host.World.Get(), Root);
    Host.Streaming->OnUpdate(0.0f);
    EXPECT_EQ(Host.Streaming->GetLevelState(Door), ELevelState::Loaded) << "rewriting the instance node from its prefab does not restream it";
    EXPECT_EQ(Host.Registry().NumEntities(), Placed + 2) << "and the level is neither copied nor dropped";
    EXPECT_EQ(CountUnmarked(Host, Door), 0);

    Prefab->Registry.Destroy(PrefabDoor);
    Prefab->RefreshInstance(Host.World.Get(), Root);
    Host.Streaming->OnUpdate(0.0f);
    EXPECT_FALSE(Host.Registry().IsValid(Door));
    EXPECT_EQ(Host.Registry().NumEntities(), Placed - 1) << "the door the prefab dropped takes its level along";
}

TEST(LevelStreaming, ASixDeepChainOfLevelsLoadsWholeAndUnloadsWhole)
{
    constexpr int32 Depth = 6;
    FHost Host;
    FTemplateLevel Levels[Depth];
    for (int32 Index = Depth - 1; Index >= 0; --Index)
    {
        Levels[Index].Add(FVector3((float)Index, 0.0f, 0.0f));
        Levels[Index].Add(FVector3((float)Index, 1.0f, 0.0f));
        if (Index + 1 < Depth)
        {
            Levels[Index].AddInstanceOf(Levels[Index + 1].World.Get());
        }
        Levels[Index].Finish();
    }

    const ECS::FEntity Top = Host.PlaceInstance(Levels[0].World.Get());
    const uint32 Before = Host.Registry().NumEntities();
    ASSERT_TRUE(Host.Streaming->LoadLevel(Top));

    // Two entities a level and an instance for each but the last.
    EXPECT_EQ(Host.Registry().NumEntities(), Before + Depth * 2 + (Depth - 1));

    ECS::FEntity Deepest = Top;
    TVector<ECS::FEntity> Chain;
    for (int32 Index = 1; Index < Depth; ++Index)
    {
        ECS::FEntity Next = ECS::NullEntity;
        for (ECS::FEntity Entity : Host.Streaming->GetLevelEntities(Deepest))
        {
            if (Host.Registry().HasAll<SLevelInstanceComponent>(Entity))
            {
                Next = Entity;
            }
        }
        ASSERT_FALSE(Next.IsNull()) << "level " << Index << " is placed";
        ASSERT_EQ(Host.Streaming->GetLevelState(Next), ELevelState::Loaded) << "level " << Index << " loads with its parent";
        Chain.Add(Next);
        Deepest = Next;
    }
    const FVector3 DeepSpot((float)(Depth - 1), 1.0f, 0.0f);
    const uint32 DeepIndex = Host.IndexAt(Deepest, DeepSpot);
    EXPECT_NE(DeepIndex, ~0u);
    EXPECT_EQ(ECS::Utils::ComputeWorldTransform(Host.Registry(), Host.Streaming->GetLevelEntities(Deepest)[DeepIndex]).GetLocation(), DeepSpot);

    Host.Streaming->UnloadLevel(Top);
    Host.Streaming->OnUpdate(0.0f);
    EXPECT_EQ(Host.Registry().NumEntities(), Before) << "every nested level goes with the top one";
    for (ECS::FEntity Nested : Chain)
    {
        EXPECT_EQ(Host.Streaming->GetLevelState(Nested), ELevelState::Unloaded);
    }

    ASSERT_TRUE(Host.Streaming->LoadLevel(Top));
    EXPECT_EQ(Host.Registry().NumEntities(), Before + Depth * 2 + (Depth - 1)) << "and the whole chain comes back once";
}

namespace
{
    // An outer level holding a middle one holding the saved scene, so the scene is two instances deep.
    struct FNestedSavedScene
    {
        FSavedLevelScene Inner;
        FTemplateLevel Middle;
        FTemplateLevel Outer;

        FNestedSavedScene()
        {
            Middle.AddInstanceOf(Inner.Level.World.Get());
            Middle.Finish();
            Outer.AddInstanceOf(Middle.World.Get());
            Outer.Finish();
        }

        static ECS::FEntity NestedInstanceIn(FHost& Host, ECS::FEntity Instance)
        {
            for (ECS::FEntity Entity : Host.Streaming->GetLevelEntities(Instance))
            {
                if (Host.Registry().IsValid(Entity) && Host.Registry().HasAll<SLevelInstanceComponent>(Entity))
                {
                    return Entity;
                }
            }
            return ECS::NullEntity;
        }

        static ECS::FEntity Scene(FHost& Host, ECS::FEntity Top)
        {
            return NestedInstanceIn(Host, NestedInstanceIn(Host, Top));
        }
    };
}

TEST(LevelStreaming, UnloadingAnOuterLevelKeepsWhatThePlayerDidInsideItsNestedLevels)
{
    FHost Host(EWorldType::Game);
    FNestedSavedScene Scene;
    const ECS::FEntity Top = Host.PlaceInstance(Scene.Outer.World.Get());
    SaveGame::RecordLevelEntities(Host.Registry());

    ASSERT_TRUE(Host.Streaming->LoadLevel(Top));
    ECS::FEntity Inner = FNestedSavedScene::Scene(Host, Top);
    ASSERT_EQ(Host.Streaming->GetLevelState(Inner), ELevelState::Loaded);
    Host.Registry().Get<SSaveGameTestComponent>(FSavedLevelScene::Find(Host, Inner, ChestSpot)).Coins = 5;
    Host.World->DestroyEntity(FSavedLevelScene::Find(Host, Inner, VaseSpot));

    Host.Streaming->UnloadLevel(Top);
    Host.Streaming->OnUpdate(0.0f);
    ASSERT_TRUE(Host.Streaming->LoadLevel(Top));

    Inner = FNestedSavedScene::Scene(Host, Top);
    const ECS::FEntity Chest = FSavedLevelScene::Find(Host, Inner, ChestSpot);
    ASSERT_FALSE(Chest.IsNull()) << "the nested level must not come back empty";
    EXPECT_EQ(Host.Registry().Get<SSaveGameTestComponent>(Chest).Coins, 5);
    EXPECT_TRUE(FSavedLevelScene::Find(Host, Inner, VaseSpot).IsNull());
}

TEST(LevelStreaming, DestroyingAnAncestorOfAnInstanceKeepsWhatThePlayerDidInItsLevel)
{
    FHost Host(EWorldType::Game);
    FSavedLevelScene Scene;

    const ECS::FEntity Town = Host.Registry().Create();
    Host.Registry().Emplace<STransformComponent>(Town);
    const ECS::FEntity Instance = Host.PlaceInstance(Scene.Level.World.Get());
    Host.Registry().AttachChild(Instance, Town);
    Host.Registry().Emplace<SSaveGameComponent>(Instance).SaveKey = FName("Cellar");

    ASSERT_TRUE(Host.Streaming->LoadLevel(Instance));
    Host.Registry().Get<SSaveGameTestComponent>(FSavedLevelScene::Find(Host, Instance, ChestSpot)).Coins = 3;
    Host.World->DestroyEntity(Town);
    Host.Streaming->OnUpdate(0.0f);

    const ECS::FEntity Rebuilt = Host.PlaceInstance(Scene.Level.World.Get());
    Host.Registry().Emplace<SSaveGameComponent>(Rebuilt).SaveKey = FName("Cellar");
    ASSERT_TRUE(Host.Streaming->LoadLevel(Rebuilt));
    const ECS::FEntity Chest = FSavedLevelScene::Find(Host, Rebuilt, ChestSpot);
    ASSERT_FALSE(Chest.IsNull());
    EXPECT_EQ(Host.Registry().Get<SSaveGameTestComponent>(Chest).Coins, 3) << "the level was saved before the destroy took it";
}

TEST(LevelStreaming, AnInstanceRemovedAndRestoredBeforeTheNextUpdateStreamsInOnce)
{
    FHost Host;
    FTemplateLevel Level;
    Level.Add(FVector3(1.0f, 0.0f, 0.0f));
    Level.Finish();

    const ECS::FEntity Instance = Host.PlaceInstance(Level.World.Get());
    Host.Registry().Get<SLevelInstanceComponent>(Instance).bLoadOnStart = true;
    Host.Streaming->OnUpdate(0.0f);
    const uint32 Loaded = Host.Registry().NumEntities();
    ASSERT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Loaded);

    // As an undo restores a deleted instance under its own id.
    const SLevelInstanceComponent Saved = Host.Registry().Get<SLevelInstanceComponent>(Instance);
    Host.Registry().Remove<SLevelInstanceComponent>(Instance);
    Host.Registry().Emplace<SLevelInstanceComponent>(Instance, Saved);
    Host.Streaming->OnUpdate(0.0f);

    EXPECT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Loaded) << "the restored instance is not held as unloaded";
    EXPECT_EQ(Host.Registry().NumEntities(), Loaded) << "and its level is there exactly once";
}

TEST(LevelStreaming, DuplicatingAnInstanceCopiesTheInstanceAndNotWhatItStreamedIn)
{
    FHost Host;
    FTemplateLevel Level;
    Level.Add(FVector3(1.0f, 0.0f, 0.0f));
    Level.Add(FVector3(2.0f, 0.0f, 0.0f));
    Level.Finish();

    const ECS::FEntity Instance = Host.PlaceInstance(Level.World.Get());
    ASSERT_TRUE(Host.Streaming->LoadLevel(Instance));
    const uint32 Loaded = Host.Registry().NumEntities();

    const ECS::FEntity Copy = Host.World->DuplicateEntity(Instance);
    EXPECT_EQ(Host.Registry().NumEntities(), Loaded + 1);
    EXPECT_TRUE(Host.Registry().GetHierarchy().GetFirstChild(Copy).IsNull());
    ASSERT_TRUE(Host.Streaming->LoadLevel(Copy));
    EXPECT_EQ(Host.Registry().NumEntities(), Loaded + 3) << "the copy streams a level of its own";

    // A copy of a streamed entity is a plain entity the level's unload leaves alone.
    const ECS::FEntity Streamed = Host.Streaming->GetLevelEntities(Instance)[0];
    const ECS::FEntity Kept = Host.World->DuplicateEntity(Streamed);
    const bool bKeepsLevelMarks = Host.Registry().HasAny<SStreamedEntityComponent, FTransientEntityTag, FHideInSceneOutliner>(Kept);
    EXPECT_FALSE(bKeepsLevelMarks);
    Host.Streaming->UnloadLevel(Instance);
    EXPECT_TRUE(Host.Registry().IsValid(Kept));
}

TEST(LevelStreaming, APrefabMadeFromAnEntityHoldingAnInstanceLeavesItsLevelOut)
{
    FHost Host;
    FTemplateLevel Level;
    Level.Add(FVector3(1.0f, 0.0f, 0.0f));
    Level.Add(FVector3(2.0f, 0.0f, 0.0f));
    Level.Finish();

    const ECS::FEntity Root = Host.Registry().Create();
    Host.Registry().Emplace<STransformComponent>(Root);
    const ECS::FEntity Instance = Host.PlaceInstance(Level.World.Get());
    Host.Registry().AttachChild(Instance, Root);
    ASSERT_TRUE(Host.Streaming->LoadLevel(Instance));

    TStrongObjectPtr<CPrefab> Prefab = NewPrefab();
    Prefab->CaptureFromWorld(Host.World.Get(), Root);
    EXPECT_EQ(Prefab->Registry.NumEntities(), 2u) << "the root and the instance, which streams its level wherever the prefab is placed";
}

namespace
{
    // Everything a restore reads and writes, taken the way a save file takes it.
    TVector<uint8> SaveWorld(FHost& Host)
    {
        TVector<uint8> Bytes;
        FMemoryWriter Writer(Bytes);
        EXPECT_TRUE(SaveGame::SerializeRegistry(Writer, Host.Registry()));
        return Bytes;
    }

    void RestoreWorld(FHost& Host, const TVector<uint8>& Bytes)
    {
        FMemoryReader Reader(Bytes);
        EXPECT_TRUE(SaveGame::SerializeRegistry(Reader, Host.Registry()));
    }

    int32& CoinsAt(FHost& Host, ECS::FEntity Instance)
    {
        return Host.Registry().Get<SSaveGameTestComponent>(FSavedLevelScene::Find(Host, Instance, ChestSpot)).Coins;
    }
}

TEST(LevelStreaming, RestoringASaveMadeBeforeALevelWasVisitedPutsItBackAsAuthored)
{
    FHost Host(EWorldType::Game);
    FSavedLevelScene Scene;
    const ECS::FEntity Instance = Scene.Place(Host);
    const TVector<uint8> Unvisited = SaveWorld(Host);

    Host.Streaming->LoadLevel(Instance);
    CoinsAt(Host, Instance) = 7;
    Host.World->DestroyEntity(FSavedLevelScene::Find(Host, Instance, VaseSpot));
    RestoreWorld(Host, Unvisited);

    ASSERT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Loaded) << "a restore leaves streaming to the game";
    EXPECT_EQ(CoinsAt(Host, Instance), 1);
    EXPECT_FALSE(FSavedLevelScene::Find(Host, Instance, VaseSpot).IsNull());
}

TEST(LevelStreaming, RestoringBringsBackWhatWasDestroyedSinceTheSave)
{
    FHost Host(EWorldType::Game);
    FSavedLevelScene Scene;
    const ECS::FEntity Instance = Scene.Place(Host);
    Host.Streaming->LoadLevel(Instance);
    CoinsAt(Host, Instance) = 5;
    const TVector<uint8> VaseWhole = SaveWorld(Host);

    CoinsAt(Host, Instance) = 6;
    Host.World->DestroyEntity(FSavedLevelScene::Find(Host, Instance, VaseSpot));
    RestoreWorld(Host, VaseWhole);

    EXPECT_EQ(CoinsAt(Host, Instance), 5);
    EXPECT_FALSE(FSavedLevelScene::Find(Host, Instance, VaseSpot).IsNull());
}

TEST(LevelStreaming, ARestoreIsNotOverwrittenByTheNestedLevelItTakesAway)
{
    FHost Host(EWorldType::Game);
    FSavedLevelScene Inner;
    FTemplateLevel Outer;
    Outer.AddInstanceOf(Inner.Level.World.Get());
    Outer.Finish();
    const ECS::FEntity Instance = Host.PlaceInstance(Outer.World.Get());
    SaveGame::RecordLevelEntities(Host.Registry());

    Host.Streaming->LoadLevel(Instance);
    ECS::FEntity Nested = Host.Streaming->GetLevelEntities(Instance)[0];
    const FString NestedKey = Host.Streaming->GetSaveKey(Nested);
    ASSERT_FALSE(NestedKey.IsEmpty());
    CoinsAt(Host, Nested) = 9;
    Host.World->DestroyEntity(Nested);
    Host.Streaming->OnUpdate(0.0f);
    const TVector<uint8> NestedGone = SaveWorld(Host);

    const auto SavedState = [&]
    {
        TVector<TPair<FString, TVector<uint8>>> Levels;
        Host.Streaming->CaptureSaveState(Levels);
        for (const TPair<FString, TVector<uint8>>& Level : Levels)
        {
            if (Level.Key == NestedKey)
            {
                return Level.Value;
            }
        }
        return TVector<uint8>();
    };
    const TVector<uint8> AsSaved = SavedState();
    ASSERT_FALSE(AsSaved.IsEmpty());

    // The next session, with the nested level alive and holding something else.
    Host.Streaming->RestoreSaveState({});
    Nested = Host.Streaming->GetLevelEntities(Instance)[0];
    ASSERT_EQ(Host.Streaming->GetLevelState(Nested), ELevelState::Loaded);
    CoinsAt(Host, Nested) = 2;

    RestoreWorld(Host, NestedGone);
    EXPECT_FALSE(Host.Registry().IsValid(Nested));
    EXPECT_EQ(SavedState(), AsSaved) << "what this session did to the nested level is what the save replaces";
}

TEST(LevelStreaming, ARequestFromAParallelPassWaitsForTheSyncPoint)
{
    FHost Host;
    FTemplateLevel Level;
    Level.Add(FVector3(1.0f, 0.0f, 0.0f));
    Level.Finish();
    const ECS::FEntity Instance = Host.PlaceInstance(Level.World.Get());
    const ECS::FEntity Plain = Host.Registry().Create();

    {
        const ECS::FCommandBus::FDeferScope Parallel(true);
        EXPECT_TRUE(Host.Streaming->LoadLevel(Instance));
        EXPECT_FALSE(Host.Streaming->LoadLevel(Plain)) << "it is not a level instance, which is known at once";
        EXPECT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Unloaded) << "others may be reading the levels";
    }
    Host.World->FlushCommands();
    ASSERT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Loaded);

    {
        const ECS::FCommandBus::FDeferScope Parallel(true);
        Host.Streaming->UnloadLevel(Instance);
        EXPECT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Loaded);
        EXPECT_EQ(Host.NumLive(Instance), 1u);
    }
    Host.World->FlushCommands();
    EXPECT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Unloaded);
    EXPECT_EQ(Host.Registry().NumEntities(), 2u) << "the instance and the plain entity";
}

namespace
{
    // Reaches a streamed copy before its scripts ready, which is where a test can give them something to do.
    struct FBeforeReady final : INetworkRuntime
    {
        TFunction<void(TSpan<const ECS::FEntity>)> OnPlaced;
        INetworkRuntime* Previous = nullptr;

        FBeforeReady() { Previous = SetNetworkRuntime(this); }
        ~FBeforeReady() { SetNetworkRuntime(Previous); }

        void OnLevelInstantiated(CWorld*, ECS::FEntity, TSpan<const ECS::FEntity> Entities) override { OnPlaced(Entities); }
    };

    CEntityScriptTest* TestScriptOn(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        return Cast<CEntityScriptTest>(EntityScripts::Find(Registry, Entity, CEntityScriptTest::StaticClass()));
    }

    void DetachWithEntity(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        EntityScripts::DetachAll(Registry, Entity);
    }

    struct FStreamingHook
    {
        FHost* Host = nullptr;
        TVector<ECS::FEntity> Instances;
    };
}

TEST(LevelStreaming, ALevelThatUnloadsItselfAsItReadiesIsNotAnnouncedAsLoaded)
{
    FBeforeReady Runtime;
    FWorldContext Context;
    Context.NetMode = ENetMode::ListenServer;
    FHost Host(EWorldType::Game);
    FWorldTestAccess::SetOwningContext(*Host.World, &Context);

    FTemplateLevel Level;
    EntityScripts::Attach(Level.Registry(), Level.Add(FVector3(0.0f)), CEntityScriptTest::StaticClass());
    Level.Finish();

    FStreamingHook Hook{ &Host, { Host.PlaceInstance(Level.World.Get()) } };
    Runtime.OnPlaced = [&](TSpan<const ECS::FEntity> Entities)
    {
        CEntityScriptTest* Script = TestScriptOn(Host.Registry(), Entities[0]);
        ASSERT_NE(Script, nullptr);
        Script->HookContext = &Hook;
        Script->ReadyHook = [](CEntityScriptTest&, void* Given)
        {
            FStreamingHook& Mine = *static_cast<FStreamingHook*>(Given);
            Mine.Host->Streaming->UnloadLevel(Mine.Instances[0]);
        };
    };

    ECS::TEventReader<SLevelLoadedEvent> Loaded;
    ECS::TEventReader<SLevelUnloadedEvent> Unloaded;
    Host.Streaming->LoadLevel(Hook.Instances[0]);
    Host.World->FlushCommands();

    EXPECT_EQ(Host.Streaming->GetLevelState(Hook.Instances[0]), ELevelState::Unloaded);
    EXPECT_EQ(ECS::ReadEvents(Host.World->GetEvents(), Unloaded).Num(), 1u);
    EXPECT_EQ(ECS::ReadEvents(Host.World->GetEvents(), Loaded).Num(), 0u) << "it is already gone, so nobody should be told it arrived";
    FWorldTestAccess::SetOwningContext(*Host.World, nullptr);
}

TEST(LevelStreaming, AScriptLeavingWithItsLevelMayLoadManyOthers)
{
    FHost Host(EWorldType::Game);
    Host.Registry().GetSignals<SEntityScriptComponent>().OnDestroy.Connect<&DetachWithEntity>();

    FTemplateLevel Level;
    EntityScripts::Attach(Level.Registry(), Level.Add(FVector3(0.0f)), CEntityScriptTest::StaticClass());
    Level.Add(FVector3(1.0f));
    Level.Finish();
    FTemplateLevel Other;
    Other.Add(FVector3(0.0f));
    Other.Finish();

    const ECS::FEntity Instance = Host.PlaceInstance(Level.World.Get());
    Host.Streaming->LoadLevel(Instance);

    // Enough of them that the table holding every level has to grow.
    constexpr int32 kOthers = 64;
    FStreamingHook Hook{ &Host, {} };
    for (int32 Index = 0; Index < kOthers; ++Index)
    {
        Hook.Instances.Add(Host.PlaceInstance(Other.World.Get()));
    }
    CEntityScriptTest* Script = TestScriptOn(Host.Registry(), Host.Streaming->GetLevelEntities(Instance)[0]);
    ASSERT_NE(Script, nullptr);
    Script->HookContext = &Hook;
    Script->DetachHook = [](CEntityScriptTest&, void* Given)
    {
        FStreamingHook& Mine = *static_cast<FStreamingHook*>(Given);
        for (ECS::FEntity Next : Mine.Instances)
        {
            Mine.Host->Streaming->LoadLevel(Next);
        }
    };

    Host.Streaming->UnloadLevel(Instance);
    EXPECT_EQ(Host.Streaming->GetLevelState(Instance), ELevelState::Unloaded);
    EXPECT_EQ(Host.Streaming->GetLevelEntities(Instance).Num(), 0u);
    for (ECS::FEntity Next : Hook.Instances)
    {
        EXPECT_EQ(Host.Streaming->GetLevelState(Next), ELevelState::Loaded);
    }
    EXPECT_EQ(Host.Registry().NumEntities(), 1u + kOthers * 2u);
}

namespace
{
    // A game world with the camera system started, which is what notices a camera appearing.
    struct FCameraHost : FHost
    {
        TStrongObjectPtr<CEntitySystem> Cameras;

        FCameraHost()
            : FHost(EWorldType::Game)
        {
            Registry().Ctx().Emplace<SCameraGlobalState>();
            Registry().Ctx().Emplace<FResolvedSceneView>();
            FWorldTestAccess::CreateSubsystem(*World, CCameraSubsystem::StaticClass());

            Cameras = Cast<CEntitySystem>(NewObject(FindObject<CClass>(FName("CCameraSystem")), nullptr, NAME_None, FGuid::New(), OF_Transient).Get());
            Cameras->SetOwningWorld(World.Get());
            Cameras->ConfigureSystem();
            Cameras->OnStartup(SExclusiveContext(FWorldTestAccess::SystemContext(*World)));
        }

        ~FCameraHost()
        {
            Cameras->OnTeardown(SExclusiveContext(FWorldTestAccess::SystemContext(*World)));
            Cameras->SetOwningWorld(nullptr);
        }

        ECS::FEntity Viewed() const { return World->GetCamera()->GetActiveCameraEntity(); }
        void Update() { Cameras->OnUpdate(FWorldTestAccess::SystemContext(*World)); }
    };
}

TEST(LevelStreaming, ALevelsCameraIsUsedOnlyWhenNothingElseIsViewed)
{
    FTemplateLevel Level;
    Level.Registry().Emplace<SCameraComponent>(Level.Add(FVector3(0.0f))).bAutoActivate = true;
    Level.Finish();

    FCameraHost Empty;
    const ECS::FEntity Alone = Empty.PlaceInstance(Level.World.Get());
    Empty.Streaming->LoadLevel(Alone);
    EXPECT_EQ(Empty.Viewed(), Empty.Streaming->GetLevelEntities(Alone)[0]) << "a world that views nothing takes the level's";

    FCameraHost Host;
    const ECS::FEntity Player = Host.Registry().Create();
    Host.Registry().Emplace<STransformComponent>(Player);
    SCameraComponent StartsOnItsOwn;
    StartsOnItsOwn.bAutoActivate = true;
    Host.Registry().Emplace<SCameraComponent>(Player, StartsOnItsOwn);
    ASSERT_EQ(Host.Viewed(), Player);

    const ECS::FEntity Instance = Host.PlaceInstance(Level.World.Get());
    Host.Streaming->LoadLevel(Instance);
    const ECS::FEntity Arrived = Host.Streaming->GetLevelEntities(Instance)[0];
    EXPECT_EQ(Host.Viewed(), Player) << "a level streaming in must not take the player's view";

    Host.World->DestroyEntity(Player);
    Host.Update();
    EXPECT_EQ(Host.Viewed(), Arrived) << "with the player's camera gone, one that would start on its own takes over";
}

TEST(LevelStreaming, ABakedNavMeshGoesWhereItsLevelIsPlaced)
{
    NavTest::FNavWorld Baked;
    Baked.Create(32.0f);
    Baked.Start();
    ASSERT_TRUE(Baked.WaitReady());

    FTemplateLevel Level;
    const ECS::FEntity Volume = Level.Add(FVector3(0.0f, 2.0f, 0.0f));
    Level.Registry().Emplace<SNavMeshComponent>(Volume, Baked.Nav());
    Level.Finish();
    Baked.Stop();

    const auto NavOf = [](FHost& Host, ECS::FEntity Instance) -> SNavMeshComponent&
    {
        return Host.Registry().Get<SNavMeshComponent>(Host.Streaming->GetLevelEntities(Instance)[0]);
    };

    FHost Host(EWorldType::Game);
    const FVector3 Away(300.0f, 10.0f, -200.0f);
    const ECS::FEntity Moved = Host.PlaceInstance(Level.World.Get(), Away);
    Host.Streaming->LoadLevel(Moved);
    const SNavMeshComponent& Nav = NavOf(Host, Moved);
    EXPECT_EQ(Nav.Center, Away + FVector3(0.0f, 2.0f, 0.0f));

    FNavMesh Mesh;
    ASSERT_TRUE(Mesh.Initialize(Nav.Origin, Nav.TileWorldSize, Nav.Tiles.Num(), Nav.MaxPolysPerTile, TVector<SNavTileData>(Nav.Tiles)));
    const FNavQueryFilter Filter;
    FVector3 Ground;
    EXPECT_TRUE(Mesh.ProjectPoint(Away + FVector3(3.0f, 0.0f, 4.0f), FVector3(0.5f), Filter, Ground));
    EXPECT_NEAR(Ground.x, Away.x + 3.0f, 0.1f);
    EXPECT_NEAR(Ground.y, Away.y, 0.5f);
    EXPECT_FALSE(Mesh.ProjectPoint(FVector3(3.0f, 0.0f, 4.0f), FVector3(0.5f), Filter, Ground)) << "nothing is left where it was baked";
    FNavPath Path;
    EXPECT_TRUE(Mesh.FindPath(Away + FVector3(-12.0f, 0.0f, -12.0f), Away + FVector3(12.0f, 0.0f, 12.0f), Filter, Path));
    EXPECT_FALSE(Path.bPartial);

    // Tiles are squares along the world's axes, so a turned level has to bake its own.
    const ECS::FEntity Turned = Host.PlaceInstance(Level.World.Get(), Away);
    Host.Registry().Get<STransformComponent>(Turned).SetRotation(Math::FromYawDegrees(45.0f));
    Host.Streaming->LoadLevel(Turned);
    const SNavMeshComponent& Rebaked = NavOf(Host, Turned);
    EXPECT_FALSE(Rebaked.HasBakedData());
    EXPECT_TRUE(Rebaked.bBakeRequested || Rebaked.bAutoBake);
    EXPECT_GT(Rebaked.Extents.x, Nav.Extents.x * 1.4f) << "the volume grows to cover the same ground once turned";
}
