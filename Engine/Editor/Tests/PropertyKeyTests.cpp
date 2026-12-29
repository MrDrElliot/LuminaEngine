#include <gtest/gtest.h>

#include "Assets/AssetTypes/Sequence/Sequence.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "UI/Tools/SequencerEditMode.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/SystemSingletons.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    // The key buttons of the details panel, without the panel.
    class PropertyKeys : public testing::Test
    {
    protected:

        PropertyKeys()
        {
            STransformComponent::StaticStruct();
            SNameComponent::StaticStruct();
            SPointLightComponent::StaticStruct();
            CSequence::StaticClass()->GetDefaultObject();
            RegisterPendingTypes();

            World = NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            FWorldTestAccess::SetWorldType(*World, EWorldType::Editor);
            FWorldTestAccess::CreateSingletonEntity(*World);
            World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World.Get());
            World->GetEntityRegistry().Ctx().Emplace<SCameraGlobalState>();

            Lamp = World->ConstructEntity("Lamp");
            World->GetEntityRegistry().Emplace<SPointLightComponent>(Lamp);

            Sequence = NewObject<CSequence>(CPackage::CreatePackage("/PropertyKeys/Sequence"), "Sequence");
            Sequence->Duration = 10.0f;
            Mode.SetSequence(World.Get(), Sequence.Get());
        }

        ~PropertyKeys() override { Mode.OnExit(World.Get()); }

        SPointLightComponent& Light() { return World->GetEntityRegistry().Get<SPointLightComponent>(Lamp); }

        EPropertyKeyState State(const char* Path, const CStruct* Type = SPointLightComponent::StaticStruct())
        {
            return Mode.GetKeyState(World.Get(), Lamp, Type, Path);
        }

        void Toggle(const char* Path, const CStruct* Type = SPointLightComponent::StaticStruct())
        {
            Mode.ToggleKey(World.Get(), Lamp, Type, Path);
        }

        TStrongObjectPtr<CWorld>    World;
        TStrongObjectPtr<CSequence> Sequence;
        FSequencerEditMode          Mode;
        ECS::FEntity                Lamp;
    };
}

TEST_F(PropertyKeys, KeyingANumberAnimatesItFromWhatItHoldsNow)
{
    EXPECT_EQ(State("Intensity"), EPropertyKeyState::NotAnimated);
    Light().Intensity = 2.0f;
    Toggle("Intensity");
    EXPECT_EQ(State("Intensity"), EPropertyKeyState::Keyed);
    ASSERT_EQ(Sequence->Bindings.Num(), 1);
    ASSERT_EQ(Sequence->Tracks.Num(), 1);

    Mode.Seek(World.Get(), 4.0f);
    EXPECT_EQ(State("Intensity"), EPropertyKeyState::Animated);
    Light().Intensity = 6.0f;
    Toggle("Intensity");
    EXPECT_EQ(Sequence->Tracks.Num(), 1);

    Mode.Seek(World.Get(), 2.0f);
    EXPECT_NEAR(Light().Intensity, 4.0f, 0.01f);
}

TEST_F(PropertyKeys, AnEditAfterKeyingIsShownAndUpdatesTheKey)
{
    Light().Intensity = 2.0f;
    Toggle("Intensity");
    Light().Intensity = 3.0f;
    EXPECT_EQ(State("Intensity"), EPropertyKeyState::Changed);
    Toggle("Intensity");
    EXPECT_EQ(State("Intensity"), EPropertyKeyState::Keyed);
    EXPECT_FLOAT_EQ(Light().Intensity, 3.0f);
    EXPECT_EQ(TrackCast<SSequenceTrack_Property>(Sequence->Tracks[0])->Curve.Curve.Keys.Num(), 1);
}

TEST_F(PropertyKeys, TheLastKeyTakesItsTrackWithItAndTheValueGoesBack)
{
    Light().Intensity = 2.0f;
    Toggle("Intensity");
    Mode.Seek(World.Get(), 4.0f);
    Light().Intensity = 6.0f;
    Toggle("Intensity");
    Toggle("Intensity");
    EXPECT_EQ(State("Intensity"), EPropertyKeyState::Animated);
    EXPECT_FLOAT_EQ(Light().Intensity, 2.0f);

    Mode.Seek(World.Get(), 0.0f);
    Toggle("Intensity");
    EXPECT_EQ(State("Intensity"), EPropertyKeyState::NotAnimated);
    EXPECT_TRUE(Sequence->Tracks.IsEmpty());
}

TEST_F(PropertyKeys, ClosingTheSequencePutsBackWhatItDrove)
{
    Light().Intensity = 2.0f;
    Toggle("Intensity");
    Mode.Seek(World.Get(), 4.0f);
    Light().Intensity = 6.0f;
    Toggle("Intensity");
    EXPECT_FLOAT_EQ(Light().Intensity, 6.0f);
    Mode.OnExit(World.Get());
    EXPECT_FLOAT_EQ(Light().Intensity, 2.0f);
}

TEST_F(PropertyKeys, AVectorKeysEveryAxisAndTheTransformKeysAsOne)
{
    Toggle("LightColor");
    EXPECT_EQ(State("LightColor"), EPropertyKeyState::Keyed);
    EXPECT_EQ(Sequence->Tracks.Num(), 3);
    EXPECT_EQ(State("LightColor.x"), EPropertyKeyState::Keyed);

    EXPECT_EQ(State("Transform", STransformComponent::StaticStruct()), EPropertyKeyState::NotAnimated);
    Toggle("Transform", STransformComponent::StaticStruct());
    EXPECT_EQ(State("Transform", STransformComponent::StaticStruct()), EPropertyKeyState::Keyed);
    ASSERT_EQ(Sequence->Tracks.Num(), 4);

    World->GetEntityRegistry().Get<STransformComponent>(Lamp).SetLocation(FVector3(5.0f, 0.0f, 0.0f));
    EXPECT_EQ(State("Transform", STransformComponent::StaticStruct()), EPropertyKeyState::Changed);
    Toggle("Transform", STransformComponent::StaticStruct());
    Toggle("Transform", STransformComponent::StaticStruct());
    EXPECT_EQ(Sequence->Tracks.Num(), 3);
}

TEST_F(PropertyKeys, AnOnOffValueHoldsUntilItsNextKey)
{
    Light().bCastShadows = true;
    Toggle("bCastShadows");
    Mode.Seek(World.Get(), 4.0f);
    Light().bCastShadows = false;
    Toggle("bCastShadows");
    Mode.Seek(World.Get(), 3.5f);
    EXPECT_TRUE(Light().bCastShadows);
    Mode.Seek(World.Get(), 4.0f);
    EXPECT_FALSE(Light().bCastShadows);
}

TEST_F(PropertyKeys, WhatCannotBeAnimatedOffersNoKey)
{
    EXPECT_EQ(State("NoSuchProperty"), EPropertyKeyState::NotKeyable);
    EXPECT_EQ(State("Name", SNameComponent::StaticStruct()), EPropertyKeyState::NotKeyable);

    // Bindings find their entity by name, so a second Lamp could only ever move the first.
    const ECS::FEntity Second = World->ConstructEntity("Lamp");
    World->GetEntityRegistry().Emplace<SPointLightComponent>(Second);
    const ECS::FEntity Shadowed = World->GetEntityByName("Lamp") == Lamp ? Second : Lamp;
    Mode.ToggleKey(World.Get(), Shadowed, SPointLightComponent::StaticStruct(), "Intensity");
    EXPECT_TRUE(Sequence->Tracks.IsEmpty() && Sequence->Bindings.IsEmpty());
}
