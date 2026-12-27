#include "RuntimePCH.h"
#include "ScenePrimitiveSet.h"
#include "ScenePrimitiveSetInternal.h"

#include "Containers/Algorithm.h"
#include "TaskSystem/Fork/ForkRuntime.h"

namespace Lumina
{
    namespace ScenePrimitiveSetStreamInternal
    {
        // Movers come in any slot order, so this costs one pass over the blocks and the bitmap where a sort of one entry per mover would not.
        void SortUniqueBlocks(TVector<uint32>& Blocks, TVector<uint64>& Bits)
        {
            if (Blocks.IsEmpty())
            {
                return;
            }
            Bits.Init(0ull, (int32)(*Algo::MaxElement(Blocks) / 64u + 1u));
            for (const uint32 Block : Blocks)
            {
                Bits[Block / 64u] |= 1ull << (Block % 64u);
            }
            Blocks.Reset();
            for (uint32 Word = 0; Word < (uint32)Bits.Num(); ++Word)
            {
                for (uint64 Mask = Bits[Word]; Mask != 0ull; Mask &= Mask - 1ull)
                {
                    Blocks.Add(Word * 64u + (uint32)Math::CountTrailingZeros64(Mask));
                }
            }
        }

        void AddStreamedBlocks(TVector<uint32>& Blocks, uint32 FirstSlot, uint32 Span)
        {
            const uint32 Last = (FirstSlot + Span - 1u) / kInstanceCullBlockSize;
            for (uint32 Block = FirstSlot / kInstanceCullBlockSize; Block <= Last; ++Block)
            {
                if (Blocks.IsEmpty() || Blocks.Last() != Block)
                {
                    Blocks.Add(Block);
                }
            }
        }
    }

    void FScenePrimitiveSet::ApplyMovedTransforms(const FSyncPools& Pools, TSpan<const ECS::FEntity> Moved)
    {
        LUMINA_PROFILE_SECTION("Sync/Apply/Moved");

        const uint32 Count = (uint32)Moved.Num();
        const uint32 NumSlots = Jobs::IsRuntimeRunning() ? Jobs::GetNumThreadSlots() : 0u;
        const bool bStream = Count >= ScenePrimitiveSetInternal::kMinStreamedMoves && NumSlots > 1 && StreamCount + Count <= StreamTarget.Capacity
                          && StreamTarget.Records != nullptr && StreamTarget.Slots != nullptr;
        uint32 Continuing = 0;
        if (bStream)
        {
            Continuing = StreamMovedTransforms(Pools, Moved);
        }
        else if (Count > 0)
        {
            ApplyMovedThroughCPU(Pools, Moved);
        }
        else
        {
            // The catch-up reads this frame's claims, so a frame the movers covered alone still opens a pass.
            BeginMovedClaims();
        }

        ScenePrimitiveSetStreamInternal::SortUniqueBlocks(StreamedBlocks, StreamedBlockBits);

        // The changed list holds each entity once, so the movers that streamed again count exactly.
        const bool bNoneStopped = Continuing == StreamedLastFrame.Count;
        CatchUpStoppedStreams(Pools, MovedClaimStamp, bNoneStopped);
    }

    uint32 FScenePrimitiveSet::BeginMovedClaims()
    {
        // Zero is the never-claimed value, so a wrapped stamp clears the claims rather than reusing them.
        if (++MovedClaimStamp == 0u)
        {
            EntityRecords.ForEach([](FEntityRecord& Record) { Record.MovedClaim = 0u; });
            MovedClaimStamp = 1u;
        }
        return MovedClaimStamp;
    }

    void FScenePrimitiveSet::ApplyMovedThroughCPU(const FSyncPools& Pools, TSpan<const ECS::FEntity> Moved)
    {
        const uint32 Count = (uint32)Moved.Num();
        SyncStats.SyncEntityCalls += Count;

        const uint32 Stamp = BeginMovedClaims();

        const auto ApplyOne = [this, &Pools, Stamp](ECS::FEntity Entity, TVector<uint32>* OutDirty)
        {
            if (Entity == ECS::NullEntity || HasCoalescedRecord(Entity))
            {
                return;
            }
            // An entity with no record has nothing drawn to move.
            FEntityRecord* Record = EntityRecords.Find(Entity);
            if (Record == nullptr || std::atomic_ref<uint32>(Record->MovedClaim).exchange(Stamp, std::memory_order_relaxed) == Stamp)
            {
                return;
            }
            ApplyEntityTransform(Pools, Entity, ScenePrimitiveSetInternal::kMovedSources, OutDirty);
        };

        const uint32 NumSlots = Jobs::IsRuntimeRunning() ? Jobs::GetNumThreadSlots() : 0u;
        if (Count < ScenePrimitiveSetInternal::kParallelMoveThreshold || NumSlots <= 1)
        {
            for (ECS::FEntity Entity : Moved)
            {
                ApplyOne(Entity, nullptr);
            }
            return;
        }

        SyncStats.RefreshInstanceCalls += Count;

        ResetParallelBuckets();
        Jobs::ParallelFor(Count, [&ApplyOne, Moved, this](const Jobs::FRange& Range)
        {
            TVector<uint32>& Bucket = BucketFor(Range.Thread).Slots;
            for (uint32 i = Range.Start; i < Range.End; ++i)
            {
                ApplyOne(Moved[i], &Bucket);
            }
        }, 64);

        MergeParallelDirtySlots();
    }

    bool FScenePrimitiveSet::StreamEntityTransform(const FSyncPools& Pools, ECS::FEntity Entity, uint32 Record, FDirtySlotBucket& Bucket)
    {
        FEntityRecord* Stamp = FindStreamRecord(Entity);
        if (Stamp != nullptr && Stamp->StreamSlot == kNoStreamSlot)
        {
            return false;
        }
        const SGlobalTransformComponent* Transform = Stamp != nullptr ? Pools.Transform->TryRead(Entity) : nullptr;
        if (Transform == nullptr)
        {
            StreamTarget.Slots[Record] = kNoStreamSlot;
            return true;
        }

        WriteStreamRecord(*Stamp, Record, Transform->GetMatrix());
        // Zero is no frame, so a record cleared by a wrapped counter never reads as continuing.
        Bucket.Continuing += (Stamp->MoveFrame != 0u && Stamp->MoveFrame + 1u == StreamFrame) ? 1u : 0u;
        Stamp->MoveFrame = StreamFrame;
        Bucket.Streamed.Add(Entity);
        ScenePrimitiveSetStreamInternal::AddStreamedBlocks(Bucket.StreamedBlocks, Stamp->StreamSlot, Stamp->StreamSpan);
        for (uint32 Slot = 0; Stamp->bStreamCaster && Slot < Stamp->StreamSpan; ++Slot)
        {
            Bucket.StreamedCasters.Add(Stamp->StreamSlot + Slot);
        }
        return true;
    }

    // A mesh in place streams, since several sources or a foreground remap need the CPU path.
    void FScenePrimitiveSet::BuildStreamCacheEntry(FEntityRecord& Record) const
    {
        Record.StreamGeneration = StreamCacheGeneration;
        Record.StreamSlot       = kNoStreamSlot;
        Record.StreamSpan       = 1;
        Record.bStreamDFCaster  = false;
        Record.bStreamCaster    = false;

        uint32 Index = Constants::kIndexNoneU32;
        for (const uint32 Link : Record.Links)
        {
            if (Link == Constants::kIndexNoneU32)
            {
                continue;
            }
            if (Index != Constants::kIndexNoneU32)
            {
                return;
            }
            Index = Link;
        }
        if (Index == Constants::kIndexNoneU32)
        {
            return;
        }
        const FScenePrimitive& Prim = Primitives[Index];
        const uint32 Span = Prim.SurfaceCount;
        if (Span == 0u || Span > TRANSFORM_STREAM_MAX_SPAN || IsRemappedForeground(Prim))
        {
            return;
        }

        // The head slot is the one RefreshInstances gave the transform, which a single surface or a slot run starts at.
        const uint32 First = Bindings[Prim.BindingBase].InstanceSlot;
        if ((Span > 1u && !HasSlotRun(Prim)) || First >= (uint32)RetainedCullEntries.Num() || First + Span - 1u > TRANSFORM_STREAM_SLOT_MASK)
        {
            return;
        }
        bool bDFCaster = false;
        bool bCaster   = false;
        for (uint32 Slot = First; Slot < First + Span; ++Slot)
        {
            const EInstanceFlags Flags = (EInstanceFlags)((RetainedCullEntries[Slot].DrawIDAndFlags >> 16u) & 0xFFFFu);
            bDFCaster |= EnumHasAnyFlags(Flags, EInstanceFlags::HasDistanceField);
            bCaster   |= EnumHasAnyFlags(Flags, EInstanceFlags::CastShadow);
        }

        Record.StreamSlot      = First;
        Record.StreamSpan      = (uint8)Span;
        Record.StreamCenter    = Prim.LocalCenter;
        Record.StreamRadius    = Prim.LocalRadius * Math::Max(Prim.BoundsScale, 1.0f);
        Record.bStreamDFCaster = bStreamDistanceFieldSpheres && bDFCaster;
        Record.bStreamCaster   = bCaster && Record.Links[(uint32)EPrimitiveSource::SkeletalMesh] == Constants::kIndexNoneU32;
    }

    FScenePrimitiveSet::FEntityRecord* FScenePrimitiveSet::FindStreamRecord(ECS::FEntity Entity)
    {
        FEntityRecord* Record = EntityRecords.Find(Entity);
        if (Record == nullptr || Record->Entity != Entity.Value)
        {
            return nullptr;
        }
        if (Record->StreamGeneration != StreamCacheGeneration)
        {
            BuildStreamCacheEntry(*Record);
        }
        return Record;
    }

    void FScenePrimitiveSet::WriteStreamRecord(const FEntityRecord& Stamp, uint32 Record, const FMatrix4& Matrix)
    {
        using namespace ScenePrimitiveSetInternal;

        const FTransformStreamRecord Out = MakeStreamRecord(Matrix, Stamp.StreamCenter, Stamp.StreamRadius);
        StreamRecord(StreamTarget.Records[Record], Out);
        StreamTarget.Slots[Record] = Stamp.StreamSlot | ((uint32)(Stamp.StreamSpan - 1u) << TRANSFORM_STREAM_SPAN_SHIFT);
        if (Stamp.bStreamDFCaster)
        {
            for (uint32 Slot = Stamp.StreamSlot; Slot < Stamp.StreamSlot + Stamp.StreamSpan; ++Slot)
            {
                RetainedCullEntries[Slot].SphereBounds = Out.SphereBounds;
            }
        }

        // A streamed entity owns one primitive, and only a skeletal one is read back on the CPU, by the skinned gather.
        const uint32 Skeletal = Stamp.Links[(uint32)EPrimitiveSource::SkeletalMesh];
        if (Skeletal != Constants::kIndexNoneU32)
        {
            Bounds[Skeletal] = Out.SphereBounds;
            Primitives[Skeletal].WorldMaxScale = TransformMaxScale(Matrix);
        }
    }

    void FScenePrimitiveSet::OpenStreamFrame()
    {
        // Zero is never a frame, so a wrapped counter clears the records rather than matching an old stamp.
        if (++StreamFrame == 0u)
        {
            EntityRecords.ForEach([](FEntityRecord& Record) { Record.MoveFrame = 0u; });
            StreamFrame = 1u;
        }
    }

    void FScenePrimitiveSet::InvalidateStreamCache(ECS::FEntity Entity)
    {
        if (FEntityRecord* Record = EntityRecords.Find(Entity))
        {
            Record->StreamGeneration = 0u;
        }
    }

    void FScenePrimitiveSet::SetStreamDistanceFieldSpheres(bool bEnabled)
    {
        if (bStreamDistanceFieldSpheres != bEnabled)
        {
            bStreamDistanceFieldSpheres = bEnabled;
            InvalidateAllStreamCache();
        }
    }

    void FScenePrimitiveSet::InvalidateAllStreamCache()
    {
        // Zero marks an empty entry, so a wrapped generation clears the records instead.
        if (++StreamCacheGeneration == 0u)
        {
            EntityRecords.ForEach([](FEntityRecord& Record) { Record.StreamGeneration = 0u; });
            StreamCacheGeneration = 1u;
        }
    }

    uint32 FScenePrimitiveSet::StreamMovedTransforms(const FSyncPools& Pools, TSpan<const ECS::FEntity> Moved)
    {
        LUMINA_PROFILE_SECTION("Sync/Apply/Stream");

        const uint32 Count = (uint32)Moved.Num();
        SyncStats.SyncEntityCalls += Count;

        const uint32 Stamp = BeginMovedClaims();

        ResetParallelBuckets();
        for (FDirtySlotBucket& Bucket : ParallelDirtySlots)
        {
            Bucket.Streamed.Reset();
            Bucket.StreamedBlocks.Reset();
            Bucket.StreamedCasters.Reset();
            Bucket.Continuing = 0;
        }

        // Record i belongs to Moved[i], so a duplicate mover streams twice harmlessly and only the CPU path claims, since a locked exchange drains write-combining.
        const auto StreamOne = [this, &Pools, Stamp](ECS::FEntity Entity, uint32 Record, FDirtySlotBucket& Bucket)
        {
            if (Entity != ECS::NullEntity && !HasCoalescedRecord(Entity))
            {
                if (StreamEntityTransform(Pools, Entity, Record, Bucket))
                {
                    return;
                }
                FEntityRecord* Claim = EntityRecords.Find(Entity);
                if (Claim != nullptr && std::atomic_ref<uint32>(Claim->MovedClaim).exchange(Stamp, std::memory_order_relaxed) != Stamp)
                {
                    ApplyEntityTransform(Pools, Entity, ScenePrimitiveSetInternal::kMovedSources, &Bucket.Slots);
                }
            }
            StreamTarget.Slots[Record] = kNoStreamSlot;
        };

        const uint32 Base = StreamCount;
        Jobs::ParallelFor(Count, [&StreamOne, Moved, Base, this](const Jobs::FRange& Range)
        {
            FDirtySlotBucket& Bucket = BucketFor(Range.Thread);
            for (uint32 i = Range.Start; i < Range.End; ++i)
            {
                StreamOne(Moved[i], Base + i, Bucket);
            }
            _mm_sfence();
        }, 64);

        MergeParallelDirtySlots();

        uint32 Continuing = 0;
        for (FDirtySlotBucket& Bucket : ParallelDirtySlots)
        {
            StreamedThisFrame.Take(Bucket.Streamed);
            StreamedBlocks.Append(Bucket.StreamedBlocks);
            StreamedCasters.Append(Bucket.StreamedCasters);
            Continuing += Bucket.Continuing;
        }

        StreamCount = Base + Count;
        return Continuing;
    }

    void FScenePrimitiveSet::CatchUpStoppedStreams(const FSyncPools& Pools, uint32 MovedStamp, bool bNoneStopped)
    {
        StoppedScratch.Reset();
        if (!StreamedLastFrame.IsEmpty() && !bNoneStopped)
        {
            LUMINA_PROFILE_SECTION("Sync/Apply/CatchUp");

            ResetParallelBuckets();
            for (FDirtySlotBucket& Bucket : ParallelDirtySlots)
            {
                Bucket.Stopped.Reset();
            }

            // Streamed again, or moved through the CPU path this frame, means its copies are already handled.
            const uint32 Frame = StreamFrame;
            Jobs::ParallelForOrSerial(StreamedLastFrame.Used, 1, [&](const Jobs::FRange& Range)
            {
                TVector<ECS::FEntity>& Stopped = BucketFor(Range.Thread).Stopped;
                for (uint32 List = Range.Start; List < Range.End; ++List)
                {
                    for (const ECS::FEntity Entity : StreamedLastFrame.Lists[List])
                    {
                        const FEntityRecord* Record = EntityRecords.Find(Entity);
                        if (Record != nullptr && Record->MoveFrame != Frame && Record->MovedClaim != MovedStamp)
                        {
                            Stopped.Add(Entity);
                        }
                    }
                }
            });
            for (FDirtySlotBucket& Bucket : ParallelDirtySlots)
            {
                StoppedScratch.Append(Bucket.Stopped);
            }
        }

        Memory::Swap(StreamedLastFrame, StreamedThisFrame);
        StreamedThisFrame.Clear();

        if (!StoppedScratch.IsEmpty())
        {
            ApplyMovedThroughCPU(Pools, TSpan<const ECS::FEntity>(StoppedScratch.GetData(), StoppedScratch.Num()));
        }
    }

    void FScenePrimitiveSet::ResetStreamState()
    {
        InvalidateAllStreamCache();
        StreamedLastFrame.Clear();
        StreamedThisFrame.Clear();
        StreamedBlocks.Reset();
        StreamedCasters.Reset();
        StreamCount = 0;
    }
}
