#include <gtest/gtest.h>

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Paths/Paths.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ManagedTypeRegistry.h"
#include "Scripting/ScriptableTest.h"
#include "Scripting/ScriptTypeRegistry.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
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

TEST(PrefabSpawnLifecycle, SetUpRunsOnThePlacedInstanceBeforeItsScriptsStart)
{
    FSpawnWorld Fixture(EWorldType::Game);
    const ECS::FEntity Parent = Fixture.Registry->Create();
    Fixture.Registry->Emplace<STransformComponent>(Parent);

    int32 Calls = 0;
    const FTransform Place(FVector3(1.0f, 2.0f, 3.0f));
    const ECS::FEntity Root = Fixture.Prefab->Instantiate(Fixture.World.Get(), Place, Parent, [&](ECS::FEntity Spawned)
    {
        ++Calls;
        ASSERT_NE(Fixture.ScriptOn(Spawned), nullptr);
        ASSERT_NE(Fixture.ChildScriptOf(Spawned), nullptr);
        EXPECT_EQ(Fixture.ScriptOn(Spawned)->AttachCount, 0);
        EXPECT_EQ(Fixture.ChildScriptOf(Spawned)->ReadyCount, 0);
        EXPECT_EQ(Fixture.Registry->GetHierarchy().GetParent(Spawned), Parent);
        EXPECT_FLOAT_EQ(Fixture.Registry->Get<ECS::Read<STransformComponent>>(Spawned).GetLocation().y, 2.0f);
    });

    EXPECT_EQ(Calls, 1);
    EXPECT_EQ(Fixture.ScriptOn(Root)->AttachCount, 1);
    EXPECT_EQ(Fixture.ScriptOn(Root)->ReadyCount, 1);
}

TEST(PrefabSpawnLifecycle, TheAuthoredValuesOfTheRootStayReadableOnceAnInstanceHasItsOwn)
{
    FSpawnWorld Fixture(EWorldType::Game);
    const ECS::FEntity Root = Fixture.Prefab->Instantiate(Fixture.World.Get());
    Fixture.Registry->Get<STransformComponent>(Root).SetTransform(FTransform(FVector3(7.0f, 0.0f, 0.0f)));

    const STransformComponent* Authored = Fixture.Prefab->FindRootComponent<STransformComponent>();
    ASSERT_NE(Authored, nullptr);
    EXPECT_FLOAT_EQ(Authored->Transform.GetLocation().x, 0.0f);
    EXPECT_EQ(Fixture.Prefab->FindRootComponent<SPrefabInstanceComponent>(), nullptr) << "the root was never given one";
}

TEST(PrefabSpawnLifecycle, AnInstanceItsSetUpDestroysComesBackAsNothing)
{
    FSpawnWorld Fixture(EWorldType::Game);
    const ECS::FEntity Root = Fixture.Prefab->Instantiate(Fixture.World.Get(), FTransform(), ECS::NullEntity, [&](ECS::FEntity Spawned)
    {
        ECS::Utils::DestroyEntityHierarchy(*Fixture.Registry, Spawned);
    });
    EXPECT_EQ(Root, ECS::NullEntity);
    Fixture.Frame();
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

class FPrefabSpawnScriptTest : public ::testing::Test
{
public:

    static void SetUpTestSuite()
    {
        Paths::InitializePaths();
        DotNet::Initialize();
    }

    static void TearDownTestSuite()
    {
        if (DotNet::IsInitialized())
        {
            LoadScripts(FString());
            DotNet::Shutdown();
        }
    }

protected:

    void SetUp() override
    {
        if (!DotNet::IsInitialized())
        {
            GTEST_SKIP() << "the managed host did not start in this process";
        }
        RegisterPendingTypes();
    }

    static bool LoadScripts(const FString& Source)
    {
        using FLoadSourceFn = int32(*)(const char*, int32);
        auto* Load = (FLoadSourceFn)DotNet::ResolveManagedExport("Test_LoadScriptSource");
        if (Load == nullptr)
        {
            return false;
        }
        Scripting::RegisterBuiltInManagedTypeStages();
        Scripting::FManagedTypeRegistry::Get().PreUnloadAll();
        if (Load(*Source, Source.Len()) != 0)
        {
            Scripting::FManagedTypeRegistry::Get().UnloadAbortedAll();
            return false;
        }
        TVector<Scripting::FManagedTypeDefinition> Definitions;
        TVector<Scripting::FManagedTypeAlias> Aliases;
        DotNet::GatherManagedTypeDefinitions(Definitions, Aliases);
        Scripting::FManagedTypeRegistry::Get().CompileAll(Definitions, Aliases);
        return true;
    }
};

TEST_F(FPrefabSpawnScriptTest, AValueSetWhileSpawningIsThereWhenTheScriptIsReady)
{
    constexpr const char* kSource = R"(
        using Lumina;
        using LuminaSharp;

        [Reflect]
        public partial class SetUpProbe : CEntityScript
        {
            [Property] public float Speed = 1.0f;
            [Property] public float SpeedAtReady;

            public override void OnReady() { SpeedAtReady = Speed; }
        }

        [Reflect]
        public partial class SpawnerProbe : CEntityScript
        {
            [Property] public CPrefab? Prefab;

            [Function] public void Spawn() => World.Spawner.SpawnPrefab<SetUpProbe>(Prefab!, FTransform.Identity, Probe => Probe.Speed = 9.0f);
        }
    )";
    ASSERT_TRUE(LoadScripts(kSource)) << "the test script compiles";

    FSpawnWorld Fixture(EWorldType::Game);
    CClass* ProbeClass = FindObject<CClass>(FName("SetUpProbe"));
    CClass* SpawnerClass = FindObject<CClass>(FName("SpawnerProbe"));
    ASSERT_NE(ProbeClass, nullptr);
    ASSERT_NE(SpawnerClass, nullptr);

    const TStrongObjectPtr<CPrefab> Prefab(NewObject<CPrefab>(nullptr, NAME_None, FGuid::New(), OF_Transient));
    const ECS::FEntity Node = Prefab->Registry.Create();
    Prefab->Registry.Emplace<SPrefabComponent>(Node).StableID = FName("root");
    Prefab->Registry.Emplace<STransformComponent>(Node);
    Prefab->Registry.Emplace<SEntityScriptComponent>(Node).Scripts.Add(static_cast<CEntityScript*>(NewObjectUnowned(ProbeClass, nullptr, NAME_None, FGuid::New(), OF_Transient)));

    CEntityScript* Spawner = EntityScripts::Attach(*Fixture.Registry, Fixture.Registry->Create(), SpawnerClass);
    ASSERT_NE(Spawner, nullptr);
    *SpawnerClass->GetProperty(FName("Prefab"))->GetValuePtr<TStrongObjectPtr<CPrefab>>(Spawner) = Prefab;
    FFunctionFrame(*SpawnerClass->FindFunction(FName("Spawn"))).Invoke(Spawner);

    CEntityScript* Spawned = nullptr;
    Fixture.Registry->View<SPrefabInstanceComponent>().ForEach([&](ECS::FEntity Entity, const SPrefabInstanceComponent&)
    {
        Spawned = EntityScripts::Find(*Fixture.Registry, Entity, ProbeClass);
    });
    ASSERT_NE(Spawned, nullptr);
    EXPECT_FLOAT_EQ(*ProbeClass->GetProperty(FName("SpeedAtReady"))->GetValuePtr<float>(Spawned), 9.0f);
}
