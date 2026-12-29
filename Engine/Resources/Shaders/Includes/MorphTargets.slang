#pragma once

// Included by SceneGlobals.slang, which declares the bone arenas an instance's blend shape weights share.

struct FMorphOffset
{
    float3 Position;
    float3 Normal;
};

FMorphOffset NoMorphOffset()
{
    FMorphOffset Offset;
    Offset.Position = float3(0.0);
    Offset.Normal   = float3(0.0);
    return Offset;
}

FMorphRange GetMorphRange(FMeshletHeader* Header, uint MeshletIndex)
{
    FMorphRange Range = {};
    if (Header.bMorphs)
    {
        Range = Header.Morph.Ranges[MeshletIndex];
    }
    return Range;
}

FMorphBlock GetMorphBlock(FMeshletHeader* Header, FMorphRange Range, uint Index)
{
    return loadAligned<16>(Header.Morph.Blocks + (Range.FirstBlock + Index));
}

uint* GetMorphWeightWords(GPUSpan<FBoneTransform> Arena, FMorphHeader* Morph, uint BoneOffset)
{
    return reinterpret<uint*>(Arena.At(BoneOffset - Morph.WeightRecords));
}

// The count leading the words is compared because a slice laid out for the mesh's previous shapes holds something else there.
bool HasMorphWeights(GPUSpan<FBoneTransform> Arena, FMeshletHeader* Header, uint BoneOffset)
{
    if (!Header.bMorphs || BoneOffset == kNoBoneSlice || BoneOffset > Arena.Count || BoneOffset < Header.Morph.WeightRecords)
    {
        return false;
    }
    return GetMorphWeightWords(Arena, Header.Morph, BoneOffset)[0] == Header.Morph.NumShapes;
}

float GetMorphWeight(GPUSpan<FBoneTransform> Arena, FMeshletHeader* Header, uint BoneOffset, uint Shape)
{
    return asfloat(GetMorphWeightWords(Arena, Header.Morph, BoneOffset)[Shape + 1u]);
}

bool MorphMovesVertex(uint2 MovedMask, uint VertexLocalIdx)
{
    return (MovedMask[VertexLocalIdx >> 5u] & (1u << (VertexLocalIdx & 31u))) != 0u;
}

// Requires MorphMovesVertex, since the deltas hold only moved vertices.
FMorphOffset LoadMorphOffset(FMeshletHeader* Header, uint2 MovedMask, uint FirstDelta, float Scale, uint VertexLocalIdx)
{
    const uint Below = (1u << (VertexLocalIdx & 31u)) - 1u;
    const uint Rank  = VertexLocalIdx < 32u ? countbits(MovedMask.x & Below) : countbits(MovedMask.x) + countbits(MovedMask.y & Below);

    const FMorphDelta Delta = Header.Morph.Deltas[FirstDelta + Rank];
    const float2 PositionXY       = unpackSnorm2x16ToFloat(Delta.PositionXY);
    const float2 PositionZNormalX = unpackSnorm2x16ToFloat(Delta.PositionZNormalX);
    const float2 NormalYZ         = unpackSnorm2x16ToFloat(Delta.NormalYZ);

    FMorphOffset Offset;
    Offset.Position = float3(PositionXY, PositionZNormalX.x) * Scale;
    Offset.Normal   = float3(PositionZNormalX.y, NormalYZ) * 2.0;
    return Offset;
}

void AddMorphOffset(inout FMorphOffset Sum, FMorphOffset Offset, float Weight)
{
    // Precise, so a vertex copied into two meshlets lands on the same bits in both.
    precise float3 Position = Sum.Position + Offset.Position * Weight;
    Sum.Position = Position;
    Sum.Normal  += Offset.Normal * Weight;
}

// Walks every shape of the meshlet for one vertex, for callers with no workgroup to share the weights across.
FMorphOffset SumMorphOffsets(GPUSpan<FBoneTransform> Arena, FMeshletHeader* Header, FMorphRange Range, uint VertexLocalIdx, uint BoneOffset)
{
    FMorphOffset Sum = NoMorphOffset();
    for (uint i = 0; i < Range.NumBlocks; ++i)
    {
        const FMorphBlock Block  = GetMorphBlock(Header, Range, i);
        const float       Weight = GetMorphWeight(Arena, Header, BoneOffset, Block.Shape);
        if (Weight != 0.0 && MorphMovesVertex(Block.MovedMask, VertexLocalIdx))
        {
            AddMorphOffset(Sum, LoadMorphOffset(Header, Block.MovedMask, Block.FirstDelta, Block.Scale, VertexLocalIdx), Weight);
        }
    }
    return Sum;
}

// How far any vertex of the meshlet can be from where it was authored.
float GetMorphReach(GPUSpan<FBoneTransform> Arena, FMeshletHeader* Header, uint MeshletIndex, uint BoneOffset)
{
    const FMorphRange Range = GetMorphRange(Header, MeshletIndex);
    float Reach = 0.0;
    if (Range.NumBlocks != 0u && HasMorphWeights(Arena, Header, BoneOffset))
    {
        for (uint i = 0; i < Range.NumBlocks; ++i)
        {
            const FMorphBlock Block = GetMorphBlock(Header, Range, i);
            Reach += abs(GetMorphWeight(Arena, Header, BoneOffset, Block.Shape)) * Block.Reach;
        }
    }
    return Reach;
}

void ApplyMorphOffset(inout FSkinSource S, FMorphOffset Offset)
{
    S.Position += Offset.Position;

    const float3 Normal = S.Normal + Offset.Normal;
    if (dot(Normal, Normal) > 1e-8)
    {
        S.Normal = normalize(Normal);

        const float3 Tangent = S.Tangent.xyz - S.Normal * dot(S.Normal, S.Tangent.xyz);
        if (dot(Tangent, Tangent) > 1e-8)
        {
            S.Tangent.xyz = normalize(Tangent);
        }
    }
}
