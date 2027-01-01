#include "Includes/AppendBuffer.slang"
#include "Includes/Culling.slang"
#include "Includes/Impostor.slang"

// The reject set and the LOD pick must match BuildMeshletBlocks exactly.

#define LOCAL_SIZE_X INSTANCE_CULL_BLOCK_SIZE

struct FCullInstancesArgs
{
    uint  NumViews;
    uint  NumBatches;
    uint  _Pad0;
    // A skinned slot whose side data lacks this tag was not gathered this frame and must not be emitted.
    uint  SkinFrameTag;

    // Parallel arrays split by access rate; every lane streams CullEntries, only survivors read the other two.
    GPUSpan<FInstanceCullEntry> RetainedCullEntries;
    GPUSpan<FTransform3x4>      RetainedTransforms;
    GPUSpan<FInstanceStatic>    RetainedStatic;
    // Passed here, since the scene root this pass reads was published before the retained arrays were.
    GPUSpan<FInstanceProxy>     RetainedProxies;
    GPUSpan<FSurfaceDesc>       SurfaceDescs;

    GPUSpan<FGPUInstance>      OutInstances;
    GPUSpan<uint>              OutInstanceCount;
    // Indexed OutSlot * NumViews + v, the flat domain BuildMeshletBlocks dispatches over.
    GPUSpan<uint2>             OutInstanceViewRanges;
    // Only the two capacities are accumulated here; BuildDrawPrefix owns every other field.
    GPUSpan<FRenderBucket>     OutBuckets;
    GPUSpan<uint>              OutOverflowFlag;
    // Indexed by retained slot, so it is readable before compaction exists.
    GPUSpan<FSkinnedFrameData> SkinnedFrameData;
    // Only its Count is read here; Skinning.slang owns the writes.
    GPUSpan<FPreSkinnedVertex> PreSkinArena;
    // Runs past capacity by design, since the end value is the demand the CPU grows the buffer from.
    GPUSpan<uint>              OutPreSkinCursor;
    // One per workgroup of consecutive retained slots; empty disables the skip.
    GPUSpan<FInstanceBlockBounds> BlockBounds;

    // Retained slots the camera sees too small to draw as meshlets, which the proxy pass splats instead. Empty turns proxies off.
    GPUSpan<uint>              OutProxyList;
    // The proxy pass's indirect draw, whose second word counts the list.
    GPUSpan<uint>              OutProxyDrawArgs;
};
FCullInstancesArgs* Pass() { return GetPassArgs<FCullInstancesArgs>(); }

// A smaller slice skins inline, since a few tiny far meshlets cost more as latency-bound pre-skin groups than in the few views that draw them.
static const uint kMinPreSkinVertices = 256u;

// Must reject the same blocks as Skinning.slang's per-workgroup skip, or the draw path reads unwritten pre-skin memory.
uint ClaimPreSkinSlice(FMeshletHeader* Header, uint MeshletOffset, uint MeshletCount, uint MeshletTotal)
{
    if (MeshletCount == 0u)
    {
        return kNoPreSkinBase;
    }

    // Whole-block reject bounded by the header's own count, since a partial slice is worse than inline skinning.
    if (MeshletOffset + MeshletCount > min(MeshletTotal, Header.MeshletCount))
    {
        return kNoPreSkinBase;
    }

    const uint FirstVertex = Header.Meshlets[MeshletOffset].VertexOffset;
    const FMeshlet Last    = loadAligned<16>(Header.Meshlets + (MeshletOffset + MeshletCount - 1u));
    const uint EndVertex   = Last.VertexOffset + Last.VertexCount;

    if (EndVertex <= FirstVertex || EndVertex - FirstVertex < kMinPreSkinVertices)
    {
        return kNoPreSkinBase;
    }

    const uint Slot = AppendReserve(Pass().OutPreSkinCursor, Pass().PreSkinArena, /*Base*/ 0u,
                                    EndVertex - FirstVertex);
    if (Slot == kAppendFull)
    {
        return kNoPreSkinBase;
    }

    // Fold in the span start so the writer and the reader can both index by the meshlet's own VertexOffset.
    return Slot - FirstVertex;
}

// Conservative, so a passing block still tests each of its instances.
bool IsBlockInReach(FInstanceBlockBounds Block, float3 CamPos)
{
    if (Block.bAlwaysScan != 0u)
    {
        return true;
    }
    if (Block.Reach < 0.0)
    {
        return false;
    }
    const float3 ToBox = clamp(CamPos, Block.Min, Block.Max) - CamPos;
    return dot(ToBox, ToBox) <= Block.Reach * Block.Reach;
}

// Staging all MAX_CULL_VIEWS took 16 KB a group and stalled half the launches on shared memory, so only the first few are staged.
static const uint kStagedCullViews = 8u;
groupshared FCullView gsViews[kStagedCullViews];

// The view index is uniform, so a view past the staged ones is one broadcast load rather than one per lane.
FCullView GetCullView(uint View)
{
    return View < kStagedCullViews ? gsViews[View] : CullViews().GetAligned(View);
}

// The proxy pass stands in for a proxied instance only in the views drawn from the camera's own projection.
bool IsCameraProxyView(FCullView View, uint ViewIndex, bool bProxied)
{
    return bProxied && (ViewIndex == 0u || View.HasFlag(CULL_VIEW_FLAG_CUSTOM_DEPTH_ONLY));
}

[shader("compute")]
[numthreads(LOCAL_SIZE_X, 1, 1)]
void ComputeMain(uint3 GlobalID : SV_DispatchThreadID, uint3 GroupID : SV_GroupID, uint3 LocalID : SV_GroupThreadID)
{
    // The group's slots are one block, and the same answer for every lane keeps the barrier below uniform.
    const uint BlockIdx = GroupID.x + GroupID.y * MAX_DISPATCH_AXIS;
    if (Pass().BlockBounds.Contains(BlockIdx) && !IsBlockInReach(RetainedToRender(Pass().BlockBounds.Get(BlockIdx)), GetCullCameraPosition()))
    {
        return;
    }

    // Ahead of every early return, since the whole group has to reach the barrier.
    const uint NumViews = min(Pass().NumViews, (uint)MAX_CULL_VIEWS);
    if (LocalID.x < min(NumViews, kStagedCullViews))
    {
        gsViews[LocalID.x] = CullViews().GetAligned(LocalID.x);
    }
    GroupMemoryBarrierWithGroupSync();

    // Undoes the Y fold the dispatch applies past MAX_DISPATCH_AXIS groups.
    const uint SlotIdx = GlobalID.x + GroupID.y * MAX_DISPATCH_AXIS * LOCAL_SIZE_X;
    if (!Pass().RetainedCullEntries.Contains(SlotIdx))
    {
        return;
    }

    // The only load on the reject path, 32 bytes and two slots per cache line.
    FInstanceCullEntry Cull = Pass().RetainedCullEntries.Get(SlotIdx);

    if (!Cull.HasFlag(EInstanceFlags::Active))
    {
        return;   // the payload beside a freed slot is stale by design
    }

    const bool bSkinned = Cull.HasFlag(EInstanceFlags::Skinned);

    FSkinnedFrameData Skin = (FSkinnedFrameData)0;
    uint SkinnedIndex = kNoSkinnedIndex;
    if (bSkinned)
    {
        SkinnedIndex = Pass().RetainedStatic.At(SlotIdx).SkinnedIndex;
        if (!Pass().SkinnedFrameData.Contains(SkinnedIndex))
        {
            return;
        }

        // The array is never cleared and its indices are reused, so the tag and the owner reject stale entries.
        Skin = Pass().SkinnedFrameData.Get(SkinnedIndex);
        if (!Skin.IsFromFrame(Pass().SkinFrameTag) || Skin.RetainedSlot != SlotIdx)
        {
            return;
        }
    }

    float3       Center = WorldToRender(Cull.SphereBounds.xyz);
    float        Radius = Cull.SphereBounds.w;
    const bool   bNoCull = Cull.HasFlag(EInstanceFlags::NoCull);

    // Cheapest reject, and the only view-independent one.
    const float3 CamPos = GetCullCameraPosition();
    const float3 ToCam  = Center - CamPos;
    const float  DistSq = dot(ToCam, ToCam);

    if (!bNoCull && Cull.MaxDrawDistance > 0.0)
    {
        const float CutOff = Cull.MaxDrawDistance + Radius;
        if (DistSq > CutOff * CutOff)
        {
            return;
        }
    }

    // Thinned foliage keeps a share falling with distance squared, so the count on screen stays level, and every view sees the same choice.
    FTransform3x4 Transform = (FTransform3x4)0;
    bool bHasTransform = false;
    const float Keep = bNoCull ? 1.0 : ThinningKeep(DistSq, Cull.ThinningStartDistance);
    if (Keep < 1.0)
    {
        // Hashed on the pivot, the one position the proxy pass rebuilds bit for bit from the same transform. Only foliage thins, and it holds its own.
        Transform = RetainedToRender(Pass().RetainedTransforms.Get(SlotIdx));
        bHasTransform = true;
        const float3 Pivot = float3(Transform.Row0.w, Transform.Row1.w, Transform.Row2.w);
        const float3 Scale = ThinningScale(Keep, Pivot);
        if (Scale.y <= 0.0)
        {
            return;
        }

        Transform.Row0.xyz *= Scale.x;
        Transform.Row1.xyz *= Scale.y;
        Transform.Row2.xyz *= Scale.z;
        Center = Pivot + (Center - Pivot) * Scale;
        Radius *= Scale.x;
    }

    const uint Layers      = Cull.bCustomLayers ? Pass().RetainedStatic.At(SlotIdx).RenderLayers : RENDER_LAYER_DEFAULT_MASK;
    const uint CaptureMask = Cull.bCustomLayers ? Pass().RetainedStatic.At(SlotIdx).CaptureFilterMask : 0u;

    const bool bForeground = (Layers & RENDER_LAYER_FOREGROUND_MASK) != 0u && Scene().Foreground.IsActive();
    if (bForeground)
    {
        Center  = Scene().Foreground.Draw(Center);
        Radius *= Scene().Foreground.RadiusScale();
    }

    // Too small for its meshlets, the camera sees the instance as one splat the proxy pass draws off the retained slot alone.
    const bool bProxyCandidate = !bSkinned && !bNoCull && !Cull.HasFlag(EInstanceFlags::ShadowOnly) && Cull.HasFlag(EInstanceFlags::HasGeometry) && !Cull.bNoProxy
                              && Pass().OutProxyList.Count > 0u && (Scene().CullData.VirtualGeometryFlags & VG_FLAG_PROXIES) != 0u;
    bool   bProxied     = false;
    bool   bDrawsProxy  = true;
    float3 ProxyCenter  = Center;
    float  ProxyRadius  = Radius;
    if (bProxyCandidate && Cull.HasFlag(EInstanceFlags::Impostor) && Pass().RetainedProxies.Contains(SlotIdx))
    {
        // Every surface measures the mesh's whole sphere and hashes the pivot, so the instance swaps to its one impostor at once.
        if (!bHasTransform)
        {
            Transform = RetainedToRender(Pass().RetainedTransforms.Get(SlotIdx - Pass().RetainedStatic.At(SlotIdx).TransformOffset));
            bHasTransform = true;
        }
        const FInstanceProxy Proxy = Pass().RetainedProxies.GetAligned(SlotIdx);
        ProxyCenter = mul(Transform.ToMatrix(), float4(Proxy.LocalCenter, 1.0)).xyz;
        ProxyRadius = abs(Proxy.SplatHalfSize) * TransformMaxScale(Transform);
        bDrawsProxy = Proxy.SplatHalfSize > 0.0;
        const float TransitionPixels = ImpostorTransitionPixels(Pass().RetainedStatic.At(SlotIdx).MeshletHeader, Scene().CullData.ImpostorTransitionPixels);
        bProxied    = TransitionPixels > 0.0
                   && IsProxySized(ProxyCenter, ProxyRadius, float3(Transform.Row0.w, Transform.Row1.w, Transform.Row2.w), TransitionPixels);
    }
    else if (bProxyCandidate && Scene().CullData.ProxyTransitionPixels > 0.0)
    {
        bProxied = IsProxySized(Center, Radius, WorldToRender(Cull.SphereBounds.xyz), Scene().CullData.ProxyTransitionPixels);
    }
    if (bProxied && bDrawsProxy)
    {
        // Only what the camera could see, since the proxy pass draws the list without a cull of its own.
        const FCullView Camera = GetCullView(0u);
        if (NumViews > 0u && (Camera.LayerMask & Layers) != 0u && PassesCaptureFilter(Camera, CaptureMask) && !Camera.HasFlag(CULL_VIEW_FLAG_CAST_SHADOW_ONLY)
            && FrustumContainsSphere(Camera.FrustumPlanes, ProxyCenter, ProxyRadius))
        {
            const uint ProxySlot = AppendReserve(Pass().OutProxyDrawArgs.At(1u), Pass().OutProxyList.Count, 0u);
            if (ProxySlot != kAppendFull)
            {
                Pass().OutProxyList.Set(ProxySlot, SlotIdx);
            }
        }
    }

    // Past the table this reads garbage counts that BuildMeshletBlocks would append against unbounded.
    if (!Pass().SurfaceDescs.Contains(Cull.SurfaceDescIndex))
    {
        return;
    }

    // Through the pointer, since a copy of the desc keeps its LOD arrays in local memory for the dynamic slot reads.
    FSurfaceDesc* Desc = Pass().SurfaceDescs.At(Cull.SurfaceDescIndex);

    // Bounds every LODMeshlet* index below, whatever else the table gets wrong.
    const uint NumLODs = min(Desc.NumLODs, (uint)MESHLET_MAX_LODS);

    // Never per-view for skinned, since the pre-skin slice was assigned against the CPU's camera pick.
    const bool bSelectPerView = !bSkinned;

    // A flag rather than a null-pointer test, since a slot that rejects here never loads the static payload.
    const bool bHasGeometry = Cull.HasFlag(EInstanceFlags::HasGeometry);

    // Skinned ranges already fold in the header-resident test, and a static instance uses slot 0 only to test for geometry.
    uint SurfaceMeshletOffset = bSkinned ? Skin.SurfaceMeshletOffset : Desc.LODMeshletOffset[0];
    uint SurfaceMeshletCount  = bSkinned ? Skin.SurfaceMeshletCount
                                         : (bHasGeometry && NumLODs > 0u ? Desc.LODMeshletCount[0] : 0u);

    if (SurfaceMeshletCount == 0u)
    {
        return;
    }

    // No early break, since every view the instance is visible to has to reserve room.
    const bool bCaster     = Cull.HasFlag(EInstanceFlags::CastShadow);
    const bool bShadowOnly = Cull.HasFlag(EInstanceFlags::ShadowOnly);
    const bool bFoliage    = Cull.HasFlag(EInstanceFlags::Foliage);
    const uint CustomDepthStencil = Cull.CustomDepthStencil;
    const bool bCustomDepth       = (CustomDepthStencil & CUSTOM_DEPTH_ENABLED_BIT) != 0u;
    const uint DrawID   = Cull.DrawID;
    const bool bInRange = DrawID < Pass().NumBatches;
    const bool bShadowCached = IsShadowCached(SlotIdx);
    const bool bMover        = IsMover(bSkinned, Cull.bShadowCacheable, bShadowCached);

    // A skinned instance needs a pre-skin slice only when some view emits it.
    bool bNeedsSkin = false;

    // End of the last LOD, the bound on every mesh-global meshlet index the cull emits.
    const uint LODMeshletTotal = bSkinned ? Skin.MeshletTotalCount
                               : (bHasGeometry && NumLODs > 0u
                                   ? Desc.LODMeshletOffset[NumLODs - 1u] + Desc.LODMeshletCount[NumLODs - 1u]
                                   : 0u);

    // Needed before the compacted slot is claimed, because that slot indexes the range slab.
    uint FirstVisibleView = NumViews;
    for (uint v = 0; v < NumViews; ++v)
    {
        const FCullView View = GetCullView(v);
        if (!IsCameraProxyView(View, v, bProxied)
            && IsInstanceVisibleToView(View, Center, Radius, bNoCull, bCaster, bShadowOnly, bFoliage, bSkinned, bCustomDepth, Layers, bShadowCached, bMover, CaptureMask))
        {
            FirstVisibleView = v;
            break;
        }
    }

    if (FirstVisibleView == NumViews)
    {
        return;
    }

    // Order is arbitrary since the draw list carries InstanceID explicitly.
    const uint OutSlot = AppendReserve(Pass().OutInstanceCount, Pass().OutInstances, /*Base*/ 0u);

    if (OutSlot == kAppendFull)
    {
        // The CPU grows the buffer from the read-back count, so this costs one frame rather than a write past the allocation.
        Pass().OutOverflowFlag.Set(0u, 1u);
        return;
    }

    // Reached, not copied, since a local copy puts a PhysicalStorageBuffer pointer in an OpVariable without Aliased or Restrict (invalid SPIR-V).
    FInstanceStatic* Static = Pass().RetainedStatic.At(SlotIdx);

    // Bounded by the header's own count, since a run no mesh can back becomes BuildMeshletBlocks' trip count and hangs the GPU.
    const uint MeshletTotal = min(LODMeshletTotal, Static.MeshletHeader.MeshletCount);

    const uint TransformOffset = Static.TransformOffset;
    if (!bHasTransform)
    {
        Transform = RetainedToRender(Pass().RetainedTransforms.Get(SlotIdx - TransformOffset));
    }
    if (bForeground)
    {
        Transform = Scene().Foreground.Draw(Transform);
    }
    const float MaxScale = TransformMaxScale(Transform);

    // The widened sphere, so the slot range bounds the same groups the meshlet cut tests.
    const float4 SphereBounds = float4(Center, Radius);

    // The primary camera's pick, which the instance carries for anything that reads it outside a view.
    if (bSelectPerView && bHasGeometry)
    {
        const uint2 CameraRange = SelectViewMeshletRange(Desc, GetCullView(0u), SphereBounds, MaxScale);
        SurfaceMeshletOffset = CameraRange.x;
        SurfaceMeshletCount  = CameraRange.y;
    }

    // The single per-(instance, view) decision, read by BuildMeshletBlocks so the reservation and the append cannot disagree.
    for (uint v = 0; v < NumViews; ++v)
    {
        FCullView View = GetCullView(v);

        uint2 Range     = uint2(0u, 0u);
        uint  Emitted   = 0u;

        // Views before the first visible one already failed the test above, and that view already passed it.
        const bool bVisible = v == FirstVisibleView
                           || (v > FirstVisibleView && !IsCameraProxyView(View, v, bProxied)
                               && IsInstanceVisibleToView(View, Center, Radius, bNoCull, bCaster, bShadowOnly, bFoliage, bSkinned, bCustomDepth, Layers, bShadowCached, bMover, CaptureMask));
        if (bVisible)
        {
            // View 0 reuses the camera's pick above.
            if (bSelectPerView && v > 0u)
            {
                Range = bHasGeometry ? SelectViewMeshletRange(Desc, View, SphereBounds, MaxScale) : uint2(0u, 0u);
            }
            else
            {
                Range     = uint2(SurfaceMeshletOffset, SurfaceMeshletCount);
            }

            // Clamped here, so the builder inherits a range that is already in bounds.
            Emitted = (Range.y == 0u || Range.x >= MeshletTotal || !bInRange)
                    ? 0u
                    : min(Range.y, MeshletTotal - Range.x);

            bNeedsSkin = bNeedsSkin || Emitted > 0u;
        }

        if (Emitted > 0u)
        {
            FRenderBucket* Bucket = Pass().OutBuckets.At(v * Pass().NumBatches + DrawID);

            // Cluster cuts can draw from any slot in the selected range.
            InterlockedAdd(Bucket.DrawCapacity, Emitted);

            // Rounded up per instance because blocks never span instances, and split on runs as BuildMeshletBlocks splits them.
            const uint Blocks = RangeBlockCount(uint2(Range.x, Emitted), bSelectPerView);
            // Doubled for a two-phase view, whose early-drawn instances are built again at the back for the late re-test.
            InterlockedAdd(Bucket.BlockCapacity, View.HasFlag(CULL_VIEW_FLAG_MESHLET_HIZ) ? Blocks * 2u : Blocks);
        }

        // Written for every view, zero included, or the builder would read last frame's range.
        Pass().OutInstanceViewRanges.Set(OutSlot * Pass().NumViews + v, uint2(Range.x, Emitted));
    }

    uint SkinBase = kNoPreSkinBase;

    // Slot 0 is the null header, so this asks whether the header describes geometry.
    if (bSkinned && Static.MeshletHeader.MeshletCount != 0u)
    {
        // The CPU marks every instance of a group but one with that one's index, and the group's first visible member claims the slice there.
        const uint Seeded = Skin.SkinnedVertexBase;
        const uint Owner  = IsPreSkinShare(Seeded) ? (Seeded & ~kPreSkinShareBit) : SkinnedIndex;

        // An unclaimed slice is not dropped, since the draw path blends its bones inline instead.
        if (bNeedsSkin && Pass().SkinnedFrameData.Contains(Owner))
        {
            uint Previous;
            InterlockedCompareExchange(Pass().SkinnedFrameData.At(Owner).SkinnedVertexBase, kNoPreSkinBase, kPreSkinClaiming, Previous);
            if (Previous == kNoPreSkinBase)
            {
                SkinBase = ClaimPreSkinSlice(Static.MeshletHeader, SurfaceMeshletOffset, SurfaceMeshletCount, MeshletTotal);
                // Written back so the skinning passes see the base the draw path reads off the compacted instance.
                InterlockedExchange(Pass().SkinnedFrameData.At(Owner).SkinnedVertexBase, SkinBase, Previous);
            }
            else
            {
                SkinBase = kPreSkinShareBit | Owner;
            }
        }
    }

    // Safe to assemble in a local because FGPUInstance holds a header slot, not an address.
    FGPUInstance Inst            = (FGPUInstance)0;
    Inst.Transform               = Transform;
    Inst.SphereBounds            = SphereBounds;
    Inst.MeshletHeaderSlot       = Static.MeshletHeaderSlot;
    Inst.MeshletVisibilityBase   = Static.MeshletVisibilityBase;
    Inst.DrawID                  = DrawID;
    Inst.Flags                   = Cull.Flags;
    Inst.CustomData              = Static.CustomData;
    Inst.MaterialIndex           = Static.MaterialIndex;
    Inst.EntityID                = Static.EntityID;
    // Per frame for skinned, since the compacted arena base cannot live in the retained payload.
    Inst.BoneOffset              = bSkinned ? Skin.BoneOffset : 0u;
    Inst.SkinnedVertexBase       = bSkinned ? SkinBase : Static.SkinnedVertexBase;
    Inst.SkinnedBoundsBase       = bSkinned ? Skin.SkinnedBoundsBase : kNoSkinnedBounds;
    Inst.SurfaceMeshletOffset    = SurfaceMeshletOffset;
    Inst.SurfaceMeshletCount     = SurfaceMeshletCount;
    // A skinned mesh keeps its desc too, for the camera's cut within the slice the CPU pre-skinned.
    Inst.SurfaceDescIndex        = Cull.SurfaceDescIndex;
    Inst.MeshletTotalCount       = MeshletTotal;
    // Survives compaction, unlike OutSlot, and keys the two-phase visibility flags.
    Inst.RetainedSlot            = SlotIdx;
    Inst.RenderLayers            = Layers;

    // Decided once from the camera, so the visbuffer, shadow and deferred passes all draw the instance with the same offset.
    uint FrameBits = (Cull.bNoShadowWPO ? GPU_INSTANCE_NO_SHADOW_WPO_BIT : 0u) | (bShadowCached ? GPU_INSTANCE_SHADOW_CACHED_BIT : 0u)
                   | (bMover ? GPU_INSTANCE_MOVER_BIT : 0u);
    const float WPODisableDistance = Static.WPODisableDistance;
    if (WPODisableDistance > 0.0 && DistSq > WPODisableDistance * WPODisableDistance)
    {
        FrameBits |= GPU_INSTANCE_NO_WPO_BIT;
    }
    // FSunShadowCache holds a swaying caster from the same distance, so its cached shadow is the still one drawn here.
    const float ShadowSwayDistance = Scene().CullData.ShadowSwayDistance;
    if (ShadowSwayDistance > 0.0 && DistSq > ShadowSwayDistance * ShadowSwayDistance)
    {
        FrameBits |= GPU_INSTANCE_NO_SHADOW_WPO_BIT;
    }
    Inst.CustomDepthStencil      = CustomDepthStencil | FrameBits | (TransformOffset << GPU_INSTANCE_TRANSFORM_OFFSET_SHIFT);

    Pass().OutInstances.Set(OutSlot, Inst);
}
