#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "World/World.h"
#include "World/Entity/Components/CameraFollowComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/CameraRigSystem.h"
#include "World/Entity/Systems/CameraSystem.h"
#include "World/Entity/TransformUtils.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    // A target with a camera following it without lag, so each step shows where the camera wants to be.
    struct FFollowRig
    {
        TStrongObjectPtr<CWorld> World;
        CCameraRigSystem*        System = nullptr;
        ECS::FEntity             Target = ECS::NullEntity;
        ECS::FEntity             Camera = ECS::NullEntity;

        FFollowRig()
        {
            RegisterPendingTypes();
            World = NewObjectUnowned<CWorld>(nullptr, FName("CameraRigTestWorld"), FGuid::New(), OF_Transient);
            ECS::FRegistry& Registry = World->GetEntityRegistry();
            Registry.Ctx().Emplace<CWorld*>(World.Get());

            Target = Registry.Create();
            Registry.Emplace<STransformComponent>(Target).SetLocation(FVector3(4.0f, 1.0f, -7.0f));
            Camera = Registry.Create();
            Registry.Emplace<STransformComponent>(Camera);
            SCameraFollowComponent& Follow = Registry.Emplace<SCameraFollowComponent>(Camera);
            Follow.Target = Target;
            Follow.LookAtOffset = FVector3(0.0f);
            Follow.PositionLagSpeed = 0.0f;
            Follow.RotationLagSpeed = 0.0f;

            System = NewObjectUnowned<CCameraRigSystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            System->SetOwningWorld(World.Get());
            System->ConfigureSystem();
            System->OnStartup(SExclusiveContext(FWorldTestAccess::SystemContext(*World)));
        }

        ~FFollowRig()
        {
            System->OnTeardown(SExclusiveContext(FWorldTestAccess::SystemContext(*World)));
            System->SetOwningWorld(nullptr);
        }

        FQuat Look(float TargetYawDegrees, const FVector3& Offset)
        {
            ECS::FRegistry& Registry = World->GetEntityRegistry();
            Registry.Get<STransformComponent>(Target).SetRotation(Math::FromYawDegrees(TargetYawDegrees));
            Registry.Get<SCameraFollowComponent>(Camera).Offset = Offset;

            SSystemContext Context = FWorldTestAccess::SystemContext(*World);
            Context.DeltaTime = 0.1;
            System->OnUpdate(Context);
            return ECS::Utils::ComputeWorldTransform(Registry, Camera).GetRotation();
        }
    };
}

TEST(CameraRig, ANearlyOverheadFollowCameraTurnsWithItsTarget)
{
    FFollowRig Rig;
    for (const float Height : { -10.0f, 10.0f })
    {
        for (float Yaw = 0.0f; Yaw < 360.0f; Yaw += 45.0f)
        {
            const FQuat Look = Rig.Look(Yaw, FVector3(0.0f, Height, -0.3f));
            const FVector3 TargetRight = Math::FromYawDegrees(Yaw) * FVector3(1.0f, 0.0f, 0.0f);
            EXPECT_GT(Math::Dot(Look * FVector3(1.0f, 0.0f, 0.0f), TargetRight), 0.9999f) << Height << " " << Yaw;
        }
    }
}

TEST(CameraRig, RisingOverTheTargetNeverSwingsTheFollowCamera)
{
    FFollowRig Rig;
    for (const float Height : { -10.0f, 10.0f })
    {
        FQuat Last = Rig.Look(90.0f, FVector3(0.0f, Height, -2.0f));
        for (float Back = 1.95f; Back > 0.01f; Back -= 0.05f)
        {
            const FQuat Look = Rig.Look(90.0f, FVector3(0.0f, Height, -Back));
            const float TurnDegrees = Math::Degrees(2.0f * Math::Acos(Math::Min(Math::Abs(Math::Dot(Last, Look)), 1.0f)));
            EXPECT_LT(TurnDegrees, 1.0f) << Height << " " << Back;
            Last = Look;
        }
    }
}

TEST(CameraView, ClipPlanesSetByAGameReachTheRenderedView)
{
    RegisterPendingTypes();
    ECS::FRegistry Registry;
    SCameraGlobalState& State = Registry.Ctx().Emplace<SCameraGlobalState>();
    FResolvedSceneView& Resolved = Registry.Ctx().Emplace<FResolvedSceneView>();
    Resolved.bHasView = true;

    State.ActiveCameraEntity = Registry.Create();
    Registry.Emplace<STransformComponent>(State.ActiveCameraEntity);
    Registry.Emplace<SCameraComponent>(State.ActiveCameraEntity);

    const auto RenderWith = [&](float Near, float Far) -> const FViewVolume&
    {
        SCameraComponent& Camera = Registry.Get<SCameraComponent>(State.ActiveCameraEntity);
        Camera.NearPlane = Near;
        Camera.FarPlane = Far;
        CCameraSystem::ResolveActiveCameraView(Registry);
        return Resolved.ViewVolume;
    };

    EXPECT_EQ(RenderWith(0.5f, 200.0f).GetNear(), 0.5f);
    EXPECT_EQ(RenderWith(0.5f, 200.0f).GetFar(), 200.0f);

    const FViewVolume& Inverted = RenderWith(0.0f, -5.0f);
    EXPECT_GT(Inverted.GetNear(), 0.0f);
    EXPECT_GT(Inverted.GetFar(), Inverted.GetNear());
}
