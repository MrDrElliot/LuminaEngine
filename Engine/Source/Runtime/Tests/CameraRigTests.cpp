#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "World/World.h"
#include "World/Entity/Components/CameraFollowComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/CameraRigSystem.h"
#include "World/Entity/Systems/CameraSystem.h"
#include "World/Entity/TransformUtils.h"
#include "World/Subsystems/CameraSubsystem.h"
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

namespace
{
    TStrongObjectPtr<CWorld> MakeBareWorld()
    {
        RegisterPendingTypes();
        return NewObject<CWorld>(nullptr, FName("CameraViewTestWorld"), FGuid::New(), OF_Transient);
    }

    // Two cameras in a bare world, with the first one live.
    struct FViewRig
    {
        TStrongObjectPtr<CWorld> World = MakeBareWorld();
        ECS::FRegistry&         Registry = World->GetEntityRegistry();
        SCameraGlobalState&     State = Registry.Ctx().Emplace<SCameraGlobalState>();
        FResolvedSceneView&     Resolved = Registry.Ctx().Emplace<FResolvedSceneView>();
        ECS::FEntity            First = MakeCamera();
        ECS::FEntity            Second = MakeCamera();

        FViewRig()
        {
            Resolved.bHasView = true;
            State.ActiveCameraEntity = First;
        }

        ECS::FEntity MakeCamera()
        {
            const ECS::FEntity Entity = Registry.Create();
            Registry.Emplace<STransformComponent>(Entity);
            Registry.Emplace<SCameraComponent>(Entity);
            return Entity;
        }

        SCameraComponent& Camera(ECS::FEntity Entity) { return Registry.Get<SCameraComponent>(Entity); }

        const FViewVolume& Render()
        {
            CCameraSystem::ResolveActiveCameraView(Registry);
            return Resolved.ViewVolume;
        }

        // Halfway through an eased switch from the first camera to the second.
        const FViewVolume& RenderHalfBlended()
        {
            State.bHasResolvedView = true;
            State.LastViewLens = Camera(First).GetLens();
            World->GetCamera()->SetActiveCamera(Second, 2.0f, ECameraBlendFunction::Linear);
            State.Blend.Elapsed = 1.0f;
            return Render();
        }
    };
}

TEST(CameraView, ClipPlanesSetByAGameReachTheRenderedView)
{
    FViewRig Rig;
    const auto RenderWith = [&](float Near, float Far) -> const FViewVolume&
    {
        Rig.Camera(Rig.First).NearPlane = Near;
        Rig.Camera(Rig.First).FarPlane = Far;
        return Rig.Render();
    };

    EXPECT_EQ(RenderWith(0.5f, 200.0f).GetNear(), 0.5f);
    EXPECT_EQ(RenderWith(0.5f, 200.0f).GetFar(), 200.0f);

    const FViewVolume& Inverted = RenderWith(0.0f, -5.0f);
    EXPECT_GT(Inverted.GetNear(), 0.0f);
    EXPECT_GT(Inverted.GetFar(), Inverted.GetNear());
}

TEST(CameraView, AnOrthographicCameraStaysOneAfterASave)
{
    FViewRig Rig;
    Rig.Camera(Rig.First).SetOrthographic(24.0f);

    TVector<uint8> Bytes;
    FMemoryWriter Writer(Bytes);
    SCameraComponent::StaticStruct()->SerializeProperties(Writer, &Rig.Camera(Rig.First));
    FMemoryReader Reader(Bytes);
    SCameraComponent::StaticStruct()->SerializeProperties(Reader, &Rig.Camera(Rig.Second));

    Rig.State.ActiveCameraEntity = Rig.Second;
    EXPECT_TRUE(Rig.Render().IsOrthographic());
    EXPECT_EQ(Rig.Render().GetOrthoWidth(), 24.0f);

    Rig.Camera(Rig.Second).SetPerspectiveProjection();
    EXPECT_FALSE(Rig.Render().IsOrthographic());
}

TEST(CameraView, ABlendEasesBetweenOrthographicWidths)
{
    FViewRig Rig;
    Rig.Camera(Rig.First).SetOrthographic(10.0f);
    Rig.Camera(Rig.Second).SetOrthographic(30.0f);

    const FViewVolume& View = Rig.RenderHalfBlended();
    EXPECT_TRUE(View.IsOrthographic());
    EXPECT_FLOAT_EQ(View.GetOrthoWidth(), 20.0f);
    EXPECT_EQ(Rig.Camera(Rig.Second).OrthoWidth, 30.0f) << "a blend never writes the width the camera saves";
}

TEST(CameraView, ABlendBetweenProjectionsTakesTheNewOneWhole)
{
    FViewRig Rig;
    Rig.Camera(Rig.First).SetOrthographic(10.0f);
    Rig.Camera(Rig.First).SetFOV(20.0f);
    Rig.Camera(Rig.Second).SetFOV(60.0f);

    const FViewVolume& View = Rig.RenderHalfBlended();
    EXPECT_FALSE(View.IsOrthographic());
    EXPECT_EQ(View.GetFOV(), 60.0f) << "the old camera's unused angle has no part in the new view";
}

TEST(CameraLens, TheWidthReadsBackBeforeTheCameraRenders)
{
    SCameraComponent Camera;
    Camera.Projection = EViewProjectionMode::Orthographic;
    Camera.OrthoWidth = 42.0f;
    EXPECT_TRUE(Camera.IsOrthographic());
    EXPECT_EQ(Camera.GetOrthoWidth(), 42.0f);
}

TEST(CameraLens, PullingTheForegroundInBringsTheNearPlaneWithIt)
{
    SCameraComponent Camera;
    Camera.NearPlane = 0.05f;
    Camera.ForegroundDepthScale = 0.1f;
    Camera.ApplyCameraProperties();
    EXPECT_FLOAT_EQ(Camera.GetViewVolume().GetNear(), 0.05f);

    Camera.ForegroundFOV = 60.0f;
    Camera.ApplyCameraProperties();
    EXPECT_FLOAT_EQ(Camera.GetViewVolume().GetNear(), 0.005f);
    EXPECT_FLOAT_EQ(Camera.GetNearPlane(), 0.05f);

    Camera.Projection = EViewProjectionMode::Orthographic;
    Camera.ApplyCameraProperties();
    EXPECT_FLOAT_EQ(Camera.GetViewVolume().GetNear(), 0.05f);
}
