#include <gtest/gtest.h>

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptableTest.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/TimerSubsystem.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    constexpr double kFrame = 1.0 / 60.0;

    struct FSpawnWorld
    {
        TStrongObjectPtr<CWorld>  World;
        TStrongObjectPtr<CPrefab> Prefab;
        ECS::FRegistry*           Registry = nullptr;

        explicit FSpawnWorld(EWorldType Type)
        {
            RegisterPendingTypes();
            World = TStrongObjectPtr<CWorld>(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
            Registry = &World->GetEntityRegistry();
            Registry->Ctx().Emplace<CWorld*>(World.Get());
            Registry->Ctx().GetOrEmplace<FTimerManager>();
            Registry->Ctx().GetOrEmplace<FCoroutineManager>();
            FWorldTestAccess::SetWorldType(*World, Type);
            FWorldTestAccess::KeepOnlySystems(*World, { "CTimerSystem", "CCoroutineSystem", "CEntityScriptSystem" });

            Prefab = TStrongObjectPtr<CPrefab>(NewObject<CPrefab>(nullptr, NAME_None, FGuid::New(), OF_Transient));
            const ECS::FEntity Root = AddScriptedNode("root");
            const ECS::FEntity Child = AddScriptedNode("child");
            Prefab->Registry.AttachChild(Child, Root);
        }

        ~FSpawnWorld()
        {
            World->GetTimers()->GetCoroutineManager().Clear();
            EntityScripts::DetachAllInRegistry(*Registry);
        }

        ECS::FEntity AddScriptedNode(const char* StableID)
        {
            const ECS::FEntity Entity = Prefab->Registry.Create();
            Prefab->Registry.Emplace<SPrefabComponent>(Entity).StableID = FName(StableID);
            Prefab->Registry.Emplace<STransformComponent>(Entity);
            auto* Authored = static_cast<CEntityScriptTest*>(NewObjectUnowned(CEntityScriptTest::StaticClass(), nullptr, NAME_None, FGuid::New(), OF_Transient));
            Prefab->Registry.Emplace<SEntityScriptComponent>(Entity).Scripts.Add(Authored);
            return Entity;
        }

        CEntityScriptTest* ScriptOn(ECS::FEntity Entity) const
        {
            return static_cast<CEntityScriptTest*>(EntityScripts::Find(*Registry, Entity, CEntityScriptTest::StaticClass()));
        }

        CEntityScriptTest* ChildScriptOf(ECS::FEntity Root) const
        {
            const ECS::FEntity Child = Registry->GetHierarchy().GetFirstChild(Root);
            return Child != ECS::NullEntity ? ScriptOn(Child) : nullptr;
        }

        void Frame() const
        {
            for (EUpdateStage Stage : { EUpdateStage::FrameStart, EUpdateStage::PrePhysics, EUpdateStage::PostPhysics, EUpdateStage::FrameEnd })
            {
                FWorldTestAccess::TickStage(*World, Stage, kFrame);
            }
        }
    };

    struct FSpawnerState
    {
        const FSpawnWorld* Fixture = nullptr;
        ECS::FEntity       Spawned = ECS::NullEntity;
        int32              ReadyWhenReturned = -1;
    };

    void SpawnOnceFromUpdate(CEntityScriptTest&, void* Context)
    {
        FSpawnerState& State = *static_cast<FSpawnerState*>(Context);
        if (State.Spawned == ECS::NullEntity)
        {
            State.Spawned = State.Fixture->Prefab->Instantiate(State.Fixture->World.Get());
            const CEntityScriptTest* Script = State.Fixture->ScriptOn(State.Spawned);
            State.ReadyWhenReturned = Script != nullptr ? Script->ReadyCount : -1;
        }
    }
}

TEST(PrefabSpawnLifecycle, AnInstanceInAPlayingWorldComesBackAttachedAndReady)
{
    FSpawnWorld Fixture(EWorldType::Game);
    const ECS::FEntity Root = Fixture.Prefab->Instantiate(Fixture.World.Get());

    CEntityScriptTest* RootScript = Fixture.ScriptOn(Root);
    CEntityScriptTest* ChildScript = Fixture.ChildScriptOf(Root);
    ASSERT_NE(RootScript, nullptr);
    ASSERT_NE(ChildScript, nullptr);

    EXPECT_EQ(RootScript->GetOwningEntity(), Root);
    EXPECT_EQ(RootScript->AttachCount, 1);
    EXPECT_EQ(RootScript->ReadyCount, 1);
    EXPECT_EQ(ChildScript->AttachCount, 1);
    EXPECT_EQ(ChildScript->ReadyCount, 1);

    Fixture.Frame();
    EXPECT_EQ(RootScript->AttachCount, 1) << "the frame's drain must not adopt it a second time";
    EXPECT_EQ(RootScript->ReadyCount, 1);
    EXPECT_EQ(RootScript->UpdateCount, 1);
}

TEST(PrefabSpawnLifecycle, AnInstanceSpawnedFromOnUpdateIsReadyBeforeTheSpawnReturns)
{
    FSpawnWorld Fixture(EWorldType::Game);
    FSpawnerState State{ &Fixture };

    auto* Spawner = static_cast<CEntityScriptTest*>(EntityScripts::Attach(*Fixture.Registry, Fixture.Registry->Create(), CEntityScriptTest::StaticClass()));
    Spawner->HookContext = &State;
    Spawner->UpdateHook = &SpawnOnceFromUpdate;

    Fixture.Frame();
    ASSERT_NE(State.Spawned, ECS::NullEntity);
    EXPECT_EQ(State.ReadyWhenReturned, 1) << "the caller of a spawn can use the instance's scripts straight away";
}

TEST(PrefabSpawnLifecycle, AnInstanceInAnEditorWorldRunsNoScriptCallbacks)
{
    FSpawnWorld Fixture(EWorldType::Editor);
    const ECS::FEntity Root = Fixture.Prefab->Instantiate(Fixture.World.Get());

    const CEntityScriptTest* RootScript = Fixture.ScriptOn(Root);
    ASSERT_NE(RootScript, nullptr);
    EXPECT_EQ(RootScript->GetOwningEntity(), ECS::NullEntity);
    EXPECT_EQ(RootScript->AttachCount, 0);
    EXPECT_EQ(RootScript->ReadyCount, 0);
}
