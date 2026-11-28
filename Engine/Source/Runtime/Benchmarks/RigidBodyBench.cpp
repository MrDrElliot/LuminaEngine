#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "Containers/Algorithm.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Physics/Physics.h"
#include "Physics/PhysicsScene.h"
#include "Physics/API/Box3D/Box3DPhysicsScene.h"
#include "Platform/Time/PlatformTime.h"
#include "World/World.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/WorldSettings.h"

// Run with ./LuminaBuild.bat Test Runtime -Benchmarks -Filter="RigidBodyBench.*", where LUMINA_RB_COUNTS, LUMINA_RB_SCENARIOS and LUMINA_RB_FPS narrow the sweep.

using namespace Lumina;

namespace
{
    enum class EScenario : uint8
    {
        // Spread out in free fall, so every body moves with no contacts and the engine side dominates.
        Fall,
        // Resting in contact with sleep off, so Box3D's collision and solve dominate.
        Pile,
        // Towers of stacked boxes that settle asleep and are then blown apart, the way a destructible city comes down.
        City,
    };

    constexpr const char* kScenarioNames[] = { "fall", "pile", "city" };

    constexpr int32 kTowerSide = 4;
    constexpr int32 kTowerFloors = 8;
    constexpr float kTowerPitch = 6.0f;

    int32 EnvInt(const char* Name, int32 Default)
    {
        const char* Env = std::getenv(Name);
        return Env != nullptr ? std::atoi(Env) : Default;
    }

    TVector<int32> ParseList(const char* Name, const char* Default)
    {
        TVector<int32> Values;
        const char* Env = std::getenv(Name);
        const char* Text = Env != nullptr ? Env : Default;
        while (*Text != '\0')
        {
            const int32 Value = std::atoi(Text);
            if (Value > 0)
            {
                Values.Add(Value);
            }
            while (*Text != '\0' && *Text != ',') { ++Text; }
            if (*Text == ',') { ++Text; }
        }
        return Values;
    }

    double Percentile(TVector<double> Values, double Fraction)
    {
        if (Values.IsEmpty())
        {
            return 0.0;
        }
        Algo::Sort(Values);
        const int32 Index = Math::Clamp((int32)(Fraction * (double)(Values.Num() - 1) + 0.5), 0, Values.Num() - 1);
        return Values[Index];
    }

    struct FPhaseMs
    {
        double Resolve = 0.0;
        double Update = 0.0;
        double Dispatch = 0.0;
        double Resolve2 = 0.0;
    };

    class FBodyWorld
    {
    public:

        FBodyWorld(EScenario InScenario, int32 InCount)
            : Scenario(InScenario), Count(InCount)
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, FName("RigidBodyBenchWorld"), FGuid::New(), OF_Transient);
            WorldOwner = World;
            Registry().Ctx().Emplace<CWorld*>(World);
            Registry().GetSignals<STransformComponent>().OnConstruct.Connect<&FBodyWorld::BindTransform>();
            if (Physics::GetPhysicsContext() == nullptr)
            {
                Physics::Initialize();
            }
            World->GetDefaultWorldSettings().MaxPhysicsBodies = 1u << 20;
            World->EnsurePhysicsScene();
            Scene = static_cast<Physics::FBox3DPhysicsScene*>(World->GetPhysicsScene());
            World->GetDefaultWorldSettings().WorldKillHeight = -1.0e6f;
        }

        ~FBodyWorld()
        {
            WorldOwner.Reset();
        }

        FBodyWorld(const FBodyWorld&) = delete;
        FBodyWorld& operator=(const FBodyWorld&) = delete;

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }

        void BuildCity()
        {
            ECS::FRegistry& R = Registry();
            const int32 PerTower = kTowerSide * kTowerSide * kTowerFloors;
            const int32 Towers = Math::Max(1, Count / PerTower);
            const int32 TowersPerRow = Math::Max(1, (int32)std::ceil(std::sqrt((float)Towers)));
            const float Origin = -(float)(TowersPerRow - 1) * kTowerPitch * 0.5f;

            const ECS::FEntity Ground = R.Create();
            R.Emplace<STransformComponent>(Ground).SetLocalLocation(FVector3(0.0f, -1.0f, 0.0f));
            R.Emplace<SRigidBodyComponent>(Ground).BodyType = EBodyType::Static;
            R.Emplace<SBoxColliderComponent>(Ground).HalfExtent = FVector3(TowersPerRow * kTowerPitch + 50.0f, 1.0f, TowersPerRow * kTowerPitch + 50.0f);

            for (int32 Tower = 0; Tower < Towers; ++Tower)
            {
                const FVector3 Center(Origin + (float)(Tower % TowersPerRow) * kTowerPitch, 0.0f, Origin + (float)(Tower / TowersPerRow) * kTowerPitch);
                for (int32 Block = 0; Block < PerTower; ++Block)
                {
                    const int32 Floor = Block / (kTowerSide * kTowerSide);
                    const int32 Cell = Block % (kTowerSide * kTowerSide);
                    const FVector3 Offset((float)(Cell % kTowerSide) - (kTowerSide - 1) * 0.5f, 0.5f + (float)Floor, (float)(Cell / kTowerSide) - (kTowerSide - 1) * 0.5f);
                    const ECS::FEntity Body = R.Create();
                    R.Emplace<STransformComponent>(Body).SetLocalLocation(Center + Offset);
                    R.Emplace<SRigidBodyComponent>(Body).BodyType = EBodyType::Dynamic;
                    R.Emplace<SBoxColliderComponent>(Body).HalfExtent = FVector3(0.5f);
                    CityBodies.Add(Body);
                    CityBlast.Add(FVector3(Offset.x * 3.0f, 2.0f + Offset.y * 0.5f, Offset.z * 3.0f));
                }
            }
        }

        // Every block flies outward from its tower's core, waking the whole city in one step.
        void BlowUpCity()
        {
            for (int32 i = 0; i < CityBodies.Num(); ++i)
            {
                Scene->SetLinearVelocity(CityBodies[i], CityBlast[i]);
            }
        }

        void Build()
        {
            if (Scenario == EScenario::City)
            {
                BuildCity();
                return;
            }

            ECS::FRegistry& R = Registry();
            const int32 PerRow = Math::Max(1, (int32)std::ceil(std::sqrt((float)Count)));
            const float Spacing = Scenario == EScenario::Fall ? 3.0f : 1.05f;
            const float Origin = -(float)(PerRow - 1) * Spacing * 0.5f;

            if (Scenario == EScenario::Pile)
            {
                const ECS::FEntity Floor = R.Create();
                R.Emplace<STransformComponent>(Floor).SetLocalLocation(FVector3(0.0f, -1.0f, 0.0f));
                R.Emplace<SRigidBodyComponent>(Floor).BodyType = EBodyType::Static;
                R.Emplace<SBoxColliderComponent>(Floor).HalfExtent = FVector3(PerRow * Spacing, 1.0f, PerRow * Spacing);
            }

            // LUMINA_RB_LAYOUT is flat, child (a mesh-like child under every body) or grouped (every body under one folder entity).
            const char* LayoutEnv = std::getenv("LUMINA_RB_LAYOUT");
            const bool bChild = LayoutEnv != nullptr && std::strcmp(LayoutEnv, "child") == 0;
            const bool bGrouped = LayoutEnv != nullptr && std::strcmp(LayoutEnv, "grouped") == 0;
            ECS::FEntity Group = ECS::NullEntity;
            if (bGrouped)
            {
                Group = R.Create();
                R.Emplace<STransformComponent>(Group);
            }

            for (int32 i = 0; i < Count; ++i)
            {
                const float X = Origin + (float)(i % PerRow) * Spacing;
                const float Z = Origin + (float)(i / PerRow) * Spacing;
                const float Y = Scenario == EScenario::Fall ? 5000.0f + (float)(i % 7) : 0.5f;
                const ECS::FEntity Body = R.Create();
                R.Emplace<STransformComponent>(Body).SetLocalLocation(FVector3(X, Y, Z));
                SRigidBodyComponent& Rigid = R.Emplace<SRigidBodyComponent>(Body);
                Rigid.BodyType = EBodyType::Dynamic;
                Rigid.bAllowSleeping = false;
                R.Emplace<SBoxColliderComponent>(Body).HalfExtent = FVector3(0.5f);
                if (bGrouped)
                {
                    ECS::Utils::ReparentEntity(R, Body, Group, false);
                }
                if (bChild)
                {
                    const ECS::FEntity Child = R.Create();
                    R.Emplace<STransformComponent>(Child).SetLocalLocation(FVector3(0.0f, 0.25f, 0.0f));
                    ECS::Utils::ReparentEntity(R, Child, Body, false);
                }
            }
        }

        double Frame(double Dt, FPhaseMs& Phases)
        {
            ECS::FRegistry& R = Registry();
            PlatformTime::FStopwatch Watch;
            PlatformTime::FStopwatch Phase;
            ECS::Utils::PropagateTransforms(R);
            Phases.Resolve += Phase.ElapsedMilliseconds();
            Phase.Restart();
            Scene->Update(Dt);
            Phases.Update += Phase.ElapsedMilliseconds();
            Phase.Restart();
            Scene->DispatchPendingEvents();
            Phases.Dispatch += Phase.ElapsedMilliseconds();
            Phase.Restart();
            ECS::Utils::PropagateTransforms(R);
            Phases.Resolve2 += Phase.ElapsedMilliseconds();
            World->FlushCommands();
            World->GetEvents().Advance();
            return Watch.ElapsedMilliseconds();
        }

        CWorld* World = nullptr;
        Physics::FBox3DPhysicsScene* Scene = nullptr;
        EScenario Scenario;
        int32 Count;
        TVector<ECS::FEntity> CityBodies;
        TVector<FVector3> CityBlast;

    private:

        static void BindTransform(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            STransformComponent& Transform = Registry.Get<STransformComponent>(Entity);
            Transform.Bind(Registry, Entity);
        }

        TStrongObjectPtr<CWorld> WorldOwner;
    };

    void RunScenario(EScenario Scenario, int32 Count, int32 Fps)
    {
        // A city has to settle and fall asleep before it is blown up.
        const int32 WarmFrames = EnvInt("LUMINA_RB_WARM", Scenario == EScenario::City ? 300 : 60);
        const int32 Frames = EnvInt("LUMINA_RB_FRAMES", 240);
        const double Dt = 1.0 / (double)Fps;

        FBodyWorld Bodies(Scenario, Count);
        PlatformTime::FStopwatch BuildWatch;
        Bodies.Build();
        const double SpawnMs = BuildWatch.ElapsedMilliseconds();

        FPhaseMs Ignored;
        for (int32 Frame = 0; Frame < WarmFrames; ++Frame)
        {
            Bodies.Frame(Dt, Ignored);
        }

        const uint32 AwakeBefore = Bodies.Scene->GetAwakeBodyCount();
        if (Scenario == EScenario::City)
        {
            Bodies.BlowUpCity();
        }

        FPhaseMs Phases;
        Physics::FPhysicsUpdateTimings Sum;
        TVector<double> FrameTimes;
        double FrameSum = 0.0;
        constexpr int32 kProfileFields = (int32)(sizeof(b3Profile) / sizeof(float));
        double ProfileSum[kProfileFields] = {};
        int32 ProfiledSteps = 0;
        double WorstMs = 0.0;
        int32 WorstFrame = 0;
        FPhaseMs WorstPhases;
        Physics::FPhysicsUpdateTimings WorstTimings;
        for (int32 Frame = 0; Frame < Frames; ++Frame)
        {
            const FPhaseMs Before = Phases;
            const double Ms = Bodies.Frame(Dt, Phases);
            const Physics::FPhysicsUpdateTimings& T = Bodies.Scene->GetLastUpdateTimings();
            if (Ms > WorstMs)
            {
                WorstMs = Ms;
                WorstFrame = Frame;
                WorstTimings = T;
                WorstPhases = FPhaseMs{ Phases.Resolve - Before.Resolve, Phases.Update - Before.Update, Phases.Dispatch - Before.Dispatch, Phases.Resolve2 - Before.Resolve2 };
            }
            Sum.SyncMs += T.SyncMs;
            Sum.InterpMs += T.InterpMs;
            Sum.WorldStepMs += T.WorldStepMs;
            Sum.DrainMs += T.DrainMs;
            Sum.Steps += T.Steps;
            Sum.DroppedSteps += T.DroppedSteps;
            if (T.Steps > 0)
            {
                float Fields[kProfileFields];
                std::memcpy(Fields, &T.LastStepProfile, sizeof(Fields));
                for (int32 Field = 0; Field < kProfileFields; ++Field)
                {
                    ProfileSum[Field] += Fields[Field];
                }
                ++ProfiledSteps;
            }
            FrameTimes.Add(Ms);
            FrameSum += Ms;
        }

        const double N = (double)Frames;
        const double Steps = Math::Max((double)Sum.Steps, 1.0);
        const b3Counters Counters = Bodies.Scene->GetWorldCounters();
        std::printf("\n[bodies %s %d at %d fps] spawn %.1f ms, %d bodies, %d contacts, %u awake before, %u after, %.2f steps/frame, %u dropped\n",
            kScenarioNames[(int32)Scenario], Count, Fps, SpawnMs, Counters.bodyCount, Counters.contactCount, AwakeBefore,
            Bodies.Scene->GetAwakeBodyCount(), Steps / N, Sum.DroppedSteps);
        std::printf("  frame    mean %.3f  p50 %.3f  p95 %.3f  max %.3f ms\n",
            FrameSum / N, Percentile(FrameTimes, 0.5), Percentile(FrameTimes, 0.95), Percentile(FrameTimes, 1.0));
        std::printf("  frame    resolve %.3f  update %.3f  dispatch %.3f  resolve after %.3f ms\n",
            Phases.Resolve / N, Phases.Update / N, Phases.Dispatch / N, Phases.Resolve2 / N);
        std::printf("  update   world step %.3f  drain %.3f  sync %.3f ms per step, interp %.3f ms per frame\n",
            Sum.WorldStepMs / Steps, Sum.DrainMs / Steps, Sum.SyncMs / Steps, Sum.InterpMs / N);
        std::printf("  worst    frame %d %.3f ms, update %.3f (step %.3f drain %.3f sync %.3f interp %.3f) dispatch %.3f, box3d pairs %.2f collide %.2f solve %.2f\n",
            WorstFrame, WorstMs, WorstPhases.Update, WorstTimings.WorldStepMs, WorstTimings.DrainMs, WorstTimings.SyncMs, WorstTimings.InterpMs,
            WorstPhases.Dispatch, WorstTimings.LastStepProfile.pairs, WorstTimings.LastStepProfile.collide, WorstTimings.LastStepProfile.solve);
        constexpr const char* kProfileNames[] = { "step", "pairs", "collide", "solve", "solverSetup", "constraints", "prepare",
            "integrateVel", "warmStart", "solveImpulses", "integratePos", "relax", "restitution", "store", "splitIslands",
            "transforms", "sensorHits", "jointEvents", "hitEvents", "refit", "bullets", "sleepIslands", "sensors" };
        static_assert(std::size(kProfileNames) == kProfileFields);
        std::printf("  box3d   ");
        for (int32 Field = 0; Field < kProfileFields; ++Field)
        {
            const double Mean = ProfileSum[Field] / Math::Max(ProfiledSteps, 1);
            if (Mean >= 0.02)
            {
                std::printf(" %s %.2f", kProfileNames[Field], Mean);
            }
        }
        std::printf(" ms per step\n");
        std::fflush(stdout);
    }
}

TEST(RigidBodyBench, Sweep)
{
    const char* ScenarioEnv = std::getenv("LUMINA_RB_SCENARIOS");
    for (int32 Count : ParseList("LUMINA_RB_COUNTS", "10000,50000,100000"))
    {
        for (int32 Fps : ParseList("LUMINA_RB_FPS", "60,165"))
        {
            for (int32 Scenario = 0; Scenario < (int32)std::size(kScenarioNames); ++Scenario)
            {
                if (ScenarioEnv == nullptr || std::strstr(ScenarioEnv, kScenarioNames[Scenario]) != nullptr)
                {
                    RunScenario((EScenario)Scenario, Count, Fps);
                }
            }
        }
    }
}
