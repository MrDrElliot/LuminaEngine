#include <gtest/gtest.h>
#include "Audio/AudioSettings.h"
#include "Core/Object/ObjectCore.h"
#include "Physics/Physics.h"
#include "Physics/PhysicsScene.h"
#include "World/World.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/AcousticsSubsystem.h"

namespace LuminaAcousticsTests
{
    using namespace Lumina;

    constexpr float kTick = 1.0f / 30.0f;
    constexpr uint32 kSettleTicks = 90;
    const FVector3 kEar(3.0f, 1.6f, 0.0f);

    struct FAcousticWorld
    {
        TStrongObjectPtr<CWorld> World;
        TStrongObjectPtr<CAcousticsSubsystem> Acoustics;
        TVector<FAudioTracedVoice> Voices;

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }

        FAcousticWorld()
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, FName("AcousticsTestWorld"), FGuid::New(), OF_Transient);
            Registry().Ctx().Emplace<CWorld*>(World.Get());
            if (Physics::GetPhysicsContext() == nullptr)
            {
                Physics::Initialize();
            }
            World->EnsurePhysicsScene();

            Acoustics = NewObject<CAcousticsSubsystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            Acoustics->SetOwningWorld(World.Get());
            Acoustics->OnInitialize();

            Box(FVector3(0.0f, -0.5f, 0.0f), FVector3(40.0f, 0.5f, 40.0f));
        }

        ~FAcousticWorld()
        {
            Acoustics->OnTeardown();
        }

        void Box(const FVector3& Center, const FVector3& HalfExtent)
        {
            const ECS::FEntity Entity = Registry().Create();
            Registry().Emplace<STransformComponent>(Entity).SetLocation(Center);
            Registry().Emplace<SBoxColliderComponent>(Entity).HalfExtent = HalfExtent;
        }

        // Walls of a closed 8 by 3 by 6 meter room around the listener, with a ceiling.
        void ClosedRoom()
        {
            Box(FVector3(3.0f, 3.25f, 0.0f), FVector3(4.5f, 0.25f, 3.5f));
            Box(FVector3(-1.25f, 1.5f, 0.0f), FVector3(0.25f, 1.5f, 3.5f));
            Box(FVector3(7.25f, 1.5f, 0.0f), FVector3(0.25f, 1.5f, 3.5f));
            Box(FVector3(3.0f, 1.5f, -3.25f), FVector3(4.5f, 1.5f, 0.25f));
            Box(FVector3(3.0f, 1.5f, 3.25f), FVector3(4.5f, 1.5f, 0.25f));
        }

        // A tall wall along z = 4, with a doorway two meters wide and 2.5 meters high around x = 0 when asked.
        void DividingWall(bool bDoorway)
        {
            if (!bDoorway)
            {
                Box(FVector3(0.0f, 3.0f, 4.0f), FVector3(12.0f, 3.0f, 0.2f));
                return;
            }
            Box(FVector3(-6.5f, 3.0f, 4.0f), FVector3(5.5f, 3.0f, 0.2f));
            Box(FVector3(6.5f, 3.0f, 4.0f), FVector3(5.5f, 3.0f, 0.2f));
            Box(FVector3(0.0f, 4.25f, 4.0f), FVector3(1.0f, 1.75f, 0.2f));
        }

        void AddVoice(const FVector3& Position)
        {
            FAudioTracedVoice& Voice = Voices.EmplaceGetRef();
            Voice.Handle.Index = (uint32)Voices.Num() - 1;
            Voice.Handle.Generation = 1;
            Voice.Position = Position;
            Voice.MaxDistance = 100.0f;
        }

        void Settle()
        {
            World->GetPhysicsScene()->Update(0.0);
            for (uint32 Tick = 0; Tick < kSettleTicks; ++Tick)
            {
                Acoustics->Simulate(*GetDefault<CAudioSettings>(), kEar, Voices, kTick);
            }
        }

        FAudioPropagation Propagation(uint32 Index) const
        {
            FAudioPropagation Result;
            EXPECT_TRUE(Acoustics->GetVoicePropagation(Voices[Index].Handle, Result));
            return Result;
        }
    };

    TEST(Acoustics, AClosedRoomRingsLongerAndWetterThanOpenGround)
    {
        FAcousticWorld Open;
        Open.Settle();

        FAcousticWorld Closed;
        Closed.ClosedRoom();
        Closed.Settle();

        EXPECT_GT(Open.Acoustics->GetOpenness(), 0.4f);
        EXPECT_LT(Closed.Acoustics->GetOpenness(), 0.05f);

        const FAudioReverbParams& OpenRoom = Open.Acoustics->GetRoomReverb();
        const FAudioReverbParams& ClosedRoom = Closed.Acoustics->GetRoomReverb();
        EXPECT_GT(ClosedRoom.WetLevel, OpenRoom.WetLevel * 2.0f);
        EXPECT_GT(ClosedRoom.DecayTime, 0.2f);
        EXPECT_GT(ClosedRoom.NumTaps, 4u) << "every wall of a closed room gives back an early reflection";

        // A tap's delay is its round trip, so none comes back later than the far corner of an 8 by 6 meter room.
        for (uint32 i = 0; i < ClosedRoom.NumTaps; ++i)
        {
            EXPECT_LT(ClosedRoom.Taps[i].Delay, 2.0f * 10.0f / 343.0f) << "tap " << i;
        }
    }

    TEST(Acoustics, AClosedRoomDecaysAsItsVolumeAndWallsPredict)
    {
        FAcousticWorld W;
        W.ClosedRoom();
        W.Settle();

        // Eyring's formula for the 8 by 3 by 6 meter room with every surface at the default absorption.
        const float Volume = 8.0f * 3.0f * 6.0f;
        const float Surface = 2.0f * (8.0f * 3.0f + 8.0f * 6.0f + 3.0f * 6.0f);
        const float Alpha = GetDefault<CAudioSettings>()->DefaultAbsorption;
        const float Expected = 0.161f * Volume / (-Surface * Math::Log(1.0f - Alpha));

        EXPECT_NEAR(W.Acoustics->GetRoomReverb().DecayTime, Expected, Expected * 0.2f);
    }

    TEST(Acoustics, AVoiceInTheOpenIsHeardDirectly)
    {
        FAcousticWorld W;
        W.AddVoice(FVector3(3.0f, 1.6f, 8.0f));
        W.Settle();

        const FAudioPropagation Path = W.Propagation(0);
        EXPECT_NEAR(Path.DirectGain, 1.0f, 0.02f);
        EXPECT_FALSE(Path.bRedirected);
    }

    TEST(Acoustics, AVoiceBehindASolidWallIsMuffledAndQuiet)
    {
        FAcousticWorld W;
        W.DividingWall(false);
        W.AddVoice(FVector3(3.0f, 1.6f, 8.0f));
        W.Settle();

        const FAudioPropagation Path = W.Propagation(0);
        EXPECT_LT(Path.DirectGain, 0.5f);
        EXPECT_GT(Path.CutoffHz, 0.0f);
        EXPECT_LT(Path.CutoffHz, 2000.0f);
        EXPECT_LT(Path.ReverbScale, 1.0f);
        EXPECT_GT(Path.ReverbScale, Path.DirectGain) << "a sound behind a wall is heard more through the room than through the wall";
    }

    TEST(Acoustics, AVoiceBehindAWallIsHeardThroughTheDoorway)
    {
        FAcousticWorld Solid;
        Solid.DividingWall(false);
        Solid.AddVoice(FVector3(3.0f, 1.6f, 8.0f));
        Solid.Settle();

        FAcousticWorld Door;
        Door.DividingWall(true);
        Door.AddVoice(FVector3(3.0f, 1.6f, 8.0f));
        Door.Settle();

        const FAudioPropagation Through = Solid.Propagation(0);
        const FAudioPropagation Around = Door.Propagation(0);

        EXPECT_TRUE(Around.bRedirected);
        EXPECT_GT(Around.CutoffHz, Through.CutoffHz) << "bending round a door edge muffles less than passing through a wall";
        EXPECT_GT(Around.DirectGain, Through.DirectGain);
        EXPECT_GT(Around.PathLength, Math::Distance(kEar, FVector3(3.0f, 1.6f, 8.0f)));

        // The voice sits straight ahead of the listener, while the doorway is off to the side at x = 0.
        EXPECT_LT(Around.ApparentPosition.x, 2.0f);
    }
}
