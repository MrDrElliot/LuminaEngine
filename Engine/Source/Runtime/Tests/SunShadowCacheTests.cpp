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
        TVector<ECS::FEntity>           Entities;
        FScenePrimitiveSet              Primitives;
        FSunShadowCache                 Cache;
        TVector<FTransformStreamRecord> Records;
        TVector<uint32>                 Slots;

        FCasterScene()
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, FName("SunShadowCacheTestWorld"), FGuid::New(), OF_Transient);

            TSharedPtr<FDynamicMeshRenderData> Data = MakeShared<FDynamicMeshRenderData>();
            Data->SharedResource    = MakeShared<FMeshResource>();
            Data->Resource          = Data->SharedResource.get();
            Data->LocalRadius       = 1.0f;
            Data->MeshletHeaderSlot = 1u;
            Data->Surfaces.AddDefaulted();

            ECS::FRegistry& Registry = World->GetEntityRegistry();
            for (uint32 i = 0; i < kEntities; ++i)
            {
                const ECS::FEntity Entity = World->ConstructEntity("Caster");
                Registry.Emplace<SDynamicMeshComponent>(Entity).PublishRenderData(Data);
                Entities.Add(Entity);
            }
            ECS::Utils::PropagateTransforms(Registry);

            Records.SetNum(kEntities);
            Slots.SetNum(kEntities);
            Primitives.Reset();
            Primitives.SetTransformStream({ Records.GetData(), Slots.GetData(), kEntities });
            Cache.SetEnabled(true);
        }

        ~FCasterScene() { Primitives.Reset(); }

        // One frame in which the first of every Step entities moves.
        void Frame(uint32 Step)
        {
            ECS::FRegistry& Registry = World->GetEntityRegistry();
            TVector<ECS::FEntity> Moved;
            for (uint32 i = 0; Step > 0u && i < kEntities; i += Step)
            {
                Registry.Get<STransformComponent>(Entities[i]).Transform.Translate(FVector3(0.01f, 0.0f, 0.0f));
                Moved.Add(Entities[i]);
            }
            ECS::Utils::PropagateTransforms(Registry);
            Primitives.Sync(*World, TSpan<const ECS::FEntity>(Moved.GetData(), Moved.Num()));

            const auto View = [](const TVector<uint32>& List) { return TSpan<const uint32>(List.GetData(), List.Num()); };
            FSunShadowCache::FSlotChanges Changes;
            Changes.StreamedBlocks  = View(Primitives.GetStreamedBlocks());
            Changes.StreamedCasters = View(Primitives.GetStreamedCasters());
            Cache.Update(Changes, Primitives, true, FVector3(0.0f));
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

    TVector<FVector4> Touches;
    bool bAll = false;
    Scene.Cache.TakeTouches(Touches, bAll);
    Scene.Frame(kStep);
    Scene.Cache.TakeTouches(Touches, bAll);
    EXPECT_FALSE(bAll);
    EXPECT_TRUE(Touches.IsEmpty()) << "a mover already out of the cache leaves no page to redraw";
}
