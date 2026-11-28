#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"
#include "UI/Properties/Customizations/CoreTypeCustomization.h"
#include "UI/Properties/PropertyEditContexts.h"
#include "World/World.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/TransformUtils.h"

using namespace Lumina;

namespace
{
    struct FSpaceFixture
    {
        FSpaceFixture()
        {
            STransformComponent::StaticStruct();
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World);

            ECS::FRegistry& Registry = World->GetEntityRegistry();
            Parent = World->ConstructEntity("Parent");
            Child = World->ConstructEntity("Child");
            Registry.Get<STransformComponent>(Parent).SetLocalTransform(FTransform(FVector3(10.0f, 0.0f, 0.0f), FVector3(0.0f, 45.0f, 0.0f), FVector3(2.0f)));
            ECS::Utils::ReparentEntity(Registry, Child, Parent, false);
            Registry.Get<STransformComponent>(Child).SetLocalLocation(FVector3(0.0f, 2.0f, 0.0f));
            ECS::Utils::PropagateTransforms(Registry);

            WorldCtx.World = World;
            WorldCtx.Entity = Child;
            Context.Provide(&WorldCtx);
        }

        TSharedPtr<FPropertyHandle> HandleFor(void* Container) const
        {
            return MakeShared<FPropertyHandle>(Container, STransformComponent::StaticStruct()->GetProperty("LocalTransform"));
        }

        void* ChildContainer() const
        {
            return const_cast<STransformComponent*>(World->GetEntityRegistry().TryGet<ECS::Read<STransformComponent>>(Child));
        }

        void Draw(FTransformPropertyCustomization& Customization, const TSharedPtr<FPropertyHandle>& Handle) const
        {
            FImGuiTestHarness::BeginFrame();
            Customization.UpdateAndDraw(Handle, FPropertyDrawArgs{ false, Context });
            FImGuiTestHarness::EndFrame();
        }

        CWorld* World = nullptr;
        ECS::FEntity Parent;
        ECS::FEntity Child;
        FWorldEditContext WorldCtx;
        FPropertyEditContext Context;
    };
}

// The world view shows the composed pose, and an edit made there lands as the local that produces it.
TEST(TransformSpaceCustomization, TheWorldViewShowsAndWritesTheComposedPose)
{
    FImGuiTestHarness Harness;
    FSpaceFixture Fixture;
    const TSharedPtr<FPropertyHandle> Handle = Fixture.HandleFor(Fixture.ChildContainer());
    FTransformPropertyCustomization Customization;

    Fixture.Draw(Customization, Handle);
    EXPECT_TRUE(Math::IsNearlyEqual(Customization.DisplayValue.GetLocation(), FVector3(0.0f, 2.0f, 0.0f)));

    Fixture.WorldCtx.bShowGlobalTransform = true;
    Fixture.Draw(Customization, Handle);
    EXPECT_TRUE(Math::IsNearlyEqual(Customization.DisplayValue.GetLocation(), FVector3(10.0f, 4.0f, 0.0f), 1e-4f));
    EXPECT_TRUE(Math::IsNearlyEqual(Customization.DisplayValue.GetScale(), FVector3(2.0f), 1e-4f));

    FTransform Moved = Customization.DisplayValue;
    Moved.SetLocation(FVector3(12.0f, 4.0f, 1.0f));
    Customization.DisplayValue = Moved;
    Customization.UpdatePropertyValue(Handle);

    // The details panel patches the component after the write, which is what stamps the row.
    ECS::FRegistry& Registry = Fixture.World->GetEntityRegistry();
    Registry.PatchRaw(ECS::GetComponentTypeID<STransformComponent>(), Fixture.Child);
    EXPECT_TRUE(Math::IsNearlyEqual(Fixture.World->GetEntityTransform(Fixture.Child).GetLocation(), FVector3(12.0f, 4.0f, 1.0f), 1e-4f));
    EXPECT_TRUE(Math::IsNearlyEqual(Registry.TryGet<ECS::Read<STransformComponent>>(Fixture.Child)->GetLocalScale(), FVector3(1.0f), 1e-4f));

    // Back in local, the row shows what the edit stored rather than the world pose.
    Fixture.WorldCtx.bShowGlobalTransform = false;
    Fixture.Draw(Customization, Handle);
    EXPECT_TRUE(Customization.DisplayValue == Registry.TryGet<ECS::Read<STransformComponent>>(Fixture.Child)->LocalTransform);
}

// A move made elsewhere reaches the world view on the next draw.
TEST(TransformSpaceCustomization, TheWorldViewFollowsAParentMovedElsewhere)
{
    FImGuiTestHarness Harness;
    FSpaceFixture Fixture;
    const TSharedPtr<FPropertyHandle> Handle = Fixture.HandleFor(Fixture.ChildContainer());
    FTransformPropertyCustomization Customization;
    Fixture.WorldCtx.bShowGlobalTransform = true;
    Fixture.Draw(Customization, Handle);

    ECS::FRegistry& Registry = Fixture.World->GetEntityRegistry();
    Registry.Get<STransformComponent>(Fixture.Parent).SetLocalLocation(FVector3(20.0f, 0.0f, 5.0f));
    Fixture.Draw(Customization, Handle);
    EXPECT_TRUE(Math::IsNearlyEqual(Customization.DisplayValue.GetLocation(), FVector3(20.0f, 4.0f, 5.0f), 1e-4f));
}

// Only the edited entity's own transform has a world pose, so any other FTransform and a multi-selection stay local.
TEST(TransformSpaceCustomization, TransformsThatAreNotTheEntitysOwnStayLocal)
{
    FImGuiTestHarness Harness;
    FSpaceFixture Fixture;
    Fixture.WorldCtx.bShowGlobalTransform = true;

    STransformComponent Loose;
    Loose.SetLocalLocation(FVector3(0.0f, 2.0f, 0.0f));
    FTransformPropertyCustomization LooseCustomization;
    Fixture.Draw(LooseCustomization, Fixture.HandleFor(&Loose));
    EXPECT_TRUE(Math::IsNearlyEqual(LooseCustomization.DisplayValue.GetLocation(), FVector3(0.0f, 2.0f, 0.0f)));

    Fixture.WorldCtx.Entity = ECS::NullEntity;
    FTransformPropertyCustomization MultiCustomization;
    Fixture.Draw(MultiCustomization, Fixture.HandleFor(Fixture.ChildContainer()));
    EXPECT_TRUE(Math::IsNearlyEqual(MultiCustomization.DisplayValue.GetLocation(), FVector3(0.0f, 2.0f, 0.0f)));
}
