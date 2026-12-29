#include "RuntimePCH.h"
#include "ScenePrimitiveSet.h"
#include "ScenePrimitiveSetInternal.h"

#include "Assets/AssetTypes/Material/MaterialOverrideSlots.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Containers/Algorithm.h"
#include "Containers/HashPrimitives.h"
#include "Renderer/RenderManager.h"
#include "Renderer/RHIUpload.h"
#include "World/Entity/EntityUtils.h"
#include "World/World.h"

namespace Lumina
{
    namespace ScenePrimitiveSetInternal
    {
        template <typename TComponent>
        void ReadCommonMeshState(FScenePrimitive& Prim, FPrimitiveCullData& Cull, const TComponent& Component)
        {
            Prim.CustomData         = Component.CustomPrimitiveData.Data.Packed;
            Prim.BoundsScale        = Component.BoundsScale;
            Prim.bCastShadow        = Component.bCastShadow;
            Prim.bAffectDistanceField = Component.bAffectDistanceField;
            Prim.bAllowImpostor       = Component.bAllowImpostor;
            Prim.bShadowWPO         = Component.bShadowWorldPositionOffset;
            Prim.WPODisableDistance = Component.WorldPositionOffsetDisableDistance;
            Prim.RenderLayers       = Component.RenderLayers.Bits;
            Prim.CustomDepthStencil = PackCustomDepthStencil(Component.bRenderCustomDepth, Component.CustomDepthStencilValue);

            Cull.MaxDrawDistance = Component.MaxDrawDistance;
            Cull.bCastShadow     = Component.bCastShadow ? 1u : 0u;
        }
    }

    void FScenePrimitiveSet::SetCaptureFilterMasks(THashMap<ECS::FEntity, uint32>&& Masks)
    {
        if (Masks.IsEmpty() && CaptureFilterMasks.IsEmpty())
        {
            return;
        }

        for (const auto& Pair : CaptureFilterMasks)
        {
            if (Masks.FindRef(Pair.Key) != Pair.Value)
            {
                PendingMarks.Add({ Pair.Key, EPrimitiveSource::AnySource, EPrimitiveDirty::Data });
            }
        }
        for (const auto& Pair : Masks)
        {
            if (!CaptureFilterMasks.Contains(Pair.Key))
            {
                PendingMarks.Add({ Pair.Key, EPrimitiveSource::AnySource, EPrimitiveDirty::Data });
            }
        }
        CaptureFilterMasks = Move(Masks);
    }

    //~ Primitive sync

    void FScenePrimitiveSet::SyncPrimitives(ECS::FRegistry& Registry, const FSyncPools& Pools, TSpan<const FPrimitiveChange> Requests)
    {
        if (Requests.IsEmpty())
        {
            return;
        }
        SyncStats.SyncEntityCalls += (uint32)Requests.Num();

        ClassifyPrimitiveSyncs(Registry, Pools, Requests);

        for (const FPrimitiveChange& Move : PrimitiveMoveScratch)
        {
            ApplyEntityTransform(Pools, Move.Entity, (uint8)(1u << (uint32)Move.Source), nullptr);
        }

        const uint32 Count = (uint32)PrimitiveSyncWork.Num();
        if (Count == 0u)
        {
            return;
        }

        Jobs::ParallelForOrSerial(Count, ScenePrimitiveSetInternal::kParallelSyncThreshold, [this, &Pools](const Jobs::FRange& Range)
        {
            for (uint32 Work = Range.Start; Work < Range.End; ++Work)
            {
                ReadPrimitiveState(Pools, Work);
            }
        }, 64);

        for (uint32 Work = 0; Work < Count; ++Work)
        {
            BindPrimitiveState(Work);
        }

        RefreshSyncedPrimitives(Pools);
    }

    // Removals and adds settle the primitive table first, since a swap-remove moves the indices the later phases work on.
    void FScenePrimitiveSet::ClassifyPrimitiveSyncs(ECS::FRegistry& Registry, const FSyncPools& Pools, TSpan<const FPrimitiveChange> Requests)
    {
        PrimitiveSyncWork.Reset();
        PrimitiveMoveScratch.Reset();

        for (int32 r = 0; r < Requests.Num(); ++r)
        {
            const FPrimitiveChange& Request = Requests[r];
            const ECS::FEntity Entity = Request.Entity;
            const uint32       Source = (uint32)Request.Source;
            DEBUG_ASSERT(Source < kLinkedSources);

            InvalidateStreamCache(Entity);

            const uint32 Index = FindLinked(Entity, Request.Source);
            if (Request.Flags == EPrimitiveDirty::Transform)
            {
                if (Index != Constants::kIndexNoneU32)
                {
                    PrimitiveMoveScratch.Add(Request);
                }
                continue;
            }

            const bool bShouldExist = Registry.IsValid(Entity) && !Pools.IsHidden(Entity)
                                   && Pools.Sources[Source]->Contains(Entity) && Pools.Transform->Contains(Entity);
            if (!bShouldExist)
            {
                if (Index != Constants::kIndexNoneU32)
                {
                    RemovePrimitive(Index);
                }
                continue;
            }

            if (Index == Constants::kIndexNoneU32)
            {
                // Changes are collected before removals, so a destroyed entity's removal can arrive after its recycled index is reused.
                RemoveRecycledIndexPrimitives(Entity);
                AddPrimitive(Entity, Request.Source);
            }
            PrimitiveSyncWork.EmplaceGetRef().Request = (uint32)r;
        }

        for (FPrimitiveSyncWork& Work : PrimitiveSyncWork)
        {
            const FPrimitiveChange& Request = Requests[(int32)Work.Request];
            Work.Index = FindLinked(Request.Entity, Request.Source);
        }
    }

    // Touches only its own primitive and component, so the parallel half of a sync; anything shared waits for BindPrimitiveState.
    void FScenePrimitiveSet::ReadPrimitiveState(const FSyncPools& Pools, uint32 WorkIndex)
    {
        FPrimitiveSyncWork& Work = PrimitiveSyncWork[WorkIndex];
        FScenePrimitive&    Prim = Primitives[Work.Index];

        Work.OldSurfaces     = Prim.Surfaces;
        Work.OldHandle       = Prim.ResolveHandle;
        Work.OldGeneration   = Prim.ResolveGeneration;
        Work.bHadCustomDepth = Prim.CustomDepthStencil != 0u;
        Work.NewBoneCount    = Prim.BoneCount;
        Work.bContentChanged = false;
        Work.MaterialParameters = nullptr;

        Prim.Surfaces = nullptr;
        Work.bPresent = Prim.Source == EPrimitiveSource::DynamicMesh ? ReadDynamicMeshState(Pools, Work) : ReadMeshState(Pools, Work);
        if (!Work.bPresent)
        {
            return;
        }

        Prim.CaptureFilterMask = CaptureFilterMasks.FindRef(Prim.Entity);
        SyncParameterOverrides(Prim, Work.MaterialParameters);

        if (const SGlobalTransformComponent* Transform = Pools.Transform->TryRead(Prim.Entity))
        {
            RebuildWorldBounds(Work.Index, Transform->GetMatrix());
        }
    }

    bool FScenePrimitiveSet::ReadMeshState(const FSyncPools& Pools, FPrimitiveSyncWork& Work)
    {
        FScenePrimitive&    Prim = Primitives[Work.Index];
        FPrimitiveCullData& Cull = CullData[Work.Index];

        const SMeshComponent* Base = nullptr;
        const void*           LiveMesh = nullptr;

        // Any thread, since the read runs on workers; the resolve pass picks the entity up next frame.
        const auto RequestResolve = [&Pools, &Prim]
        {
            if (Pools.ResolveQueue != nullptr)
            {
                Pools.ResolveQueue->Enqueue(Prim.Entity, Prim.Source == EPrimitiveSource::StaticMesh ? EMeshResolveSource::StaticMesh : EMeshResolveSource::SkeletalMesh);
            }
        };

        if (Prim.Source == EPrimitiveSource::StaticMesh)
        {
            const SStaticMeshComponent* Component = Pools.StaticMesh->TryRead(Prim.Entity);
            if (Component == nullptr)
            {
                return false;
            }
            ScenePrimitiveSetInternal::ReadCommonMeshState(Prim, Cull, *Component);
            Work.MaterialParameters = &Component->MaterialParameters;
            Base     = Component;
            LiveMesh = (const void*)Component->StaticMesh.Get();
        }
        else
        {
            const SSkeletalMeshComponent* Component = Pools.SkeletalMesh->TryRead(Prim.Entity);
            if (Component == nullptr)
            {
                return false;
            }
            ScenePrimitiveSetInternal::ReadCommonMeshState(Prim, Cull, *Component);
            Work.MaterialParameters = &Component->MaterialParameters;
            Base     = Component;
            LiveMesh = (const void*)Component->SkeletalMesh.Get();

            // Read here rather than at bind, since the slice is keyed to the SKELETON.
            const CSkeletalMesh*     SkelMesh = Component->SkeletalMesh.Get();
            const FSkeletonResource* SkelRes  = (SkelMesh != nullptr && SkelMesh->Skeleton.IsValid())
                                              ? SkelMesh->Skeleton->GetSkeletonResource()
                                              : nullptr;
            Work.NewBoneCount      = SkelRes != nullptr ? (uint32)SkelRes->GetNumBones() : 0u;
            const FMeshResource* MeshRes = SkelMesh != nullptr ? SkelMesh->TryGetMeshResource() : nullptr;
            Prim.RequiredBoneCount = MeshRes != nullptr ? MeshRes->RequiredBoneCount : 0u;
            Prim.MorphRecordCount  = MeshRes != nullptr ? GetMorphWeightRecords(MeshRes->Morphs.GetNumShapes()) : 0u;
            Prim.ClothRecordCount  = MeshRes != nullptr && MeshRes->MeshBuffers.NumClothParticles != 0u ? 1u : 0u;

            if (Work.NewBoneCount != 0u && Prim.RequiredBoneCount > Work.NewBoneCount)
            {
                LOG_ERROR("Skinning: mesh '{}' references {} bones but its skeleton provides {}. Vertices "
                          "weighted to joints >= {} read past the bone slice and will be wildly displaced. "
                          "Mesh and skeleton are out of sync, reimport both.",
                          SkelMesh->GetName(), Prim.RequiredBoneCount, Work.NewBoneCount, Work.NewBoneCount);
            }
        }

        Prim.LocalCenter       = Base->CachedLocalCenter;
        Prim.LocalRadius       = Base->CachedLocalRadius;
        Prim.MeshletHeaderSlot = Base->CachedMeshletHeaderSlot;
        Prim.BaseFlags         = Base->CachedBaseFlags;
        Prim.ResolveHandle     = Base->ResolveHandle;

        if (Prim.ResolveHandle == INVALID_MESH_RESOLVE_HANDLE || (Base->CachedMeshKey != LiveMesh && !Base->bShowingPreviousMesh))
        {
            if (LiveMesh != nullptr)
            {
                RequestResolve();
            }
            return true;
        }

        FMeshResolveCache& Cache = *Pools.ResolveCache;
        if (!Cache.IsValidHandle(Prim.ResolveHandle))
        {
            RequestResolve();
            return true;
        }

        const FResolvedMesh& Entry = Cache.GetEntry(Prim.ResolveHandle);
        if (Entry.bResolved)
        {
            Prim.Surfaces          = &Entry.Surfaces;
            Prim.ResolveGeneration = Entry.Generation;
        }
        return true;
    }

    bool FScenePrimitiveSet::ReadDynamicMeshState(const FSyncPools& Pools, FPrimitiveSyncWork& Work)
    {
        FScenePrimitive&    Prim = Primitives[Work.Index];
        FPrimitiveCullData& Cull = CullData[Work.Index];

        // Untracked, since the synced version is bookkeeping, not an edit.
        SDynamicMeshComponent* Component = Pools.DynamicMesh->TryGetUntracked(Prim.Entity);
        if (Component == nullptr)
        {
            return false;
        }
        ScenePrimitiveSetInternal::ReadCommonMeshState(Prim, Cull, *Component);
        Work.MaterialParameters = &Component->MaterialParameters;

        // A worker can publish after this frame's upload flush, so new data waits for its batch rather than draw an unwritten header.
        const uint32 Version = Component->LoadRenderDataVersion();
        TSharedPtr<FDynamicMeshRenderData> Latest = Component->LoadRenderData();
        auto IsUploaded = [](const TSharedPtr<FDynamicMeshRenderData>& Data) { return RHI::Upload::IsBatchComplete(Data->Resource->MeshBuffers.UploadBatch); };
        Work.bAwaitingUpload = Latest && Latest != Prim.DynamicRenderData && !IsUploaded(Latest);
        if (!Work.bAwaitingUpload)
        {
            Component->SyncedRenderDataVersion = Version;
            Memory::Swap(Prim.DynamicRenderData, Latest);
            Work.OldDynamicData = Move(Latest);
            Work.OldPendingData = Move(Prim.PendingDynamicRenderData);
        }
        else if (!Prim.PendingDynamicRenderData)
        {
            Prim.PendingDynamicRenderData = Move(Latest);
        }
        else if (IsUploaded(Prim.PendingDynamicRenderData))
        {
            // A mesh republished every frame never has its newest upload done here, so it advances through the one waiting longest.
            Work.OldDynamicData = Move(Prim.DynamicRenderData);
            Prim.DynamicRenderData = Move(Prim.PendingDynamicRenderData);
            Prim.PendingDynamicRenderData = Move(Latest);
        }
        else
        {
            Work.OldDynamicData = Move(Latest);
        }

        const FDynamicMeshRenderData* Data = Prim.DynamicRenderData.get();
        if (Data == nullptr || Data->MeshletHeaderSlot == 0 || Data->Surfaces.IsEmpty())
        {
            Work.NewDynamicData = Move(Prim.DynamicRenderData);
            return true;
        }

        Prim.LocalCenter       = Data->LocalCenter;
        Prim.LocalRadius       = Data->LocalRadius;
        Prim.MeshletHeaderSlot = Data->MeshletHeaderSlot;
        Prim.ResolveHandle     = INVALID_MESH_RESOLVE_HANDLE;

        EInstanceFlags BaseFlags = EInstanceFlags::None;
        if (Component->bReceiveShadow)          { BaseFlags |= EInstanceFlags::ReceiveShadow; }
        if (!Component->bReceiveDecals)         { BaseFlags |= EInstanceFlags::NoDecals; }
        if (Component->bIgnoreOcclusionCulling) { BaseFlags |= EInstanceFlags::IgnoreOcclusionCulling; }
        Prim.BaseFlags = BaseFlags;

        Prim.Surfaces          = &Data->Surfaces;
        Prim.ResolveGeneration = 0;

        // The identity test is blind here; see BindingsMatchSurfaces.
        Work.bContentChanged = !BindingsMatchSurfaces(Work.Index, Data->Surfaces);
        return true;
    }

    void FScenePrimitiveSet::SyncParameterOverrides(FScenePrimitive& Prim, const SMaterialParameters* Overrides)
    {
        const uint64 Hash = Overrides != nullptr ? Overrides->Hash() : 0u;
        uint64 Key = 0u;
        if (Hash != 0u && Prim.Surfaces != nullptr)
        {
            // The surfaces themselves are keyed rather than their address, which a republished dynamic mesh can reuse.
            Key = Containers::CombineHash(Hash, Prim.ResolveGeneration);
            for (const FResolvedSurface& Surface : *Prim.Surfaces)
            {
                Key = Containers::CombineHash(Key, (uint64)(uintptr_t)Surface.SourceMaterial ^ ((uint64)Surface.MaterialIdx << 40) ^ (uint64)(uint32)Surface.MaterialSlot);
            }
            Key |= 1u;
        }

        if (Key == Prim.OverrideKey)
        {
            return;
        }
        Prim.OverrideKey = Key;

        // Released only once the new ones are taken, so a slot this primitive alone held can be rewritten rather than freed.
        TVector<FMaterialOverrideSlots::FHandle> Previous = Move(Prim.OverrideSlots);
        Prim.OverrideSlots.Reset();

        FMaterialOverrideSlots* Registry = Render().GetMaterialOverrideSlots();
        if (Key == 0u || Registry == nullptr)
        {
            return;
        }

        const TVector<FResolvedSurface>& Surfaces = *Prim.Surfaces;
        Prim.OverrideSlots.SetNum(Surfaces.Num());

        TInlineVector<SMaterialParameterOverride, 8> ForSurface;
        for (int32 s = 0; s < Surfaces.Num(); ++s)
        {
            const FResolvedSurface& Surface = Surfaces[s];
            CMaterialInterface* Source = Surface.SourceMaterial;

            // A surface drawing a fallback keeps it, and its own material resolving changes the key and lands here again.
            if (!IsValid(Source) || Source->GetGUID() != Surface.SourceMaterialGuid || Source->GetMaterialIndex() != (int32)Surface.MaterialIdx)
            {
                continue;
            }

            ForSurface.Reset();
            Overrides->CollectForSlot(Surface.MaterialSlot, ForSurface);
            if (ForSurface.IsEmpty())
            {
                continue;
            }
            if (s < Previous.Num())
            {
                Prim.OverrideSlots[s] = Move(Previous[s]);
            }
            Registry->Assign(Prim.OverrideSlots[s], Source, ForSurface);
        }
    }

    void FScenePrimitiveSet::BindPrimitiveState(uint32 WorkIndex)
    {
        FPrimitiveSyncWork& Work = PrimitiveSyncWork[WorkIndex];
        Work.OldDynamicData.reset();
        Work.NewDynamicData.reset();
        Work.OldPendingData.reset();
        if (Work.bAwaitingUpload)
        {
            DynamicMeshesAwaitingUpload.Add(Primitives[Work.Index].Entity);
        }
        if (!Work.bPresent)
        {
            return;
        }

        const uint32     Index = Work.Index;
        FScenePrimitive& Prim  = Primitives[Index];

        SetBoneCount(Index, Work.NewBoneCount);
        if ((Prim.CustomDepthStencil != 0u) != Work.bHadCustomDepth)
        {
            CustomDepthCount += Work.bHadCustomDepth ? ~0u : 1u;
        }

        const bool bSurfacesChanged = Prim.Surfaces != Work.OldSurfaces
                                   || Prim.ResolveHandle != Work.OldHandle
                                   || Prim.ResolveGeneration != Work.OldGeneration
                                   || Work.bContentChanged;
        if (bSurfacesChanged)
        {
            BindSurfaces(Index);
        }

        ScenePrimitiveSetInternal::WarnOnGeometryKindMismatch(Prim.MeshletHeaderSlot, Prim.BaseFlags, Prim.Entity.Value, Prim.Source);

        // One of the two places a primitive's resolve identity settles; mirror it for the sweep.
        ResolveKeys[Index] = PackResolveKey(Prim.ResolveHandle, Prim.ResolveGeneration);
        if (Prim.ResolveHandle != Work.OldHandle)
        {
            UnlinkHandle(Index, Work.OldHandle);
            LinkHandle(Index, Prim.ResolveHandle);
        }

        TrackForeground(Index);
    }

    void FScenePrimitiveSet::RefreshSyncedPrimitives(const FSyncPools& Pools)
    {
        const uint32 Count = (uint32)PrimitiveSyncWork.Num();
        const auto RefreshOne = [this, &Pools](const FPrimitiveSyncWork& Work, FDirtySlotBucket* Sink)
        {
            if (!Work.bPresent)
            {
                return;
            }
            if (const SGlobalTransformComponent* Transform = Pools.Transform->TryRead(Primitives[Work.Index].Entity))
            {
                RefreshInstances(Work.Index, Transform->GetMatrix(), Sink);
            }
        };

        if (Count < ScenePrimitiveSetInternal::kParallelSyncThreshold)
        {
            for (const FPrimitiveSyncWork& Work : PrimitiveSyncWork)
            {
                RefreshOne(Work, nullptr);
            }
            return;
        }

        ResetParallelBuckets();
        Jobs::ParallelFor(Count, [this, &RefreshOne](const Jobs::FRange& Range)
        {
            FDirtySlotBucket& Bucket = BucketFor(Range.Thread);
            for (uint32 Work = Range.Start; Work < Range.End; ++Work)
            {
                RefreshOne(PrimitiveSyncWork[Work], &Bucket);
            }
        }, 64);
        SyncStats.RefreshInstanceCalls += Count;
        MergeParallelDirtySlots();
    }

    //~ Sync

    void FScenePrimitiveSet::ClearScene()
    {
        Batches.Reset();
        // Always paired with Batches.Reset(), which renumbers every batch index the memo cached.
        BindingMemoByHandle.Reset();

        Primitives.Reset();
        Bounds.Reset();
        CullData.Reset();
        ResolveKeys.Reset();
        HandleListHead.Reset();
        NextByHandle.Reset();
        PrevByHandle.Reset();
        LastSweptTableGeneration = 0;
        BonelessSkinnedCount = 0;
        CustomDepthCount = 0;
        SkeletalIndices.Reset();
        DynamicMeshesAwaitingUpload.Reset();
        // Every slice died with the primitives, so the arena restarts rather than leaking live bases.
        BoneSlices.Reset();
        BoneSliceSweepCursor = 0;

        Bindings.Reset();
        DeadBindings = 0;
        BindingFreeRanges.Reset();
        FreeRangeBindings = 0;

        RetainedCullEntries.Reset();
        RetainedTransforms.Reset();
        RetainedStatic.Reset();
        RetainedProxies.Reset();
        InstanceFreeSlots.Reset();
        FreeSlotRuns.Reset();
        DirtyInstanceSlots.Reset();
        DeactivatedSlots.Reset();
        DirtyStaticSlots.Reset();
        ZeroedSlotRanges.Reset();
        bFullInstanceUpload = true;
        bFullStaticUpload   = true;
        SkinnedIndexFreeList.Reset();
        SkinnedIndexExtent = 0;
        SurfaceDescs.Reset();
        SurfaceDescByHash.Reset();
        bSurfaceDescsDirty = true;
        MaxSurfaceDescMeshlets = 0;
        SlotMeshletVisibility.Reset();
        MeshletVisibilityFreeLists.Reset();
        MeshletVisibilityExtent = 1u;
        LargestLODMeshletTotal  = 0u;

        // The blocks lived in the retained arrays just dropped, so a species re-acquires one rather than scattering over other slots.
        GrassSpecies.Reset();
        FreeSlotBlocks.Reset();
        GrassSlotCount = 0;

        ResetEntityRecords();
        ForegroundKeys.Reset();
        PendingForegroundRefresh = EForegroundRefresh::None;

        FoliageByEntity.Clear();
        FoliageInstanceCount = 0;
        PendingFoliageReleases.Reset();
        ImpostorPointSet.Reset();

        ResetStreamState();
        bResolveTableChanged = false;
    }

    void FScenePrimitiveSet::Reset()
    {
        ClearScene();
        PendingMarks.Reset();
        bRescanRequested = true;
    }

    void FScenePrimitiveSet::CollectChanges(ECS::FRegistry& Registry, uint32 Since)
    {
        LUMINA_PROFILE_SCOPE();

        const auto Collect = [&]<typename TComponent>(EPrimitiveSource Source)
        {
            const ECS::FSparseSet* Pool = Registry.FindStorage(ECS::GetComponentTypeID<TComponent>());
            if (Pool == nullptr || !Pool->IsTrackingChanges())
            {
                return;
            }
            Pool->CollectChangedSince(Since, ChangedScratch);
            for (ECS::FEntity Entity : ChangedScratch)
            {
                DrainScratch.Add({ Entity, Source, EPrimitiveDirty::Data | EPrimitiveDirty::Membership });
            }
            Pool->ForEachRemovedSince(Since, [&](ECS::FEntity Entity) { DrainScratch.Add({ Entity, Source, EPrimitiveDirty::Membership }); });
        };
        Collect.template operator()<SStaticMeshComponent>(EPrimitiveSource::StaticMesh);
        Collect.template operator()<SDynamicMeshComponent>(EPrimitiveSource::DynamicMesh);
        Collect.template operator()<SSkeletalMeshComponent>(EPrimitiveSource::SkeletalMesh);
        Collect.template operator()<SFoliageComponent>(EPrimitiveSource::Foliage);

        // Bevy's Added and RemovedComponents of the disabling and hidden tags, since the sync drops whatever an entity should no longer draw.
        const auto MarkVisibility = [&](ECS::FEntity Entity) { DrainScratch.Add({ Entity, EPrimitiveSource::AnySource, EPrimitiveDirty::Visibility | EPrimitiveDirty::Membership }); };
        const ECS::FSparseSet* const HidingPools[] = { Registry.FindDisablingStorage(), Registry.FindStorage(ECS::GetComponentTypeID<SInheritedHiddenTag>()) };
        for (const ECS::FSparseSet* Hiding : HidingPools)
        {
            if (Hiding != nullptr && Hiding->IsTrackingChanges())
            {
                Hiding->ForEachChangedSince(Since, [&](ECS::FEntity Entity, uint32) { MarkVisibility(Entity); });
                Hiding->ForEachRemovedSince(Since, MarkVisibility);
            }
        }

        DrainScratch.Append(PendingMarks);
        PendingMarks.Reset();
    }

    bool FScenePrimitiveSet::HasPendingChanges(const ECS::FRegistry& Registry, uint32 Since) const
    {
        if (!PendingMarks.IsEmpty())
        {
            return true;
        }
        const auto Pending = [&](const ECS::FSparseSet* Pool)
        {
            return Pool != nullptr && (Pool->HasAnyChangeSince(Since) || Pool->HasRemovalsSince(Since));
        };
        return Pending(Registry.FindStorage(ECS::GetComponentTypeID<SStaticMeshComponent>()))
            || Pending(Registry.FindStorage(ECS::GetComponentTypeID<SDynamicMeshComponent>()))
            || Pending(Registry.FindStorage(ECS::GetComponentTypeID<SSkeletalMeshComponent>()))
            || Pending(Registry.FindStorage(ECS::GetComponentTypeID<SFoliageComponent>()))
            || Pending(Registry.FindDisablingStorage())
            || Pending(Registry.FindStorage(ECS::GetComponentTypeID<SInheritedHiddenTag>()));
    }

    bool FScenePrimitiveSet::MissedRemovals(const ECS::FRegistry& Registry, uint32 Since) const
    {
        const auto Missed = [&](const ECS::FSparseSet* Pool) { return Pool != nullptr && Pool->HasDroppedRemovalsSince(Since); };
        return Missed(Registry.FindStorage(ECS::GetComponentTypeID<SStaticMeshComponent>()))
            || Missed(Registry.FindStorage(ECS::GetComponentTypeID<SDynamicMeshComponent>()))
            || Missed(Registry.FindStorage(ECS::GetComponentTypeID<SSkeletalMeshComponent>()))
            || Missed(Registry.FindStorage(ECS::GetComponentTypeID<SFoliageComponent>()))
            || Missed(Registry.FindDisablingStorage())
            || Missed(Registry.FindStorage(ECS::GetComponentTypeID<SInheritedHiddenTag>()));
    }

    void FScenePrimitiveSet::FullRescan(ECS::FRegistry& Registry)
    {
        LUMINA_PROFILE_SCOPE();

        ClearScene();

        const FSyncPools Pools(Registry);

        // Level load rebuilds from nothing, so unlike the incremental path the counts here are exact.
        const int32 MeshCount = IntCastChecked<int32>(Pools.StaticMesh->GetDenseSize() + Pools.SkeletalMesh->GetDenseSize() + Pools.DynamicMesh->GetDenseSize());
        Primitives.Reserve(MeshCount);
        Bounds.Reserve(MeshCount);
        CullData.Reserve(MeshCount);
        ResolveKeys.Reserve(MeshCount);
        NextByHandle.Reserve(MeshCount);
        PrevByHandle.Reserve(MeshCount);
        Bindings.Reserve(MeshCount);
        RetainedCullEntries.Reserve(MeshCount);
        RetainedTransforms.Reserve(MeshCount);
        RetainedStatic.Reserve(MeshCount);
        RetainedProxies.Reserve(MeshCount);

        PrimitiveSyncScratch.Reset();
        PrimitiveSyncScratch.Reserve(MeshCount);
        for (ECS::FEntity Entity : Registry.View<SStaticMeshComponent>())
        {
            PrimitiveSyncScratch.Add({ Entity, EPrimitiveSource::StaticMesh, EPrimitiveDirty::All });
        }
        for (ECS::FEntity Entity : Registry.View<SDynamicMeshComponent>())
        {
            PrimitiveSyncScratch.Add({ Entity, EPrimitiveSource::DynamicMesh, EPrimitiveDirty::All });
        }
        for (ECS::FEntity Entity : Registry.View<SSkeletalMeshComponent>())
        {
            PrimitiveSyncScratch.Add({ Entity, EPrimitiveSource::SkeletalMesh, EPrimitiveDirty::All });
        }
        SyncPrimitives(Registry, Pools, TSpan<const FPrimitiveChange>(PrimitiveSyncScratch.GetData(), PrimitiveSyncScratch.Num()));

        for (ECS::FEntity Entity : Registry.View<SFoliageComponent>())
        {
            SyncFoliage(Registry, Pools, Entity);
        }
        FlushFoliageReleases();
    }

    void FScenePrimitiveSet::PollUnhookedSources(ECS::FRegistry& Registry)
    {
        PollSkeletalBoneRanges(Registry);
        PollDynamicMeshUploads();
    }

    void FScenePrimitiveSet::PollDynamicMeshUploads()
    {
        for (ECS::FEntity Entity : DynamicMeshesAwaitingUpload)
        {
            PendingMarks.Add({ Entity, EPrimitiveSource::DynamicMesh, EPrimitiveDirty::Data });
        }
        DynamicMeshesAwaitingUpload.Reset();
    }

    // A skeleton finishing its load marks nothing dirty, so a primitive that synced mid-load stays boneless.
    void FScenePrimitiveSet::PollSkeletalBoneRanges(ECS::FRegistry& Registry)
    {
        if (BonelessSkinnedCount == 0u)
        {
            return;
        }

        const ECS::TComponentStorage<SSkeletalMeshComponent> Storage = Registry.GetStorage<SSkeletalMeshComponent>();

        for (uint32 Index : SkeletalIndices)
        {
            const FScenePrimitive& Prim = Primitives[Index];

            // A live slice can only need resizing when the mesh changes, which marks the primitive itself.
            if (Prim.BoneCount != 0u)
            {
                continue;
            }

            const SSkeletalMeshComponent* Component = Storage->TryRead(Prim.Entity);
            if (Component == nullptr)
            {
                continue;
            }

            const CSkeletalMesh* SkelMesh = Component->SkeletalMesh.Get();
            const FSkeletonResource* SkelRes = (SkelMesh != nullptr && SkelMesh->Skeleton.IsValid())
                                             ? SkelMesh->Skeleton->GetSkeletonResource()
                                             : nullptr;

            if (SkelRes != nullptr && SkelRes->GetNumBones() > 0)
            {
                PendingMarks.Add({ Prim.Entity, EPrimitiveSource::SkeletalMesh, EPrimitiveDirty::Data });
            }
        }
    }

    FScenePrimitiveSet::FCoalescedEntity& FScenePrimitiveSet::CoalescedRecordFor(ECS::FEntity Entity)
    {
        FEntityRecord& Mapped = EntityRecords.FindOrAdd(Entity);
        if (Mapped.CoalesceStamp == CoalesceStamp
            && Mapped.CoalesceIndex < (uint32)CoalescedScratch.Num()
            && CoalescedScratch[Mapped.CoalesceIndex].Entity == Entity.Value)
        {
            return CoalescedScratch[Mapped.CoalesceIndex];
        }

        Mapped.CoalesceStamp = CoalesceStamp;
        Mapped.CoalesceIndex = (uint32)CoalescedScratch.Num();
        FCoalescedEntity& Record = CoalescedScratch.EmplaceGetRef();
        Record.Entity = Entity.Value;
        return Record;
    }

    bool FScenePrimitiveSet::HasCoalescedRecord(ECS::FEntity Entity) const
    {
        const FEntityRecord* Mapped = EntityRecords.Find(Entity);
        return Mapped != nullptr
            && Mapped->CoalesceStamp == CoalesceStamp
            && Mapped->CoalesceIndex < (uint32)CoalescedScratch.Num()
            && CoalescedScratch[Mapped->CoalesceIndex].Entity == Entity.Value;
    }

    // A frame's entries are folded per entity before any of them are applied, so an entity touched many times syncs once.
    void FScenePrimitiveSet::CoalesceDrain(TSpan<const ECS::FEntity> Moved)
    {
        LUMINA_PROFILE_SECTION("Sync/Coalesce");

        // Stamping beats clearing, since the records span the entity index space.
        if (++CoalesceStamp == 0u)
        {
            EntityRecords.ForEach([](FEntityRecord& Record) { Record.CoalesceStamp = 0u; });
            CoalesceStamp = 1u;
        }
        CoalescedScratch.Reset();
        CoalescedScratch.Reserve(DrainScratch.Num() + Moved.Num());

        // A move dirties every linked source but never foliage, which bakes its own world transform.
        const auto FoldAllSources = [](FCoalescedEntity& Record, EPrimitiveDirty Flags)
        {
            Record.Flags[(uint32)EPrimitiveSource::StaticMesh]   |= Flags;
            Record.Flags[(uint32)EPrimitiveSource::DynamicMesh]  |= Flags;
            Record.Flags[(uint32)EPrimitiveSource::SkeletalMesh] |= Flags;
            if (Flags != EPrimitiveDirty::Transform)
            {
                Record.Flags[(uint32)EPrimitiveSource::Foliage] |= Flags;
            }
        };

        for (const FPrimitiveChange& Entry : DrainScratch)
        {
            FCoalescedEntity& Record = CoalescedRecordFor(Entry.Entity);
            if (Entry.Source == EPrimitiveSource::AnySource)
            {
                FoldAllSources(Record, Entry.Flags);
            }
            else
            {
                DEBUG_ASSERT((uint32)Entry.Source < (uint32)EPrimitiveSource::Num);
                if ((uint32)Entry.Source < (uint32)EPrimitiveSource::Num)
                {
                    Record.Flags[(uint32)Entry.Source] |= Entry.Flags;
                }
            }
        }

        // Only a mover that also has a tracker record folds into it; every other mover is applied directly later.
        if (!CoalescedScratch.IsEmpty() && !Moved.IsEmpty())
        {
            const uint32 NumThreads = Math::Max(Jobs::IsRuntimeRunning() ? Jobs::GetNumThreadSlots() : 1u, 1u);
            if ((uint32)ParallelOverlaps.Num() < NumThreads)
            {
                ParallelOverlaps.SetNum(NumThreads);
            }
            for (TVector<ECS::FEntity>& Bucket : ParallelOverlaps)
            {
                Bucket.Reset();
            }

            Jobs::ParallelFor((uint32)Moved.Num(), [this, Moved](const Jobs::FRange& Range)
            {
                TVector<ECS::FEntity>& Bucket = ParallelOverlaps[Range.Thread];
                for (uint32 i = Range.Start; i < Range.End; ++i)
                {
                    if (Moved[i] != ECS::NullEntity && HasCoalescedRecord(Moved[i]))
                    {
                        Bucket.Add(Moved[i]);
                    }
                }
            }, 2048);

            for (const TVector<ECS::FEntity>& Bucket : ParallelOverlaps)
            {
                for (ECS::FEntity Entity : Bucket)
                {
                    FoldAllSources(CoalescedRecordFor(Entity), EPrimitiveDirty::Transform);
                }
            }
        }

        SyncStats.CoalescedEntities = (uint32)CoalescedScratch.Num();
    }

    void FScenePrimitiveSet::ReserveForDrain()
    {
        using namespace ScenePrimitiveSetInternal;

        uint32 NewPrimitives = 0;
        for (const FCoalescedEntity& Record : CoalescedScratch)
        {
            const ECS::FEntity Entity = (ECS::FEntity)Record.Entity;
            for (uint32 s = 0; s < kLinkedSources; ++s)
            {
                const EPrimitiveDirty Flags = Record.Flags[s];
                if (Flags != EPrimitiveDirty::None && Flags != EPrimitiveDirty::Transform
                    && FindLinked(Entity, (EPrimitiveSource)s) == Constants::kIndexNoneU32)
                {
                    ++NewPrimitives;
                }
            }
        }

        if (NewPrimitives == 0)
        {
            return;
        }

        const SIZE_T PrimitiveTarget = Primitives.Num() + NewPrimitives;
        ReserveGeometric(Primitives, PrimitiveTarget);
        ReserveGeometric(Bounds, PrimitiveTarget);
        ReserveGeometric(CullData, PrimitiveTarget);
        ReserveGeometric(ResolveKeys, PrimitiveTarget);

        ReserveGeometric(Bindings, Bindings.Num() + NewPrimitives);

        const SIZE_T FreeSlots      = InstanceFreeSlots.Num();
        const SIZE_T NeededSlots    = NewPrimitives > FreeSlots ? NewPrimitives - FreeSlots : 0;
        const SIZE_T InstanceTarget = RetainedCullEntries.Num() + NeededSlots;
        ReserveGeometric(RetainedCullEntries, InstanceTarget);
        ReserveGeometric(RetainedTransforms, InstanceTarget);
        ReserveGeometric(RetainedStatic, InstanceTarget);
    }

    void FScenePrimitiveSet::PartitionDrain()
    {
        TransformRecords.Reset();
        StructuralRecords.Reset();
        ScenePrimitiveSetInternal::ReserveGeometric(TransformRecords, CoalescedScratch.Num());

        for (uint32 i = 0, N = (uint32)CoalescedScratch.Num(); i < N; ++i)
        {
            const FCoalescedEntity& Record = CoalescedScratch[i];

            EPrimitiveDirty All = EPrimitiveDirty::None;
            for (const EPrimitiveDirty Flags : Record.Flags)
            {
                All |= Flags;
            }

            if (All == EPrimitiveDirty::Transform)
            {
                TransformRecords.Add(i);
            }
            else if (All != EPrimitiveDirty::None)
            {
                StructuralRecords.Add(i);
            }
        }

        SyncStats.TransformRecords  = (uint32)TransformRecords.Num();
        SyncStats.StructuralRecords = (uint32)StructuralRecords.Num();
    }

    void FScenePrimitiveSet::ApplyStructuralRecords(ECS::FRegistry& Registry, const FSyncPools& Pools)
    {
        LUMINA_PROFILE_SECTION("Sync/Apply/Structural");
        LUMINA_PROFILE_VALUE("Sync/StructuralRecords", StructuralRecords.Num());

        PrimitiveSyncScratch.Reset();
        for (uint32 RecordIndex : StructuralRecords)
        {
            const FCoalescedEntity& Record = CoalescedScratch[RecordIndex];
            for (uint32 s = 0; s < kLinkedSources; ++s)
            {
                if (Record.Flags[s] != EPrimitiveDirty::None)
                {
                    PrimitiveSyncScratch.Add({ (ECS::FEntity)Record.Entity, (EPrimitiveSource)s, Record.Flags[s] });
                }
            }
        }
        SyncPrimitives(Registry, Pools, TSpan<const FPrimitiveChange>(PrimitiveSyncScratch.GetData(), PrimitiveSyncScratch.Num()));

        for (uint32 RecordIndex : StructuralRecords)
        {
            const FCoalescedEntity& Record = CoalescedScratch[RecordIndex];
            const ECS::FEntity      Entity = (ECS::FEntity)Record.Entity;

            const EPrimitiveDirty FoliageFlags = Record.Flags[(uint32)EPrimitiveSource::Foliage];
            if (FoliageFlags != EPrimitiveDirty::None && (Pools.Foliage->Contains(Entity) || FoliageByEntity.Contains(Entity)))
            {
                SyncFoliage(Registry, Pools, Entity);
            }
        }

        FlushFoliageReleases();

        if (ShouldCompactBindings())
        {
            CompactBindings();
        }
    }

    void FScenePrimitiveSet::ApplyTransformRecord(const FSyncPools& Pools, uint32 RecordIndex, TVector<uint32>* OutDirty)
    {
        const FCoalescedEntity& Record = CoalescedScratch[RecordIndex];

        uint8 SourceBits = 0;
        for (uint32 s = 0; s < kLinkedSources; ++s)
        {
            SourceBits |= Record.Flags[s] != EPrimitiveDirty::None ? (uint8)(1u << s) : (uint8)0u;
        }
        ApplyEntityTransform(Pools, (ECS::FEntity)Record.Entity, SourceBits, OutDirty);
    }

    void FScenePrimitiveSet::ApplyEntityTransform(const FSyncPools& Pools, ECS::FEntity Entity, uint8 SourceBits, TVector<uint32>* OutDirty)
    {
        const FEntityRecord* Record = EntityRecords.Find(Entity);
        if (Record == nullptr || Record->Entity != Entity.Value)
        {
            return;
        }

        const SGlobalTransformComponent* Transform = Pools.Transform->TryRead(Entity);
        if (Transform == nullptr)
        {
            return;
        }
        const FMatrix4 Matrix = Transform->GetMatrix();

        for (uint32 s = 0; s < kLinkedSources; ++s)
        {
            const uint32 Index = Record->Links[s];
            if ((SourceBits & (1u << s)) == 0 || Index == Constants::kIndexNoneU32)
            {
                continue;
            }

            const FVector4 Sphere = RebuildWorldBounds(Index, Matrix);
            RefreshInstanceTransform(Index, Matrix, Sphere, OutDirty);
        }
    }

    void FScenePrimitiveSet::ApplyTransformRecords(const FSyncPools& Pools)
    {
        const uint32 Count = (uint32)TransformRecords.Num();
        if (Count == 0)
        {
            return;
        }

        LUMINA_PROFILE_SECTION("Sync/Apply/Transforms");

        SyncStats.SyncEntityCalls += Count;

        const uint32 NumSlots = Jobs::IsRuntimeRunning() ? Jobs::GetNumThreadSlots() : 0u;
        if (Count < ScenePrimitiveSetInternal::kParallelMoveThreshold || NumSlots <= 1)
        {
            for (uint32 RecordIndex : TransformRecords)
            {
                ApplyTransformRecord(Pools, RecordIndex, nullptr);
            }
            return;
        }

        // Counted in one go rather than per record; see RefreshInstances.
        SyncStats.RefreshInstanceCalls += Count;

        ResetParallelBuckets();
        Jobs::ParallelFor(Count, [this, &Pools](const Jobs::FRange& Range)
        {
            TVector<uint32>& Bucket = BucketFor(Range.Thread).Slots;
            for (uint32 i = Range.Start; i < Range.End; ++i)
            {
                ApplyTransformRecord(Pools, TransformRecords[i], &Bucket);
            }
        }, 64);

        MergeParallelDirtySlots();
    }

    void FScenePrimitiveSet::ResetParallelBuckets()
    {
        const uint32 NumSlots = Math::Max(Jobs::IsRuntimeRunning() ? Jobs::GetNumThreadSlots() : 0u, 1u);
        if ((uint32)ParallelDirtySlots.Num() < NumSlots)
        {
            ParallelDirtySlots.SetNum(NumSlots);
        }
        for (FDirtySlotBucket& Bucket : ParallelDirtySlots)
        {
            Bucket.Slots.Reset();
            Bucket.StaticSlots.Reset();
        }
    }

    void FScenePrimitiveSet::MergeParallelDirtySlots()
    {
        using namespace ScenePrimitiveSetInternal;

        const int32 SlotCount = RetainedCullEntries.Num();

        SIZE_T Total = 0;
        SIZE_T StaticTotal = 0;
        for (const FDirtySlotBucket& Bucket : ParallelDirtySlots)
        {
            Total       += Bucket.Slots.Num();
            StaticTotal += Bucket.StaticSlots.Num();
        }

        if (Total != 0 && !bFullInstanceUpload)
        {
            if (SlotCount > 1024 && ShouldResendAllInstances(DirtyInstanceSlots.Num() + Total, SlotCount))
            {
                bFullInstanceUpload = true;
                DirtyInstanceSlots.Reset();
            }
            else
            {
                ReserveGeometric(DirtyInstanceSlots, DirtyInstanceSlots.Num() + Total);
                for (const FDirtySlotBucket& Bucket : ParallelDirtySlots)
                {
                    DirtyInstanceSlots.Append(Bucket.Slots);
                }
            }
        }

        if (StaticTotal != 0 && !bFullStaticUpload)
        {
            if (SlotCount > 1024 && (DirtyStaticSlots.Num() + StaticTotal) * 4 >= (SIZE_T)SlotCount)
            {
                bFullStaticUpload = true;
                DirtyStaticSlots.Reset();
            }
            else
            {
                ReserveGeometric(DirtyStaticSlots, DirtyStaticSlots.Num() + StaticTotal);
                for (const FDirtySlotBucket& Bucket : ParallelDirtySlots)
                {
                    DirtyStaticSlots.Append(Bucket.StaticSlots);
                }
            }
        }
    }

    // Only handles rebuilt since the last sweep are walked, through their primitive lists, and foliage per type.
    void FScenePrimitiveSet::SweepStaleResolves(ECS::FRegistry& Registry, const FSyncPools& Pools)
    {
        LUMINA_PROFILE_SECTION("Resolve Mesh Cache");
        bResolveTableChanged = false;

        FMeshResolveCache& Cache = FMeshResolveCache::Get();
        RetryScratch.Reset();

        GenSnapshot.Init(Constants::kIndexNoneU32, Cache.NumEntries());

        const uint32 NumHandles = Math::Min(Cache.NumEntries(), (uint32)HandleListHead.Num());
        for (uint32 Handle = 0; Handle < NumHandles; ++Handle)
        {
            if (Cache.GetResolvedAtGeneration(Handle) <= LastSweptTableGeneration)
            {
                continue;
            }

            const uint32 Generation = Cache.GetEntry(Handle).Generation;
            for (uint32 i = HandleListHead[Handle]; i != Constants::kIndexNoneU32; i = NextByHandle[i])
            {
                DEBUG_ASSERT(Primitives[i].ResolveHandle == Handle);
                if (Generation != (uint32)(ResolveKeys[i] >> 32))
                {
                    RetryScratch.Add(MakeKey(Primitives[i].Entity, Primitives[i].Source));
                }
            }
        }
        LastSweptTableGeneration = Cache.GetTableGeneration();

        SweepFoliageResolves(Cache);

        Algo::Sort(RetryScratch);
        RetryScratch.SetNum(static_cast<int32>(Algo::Unique(RetryScratch) - RetryScratch.begin()));

        PrimitiveSyncScratch.Reset();
        for (uint64 Target : RetryScratch)
        {
            if (KeySource(Target) != EPrimitiveSource::Foliage)
            {
                PrimitiveSyncScratch.Add({ KeyEntity(Target), KeySource(Target), EPrimitiveDirty::Data });
            }
        }
        SyncPrimitives(Registry, Pools, TSpan<const FPrimitiveChange>(PrimitiveSyncScratch.GetData(), PrimitiveSyncScratch.Num()));

        for (uint64 Target : RetryScratch)
        {
            if (KeySource(Target) == EPrimitiveSource::Foliage)
            {
                SyncFoliage(Registry, Pools, KeyEntity(Target));
            }
        }
        FlushFoliageReleases();
    }

    void FScenePrimitiveSet::Sync(CWorld& World, TSpan<const ECS::FEntity> Moved)
    {
        ECS::FRegistry& Registry = World.GetEntityRegistry();

        SyncStats = FSyncStats{};
        StreamedBlocks.Reset();
        StreamedCasters.Reset();
        StreamCount = 0;
        OpenStreamFrame();

        {
            LUMINA_PROFILE_SECTION("Sync/Poll");
            PollUnhookedSources(Registry);
        }

        // Read at LastRun and advanced on every way out, so everything stamped from here on, this sync's own writes included, is past the cursor.
        const uint32 Since = ChangeCursor.LastRun;
        if (const FRenderRescanRequest* Request = Registry.Ctx().Find<FRenderRescanRequest>(); Request != nullptr && Request->Generation != SeenRescanGeneration)
        {
            SeenRescanGeneration = Request->Generation;
            bRescanRequested = true;
        }

        if (!bRescanRequested && !HasPendingChanges(Registry, Since) && !bResolveTableChanged && Moved.IsEmpty() && StreamedLastFrame.IsEmpty() && StreamedThisFrame.IsEmpty()
            && PendingForegroundRefresh == EForegroundRefresh::None)
        {
            ChangeCursor.Advance();
            return;
        }

        LUMINA_PROFILE_SCOPE();

        if (bRescanRequested || MissedRemovals(Registry, Since))
        {
            bRescanRequested = false;
            PendingMarks.Reset();
            FullRescan(Registry);
            PublishSyncStats();
            ChangeCursor.Advance();
            return;
        }

        const FSyncPools Pools(Registry);
        ApplyForegroundRefresh(Pools);

        {
            LUMINA_PROFILE_SECTION("Sync/Drain");
            DrainScratch.Reset();
            CollectChanges(Registry, Since);
        }
        SyncStats.DrainEntries = (uint32)(DrainScratch.Num() + Moved.Num());

        CoalesceDrain(Moved);
        ReserveForDrain();

        {
            LUMINA_PROFILE_SECTION("Sync/Apply");

            PartitionDrain();
            ApplyStructuralRecords(Registry, Pools);
            ApplyTransformRecords(Pools);
            ApplyMovedTransforms(Pools, Moved);
        }

        if (bResolveTableChanged)
        {
            SweepStaleResolves(Registry, Pools);
        }

        PublishSyncStats();
        ChangeCursor.Advance();
    }

    void FScenePrimitiveSet::PublishSyncStats() const
    {
        LUMINA_PROFILE_VALUE("Sync/DrainEntries",     SyncStats.DrainEntries);
        LUMINA_PROFILE_VALUE("Sync/Coalesced",        SyncStats.CoalescedEntities);
        LUMINA_PROFILE_VALUE("Sync/TransformRecords", SyncStats.TransformRecords);
        LUMINA_PROFILE_VALUE("Sync/StructuralRecords",SyncStats.StructuralRecords);
        LUMINA_PROFILE_VALUE("Sync/SyncEntity",       SyncStats.SyncEntityCalls);
        LUMINA_PROFILE_VALUE("Sync/SyncFoliage",      SyncStats.SyncFoliageCalls);
        LUMINA_PROFILE_VALUE("Sync/BindSurfaces",     SyncStats.BindCalls);
        LUMINA_PROFILE_VALUE("Sync/BindsSkipped",     SyncStats.BindsSkipped);
        LUMINA_PROFILE_VALUE("Sync/RefreshInstances", SyncStats.RefreshInstanceCalls);
        LUMINA_PROFILE_VALUE("Sync/DirtySlots",       DirtyInstanceSlots.Num());
        LUMINA_PROFILE_VALUE("Sync/Primitives",       Primitives.Num());
        LUMINA_PROFILE_VALUE("Sync/FoliageInstances", FoliageInstanceCount);
        LUMINA_PROFILE_VALUE("Sync/GrassSlots",       GrassSlotCount);
        LUMINA_PROFILE_VALUE("Sync/RetainedSlots",    RetainedCullEntries.Num());
        LUMINA_PROFILE_VALUE("Sync/FreeSlots",        InstanceFreeSlots.Num());
        LUMINA_PROFILE_VALUE("Sync/Bindings",         Bindings.Num());
    }
}
