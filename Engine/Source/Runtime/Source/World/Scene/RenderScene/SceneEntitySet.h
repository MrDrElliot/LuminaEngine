#pragma once

#include "Containers/HashTable.h"
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/LuminaMacros.h"
#include "Memory/Memcpy.h"
#include "Platform/GenericPlatform.h"
#include "World/ECS/Entity.h"
#include "World/ECS/Registry.h"
#include "World/ECS/SparseSet.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/VisibilityComponent.h"

namespace Lumina
{
    // What a source makes of one entity.
    enum class ESceneRecord : uint8
    {
        // Left out until its component, transform or visibility changes.
        Drop,
        // Left out and asked again next sync, for a reason no tick reports, such as a material still loading.
        Retry,
        Keep,
        // Kept and rebuilt every sync, for a record that depends on time.
        KeepVolatile,
    };

    // The records one sync changed, by dense index, ready to write over what the GPU holds.
    template<typename TRecord>
    struct TSceneRecordUpload
    {
        TVector<uint32>  Indices;
        TVector<TRecord> Records;
        uint32           Count = 0;

        void Reset()
        {
            Indices.Reset();
            Records.Reset();
            Count = 0;
        }
    };

    // One dense record per entity that TSource::Build keeps, rebuilt only when a tick or removal log says its entity changed.
    template<typename TSource>
    class TSceneEntitySet
    {
    public:

        using FComponent = typename TSource::FComponent;
        using FRecord    = typename TSource::FRecord;

        TSceneEntitySet() = default;
        LE_NO_COPYMOVE(TSceneEntitySet);

        void Attach(ECS::FRegistry& InRegistry)
        {
            Detach();
            Registry = &InRegistry;
            Registry->TrackChanges<FComponent>();
            Registry->TrackChanges<SInheritedDisabledTag>();
        }

        void Detach()
        {
            Registry = nullptr;
            Records.Reset();
            Entities.Reset();
            Volatile.Reset();
            Sent.Reset();
            SentValid.Reset();
            DirtyFlags.Reset();
            Dirty.Reset();
            IndexOf.Reset();
            Retry.Reset();
            NumVolatile = 0;
            bRescan     = true;
            ++MembershipSerial;
            ++Revision;
        }

        // Game thread. Folds the adds, removes, edits and moves since the last sync into the records.
        template<typename TContext>
        void Sync(TContext& Context)
        {
            if (Registry == nullptr)
            {
                return;
            }

            const uint32 Since = Cursor.Advance();
            const ECS::FSparseSet* Set = Registry->GetStorage<FComponent>().GetSet();
            const ECS::FSparseSet* const Hiding[] = { Registry->FindDisablingStorage(), Registry->FindStorage(ECS::GetComponentTypeID<SInheritedHiddenTag>()) };

            // A sync that skipped frames may have missed removals that already rotated out.
            bRescan |= Set != nullptr && Set->HasDroppedRemovalsSince(Since);
            for (const ECS::FSparseSet* Pool : Hiding)
            {
                bRescan |= Pool != nullptr && Pool->HasDroppedRemovalsSince(Since);
            }

            if (bRescan)
            {
                bRescan = false;
                Rescan(Context, Set);
                return;
            }

            const auto RefreshOne = [&](ECS::FEntity Entity) { Refresh(Context, Entity); };
            if (Set != nullptr)
            {
                Set->ForEachRemovedSince(Since, RefreshOne);
            }
            for (const ECS::FSparseSet* Pool : Hiding)
            {
                if (Pool != nullptr)
                {
                    Pool->ForEachChangedSince(Since, [&](ECS::FEntity Entity, uint32) { Refresh(Context, Entity); });
                    Pool->ForEachRemovedSince(Since, RefreshOne);
                }
            }

            const uint64 WriteEpoch = Registry->GetWriteEpoch<FComponent>();
            if (WriteEpoch != Epoch)
            {
                Epoch = WriteEpoch;
                ScanEdits(Context, Set, Since);
            }

            // A large set reads the moved transforms off the pool's ticks, which costs nothing per record that stayed put.
            const ECS::FSparseSet* Transforms = Registry->FindStorage(ECS::GetComponentTypeID<SGlobalTransformComponent>());
            bool bMoves = Transforms != nullptr && Transforms->HasAnyChangeSince(Since);
            if (bMoves && Entities.Num() > kPerRecordMoveCheckMax)
            {
                bMoves = false;
                Transforms->ForEachChangedSince(Since, [&](ECS::FEntity Entity, uint32)
                {
                    if (IndexOf.Find(Entity.Value) != nullptr)
                    {
                        Refresh(Context, Entity);
                    }
                });
            }

            // Walked backward, since a refresh that drops a record swaps the last one into its place.
            if (bMoves || NumVolatile != 0u)
            {
                for (int32 Index = Entities.Num() - 1; Index >= 0; --Index)
                {
                    if (Volatile[Index] != 0u || (bMoves && Transforms->HasChangedSince(Entities[Index], Since)))
                    {
                        Refresh(Context, Entities[Index]);
                    }
                }
            }

            if (!Retry.IsEmpty())
            {
                RetryScratch.Reset();
                for (const auto& [Key, Entity] : Retry)
                {
                    RetryScratch.Add(Entity);
                }
                Retry.Reset();
                for (ECS::FEntity Entity : RetryScratch)
                {
                    Refresh(Context, Entity);
                }
            }
        }

        // Every record goes up again, for a GPU buffer that lost its contents or a render origin that moved.
        void MarkAllDirty()
        {
            for (uint32 Index = 0; Index < (uint32)Entities.Num(); ++Index)
            {
                MarkDirty(Index);
            }
            bResendAll = true;
        }

        // Appends the records that differ from what the GPU last received, each turned into its GPU form by Convert.
        template<typename TOut, typename TConvert>
        void TakeUploads(TSceneRecordUpload<TOut>& Out, TConvert&& Convert)
        {
            Out.Count = (uint32)Entities.Num();
            for (uint32 Index : Dirty)
            {
                DirtyFlags[Index] = 0u;
                if (Index >= Out.Count)
                {
                    continue;
                }
                if (!bResendAll && SentValid[Index] != 0u && Memory::Memcmp(&Sent[Index], &Records[Index], sizeof(FRecord)) == 0)
                {
                    continue;
                }
                Sent[Index]      = Records[Index];
                SentValid[Index] = 1u;
                Out.Indices.Add(Index);
                Out.Records.Add(Convert(Records[Index]));
            }
            Dirty.Reset();
            bResendAll = false;
        }

        // Asks for one entity again at the next sync, for a change no tick reports.
        void Touch(ECS::FEntity Entity) { Retry.TryAdd(Entity.Value, Entity); }

        NODISCARD uint32 Num() const { return (uint32)Entities.Num(); }
        NODISCARD bool Contains(uint32 EntityValue) const { return IndexOf.Find(EntityValue) != nullptr; }
        NODISCARD TSpan<const FRecord> GetRecords() const { return TSpan<const FRecord>(Records.GetData(), Records.Num()); }
        NODISCARD TSpan<const ECS::FEntity> GetEntities() const { return TSpan<const ECS::FEntity>(Entities.GetData(), Entities.Num()); }

        // Changes whenever a record is added, removed or moved to another index, which is when an order built over the indices goes stale.
        NODISCARD uint64 GetMembershipSerial() const { return MembershipSerial; }

        // Changes whenever any entity was asked again, so a consumer that derives everything at once knows when to.
        NODISCARD uint64 GetRevision() const { return Revision; }
        NODISCARD ECS::FRegistry* GetRegistry() const { return Registry; }

    private:

        template<typename TContext>
        void Rescan(TContext& Context, const ECS::FSparseSet* Set)
        {
            Records.Reset();
            Entities.Reset();
            Volatile.Reset();
            IndexOf.Reset();
            Retry.Reset();
            NumVolatile = 0;
            ++MembershipSerial;
            ++Revision;
            Epoch = Registry->GetWriteEpoch<FComponent>();

            const ECS::FEntity* Dense = Set != nullptr ? Set->GetDenseData() : nullptr;
            const int32         Count = Set != nullptr ? Set->GetDenseSize() : 0;
            for (int32 Index = 0; Index < Count; ++Index)
            {
                if (!Dense[Index].IsNull() && Set->FindLiveDense(Dense[Index]) == (uint32)Index)
                {
                    Refresh(Context, Dense[Index]);
                }
            }
        }

        template<typename TContext>
        void ScanEdits(TContext& Context, const ECS::FSparseSet* Set, uint32 Since)
        {
            if (Set == nullptr)
            {
                return;
            }

            const ECS::FEntity* Dense     = Set->GetDenseData();
            const uint32*       Ticks     = Set->GetChangeTickData();
            const int32         Count     = Set->GetDenseSize();
            const uint32        TickSince = Set->ClampSince(Since);
            for (int32 Index = 0; Index < Count; ++Index)
            {
                const bool bChanged = Ticks == nullptr || ECS::FSparseSet::IsNewerTick(Ticks[Index], TickSince);
                if (bChanged && !Dense[Index].IsNull() && Set->FindLiveDense(Dense[Index]) == (uint32)Index)
                {
                    Refresh(Context, Dense[Index]);
                }
            }
        }

        template<typename TContext>
        void Refresh(TContext& Context, ECS::FEntity Entity)
        {
            const uint32* Found = IndexOf.Find(Entity.Value);
            ++Revision;

            FRecord      Record = {};
            ESceneRecord State  = ESceneRecord::Drop;
            const bool bHidden = TSource::bHonorsHidden && Registry->template HasAll<SInheritedHiddenTag>(Entity);
            if (Registry->IsValid(Entity) && !Registry->IsDisabled(Entity) && !bHidden)
            {
                const FComponent*                Component = Registry->template GetStorage<FComponent>().TryGetUntracked(Entity);
                const SGlobalTransformComponent* Transform = Registry->template GetStorage<SGlobalTransformComponent>().TryGetUntracked(Entity);
                if (Component != nullptr && Transform != nullptr)
                {
                    State = TSource::Build(Context, *Registry, Entity, *Component, *Transform, Record);
                }
            }

            if (State == ESceneRecord::Drop || State == ESceneRecord::Retry)
            {
                if (Found != nullptr)
                {
                    Remove(*Found);
                }
                if (State == ESceneRecord::Retry)
                {
                    Retry.TryAdd(Entity.Value, Entity);
                }
                return;
            }

            const uint32 Index = Found != nullptr ? *Found : Add(Entity);
            const uint8  bNowVolatile = State == ESceneRecord::KeepVolatile ? 1u : 0u;
            NumVolatile += (uint32)bNowVolatile - (uint32)Volatile[Index];
            Volatile[Index] = bNowVolatile;
            Records[Index]  = Record;
            MarkDirty(Index);
        }

        uint32 Add(ECS::FEntity Entity)
        {
            const uint32 Index = (uint32)Entities.Num();
            Entities.Add(Entity);
            Records.Emplace();
            Volatile.Add(0u);
            if (Index >= (uint32)Sent.Num())
            {
                Sent.Emplace();
                SentValid.Add(0u);
                DirtyFlags.Add(0u);
            }
            IndexOf.TryAdd(Entity.Value, Index);
            ++MembershipSerial;
            return Index;
        }

        void Remove(uint32 Index)
        {
            const uint32 Last = (uint32)Entities.Num() - 1u;
            IndexOf.Remove(Entities[Index].Value);
            NumVolatile -= (uint32)Volatile[Index];
            if (Index != Last)
            {
                Entities[Index] = Entities[Last];
                Records[Index]  = Records[Last];
                Volatile[Index] = Volatile[Last];
                *IndexOf.Find(Entities[Index].Value) = Index;
                MarkDirty(Index);
            }
            Entities.Pop();
            Records.Pop();
            Volatile.Pop();
            ++MembershipSerial;
        }

        void MarkDirty(uint32 Index)
        {
            if (DirtyFlags[Index] == 0u)
            {
                DirtyFlags[Index] = 1u;
                Dirty.Add(Index);
            }
        }

        // Up to this many records, asking each for its transform's tick beats scanning the whole transform pool.
        static constexpr int32 kPerRecordMoveCheckMax = 256;

        ECS::FRegistry*                  Registry = nullptr;
        TVector<FRecord>                 Records;
        TVector<ECS::FEntity>            Entities;
        TVector<uint8>                   Volatile;
        // What each GPU index last received, so a record rebuilt to the same value is not sent again.
        TVector<FRecord>                 Sent;
        TVector<uint8>                   SentValid;
        TVector<uint8>                   DirtyFlags;
        TVector<uint32>                  Dirty;
        THashMap<uint32, uint32>         IndexOf;
        THashMap<uint32, ECS::FEntity>   Retry;
        TVector<ECS::FEntity>            RetryScratch;
        ECS::FChangeCursor               Cursor;
        uint64                           Epoch            = 0;
        uint64                           MembershipSerial = 0;
        uint64                           Revision         = 0;
        uint32                           NumVolatile      = 0;
        bool                             bRescan          = true;
        bool                             bResendAll       = false;
    };
}
