#pragma once

#include "Core/Math/Math.h"
#include "Renderer/MeshData.h"
#include "Renderer/MeshQuantization.h"

namespace Lumina::SkinnedVertices
{
    constexpr int32 kInfluences = 4;

    // One vertex and the bones it follows, where a joint the mesh no longer names is kIndexNone.
    struct FVertex
    {
        FVector3 Position;
        int32    Joints[kInfluences];
        uint8    Weights[kInfluences];
    };

    // Calls Visit(const FVertex&) for each one, from the source arrays while a mesh still has them and from its packed meshlets after.
    template<typename TVisit>
    void ForEach(const FMeshResource& Mesh, TVisit&& Visit)
    {
        FVertex Vertex;
        if (!Mesh.JointIndices.IsEmpty())
        {
            const size_t NumVertices = Math::Min(Mesh.Positions.Num(), Math::Min(Mesh.JointIndices.Num(), Mesh.JointWeights.Num()));
            for (int32 Index = 0, Limit = IntCastChecked<int32>(NumVertices); Index < Limit; ++Index)
            {
                Vertex.Position = Mesh.Positions[Index];
                for (int32 Influence = 0; Influence < kInfluences; ++Influence)
                {
                    Vertex.Joints[Influence]  = (int32)Mesh.JointIndices[Index][Influence];
                    Vertex.Weights[Influence] = Mesh.JointWeights[Index][Influence];
                }
                Visit(Vertex);
            }
            return;
        }

        const FMeshletData& Data = Mesh.MeshletData;
        const int32 NumMeshlets = Math::Min(Data.Meshlets.Num(), Data.MeshletBonePalettes.Num());
        for (int32 MeshletIndex = 0; MeshletIndex < NumMeshlets; ++MeshletIndex)
        {
            // The finest LOD covers every vertex, and coarser ones only re-index the same skin data.
            const FMeshlet& Meshlet = Data.Meshlets[MeshletIndex];
            if (Meshlet.LODIndex != 0u)
            {
                continue;
            }

            const FMeshletBonePalette& Palette = Data.MeshletBonePalettes[MeshletIndex];
            const uint32 End = Math::Min(Meshlet.VertexOffset + Meshlet.VertexCount, static_cast<uint32>(Data.MeshletSkinnedVertices.Num()));
            for (uint32 Index = Meshlet.VertexOffset; Index < End; ++Index)
            {
                const FMeshletSkinnedVertex& Packed = Data.MeshletSkinnedVertices[Index];
                Vertex.Position = DecodeMeshPosition(Data.PositionGrid, Packed.Position);
                for (int32 Influence = 0; Influence < kInfluences; ++Influence)
                {
                    const uint32 Slot = (Packed.JointIndices >> (Influence * 8)) & 0xFFu;
                    const uint32 PaletteEntry = Palette.Offset + Slot;
                    const bool bNamed = Slot < Palette.Count && PaletteEntry < static_cast<uint32>(Data.MeshletBoneIndices.Num());
                    Vertex.Joints[Influence]  = bNamed ? (int32)Data.MeshletBoneIndices[PaletteEntry] : Constants::kIndexNone;
                    Vertex.Weights[Influence] = (uint8)((Packed.JointWeights >> (Influence * 8)) & 0xFFu);
                }
                Visit(Vertex);
            }
        }
    }
}
