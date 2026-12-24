#pragma once

#include "Core/Math/SIMD/VTransform8.h"
#include "TaskSystem/TaskSystem.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/SystemAccess.h"

namespace Lumina::ECS::Utils
{
    // Which items the eight lanes hold, ascending. A short last batch repeats its last item, so every lane is safe to index with.
    struct FTransformLanes
    {
        uint32 Items[SIMD::VFloat8::Width];

        // Eight values of a per-item stream, one load when the items are consecutive and a gather when they are not.
        NODISCARD FORCEINLINE SIMD::VFloat8 Load(const float* Stream) const
        {
            if (Items[7] - Items[0] == 7u)
            {
                return SIMD::VFloat8::Load(Stream + Items[0]);
            }
            return _mm256_i32gather_ps(Stream, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(Items)), sizeof(float));
        }
    };

    template<typename T>
    concept CPoseKernel = std::invocable<const T&, SIMD::VPose8&, const FTransformLanes&>;

    // A kernel edits eight transforms in place, and taking a VPose8 instead of a VTransform8 leaves scale out of the load and the store.
    template<typename T>
    concept CTransformKernel = CPoseKernel<T> || std::invocable<const T&, SIMD::VTransform8&, const FTransformLanes&>;

    inline constexpr uint32 kTransformBatchGrain = 1024;

    // Runs Kernel over items [Begin, End) across workers, RowOf naming each item's pool row or InvalidDenseIndex to skip it. No two items may share a row.
    template<typename TRowOf, CTransformKernel TKernel>
        requires std::is_invocable_r_v<uint32, const TRowOf&, uint32>
    void UpdateTransforms(FRegistry& Registry, uint32 Begin, uint32 End, const TRowOf& RowOf, const TKernel& Kernel)
    {
        ValidateSystemAccess(static_cast<uint32>(GetComponentTypeID<STransformComponent>()), true, "Write<STransformComponent>");
        if (Begin >= End)
        {
            return;
        }

        const auto Storage = Registry.GetStorage<STransformComponent>();
        const auto Cursor = Storage.MakeWalkCursor();
        const uint32 Tick = FSparseSet::GetChangeTick();

        Jobs::ParallelFor(End - Begin, [&](const Jobs::FRange& Chunk)
        {
            constexpr uint32 Width = SIMD::VFloat8::Width;
            FTransformLanes Lanes;
            uint32 Rows[Width];
            FTransform* Targets[Width];
            bool bStamped = false;

            const auto Flush = [&](uint32 Live)
            {
                for (uint32 Lane = Live; Lane < Width; ++Lane)
                {
                    Lanes.Items[Lane] = Lanes.Items[Live - 1];
                    Targets[Lane] = Targets[Live - 1];
                }

                using FBatch = std::conditional_t<CPoseKernel<TKernel>, SIMD::VPose8, SIMD::VTransform8>;
                FBatch Before;
                Before.Load(Targets);
                FBatch After = Before;
                Kernel(After, Lanes);

                // Like Bevy's set_if_neq, a transform that comes out the same is neither written nor stamped.
                uint32 Changed = After.ChangedFrom(Before) & ((1u << Live) - 1u);
                bStamped |= Changed != 0;
                if (Changed == 0xFFu)
                {
                    After.Store(Targets);
                    for (const uint32 Row : Rows)
                    {
                        std::atomic_ref<uint32>(Cursor.Ticks[Row]).store(Tick, std::memory_order_relaxed);
                    }
                    return;
                }
                for (; Changed != 0; Changed &= Changed - 1)
                {
                    const int Lane = std::countr_zero(Changed);
                    After.StoreLane(*Targets[Lane], Lane);
                    std::atomic_ref<uint32>(Cursor.Ticks[Rows[Lane]]).store(Tick, std::memory_order_relaxed);
                }
            };

            uint32 Live = 0;
            for (uint32 Item = Begin + Chunk.Start; Item < Begin + Chunk.End; ++Item)
            {
                const uint32 Row = RowOf(Item);
                if (Row == FSparseSet::InvalidDenseIndex)
                {
                    continue;
                }
                Lanes.Items[Live] = Item;
                Rows[Live] = Row;
                Targets[Live] = &Cursor.At(Row).Transform;
                if (++Live == Width)
                {
                    Flush(Width);
                    Live = 0;
                }
            }
            if (Live != 0)
            {
                Flush(Live);
            }
            if (bStamped)
            {
                Storage.GetSet()->NoteStampTick(Tick);
            }
        }, kTransformBatchGrain);
    }

    // Runs Kernel over the transform pool's rows [Begin, End), where a lane's item is its row.
    template<CTransformKernel TKernel>
    void UpdateTransforms(FRegistry& Registry, uint32 Begin, uint32 End, const TKernel& Kernel)
    {
        static_assert(!TComponentTraits<STransformComponent>::InPlaceDelete, "Every row in the range is live, so none is tested for a tombstone.");
        const uint32 NumRows = static_cast<uint32>(Registry.GetStorage<STransformComponent>().GetDenseSize());
        UpdateTransforms(Registry, Begin, Math::Min(End, NumRows), [](uint32 Row) { return Row; }, Kernel);
    }
}
