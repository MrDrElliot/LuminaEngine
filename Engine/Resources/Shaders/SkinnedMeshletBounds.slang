#include "Includes/SceneGlobals.slang"

// Derived from bones rather than skinned vertices because this runs before SkinningPass.

// Skinning is a convex combination of per-bone transformed points, so enclosing those encloses the mesh.

// Object space, matching FMeshletHeader::Spheres, so the cull's model transform and MaxScale still apply.

#define LOCAL_SIZE_X 64

struct FSkinnedBoundsArgs
{
    // The x domain, sized by the longest per-slot meshlet range, so short slots idle their tail.
    uint MaxRange;
    uint _Pad;

    GPUSpan<uint>              SlotList;
    GPUSpan<FSkinnedFrameData> SkinnedFrameData;
    GPUSpan<FInstanceStatic>   RetainedStatic;
    GPUSpan<FMeshletSphere>    OutBounds;
    // Same index space as OutBounds, so one base addresses both.
    GPUSpan<FMeshletCone>      OutCones;
};
FSkinnedBoundsArgs* Pass() { return GetPassArgs<FSkinnedBoundsArgs>(); }

[shader("compute")]
[numthreads(LOCAL_SIZE_X, 1, 1)]
void ComputeMain(uint3 GlobalID : SV_DispatchThreadID)
{
    const uint SlotListIdx = GlobalID.y;
    if (!Pass().SlotList.Contains(SlotListIdx))
    {
        return;
    }

    FSkinnedFrameData Skin = Pass().SkinnedFrameData.Get(Pass().SlotList.Get(SlotListIdx));
    const uint SlotIdx = Skin.RetainedSlot;
    if (!Pass().RetainedStatic.Contains(SlotIdx))
    {
        return;
    }

    if (Skin.SkinnedBoundsBase == kNoSkinnedBounds)
    {
        return;
    }

    // Skinned never re-selects a LOD per view, so the surface range is every reachable meshlet.
    const uint RangeBegin = Skin.SurfaceMeshletOffset;
    const uint RangeEnd   = Skin.SurfaceMeshletOffset + Skin.SurfaceMeshletCount;

    const uint MeshletIdx = RangeBegin + GlobalID.x;
    if (MeshletIdx >= RangeEnd)
    {
        return;
    }

    // Reached, not copied, since a local copy would put a raw pointer in an undecorated OpVariable.
    FInstanceStatic* Static = Pass().RetainedStatic.At(SlotIdx);

    // Slot 0 is the null header, so this is readable for any slot value the slab can name.
    FMeshletHeader* Header = Static.MeshletHeader;

    // Bounded by the header's own count, because only the header knows how long its arrays are.
    if (MeshletIdx >= Header.MeshletCount)
    {
        return;
    }

    // SkinnedBoundsBase folds in RangeBegin, so this lands inside the slot's own slice.
    const uint OutIdx = Skin.SkinnedBoundsBase + MeshletIdx;

    // Blend shapes bend vertices out of the authored sphere, and turn faces past what the authored cone allows for.
    const float MorphReach = GetMorphReach(Bones(), Header, MeshletIdx, Skin.BoneOffset);
    FMeshletSphere Bind = loadAligned<16>(Header.Spheres + MeshletIdx);
    Bind.Radius += MorphReach;
    FMeshletCone AuthoredCone = Header.Cones[MeshletIdx];
    if (MorphReach > 0.0)
    {
        AuthoredCone = DisabledMeshletCone();
    }

    const FMeshletBonePalette Palette = GetBonePalette(Header, MeshletIdx);

    // When this gate fails the vertices stay in bind pose, so the bind sphere is exact rather than a guess.
    if (!CanSkinMeshlet(Palette, Skin.BoneOffset))
    {
        Pass().OutBounds.Set(OutIdx, Bind);

        // Bind pose is exact here, so the authored cone carries over verbatim with no widening.
        Pass().OutCones.Set(OutIdx, AuthoredCone);
        return;
    }

    const float4 BindCenter = float4(Bind.Center, 1.0);

    const float4 BindCone = DecodeMeshletCone(AuthoredCone);
    const float3 BindAxis = BindCone.xyz;

    float3 Lo = float3( 3.4e38,  3.4e38,  3.4e38);
    float3 Hi = float3(-3.4e38, -3.4e38, -3.4e38);
    float  MaxScaledRadius = 0.0;

    float3 AxisSum = float3(0.0, 0.0, 0.0);

    for (uint i = 0; i < Palette.Count; ++i)
    {
        const FSkinRows Rows = UnpackBoneRows(Bones().GetAligned(ResolvePaletteBone(Header, Palette, i, Skin.BoneOffset)));

        const float3 Posed = float3(dot(Rows.R0, BindCenter), dot(Rows.R1, BindCenter), dot(Rows.R2, BindCenter));

        Lo = min(Lo, Posed);
        Hi = max(Hi, Posed);

        // Per bone, because a scaled bone scales the bind radius with it.
        const float SqScaleX = dot(Rows.R0.xyz, Rows.R0.xyz);
        const float SqScaleY = dot(Rows.R1.xyz, Rows.R1.xyz);
        const float SqScaleZ = dot(Rows.R2.xyz, Rows.R2.xyz);

        MaxScaledRadius = max(MaxScaledRadius, sqrt(max(SqScaleX, max(SqScaleY, SqScaleZ))) * Bind.Radius);

        AxisSum += normalize(float3(dot(Rows.R0.xyz, BindAxis),
                                    dot(Rows.R1.xyz, BindAxis),
                                    dot(Rows.R2.xyz, BindAxis)));
    }

    // Cloth hangs wherever its particles went, however far that is from the bones.
    const FClothRange Cloth     = GetClothRange(Header, MeshletIdx);
    const FClothLink  ClothLink = GetClothLink(Bones(), Header, Skin.BoneOffset);
    const bool        bCloth    = Cloth.bAny && ClothLink.bActive;
    if (bCloth)
    {
        const FMeshlet M = loadAligned<16>(Header.Meshlets + MeshletIdx);
        float3 ClothLo = float3( 3.4e38,  3.4e38,  3.4e38);
        float3 ClothHi = float3(-3.4e38, -3.4e38, -3.4e38);
        bool   bAllBound;
        GetClothBox(Header, Cloth, ClothLink, M.VertexCount, ClothLo, ClothHi, bAllBound);

        const float ClothReach = Cloth.Reach * MaxScaledRadius / max(Bind.Radius, 1e-6);
        if (bAllBound && ClothLink.Blend >= 1.0)
        {
            Lo = ClothLo;
            Hi = ClothHi;
            MaxScaledRadius = ClothReach;
        }
        else
        {
            Lo = min(Lo, ClothLo);
            Hi = max(Hi, ClothHi);
            MaxScaledRadius = max(MaxScaledRadius, ClothReach);
        }
    }

    const float3 Center = (Lo + Hi) * 0.5;

    FMeshletSphere Out;
    Out.Center = Center;

    // Half the diagonal covers every transformed center, and the scaled bind radius covers the vertices.
    Out.Radius = length(Hi - Center) + MaxScaledRadius;

    Pass().OutBounds.Set(OutIdx, Out);

    // Cloth folds its faces any way it likes.
    if (bCloth)
    {
        Pass().OutCones.Set(OutIdx, DisabledMeshletCone());
        return;
    }

    // An authored cutoff of 1.0 already means no cone, so nothing here can make it reject.
    if (BindCone.w >= 1.0 || dot(AxisSum, AxisSum) <= 1e-12)
    {
        Pass().OutCones.Set(OutIdx, DisabledMeshletCone());
        return;
    }

    const float3 MeanAxis = normalize(AxisSum);

    // Second pass over the palette, since the mean is only known once the first one finished.
    float CosSpread = 1.0;

    for (uint j = 0; j < Palette.Count; ++j)
    {
        const FSkinRows Rows = UnpackBoneRows(Bones().GetAligned(ResolvePaletteBone(Header, Palette, j, Skin.BoneOffset)));

        const float3 Axis = normalize(float3(dot(Rows.R0.xyz, BindAxis),
                                             dot(Rows.R1.xyz, BindAxis),
                                             dot(Rows.R2.xyz, BindAxis)));

        CosSpread = min(CosSpread, dot(MeanAxis, Axis));
    }

    const float Widened = WidenCutoff(BindCone.w, CosSpread);

    // Past this the reject cone has been widened away to nothing, so the test is pure cost.
    Pass().OutCones.Set(OutIdx, (Widened < 0.9999) ? EncodeMeshletCone(MeanAxis, Widened)
                                                         : DisabledMeshletCone());
}
