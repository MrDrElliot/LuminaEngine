#include <gtest/gtest.h>

#include "Components/InteractionComponents.h"
#include "Core/Object/ObjectCore.h"
#include "Events/Event.h"
#include "Input/InputActionMap.h"
#include "Input/InputContext.h"
#include "Input/InputQuery.h"
#include "Input/InputViewport.h"
#include "Physics/Physics.h"
#include "Physics/PhysicsScene.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/InputComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Systems/SystemSingletons.h"
#include "World/Subsystems/CameraSubsystem.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    // Exact in binary, so holds land on their boundary without float drift.
    constexpr float kStep = 0.25f;

    const FVector3 Eye(0.0f, 1.5f, 0.0f);

    // A player at the origin looking down +Z through a first person camera, in a world that receives input.
    struct FInteractionWorld
    {
        TStrongObjectPtr<CWorld>   World;
        FInputViewport             Viewport;
        const bool                 bWasGameFocused = FInputViewportRegistry::Get().IsGameInputFocused();
        ECS::FEntity               Player;
        ECS::FEntity               Camera;
        TVector<SInteractionEvent> Used;

        FInteractionWorld()
        {
            RegisterPendingTypes();
            World = TStrongObjectPtr<CWorld>(NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient));
            FWorldTestAccess::SetWorldType(*World, EWorldType::Game);
            Registry().Ctx().Emplace<CWorld*>(World.Get());
            Registry().Ctx().Emplace<SCameraGlobalState>();
            FWorldTestAccess::KeepOnlySystems(*World, { "CInteractionFocusSystem" });

            FInputViewportRegistry& Viewports = FInputViewportRegistry::Get();
            Viewport.SetWindowRect(0, 0, 100, 100);
            Viewport.SetWorld(World.Get());
            Viewports.Register(&Viewport);
            Viewports.SetActiveViewport(&Viewport);
            Viewports.SetGameInputFocused(true);
            Input::SetInputMode(World.Get(), EInputMode::Game);

            SInputActionDefinition Use;
            Use.Name = FName("TestUse");
            Use.Bindings.Emplace(SKey(Lumina::EKey::E));
            FInputActionMap::Get().DefineAction(Use);

            Player = Spawn(FVector3(0.0f));
            Registry().Emplace<SInteractionFocusComponent>(Player).Action = SInputActionHandle(Use.Name);
            Camera = Spawn(Eye);
            Registry().Emplace<SCameraComponent>(Camera);
            World->GetCamera()->SetActiveCamera(Camera);
        }

        ~FInteractionWorld()
        {
            FInputActionMap::Get().SetDefinitions({});
            FInputViewportRegistry::Get().Unregister(&Viewport);
            FInputViewportRegistry::Get().SetGameInputFocused(bWasGameFocused);
        }

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }
        SInteractionFocusComponent& Focus() const { return Registry().Get<SInteractionFocusComponent>(Player); }
        SInteractionTargetComponent& Target(ECS::FEntity Entity) const { return Registry().Get<SInteractionTargetComponent>(Entity); }

        ECS::FEntity Spawn(const FVector3& Location) const
        {
            const ECS::FEntity Entity = Registry().Create();
            Registry().Emplace<STransformComponent>(Entity).SetLocation(Location);
            return Entity;
        }

        ECS::FEntity AddTarget(const char* Prompt, const FVector3& Location)
        {
            const ECS::FEntity Entity = Spawn(Location);
            SInteractionTargetComponent& Added = Registry().Emplace<SInteractionTargetComponent>(Entity);
            Added.Prompt = Prompt;
            Added.OnInteract.AddLambda([this](const SInteractionEvent& Event) { Used.Add(Event); });
            return Entity;
        }

        void AddBox(ECS::FEntity Entity, const FVector3& HalfExtent) const
        {
            Registry().Emplace<SRigidBodyComponent>(Entity).BodyType = EBodyType::Static;
            Registry().Emplace<SBoxColliderComponent>(Entity).HalfExtent = HalfExtent;
        }

        // The engine starts physics at boot, and the test harness does not.
        void StartPhysics() const
        {
            if (Physics::GetPhysicsContext() == nullptr)
            {
                Physics::Initialize();
            }
            World->EnsurePhysicsScene();
        }

        void StepPhysics() const
        {
            ECS::Utils::PropagateTransforms(Registry());
            World->GetPhysicsScene()->Update(1.0 / 60.0);
        }

        void Press()
        {
            FKeyPressedEvent Event(Lumina::EKey::E, false, false, false, false);
            Viewport.GetContext().OnEvent(Event);
        }

        void Release()
        {
            FKeyReleasedEvent Event(Lumina::EKey::E, false, false, false, false);
            Viewport.GetContext().OnEvent(Event);
        }

        ECS::FEntity Tick()
        {
            FInputActionMap::Get().UpdateContext(Viewport.GetContext(), kStep);
            Viewport.GetContext().EndFrame();
            FWorldTestAccess::TickStage(*World, EUpdateStage::PostPhysics, kStep);
            return Focus().Target;
        }
    };
}

TEST(InteractionFocus, TheTargetNearestTheMiddleOfTheViewIsNamed)
{
    FInteractionWorld W;
    ASSERT_EQ(W.World->Systems.Num(), 1) << "CInteractionFocusSystem was not found";
    EXPECT_TRUE(W.Tick().IsNull());

    const ECS::FEntity Side = W.AddTarget("Side", FVector3(0.8f, 1.5f, 2.0f));
    const ECS::FEntity Middle = W.AddTarget("Middle", FVector3(0.1f, 0.0f, 2.0f));
    W.Target(Middle).Offset = FVector3(0.0f, 1.5f, 0.0f);

    EXPECT_EQ(W.Tick(), Middle);
    EXPECT_TRUE(W.Focus().HasTarget());
    EXPECT_EQ(W.Focus().Prompt, FString("Middle"));
    EXPECT_NEAR(W.Focus().PromptLocation.y, 1.5f, 1e-4f) << "the prompt sits at the aim point, not at the feet";

    W.Target(Middle).bEnabled = false;
    EXPECT_EQ(W.Tick(), Side);

    W.Target(Side).bEnabled = false;
    EXPECT_TRUE(W.Tick().IsNull());
    EXPECT_TRUE(W.Focus().Prompt.IsEmpty());
}

TEST(InteractionFocus, PriorityBeatsABetterAimedTarget)
{
    FInteractionWorld W;
    const ECS::FEntity Middle = W.AddTarget("Middle", FVector3(0.0f, 1.5f, 2.0f));
    const ECS::FEntity Side = W.AddTarget("Side", FVector3(0.8f, 1.5f, 2.0f));
    EXPECT_EQ(W.Tick(), Middle);

    W.Target(Side).Priority = 1;
    EXPECT_EQ(W.Tick(), Side);
}

TEST(InteractionFocus, ReachIsMeasuredFromThePlayerAndNotTheCamera)
{
    FInteractionWorld W;
    W.Registry().Get<STransformComponent>(W.Camera).SetLocation(FVector3(0.0f, 1.5f, -6.0f));
    const ECS::FEntity Near = W.AddTarget("Near", FVector3(0.0f, 1.5f, 2.0f));
    EXPECT_EQ(W.Tick(), Near) << "eight meters from the camera and two from the player";

    W.Registry().Get<STransformComponent>(Near).SetLocation(FVector3(0.0f, 1.5f, 4.0f));
    EXPECT_TRUE(W.Tick().IsNull());

    W.Target(Near).Range = 5.0f;
    EXPECT_EQ(W.Tick(), Near) << "a target's own range replaces the player's";
}

TEST(InteractionFocus, AimingWithTheBodyTakesTheNearestTargetInFront)
{
    FInteractionWorld W;
    W.Focus().Aim = EInteractionAim::Body;
    W.Focus().MinFacing = 0.15f;
    W.Focus().ReachHeight = 0.0f;

    W.AddTarget("Ahead", FVector3(0.0f, 0.0f, 2.2f));
    const ECS::FEntity Corner = W.AddTarget("Corner", FVector3(1.0f, 0.0f, 1.0f));
    EXPECT_EQ(W.Tick(), Corner) << "nearer wins although the other is dead ahead";

    const ECS::FEntity Behind = W.AddTarget("Behind", FVector3(0.0f, 0.0f, -1.0f));
    EXPECT_EQ(W.Tick(), Corner) << "a target behind the body does not count";

    W.Registry().Get<STransformComponent>(Behind).SetLocation(FVector3(0.0f, 0.0f, -0.5f));
    EXPECT_EQ(W.Tick(), Behind) << "one underfoot counts whichever way the body faces";

    W.Registry().Get<STransformComponent>(Behind).SetLocation(FVector3(0.0f, 0.0f, -1.0f));
    W.Focus().MinFacing = -1.0f;
    EXPECT_EQ(W.Tick(), Behind) << "with any facing allowed only distance decides";
}

TEST(InteractionFocus, APressUsesTheTargetOnce)
{
    FInteractionWorld W;
    W.Press();
    W.Tick();
    W.Release();
    W.Tick();

    const ECS::FEntity Door = W.AddTarget("Door", FVector3(0.0f, 1.5f, 2.0f));
    W.Tick();
    EXPECT_EQ(W.Used.Num(), 0) << "a press before there was a target is not kept for it";

    W.Press();
    W.Tick();
    W.Tick();
    ASSERT_EQ(W.Used.Num(), 1) << "keeping the action down does not use it again";
    EXPECT_EQ(W.Used[0].Entity, Door);
    EXPECT_EQ(W.Used[0].Instigator, W.Player);

    W.Release();
    W.Tick();
    W.Press();
    W.Tick();
    EXPECT_EQ(W.Used.Num(), 2);
}

TEST(InteractionFocus, AHoldStartsOverWhenReleasedAndFinishesOnce)
{
    FInteractionWorld W;
    W.Target(W.AddTarget("Crate", FVector3(0.0f, 1.5f, 2.0f))).HoldSeconds = 1.0f;

    W.Press();
    W.Tick();
    W.Tick();
    W.Tick();
    EXPECT_FLOAT_EQ(W.Focus().HoldFraction, 0.5f);

    W.Release();
    W.Tick();
    EXPECT_FLOAT_EQ(W.Focus().HoldFraction, 0.0f);

    W.Press();
    for (int32 Step = 0; Step < 4; ++Step)
    {
        W.Tick();
    }
    EXPECT_EQ(W.Used.Num(), 0);
    EXPECT_FLOAT_EQ(W.Focus().HoldFraction, 0.75f);

    for (int32 Step = 0; Step < 6; ++Step)
    {
        W.Tick();
    }
    EXPECT_EQ(W.Used.Num(), 1) << "a finished hold needs a new press before it counts again";
    EXPECT_FLOAT_EQ(W.Focus().HoldFraction, 0.0f);
}

TEST(InteractionFocus, AHeldActionNeverUsesATargetItWasNotPressedOn)
{
    FInteractionWorld W;
    const ECS::FEntity First = W.AddTarget("First", FVector3(0.0f, 1.5f, 2.0f));
    const ECS::FEntity Second = W.AddTarget("Second", FVector3(0.8f, 1.5f, 2.0f));
    W.Target(First).HoldSeconds = 1.0f;
    W.Target(Second).HoldSeconds = 0.5f;

    W.Press();
    W.Tick();
    W.Tick();
    W.Target(First).bEnabled = false;
    ASSERT_EQ(W.Tick(), Second);
    for (int32 Step = 0; Step < 6; ++Step)
    {
        W.Tick();
    }
    EXPECT_EQ(W.Used.Num(), 0);
    EXPECT_FLOAT_EQ(W.Focus().HoldFraction, 0.0f);
}

TEST(InteractionFocus, APlayerWhoIsNotListeningHasNoTarget)
{
    FInteractionWorld W;
    const ECS::FEntity Door = W.AddTarget("Door", FVector3(0.0f, 1.5f, 2.0f));
    EXPECT_EQ(W.Tick(), Door);

    W.Focus().bEnabled = false;
    W.Press();
    EXPECT_TRUE(W.Tick().IsNull());

    W.Focus().bEnabled = true;
    W.Registry().Emplace<SInputComponent>(W.Player).bEnabled = false;
    EXPECT_TRUE(W.Tick().IsNull());

    W.Registry().Get<SInputComponent>(W.Player).bEnabled = true;
    EXPECT_EQ(W.Tick(), Door);
    EXPECT_EQ(W.Used.Num(), 0);
}

TEST(InteractionFocus, AnEditorWorldFindsNothing)
{
    FInteractionWorld W;
    W.AddTarget("Door", FVector3(0.0f, 1.5f, 2.0f));
    FWorldTestAccess::SetWorldType(*W.World, EWorldType::Editor);
    EXPECT_TRUE(W.Tick().IsNull());
}

TEST(InteractionFocus, AnEventSentByHandReachesTheTarget)
{
    FInteractionWorld W;
    SInteractionEvent Event;
    Event.Entity = W.AddTarget("Door", FVector3(50.0f, 0.0f, 0.0f));
    Event.Instigator = W.Player;
    ECS::SendEvent(W.World->GetEvents(), Event);
    W.Tick();

    ASSERT_EQ(W.Used.Num(), 1);
    EXPECT_EQ(W.Used[0].Entity, Event.Entity);
}

TEST(InteractionFocus, AWallHidesWhatIsBehindIt)
{
    FInteractionWorld W;
    W.StartPhysics();
    const ECS::FEntity Lever = W.AddTarget("Lever", FVector3(0.0f, 1.5f, 2.0f));
    W.StepPhysics();
    EXPECT_EQ(W.Tick(), Lever);

    W.AddBox(W.Spawn(FVector3(0.0f, 1.5f, 1.0f)), FVector3(2.0f, 2.0f, 0.1f));
    W.StepPhysics();
    EXPECT_TRUE(W.Tick().IsNull());

    W.Focus().bNeedsLineOfSight = false;
    EXPECT_EQ(W.Tick(), Lever);
}

TEST(InteractionFocus, LookingAtAChildsColliderFindsTheTargetAboveIt)
{
    FInteractionWorld W;
    W.StartPhysics();
    const ECS::FEntity Gate = W.AddTarget("Gate", FVector3(3.0f, 0.0f, 2.0f));
    const ECS::FEntity Panel = W.Spawn(FVector3(-3.0f, 1.5f, 0.0f));
    ECS::Utils::ReparentEntity(W.Registry(), Panel, Gate, false);
    W.StepPhysics();
    EXPECT_TRUE(W.Tick().IsNull()) << "the gate's own origin is out of reach and out of view";

    W.AddBox(Panel, FVector3(0.5f, 1.5f, 0.1f));
    W.StepPhysics();
    EXPECT_EQ(W.Tick(), Gate);
}
