#include <gtest/gtest.h>
#include "World/ECS/Registry.h"
#include "Platform/Time/PlatformTime.h"
#include "TaskSystem/TaskSystem.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/TransformComponent.h"
#include <cstdio>
#include "World/Entity/TransformBatch.h"
#include "World/Entity/TransformUtils.h"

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
            Registry.Emplace<STransformComponent>(E);
            Out.Add(E);
        }
    }

    // Children of one root, so every move recomposes a subtree.
    void MakeHierarchical(ECS::FRegistry& Registry, TVector<ECS::FEntity>& Out, uint32 Count)
    {
        const ECS::FEntity Root = Registry.Create();
        Registry.Emplace<STransformComponent>(Root);

        Out.Reserve(Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            const ECS::FEntity E = Registry.Create();
            Registry.Emplace<STransformComponent>(E);
            Registry.AttachChild(E, Root);
            Out.Add(E);
        }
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
                Storage.Get(E).SetLocation(FVector3((float)Frame, 0.0f, 0.0f));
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
            Sink += Registry.Get<ECS::Read<STransformComponent>>(E).GetLocation().x;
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
            Storage.Get(E).SetLocation(FVector3((float)Frame, 0.0f, 0.0f));
        }
        const auto SetEnd = Lumina::PlatformTime::Cycles();

        ECS::Utils::PropagateTransforms(Registry);
        const auto ResolveEnd = Lumina::PlatformTime::Cycles();

        Storage.GetSet()->CollectChangedSince(Cursor.Advance(), Changed);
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
            Storage.Get(Entities[Index]).SetLocation(FVector3((float)Frame, 0.0f, 0.0f));
        }, 2048);
        const auto End = Lumina::PlatformTime::Cycles();

        ECS::Utils::PropagateTransforms(Registry);
        Total += (Lumina::PlatformTime::ToSeconds(End - Start) * 1e9);
    }

    std::printf("\n  parallel flat %u x %d:  set %6.2f ns/op\n",
                Count, Frames, Total / (double)(Frames * (int32)Count));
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
                Registry.Emplace<STransformComponent>(Child).Transform.SetLocation(FVector3(0.0f, (float)c, 0.0f));
                Registry.AttachChild(Child, Root);
                if (c == 0)
                {
                    Mesh = Child;
                }
            }
            if (bItem)
            {
                const ECS::FEntity Item = Registry.Create();
                Registry.Emplace<STransformComponent>(Item).Transform.SetLocation(FVector3(0.5f, 1.0f, 0.0f));
                Registry.AttachChild(Item, Mesh);
            }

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
                Registry.Emplace<STransformComponent>(Child).Transform.SetLocation(FVector3(1.0f, 0.0f, 0.0f));
                Registry.AttachChild(Child, Parent);
                Parent = Child;
            }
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
                Storage.Get(Root).SetLocation(FVector3((float)Frame, 0.0f, 0.0f));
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

// The two ends of the crowd above, a handful moving in a large tree and one root carrying everything.
TEST(TransformBench, DISABLED_FewMovesAndOneRoot)
{
    constexpr uint32 Count  = 100000;
    constexpr int32  Frames = 200;

    ECS::FRegistry Crowd{};
    TVector<ECS::FEntity> Roots;
    MakeCharacters(Crowd, Roots, Count, 1, false);
    std::printf("\n");
    for (const uint32 Moving : { 10u, 500u })
    {
        TVector<ECS::FEntity> Movers;
        for (uint32 i = 0; i < Moving; ++i)
        {
            Movers.Add(Roots[i * (Count / Moving)]);
        }
        std::printf("  %3u of %u crowd roots move:  propagate %8.1f us/frame\n", Moving, Count, PropagateRootMoves(Crowd, Movers, Frames) / 1000.0);
    }

    ECS::FRegistry Ship{};
    TVector<ECS::FEntity> Children;
    MakeHierarchical(Ship, Children, Count);
    const TVector<ECS::FEntity> Root{ Ship.GetHierarchy().GetParent(Children[0]) };
    std::printf("  one root moves %u children:  propagate %8.1f us/frame\n", Count, PropagateRootMoves(Ship, Root, Frames) / 1000.0);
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
        auto Storage = Registry.GetStorage<STransformComponent>();

        // A view stamps with the tick it was made at, so each frame makes its own or the propagation sees no move.
        const FMoveTiming Serial = TimeMoves(Registry, Frames, [&](float X)
        {
            Registry.View<STransformComponent>().ForEach([X](STransformComponent& T) { T.SetLocation(FVector3(X, 0.0f, 0.0f)); });
        });
        const FMoveTiming Parallel = TimeMoves(Registry, Frames, [&](float X)
        {
            Jobs::ParallelFor((uint32)Storage.GetDenseSize(), [&](uint32 Dense) { Storage.Get(Storage.GetDenseData()[Dense]).SetLocation(FVector3(X, 0.0f, 0.0f)); }, 4096);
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
        auto Storage = Registry.GetStorage<STransformComponent>();
        ECS::Utils::PropagateTransforms(Registry);

        const FMoveTiming Parallel = TimeMoves(Registry, Frames, [&](float X)
        {
            Jobs::ParallelFor((uint32)Roots.Num(), [&](uint32 i) { Storage.Get(Roots[i]).SetLocation(FVector3(X, 0.0f, 0.0f)); }, 4096);
        });
        const FMoveTiming Serial = TimeMoves(Registry, Frames, [&](float X)
        {
            for (ECS::FEntity Root : Roots)
            {
                Storage.Get(Root).SetLocation(FVector3(X, 0.0f, 0.0f));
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

// A rigid body integration step on every transform, one row at a time through the component and eight at a time through UpdateTransforms.
TEST(TransformBench, DISABLED_BatchIntegrate)
{
    constexpr int32 Frames = 40;
    constexpr float Dt = 1.0f / 60.0f;

    for (const uint32 Count : { 10'000u, 100'000u, 500'000u })
    {
        ECS::FRegistry Registry{};
        TVector<ECS::FEntity> Entities;
        MakeFlat(Registry, Entities, Count);
        ECS::Utils::PropagateTransforms(Registry);
        auto Storage = Registry.GetStorage<STransformComponent>();

        TVector<float> Velocity[3];
        for (int32 Axis = 0; Axis < 3; ++Axis)
        {
            for (uint32 i = 0; i < Count; ++i)
            {
                Velocity[Axis].Add((float)((i * 7u + (uint32)Axis * 13u) % 32u) * 0.25f - 4.0f);
            }
        }
        const FQuat Spin = Math::AngleAxis(0.01f, Math::Normalize(FVector3(0.3f, 1.0f, 0.2f)));

        TVector<ECS::FEntity> Scattered = Entities;
        uint64 Seed = 0x9E3779B97F4A7C15ull;
        for (int32 Index = Scattered.Num(); Index > 1; --Index)
        {
            Seed ^= Seed << 13; Seed ^= Seed >> 7; Seed ^= Seed << 17;
            Scattered.Swap(Index - 1, static_cast<int32>(Seed % Index));
        }

        const auto OneRow = [&](STransformComponent& Component, uint32 i)
        {
            Component.AddLocation(FVector3(Velocity[0][i], Velocity[1][i], Velocity[2][i]) * Dt);
            Component.SetRotation(Math::Normalize(Spin * Component.GetRotation()));
        };
        const auto EightRows = [&](SIMD::VPose8& Pose, const ECS::Utils::FTransformLanes& Lanes)
        {
            const SIMD::VVector8 Speed{ Lanes.Load(Velocity[0].GetData()), Lanes.Load(Velocity[1].GetData()), Lanes.Load(Velocity[2].GetData()) };
            const SIMD::VQuat8 Turn{ SIMD::VFloat8(Spin.x), SIMD::VFloat8(Spin.y), SIMD::VFloat8(Spin.z), SIMD::VFloat8(Spin.w) };
            Pose.Location = Pose.Location + Speed * SIMD::VFloat8(Dt);
            Pose.Rotation = SIMD::Normalize(SIMD::Mul(Turn, Pose.Rotation));
        };

        const auto Report = [&](const char* Name, auto&& Move)
        {
            const FMoveTiming T = TimeMoves(Registry, Frames, [&](float) { Move(); });
            std::printf("  %7u %-34s update %7.3f ms  %6.2f ns/entity   propagate %.3f ms\n", Count, Name, T.MoveMs, T.MoveMs * 1e6 / Count, T.ResolveMs);
        };

        std::printf("\n");
        Report("dense, per row, one thread", [&]
        {
            for (uint32 i = 0; i < Count; ++i)
            {
                OneRow(Storage.Get(Entities[i]), i);
            }
        });
        Report("dense, batched, one thread", [&]
        {
            for (uint32 Begin = 0; Begin < Count; Begin += ECS::Utils::kTransformBatchGrain)
            {
                ECS::Utils::UpdateTransforms(Registry, Begin, Begin + ECS::Utils::kTransformBatchGrain, EightRows);
            }
        });
        Report("dense, per row, all threads", [&]
        {
            Jobs::ParallelFor(Count, [&](uint32 i) { OneRow(Storage.Get(Entities[i]), i); }, ECS::Utils::kTransformBatchGrain);
        });
        Report("dense, batched, all threads", [&] { ECS::Utils::UpdateTransforms(Registry, 0, Count, EightRows); });
        Report("scattered, per row, all threads", [&]
        {
            Jobs::ParallelFor(Count, [&](uint32 i) { OneRow(Storage.Get(Scattered[i]), i); }, ECS::Utils::kTransformBatchGrain);
        });
        Report("scattered, batched, all threads", [&]
        {
            ECS::Utils::UpdateTransforms(Registry, 0, Count, [&](uint32 i) { return Storage.GetSet()->FindLiveDense(Scattered[i]); }, EightRows);
        });
    }
    std::fflush(stdout);
    SUCCEED();
}
