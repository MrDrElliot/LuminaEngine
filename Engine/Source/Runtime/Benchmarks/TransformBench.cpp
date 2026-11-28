#include <gtest/gtest.h>
#include "World/ECS/Registry.h"
#include "Platform/Time/PlatformTime.h"
#include "TaskSystem/TaskSystem.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/DirtyComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include <cstdio>

using namespace Lumina;

namespace
{
    double Nanos(Lumina::uint64 Start, Lumina::uint64 End, size_t Ops)
    {
        const double Total = (Lumina::PlatformTime::ToSeconds(End - Start) * 1e9);
        return Ops > 0 ? Total / (double)Ops : 0.0;
    }

    void MakeFlat(ECS::FRegistry& Registry, TVector<ECS::FEntity>& Out, uint32 Count)
    {
        Out.Reserve(Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            const ECS::FEntity E = Registry.Create();
            Registry.Emplace<STransformComponent>(E).Bind(Registry, E);
            Out.Add(E);
        }
    }

    // Children of one root, so every setter takes the hierarchical QueueDirtyTransform path.
    void MakeHierarchical(ECS::FRegistry& Registry, TVector<ECS::FEntity>& Out, uint32 Count)
    {
        const ECS::FEntity Root = Registry.Create();
        Registry.Emplace<STransformComponent>(Root).Bind(Registry, Root);

        Out.Reserve(Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            const ECS::FEntity E = Registry.Create();
            Registry.Emplace<STransformComponent>(E);
            Registry.AttachChild(E, Root);
            Registry.Get<STransformComponent>(E).Bind(Registry, E);
            Out.Add(E);
        }

        Registry.Get<STransformComponent>(Root).Bind(Registry, Root);
    }

    struct FPhaseTiming
    {
        double SetNs   = 0.0;
        double ResolveNs = 0.0;
    };

    FPhaseTiming RunFrames(ECS::FRegistry& Registry, const TVector<ECS::FEntity>& Entities, int32 Frames)
    {
        auto Storage = Registry.GetStorage<STransformComponent>();

        double SetTotal = 0.0;
        double ResolveTotal = 0.0;

        for (int32 Frame = 0; Frame < Frames; ++Frame)
        {
            const auto SetStart = Lumina::PlatformTime::Cycles();
            for (ECS::FEntity E : Entities)
            {
                Storage.Get(E).SetLocalLocation(FVector3((float)Frame, 0.0f, 0.0f));
            }
            const auto SetEnd = Lumina::PlatformTime::Cycles();

            ECS::Utils::PropagateTransforms(Registry);
            const auto ResolveEnd = Lumina::PlatformTime::Cycles();

            SetTotal     += (Lumina::PlatformTime::ToSeconds(SetEnd - SetStart) * 1e9);
            ResolveTotal += (Lumina::PlatformTime::ToSeconds(ResolveEnd - SetEnd) * 1e9);
        }

        FPhaseTiming Timing;
        Timing.SetNs     = SetTotal / (double)(Frames * Entities.Num());
        Timing.ResolveNs = ResolveTotal / (double)(Frames * Entities.Num());
        return Timing;
    }
}

// Run with --gtest_also_run_disabled_tests.
TEST(TransformBench, DISABLED_ComponentEmplaceAndDestroy)
{
    constexpr uint32 kEntities = 100'000;
    constexpr int    kPasses   = 20;

    const uint64 Start = PlatformTime::Cycles();
    size_t Sink = 0;
    for (int Pass = 0; Pass < kPasses; ++Pass)
    {
        ECS::FRegistry Registry;
        TVector<ECS::FEntity> Entities;
        Entities.Reserve(kEntities);
        for (uint32 Index = 0; Index < kEntities; ++Index)
        {
            const ECS::FEntity E = Registry.Create();
            Registry.Emplace<STransformComponent>(E);
            Entities.Add(E);
        }
        Sink += Registry.NumEntities();
    }
    const uint64 End = PlatformTime::Cycles();

    std::printf("\n  Create + Emplace<STransformComponent> %u entities x %d passes: %6.3f ns/op (sink %zu)\n",
        kEntities, kPasses, Nanos(Start, End, static_cast<size_t>(kEntities) * kPasses), Sink);
}

TEST(TransformBench, DISABLED_RandomAccessComponentGet)
{
    constexpr uint32 kEntities = 200'000;
    constexpr int    kPasses   = 40;

    ECS::FRegistry Registry;
    TVector<ECS::FEntity> Entities;
    MakeFlat(Registry, Entities, kEntities);

    // Shuffled, so the lookup pays a real cache miss rather than walking the dense order.
    TVector<ECS::FEntity> Order = Entities;
    uint64 Seed = 0x9E3779B97F4A7C15ull;
    for (int32 Index = Order.Num(); Index > 1; --Index)
    {
        Seed ^= Seed << 13; Seed ^= Seed >> 7; Seed ^= Seed << 17;
        const int32 Pick = static_cast<int32>(Seed % Index);
        Order.Swap(Index - 1, Pick);
    }

    const uint64 Start = PlatformTime::Cycles();
    double Sink = 0.0;
    for (int Pass = 0; Pass < kPasses; ++Pass)
    {
        for (const ECS::FEntity E : Order)
        {
            Sink += Registry.Get<ECS::Read<STransformComponent>>(E).GetLocalLocation().x;
        }
    }
    const uint64 End = PlatformTime::Cycles();

    std::printf("\n  random Get<STransformComponent> %u entities x %d passes: %6.3f ns/op (sink %.0f)\n",
        kEntities, kPasses, Nanos(Start, End, static_cast<size_t>(kEntities) * kPasses), Sink);
}

TEST(TransformBench, DISABLED_FlatSetterFrameCost)
{
    constexpr uint32 Count  = 100000;
    constexpr int32  Frames = 20;

    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Entities;
    MakeFlat(Registry, Entities, Count);

    const FPhaseTiming T = RunFrames(Registry, Entities, Frames);
    std::printf("\n  flat   %u entities x %d frames:  set %6.2f ns/op   resolve %6.2f ns/op\n",
                Count, Frames, T.SetNs, T.ResolveNs);
    SUCCEED();
}

TEST(TransformBench, DISABLED_HierarchicalSetterFrameCost)
{
    constexpr uint32 Count  = 100000;
    constexpr int32  Frames = 20;

    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Entities;
    MakeHierarchical(Registry, Entities, Count);

    const FPhaseTiming T = RunFrames(Registry, Entities, Frames);
    std::printf("\n  hier   %u entities x %d frames:  set %6.2f ns/op   resolve %6.2f ns/op\n",
                Count, Frames, T.SetNs, T.ResolveNs);
    SUCCEED();
}

// The render scene reads every changed transform after the propagation, so a frame pays that collect too.
TEST(TransformBench, DISABLED_HierarchicalWithChangedCollect)
{
    constexpr uint32 Count  = 100000;
    constexpr int32  Frames = 20;

    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Entities;
    MakeHierarchical(Registry, Entities, Count);

    ECS::FChangeCursor Cursor;

    double SetTotal = 0.0;
    double ResolveTotal = 0.0;
    double CollectTotal = 0.0;

    auto Storage = Registry.GetStorage<STransformComponent>();
    TVector<ECS::FEntity> Changed;

    for (int32 Frame = 0; Frame < Frames; ++Frame)
    {
        const auto SetStart = Lumina::PlatformTime::Cycles();
        for (ECS::FEntity E : Entities)
        {
            Storage.Get(E).SetLocalLocation(FVector3((float)Frame, 0.0f, 0.0f));
        }
        const auto SetEnd = Lumina::PlatformTime::Cycles();

        ECS::Utils::PropagateTransforms(Registry);
        const auto ResolveEnd = Lumina::PlatformTime::Cycles();

        ECS::Utils::CollectChangedSince(*Storage.GetSet(), Cursor.Advance(), Changed);
        const auto CollectEnd = Lumina::PlatformTime::Cycles();

        SetTotal     += (Lumina::PlatformTime::ToSeconds(SetEnd - SetStart) * 1e9);
        ResolveTotal += (Lumina::PlatformTime::ToSeconds(ResolveEnd - SetEnd) * 1e9);
        CollectTotal += (Lumina::PlatformTime::ToSeconds(CollectEnd - ResolveEnd) * 1e9);
    }

    const double Ops = (double)(Frames * (int32)Count);
    std::printf("\n  hier+collect %u x %d:  set %6.2f   resolve %6.2f   collect %6.2f ns/op\n",
                Count, Frames, SetTotal / Ops, ResolveTotal / Ops, CollectTotal / Ops);
    SUCCEED();
}

TEST(TransformBench, DISABLED_ParallelFlatSetters)
{
    constexpr uint32 Count  = 200000;
    constexpr int32  Frames = 20;

    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Entities;
    MakeFlat(Registry, Entities, Count);

    auto Storage = Registry.GetStorage<STransformComponent>();

    double Total = 0.0;
    for (int32 Frame = 0; Frame < Frames; ++Frame)
    {
        const auto Start = Lumina::PlatformTime::Cycles();
        Jobs::ParallelFor(Count, [&](uint32 Index)
        {
            Storage.Get(Entities[Index]).SetLocalLocation(FVector3((float)Frame, 0.0f, 0.0f));
        }, 2048);
        const auto End = Lumina::PlatformTime::Cycles();

        ECS::Utils::PropagateTransforms(Registry);
        Total += (Lumina::PlatformTime::ToSeconds(End - Start) * 1e9);
    }

    std::printf("\n  parallel flat %u x %d:  set %6.2f ns/op\n",
                Count, Frames, Total / (double)(Frames * (int32)Count));
    SUCCEED();
}

// Isolates what MarkDirty adds on the flat path, which is dominated by the World = Local copy.
TEST(TransformBench, DISABLED_FlatWorldCopyCost)
{
    constexpr uint32 Count  = 100000;
    constexpr int32  Frames = 40;

    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Entities;
    MakeFlat(Registry, Entities, Count);

    auto Storage = Registry.GetStorage<STransformComponent>();

    double LocalOnly = 0.0;
    for (int32 Frame = 0; Frame < Frames; ++Frame)
    {
        const auto Start = Lumina::PlatformTime::Cycles();
        for (ECS::FEntity E : Entities)
        {
            Storage.Get(E).LocalTransform.SetLocation(FVector3((float)Frame, 0.0f, 0.0f));
        }
        LocalOnly += (Lumina::PlatformTime::ToSeconds(Lumina::PlatformTime::Cycles() - Start) * 1e9);
    }

    double FullSetter = 0.0;
    for (int32 Frame = 0; Frame < Frames; ++Frame)
    {
        const auto Start = Lumina::PlatformTime::Cycles();
        for (ECS::FEntity E : Entities)
        {
            Storage.Get(E).SetLocalLocation(FVector3((float)Frame, 0.0f, 0.0f));
        }
        FullSetter += (Lumina::PlatformTime::ToSeconds(Lumina::PlatformTime::Cycles() - Start) * 1e9);
        ECS::Utils::PropagateTransforms(Registry);
    }

    const double Ops = (double)(Frames * (int32)Count);
    std::printf("\n  flat setter breakdown (%u x %d):  local only %5.2f   full %5.2f   MarkDirty %5.2f ns/op\n",
                Count, Frames, LocalOnly / Ops, FullSetter / Ops, (FullSetter - LocalOnly) / Ops);
    std::printf("  sizeof=%zu  offsetof Local=%zu World=%zu (line 2 starts at 64)\n\n",
                sizeof(STransformComponent),
                offsetof(STransformComponent, LocalTransform),
                offsetof(STransformComponent, WorldTransform));
    SUCCEED();
}

namespace
{
    // Capsule-like roots, each carrying a mesh, two pieces of gear and a light, with an item socketed under the mesh.
    void MakeCharacters(ECS::FRegistry& Registry, TVector<ECS::FEntity>& Roots, uint32 Count, uint32 Children = 4, bool bItem = true)
    {
        Roots.Reserve(Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            const ECS::FEntity Root = Registry.Create();
            Registry.Emplace<STransformComponent>(Root);

            ECS::FEntity Mesh = ECS::NullEntity;
            for (uint32 c = 0; c < Children; ++c)
            {
                const ECS::FEntity Child = Registry.Create();
                Registry.Emplace<STransformComponent>(Child).LocalTransform.SetLocation(FVector3(0.0f, (float)c, 0.0f));
                Registry.AttachChild(Child, Root);
                Registry.Get<STransformComponent>(Child).Bind(Registry, Child);
                if (c == 0)
                {
                    Mesh = Child;
                }
            }
            if (bItem)
            {
                const ECS::FEntity Item = Registry.Create();
                Registry.Emplace<STransformComponent>(Item).LocalTransform.SetLocation(FVector3(0.5f, 1.0f, 0.0f));
                Registry.AttachChild(Item, Mesh);
                Registry.Get<STransformComponent>(Item).Bind(Registry, Item);
            }

            Registry.Get<STransformComponent>(Root).Bind(Registry, Root);
            Roots.Add(Root);
        }
    }

    // Chains Depth long, moved from the top, the shape where child chasing costs the most per entity.
    void MakeChains(ECS::FRegistry& Registry, TVector<ECS::FEntity>& Roots, uint32 Count, uint32 Depth)
    {
        Roots.Reserve(Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            ECS::FEntity Parent = Registry.Create();
            Registry.Emplace<STransformComponent>(Parent);
            const ECS::FEntity Root = Parent;
            for (uint32 d = 1; d < Depth; ++d)
            {
                const ECS::FEntity Child = Registry.Create();
                Registry.Emplace<STransformComponent>(Child).LocalTransform.SetLocation(FVector3(1.0f, 0.0f, 0.0f));
                Registry.AttachChild(Child, Parent);
                Registry.Get<STransformComponent>(Child).Bind(Registry, Child);
                Parent = Child;
            }
            Registry.Get<STransformComponent>(Root).Bind(Registry, Root);
            Roots.Add(Root);
        }
    }

    // Moves every root each frame and times the propagation, per root moved.
    double PropagateRootMoves(ECS::FRegistry& Registry, const TVector<ECS::FEntity>& Roots, int32 Frames)
    {
        auto Storage = Registry.GetStorage<STransformComponent>();
        ECS::Utils::PropagateTransforms(Registry);

        double ResolveTotal = 0.0;
        for (int32 Frame = 0; Frame < Frames; ++Frame)
        {
            for (ECS::FEntity Root : Roots)
            {
                Storage.Get(Root).SetLocalLocation(FVector3((float)Frame, 0.0f, 0.0f));
            }
            const auto Start = Lumina::PlatformTime::Cycles();
            ECS::Utils::PropagateTransforms(Registry);
            ResolveTotal += Lumina::PlatformTime::ToSeconds(Lumina::PlatformTime::Cycles() - Start) * 1e9;
        }
        return ResolveTotal / (double)Frames;
    }
}

TEST(TransformBench, DISABLED_CharacterHierarchyPropagation)
{
    constexpr uint32 Count  = 2000;
    constexpr int32  Frames = 200;

    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Roots;
    MakeCharacters(Registry, Roots, Count);

    const double FrameNs = PropagateRootMoves(Registry, Roots, Frames);
    std::printf("\n  characters %u x 6 entities, %d frames:  propagate %8.1f us/frame  %6.2f ns/entity\n",
                Count, Frames, FrameNs / 1000.0, FrameNs / (double)(Count * 6));
    SUCCEED();
}

// The CrowdStress shape, a capsule root carrying one mesh, at a count whose components no longer fit in cache.
TEST(TransformBench, DISABLED_CrowdPropagation)
{
    constexpr uint32 Count  = 100000;
    constexpr int32  Frames = 40;

    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Roots;
    MakeCharacters(Registry, Roots, Count, 1, false);

    const double FrameNs = PropagateRootMoves(Registry, Roots, Frames);
    std::printf("\n  crowd %u x 2 entities, %d frames:  propagate %8.1f us/frame  %6.2f ns/entity\n",
                Count, Frames, FrameNs / 1000.0, FrameNs / (double)(Count * 2));
    SUCCEED();
}

TEST(TransformBench, DISABLED_DeepChainPropagation)
{
    constexpr uint32 Count  = 1000;
    constexpr uint32 Depth  = 20;
    constexpr int32  Frames = 100;

    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Roots;
    MakeChains(Registry, Roots, Count, Depth);

    const double FrameNs = PropagateRootMoves(Registry, Roots, Frames);
    std::printf("\n  chains %u x depth %u, %d frames:  propagate %8.1f us/frame  %6.2f ns/entity\n",
                Count, Depth, Frames, FrameNs / 1000.0, FrameNs / (double)(Count * Depth));
    SUCCEED();
}

namespace
{
    struct FMoveTiming
    {
        double MoveMs = 1e30;
        double ResolveMs = 1e30;
    };

    // Fastest of Frames, since one pass carries scheduler noise; the move and the propagation are timed apart.
    template<typename TMove>
    FMoveTiming TimeMoves(ECS::FRegistry& Registry, int32 Frames, TMove&& Move)
    {
        FMoveTiming Best;
        for (int32 Frame = 0; Frame < Frames; ++Frame)
        {
            PlatformTime::FStopwatch Watch;
            Move((float)Frame);
            Best.MoveMs = Math::Min(Best.MoveMs, Watch.ElapsedMilliseconds());
            Watch.Restart();
            ECS::Utils::PropagateTransforms(Registry);
            Best.ResolveMs = Math::Min(Best.ResolveMs, Watch.ElapsedMilliseconds());
        }
        return Best;
    }
}

// Every one of 500k transform-only entities moves each frame, through the pool the way a system iterates it.
TEST(TransformBench, DISABLED_MoveHalfMillion)
{
    constexpr uint32 Count  = 500'000;
    constexpr int32  Frames = 15;

    {
        TVector<FTransform> Raw((size_t)Count);
        double Best = 1e30;
        for (int32 Frame = 0; Frame < Frames; ++Frame)
        {
            PlatformTime::FStopwatch Watch;
            for (FTransform& T : Raw)
            {
                T.SetLocation(FVector3((float)Frame, 0.0f, 0.0f));
            }
            Best = Math::Min(Best, Watch.ElapsedMilliseconds());
        }
        std::printf("\n  plain array of %u FTransforms          write %.3f ms\n", Count, Best);
    }

    {
        ECS::FRegistry Registry{};
        TVector<ECS::FEntity> Entities;
        MakeFlat(Registry, Entities, Count);
        auto View = Registry.View<STransformComponent>();
        auto Storage = Registry.GetStorage<STransformComponent>();

        const FMoveTiming Serial = TimeMoves(Registry, Frames, [&](float X)
        {
            View.ForEach([X](STransformComponent& T) { T.SetLocalLocation(FVector3(X, 0.0f, 0.0f)); });
        });
        const FMoveTiming Parallel = TimeMoves(Registry, Frames, [&](float X)
        {
            Jobs::ParallelFor((uint32)Storage.GetDenseSize(), [&](uint32 Dense) { Storage.GetAtDense(Dense).SetLocalLocation(FVector3(X, 0.0f, 0.0f)); }, 4096);
        });
        std::printf("  %u flat entities, serial view        move %.3f ms  propagate %.3f ms\n", Count, Serial.MoveMs, Serial.ResolveMs);
        std::printf("  %u flat entities, parallel pool      move %.3f ms  propagate %.3f ms\n", Count, Parallel.MoveMs, Parallel.ResolveMs);
    }

    {
        ECS::FRegistry Registry{};
        TVector<ECS::FEntity> Roots;
        for (uint32 i = 0; i < Count / 2; ++i)
        {
            const ECS::FEntity Root = Registry.Create();
            Registry.Emplace<STransformComponent>(Root);
            const ECS::FEntity Child = Registry.Create();
            Registry.Emplace<STransformComponent>(Child);
            Registry.AttachChild(Child, Root);
            Roots.Add(Root);
        }
        Registry.View<STransformComponent>().ForEach([&](ECS::FEntity E, STransformComponent& T) { T.Bind(Registry, E); });
        auto Storage = Registry.GetStorage<STransformComponent>();
        ECS::Utils::PropagateTransforms(Registry);

        const FMoveTiming Parallel = TimeMoves(Registry, Frames, [&](float X)
        {
            Jobs::ParallelFor((uint32)Roots.Num(), [&](uint32 i) { Storage.Get(Roots[i]).SetLocalLocation(FVector3(X, 0.0f, 0.0f)); }, 4096);
        });
        const FMoveTiming Serial = TimeMoves(Registry, Frames, [&](float X)
        {
            for (ECS::FEntity Root : Roots)
            {
                Storage.Get(Root).SetLocalLocation(FVector3(X, 0.0f, 0.0f));
            }
        });
        std::printf("  %u roots with a child each (%u total), parallel  move %.3f ms  propagate %.3f ms\n",
            Count / 2, Count, Parallel.MoveMs, Parallel.ResolveMs);
        std::printf("  %u roots with a child each (%u total), serial    move %.3f ms  propagate %.3f ms\n",
            Count / 2, Count, Serial.MoveMs, Serial.ResolveMs);
    }
    std::fflush(stdout);
    SUCCEED();
}

// The same work over the 128-byte component pool and over a 48-byte FTransform array, which is all a split would change.
TEST(TransformBench, DISABLED_ComponentStrideVsPlainTransform)
{
    constexpr int32 Frames = 15;
    std::printf("\n  sizeof(STransformComponent) %zu, sizeof(FTransform) %zu\n", sizeof(STransformComponent), sizeof(FTransform));

    for (uint32 Count : { 100'000u, 500'000u, 1'000'000u })
    {
        ECS::FRegistry Registry{};
        TVector<ECS::FEntity> Entities;
        MakeFlat(Registry, Entities, Count);
        auto Storage = Registry.GetStorage<STransformComponent>();
        const uint32 Dense = (uint32)Storage.GetDenseSize();

        TVector<FTransform> Plain((size_t)Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            Plain[i].SetLocation(FVector3((float)i, 1.0f, 2.0f));
            Storage.GetAtDense(i).LocalTransform.SetLocation(FVector3((float)i, 1.0f, 2.0f));
        }

        auto Best = [&](auto&& Body)
        {
            double Ms = 1e30;
            for (int32 Frame = 0; Frame < Frames; ++Frame)
            {
                PlatformTime::FStopwatch Watch;
                Body((float)Frame);
                Ms = Math::Min(Ms, Watch.ElapsedMilliseconds());
            }
            return Ms;
        };

        struct alignas(64) FPadded128 { FTransform Local; FTransform World; uint8 Rest[32]; };
        static_assert(sizeof(FPadded128) == 128);
        TVector<FPadded128> Padded((size_t)Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            Padded[i].World.SetLocation(FVector3((float)i, 1.0f, 2.0f));
        }

        SIMD::VFloat4 Sink = SIMD::VFloat4::Zero();

        // A raw 128-byte stride with no accessor, so the stride and the accessor costs separate.
        const double ReadPadded = Best([&](float) { SIMD::VFloat4 Sum = SIMD::VFloat4::Zero(); for (const FPadded128& P : Padded) Sum += P.World.Location; Sink += Sum; });

        // An extract pass on every worker copying locations out, the bandwidth-bound shape real passes have.
        TVector<SIMD::VFloat4> Extracted((size_t)Count);
        const double ParComponent = Best([&](float) { Jobs::ParallelFor(Dense, [&](uint32 i) { Extracted[i] = Storage.GetAtDense(i).GetWorldTransform().Location; }, 4096); });
        const double ParPadded    = Best([&](float) { Jobs::ParallelFor(Count, [&](uint32 i) { Extracted[i] = Padded[i].World.Location; }, 4096); });
        const double ParPlain     = Best([&](float) { Jobs::ParallelFor(Count, [&](uint32 i) { Extracted[i] = Plain[i].Location; }, 4096); });

        // Extracts walk another component's view and look the transform up by entity, so the order is scattered.
        TVector<uint32> Order((size_t)Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            Order[i] = i;
        }
        uint64 Rng = 0x9E3779B97F4A7C15ull;
        for (uint32 i = Count - 1; i > 0; --i)
        {
            Rng = Rng * 6364136223846793005ull + 1442695040888963407ull;
            const uint32 j = (uint32)((Rng >> 33) % (i + 1));
            const uint32 Tmp = Order[i]; Order[i] = Order[j]; Order[j] = Tmp;
        }
        const double ScatterComponent = Best([&](float) { Jobs::ParallelFor(Count, [&](uint32 i) { Extracted[i] = Storage.Read(Entities[Order[i]]).GetWorldTransform().Location; }, 4096); });
        const double ScatterPadded    = Best([&](float) { Jobs::ParallelFor(Count, [&](uint32 i) { Extracted[i] = Padded[Order[i]].World.Location; }, 4096); });
        const double ScatterPlain     = Best([&](float) { Jobs::ParallelFor(Count, [&](uint32 i) { Extracted[i] = Plain[Order[i]].Location; }, 4096); });

        // A cull or extract pass that only reads where each entity is.
        const double ReadComponent = Best([&](float) { SIMD::VFloat4 Sum = SIMD::VFloat4::Zero(); for (uint32 i = 0; i < Dense; ++i) Sum += Storage.GetAtDense(i).GetWorldTransform().Location; Sink += Sum; });
        const double ReadPlain     = Best([&](float) { SIMD::VFloat4 Sum = SIMD::VFloat4::Zero(); for (const FTransform& T : Plain) Sum += T.Location; Sink += Sum; });

        // A render pass that needs every lane of the pose to build a matrix.
        FMatrix4 MatrixSink(0.0f);
        const double MatrixComponent = Best([&](float) { for (uint32 i = 0; i < Dense; ++i) { const FMatrix4 M = Storage.GetAtDense(i).GetWorldTransform().GetMatrix(); MatrixSink[3] += M[3]; } });
        const double MatrixPlain     = Best([&](float) { for (const FTransform& T : Plain) { const FMatrix4 M = T.GetMatrix(); MatrixSink[3] += M[3]; } });

        // Raw writes with no setter logic, so only the stride differs.
        const double WriteComponent = Best([&](float X) { for (uint32 i = 0; i < Dense; ++i) Storage.GetAtDense(i).LocalTransform.SetLocation(FVector3(X, 0.0f, 0.0f)); });
        const double WritePlain     = Best([&](float X) { for (FTransform& T : Plain) T.SetLocation(FVector3(X, 0.0f, 0.0f)); });

        // The real setter, which adds the flat publish and dirty bookkeeping on top of the stride.
        const double Setter = Best([&](float X) { for (uint32 i = 0; i < Dense; ++i) Storage.GetAtDense(i).SetLocalLocation(FVector3(X, 0.0f, 0.0f)); });
        ECS::Utils::PropagateTransforms(Registry);

        const double N = (double)Count;
        std::printf("  %7u entities (%5.1f MB pool, %5.1f MB plain)\n", Count, N * sizeof(STransformComponent) / 1048576.0, N * sizeof(FTransform) / 1048576.0);
        std::printf("    read location   component %6.3f ms (%5.2f ns)  plain %6.3f ms (%5.2f ns)  %.2fx\n", ReadComponent, ReadComponent * 1e6 / N, ReadPlain, ReadPlain * 1e6 / N, ReadComponent / ReadPlain);
        std::printf("    build matrix    component %6.3f ms (%5.2f ns)  plain %6.3f ms (%5.2f ns)  %.2fx\n", MatrixComponent, MatrixComponent * 1e6 / N, MatrixPlain, MatrixPlain * 1e6 / N, MatrixComponent / MatrixPlain);
        std::printf("    write location  component %6.3f ms (%5.2f ns)  plain %6.3f ms (%5.2f ns)  %.2fx\n", WriteComponent, WriteComponent * 1e6 / N, WritePlain, WritePlain * 1e6 / N, WriteComponent / WritePlain);
        std::printf("    setter          component %6.3f ms (%5.2f ns)\n", Setter, Setter * 1e6 / N);
        std::printf("    read raw 128 B  padded    %6.3f ms (%5.2f ns)\n", ReadPadded, ReadPadded * 1e6 / N);
        std::printf("    parallel copy   component %6.3f ms  padded %6.3f ms  plain %6.3f ms  %.2fx\n", ParComponent, ParPadded, ParPlain, ParComponent / ParPlain);
        std::printf("    scattered get   component %6.3f ms  padded %6.3f ms  plain %6.3f ms  %.2fx\n", ScatterComponent, ScatterPadded, ScatterPlain, ScatterComponent / ScatterPlain);
        alignas(16) float Out[4];
        (Sink + SIMD::VFloat4(MatrixSink[3].x)).StoreAligned(Out);
        std::printf("    (sink %g)\n", Out[0]);
    }
    std::fflush(stdout);
    SUCCEED();
}
