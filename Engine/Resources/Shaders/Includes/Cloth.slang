#pragma once

// Included by SceneGlobals.slang, which declares the bone arenas naming each instance's cloth and the buffer that holds it.

// Mirror of Lumina::FClothLink, which the CPU writes ahead of an instance's blend shape weights and bones.
struct FClothLink
{
    uint          FirstVertex;
    // How far the cloth has taken over from the bones, from 0 to 1.
    float         Blend;
    // What the particles carry once this run of the simulation wrote them.
    uint          Stamp;
    uint          _Pad0;
    FClothHeader* Cloth;
    uint2         _Pad1;

    property bool bActive { get { return Blend > 0.0; } }
};

// Mirror of Lumina::FClothVertex, one simulated particle in mesh space.
struct FClothVertex
{
    float3 Position;
    uint   RotationXY;
    // Where the bones alone would have put it.
    float3 Skinned;
    uint   RotationZW;
    // Meters per second along the world's axes.
    float3 Velocity;
    uint   Stamp;

    // How the cloth turned here from where the bones hold it.
    property float4 Rotation { get { return UnpackSnorm4(uint2(RotationXY, RotationZW)); } }
};

FClothRange GetClothRange(FMeshletHeader* Header, uint MeshletIndex)
{
    FClothRange Range;
    Range.FirstBinding = 0xFFFFFFFFu;
    Range.Reach        = 0.0;
    if (Header.bCloth)
    {
        Range = Header.Cloth.Ranges[MeshletIndex];
    }
    return Range;
}

// Inactive when the instance is not being simulated, which leaves its cloth to the bones.
FClothLink GetClothLink(GPUSpan<FBoneTransform> Arena, FMeshletHeader* Header, uint BoneOffset)
{
    FClothLink None = {};
    if (!Header.bCloth || BoneOffset == kNoBoneSlice || BoneOffset > Arena.Count)
    {
        return None;
    }
    const uint Ahead = 1u + (Header.bMorphs ? Header.Morph.WeightRecords : 0u);
    if (BoneOffset < Ahead)
    {
        return None;
    }

    // The mesh's header can change a frame before or after the slice does, and only a link to the cloth it has now fits it.
    const FClothLink Link = *reinterpret<FClothLink*>(Arena.At(BoneOffset - Ahead));
    if (uint64_t(Link.Cloth) != uint64_t(Header.Cloth))
    {
        return None;
    }
    const uint Total = ClothVertices().Count;
    const uint Count = Header.Cloth.NumParticles;
    return Count <= Total && Link.FirstVertex <= Total - Count ? Link : None;
}

// Carries a skinned vertex along with the particles it hangs on.
void ApplyCloth(FMeshletHeader* Header, FClothRange Range, FClothLink Link, uint VertexLocalIdx, inout FPosedVertex V)
{
    const FClothBinding Binding = Header.Cloth.Bindings[Range.FirstBinding + VertexLocalIdx];
    if (!Binding.bBound)
    {
        return;
    }

    const uint3  Particles = Binding.Particles;
    const float3 Weights   = Binding.Weights;

    // Precise, so a vertex copied into two meshlets lands on the same bits in both.
    precise float3 Position = float3(0.0);
    float3 Normal  = float3(0.0);
    float3 Tangent = float3(0.0);
    for (uint i = 0u; i < 3u; ++i)
    {
        const FClothVertex Particle = ClothVertices().Get(Link.FirstVertex + Particles[i]);
        const float4       Rotation = Particle.Rotation;
        if (Particle.Stamp != Link.Stamp)
        {
            return;
        }
        Position += Weights[i] * (Particle.Position + RotateByQuat(Rotation, V.Position - Particle.Skinned));
        Normal   += Weights[i] * RotateByQuat(Rotation, V.Normal);
        Tangent  += Weights[i] * RotateByQuat(Rotation, V.Tangent);
    }

    V.Position = lerp(V.Position, Position, Link.Blend);
    V.Normal   = normalize(lerp(V.Normal, Normal, Link.Blend));
    V.Tangent  = normalize(lerp(V.Tangent, Tangent, Link.Blend));
}

// The box around every particle that carries one of the meshlet's vertices, and whether any vertex hangs on none.
void GetClothBox(FMeshletHeader* Header, FClothRange Range, FClothLink Link, uint VertexCount, inout float3 Lo, inout float3 Hi, out bool bAllBound)
{
    bAllBound = true;
    for (uint v = 0u; v < VertexCount; ++v)
    {
        const FClothBinding Binding = Header.Cloth.Bindings[Range.FirstBinding + v];
        if (!Binding.bBound)
        {
            bAllBound = false;
            continue;
        }
        for (uint i = 0u; i < 3u; ++i)
        {
            const FClothVertex Particle = ClothVertices().Get(Link.FirstVertex + Binding.Particles[i]);
            if (Particle.Stamp != Link.Stamp)
            {
                bAllBound = false;
                continue;
            }
            Lo = min(Lo, Particle.Position);
            Hi = max(Hi, Particle.Position);
        }
    }
}
