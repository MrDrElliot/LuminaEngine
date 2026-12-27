#include <gtest/gtest.h>

#include "Core/Object/ObjectCore.h"
#include "TaskSystem/Fork/ForkRuntime.h"
#include "World/World.h"
#include "World/Entity/TransformUtils.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Scene/RenderScene/Default/SunShadowCache.h"
#include "World/Scene/RenderScene/ScenePrimitiveSet.h"

using namespace Lumina;

namespace
{
    constexpr uint32 kEntities = 4096;

    // Drawn meshes in entity order, so movers and still ones land in the same slot blocks.
    struct FCasterScene
    {
        TStrongObjectPtr<CWorld>        World;
        TSharedPtr<FDynamicMeshRenderData> Data;
        TVector<ECS::FEntity>           Entities;
        FScenePrimitiveSet              Primitives;
        FSunShadowCache                 Cache;
        TVector<FTransformStreamRecord> Records;
        TVector<uint32>                 Slots;

        FCasterScene()
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, FName("SunShadowCacheTestWorld"), FGuid::New(), OF_Transient);

            Data = MakeShared<FDynamicMeshRenderData>();
            Data->SharedResource    = MakeShared<FMeshResource>();
            Data->Resource          = Data->SharedResource.get();
            Data->LocalRadius       = 1.0f;
            Data->MeshletHeaderSlot = 1u;
            Data->Surfaces.AddDefaulted();

            for (uint32 i = 0; i < kEntities; ++i)
            {
                Entities.Add(AddCaster());
            }
            ECS::Utils::PropagateTransforms(World->GetEntityRegistry());

            Records.SetNum(kEntities);
            Slots.SetNum(kEntities);
            Primitives.Reset();
            Primitives.SetTransformStream({ Records.GetData(), Slots.GetData(), kEntities });
            Cache.SetEnabled(true);
        }

        ~FCasterScene() { Primitives.Reset(); }

        ECS::FEntity AddCaster()
        {
            const ECS::FEntity Entity = World->ConstructEntity("Caster");
            World->GetEntityRegistry().Emplace<SDynamicMeshComponent>(Entity).PublishRenderData(Data);
            return Entity;
        }

        // One frame in which the first of every Step entities moves.
        void Frame(uint32 Step)
        {
            TVector<ECS::FEntity> Moved;
            for (uint32 i = 0; Step > 0u && i < kEntities; i += Step)
            {
                Moved.Add(Entities[i]);
            }
            FrameMoving(Moved);
        }

        void FrameMoving(const TVector<ECS::FEntity>& Moved)
        {
            ECS::FRegistry& Registry = World->GetEntityRegistry();
            for (const ECS::FEntity Entity : Moved)
            {
                Registry.Get<STransformComponent>(Entity).Transform.Translate(FVector3(0.01f, 0.0f, 0.0f));
            }
            ECS::Utils::PropagateTransforms(Registry);
            Primitives.Sync(*World, TSpan<const ECS::FEntity>(Moved.GetData(), Moved.Num()));

            const auto View = [](const TVector<uint32>& List) { return TSpan<const uint32>(List.GetData(), List.Num()); };
            FSunShadowCache::FSlotChanges Changes;
            Changes.Dirty           = View(Primitives.GetDirtyInstanceSlots());
            Changes.DirtyStatic     = View(Primitives.GetDirtyStaticSlots());
            Changes.Deactivated     = View(Primitives.GetDeactivatedSlots());
            Changes.bFull           = Primitives.NeedsFullInstanceUpload();
            Changes.StreamedBlocks  = View(Primitives.GetStreamedBlocks());
            Changes.StreamedCasters = View(Primitives.GetStreamedCasters());
            Cache.Update(Changes, Primitives, true, FVector3(0.0f));
            Primitives.ClearDirtyInstanceSlots();
            Primitives.ClearFullInstanceUpload();
        }

        // What the frames since the last call made draw again, and whether one of them redrew every page.
        TVector<FVirtualShadowTouch> TakeTouches(uint32 ExpectedAllCause = VSM_CAUSE_NONE)
        {
            TVector<FVirtualShadowTouch> Touches;
            uint32 AllCause = VSM_CAUSE_NONE;
            Cache.TakeTouches(Touches, AllCause);
            EXPECT_EQ(AllCause, ExpectedAllCause);
            return Touches;
        }
    };
}

// A held weapon that idles in the hand streams every frame, and the still meshes beside it used to be drawn as movers too.
TEST(SunShadowCache, AStreamedMoverLeavesItsStillNeighborsHeld)
{
    if (!Jobs::IsRuntimeRunning() || Jobs::GetNumThreadSlots() <= 1)
    {
        GTEST_SKIP() << "movers only stream across threads";
    }
    FCasterScene Scene;
    Scene.Frame(0);
    ASSERT_EQ(Scene.Cache.GetHeldCount(), kEntities);

    constexpr uint32 kStep = 4;
    constexpr uint32 kMovers = kEntities / kStep;
    for (uint32 i = 0; i < 40; ++i)
    {
        Scene.Frame(kStep);
        ASSERT_EQ(Scene.Primitives.GetTransformStreamCount(), kMovers) << "frame " << i;
        ASSERT_EQ(Scene.Primitives.GetStreamedCasters().Num(), (int32)kMovers);
        EXPECT_EQ(Scene.Cache.GetHeldCount(), kEntities - kMovers) << "frame " << i;
    }

    Scene.TakeTouches(VSM_CAUSE_REBUILT);
    Scene.Frame(kStep);
    EXPECT_TRUE(Scene.TakeTouches().IsEmpty()) << "a mover already out of the cache leaves no page to redraw";
}

// The redraw report names whoever a touch carries, so each cause has to land on the entity behind it.
TEST(SunShadowCache, ATouchSaysWhichEntityAndWhy)
{
    FCasterScene Scene;
    Scene.Frame(0);
    Scene.TakeTouches(VSM_CAUSE_REBUILT);

    const auto ExpectOne = [&](ECS::FEntity Entity, uint32 Cause, const char* What)
    {
        const TVector<FVirtualShadowTouch> Taken = Scene.TakeTouches();
        ASSERT_EQ(Taken.Num(), 1) << What;
        EXPECT_EQ(Taken[0].EntityID, Entity.Value) << What;
        EXPECT_EQ(Taken[0].Cause, Cause) << What;
    };

    const ECS::FEntity Mover = Scene.Entities[7];
    TVector<ECS::FEntity> Moved;
    Moved.Add(Mover);
    Scene.FrameMoving(Moved);
    ExpectOne(Mover, VSM_CAUSE_MOVED, "moved");

    for (uint32 i = 0; i < 20; ++i)
    {
        Scene.Frame(0);
    }
    ExpectOne(Mover, VSM_CAUSE_SETTLED, "came to rest");

    const ECS::FEntity Removed = Scene.Entities[9];
    Scene.World->DestroyEntity(Removed);
    Scene.Frame(0);
    ExpectOne(Removed, VSM_CAUSE_REMOVED, "destroyed");

    Scene.Cache.RequestInvalidateAll(VSM_CAUSE_IMPOSTOR);
    Scene.TakeTouches(VSM_CAUSE_IMPOSTOR);
}

// A freed slot can be handed to a new caster before the old one's pages clear, and the newcomer must not take the blame.
TEST(SunShadowCache, ARecycledSlotStillBlamesItsOldEntity)
{
    FCasterScene Scene;
    Scene.Frame(0);
    Scene.TakeTouches(VSM_CAUSE_REBUILT);

    const ECS::FEntity Old = Scene.Entities[11];
    Scene.World->DestroyEntity(Old);
    const ECS::FEntity New = Scene.AddCaster();
    ASSERT_NE(Old.Value, New.Value);
    Scene.Frame(0);

    const TVector<FVirtualShadowTouch> Taken = Scene.TakeTouches();
    ASSERT_EQ(Taken.Num(), 1);
    EXPECT_EQ(Taken[0].EntityID, Old.Value);
    EXPECT_EQ(Taken[0].Cause, VSM_CAUSE_REMOVED);
}
