#include "RuntimePCH.h"
#include "Renderer/SkinnedSurface.h"

#include "Containers/Algorithm.h"
#include "Containers/Grouping.h"
#include "Containers/HashTable.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Math/PointGrid.h"
#include "Renderer/MeshData.h"
#include "Renderer/MeshQuantization.h"
#include "Renderer/Vertex.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina
{
    namespace
    {
        // How near a point has to be to where its reflection falls to count as it, as a part of the mesh's size.
        constexpr float kMirrorTolerance = 2.0e-3f;
    }

    FSkinnedSurface::FSkinnedSurface(const FMeshResource& Resource)
    {
        LUMINA_PROFILE_SCOPE();

        const FMeshletData& MD = Resource.MeshletData;
        if (!Resource.bSkinnedMesh || MD.MeshletSkinnedVertices.IsEmpty())
        {
            return;
        }

        TVector<uint32> Welded;
        const bool   bWeld = MD.MeshletSourceVertices.IsEmpty();
        const uint32 Count = bWeld ? WeldMeshletVertices(MD, Welded) : Math::Max(Resource.GetNumSourceVertices(), Algo::MaxElement(MD.MeshletSourceVertices)[0] + 1u);
        const TVector<uint32>& SourceOf = bWeld ? Welded : MD.MeshletSourceVertices;
        const bool   bPalettes = MD.MeshletBonePalettes.Num() == MD.Meshlets.Num();

        Positions.SetNum(static_cast<int32>(Count), FVector3(0.0f));
        Normals.SetNum(static_cast<int32>(Count), 0u);
        Joints.SetNum(static_cast<int32>(Count), FU16Vector4(0, 0, 0, 0));
        Weights.SetNum(static_cast<int32>(Count), FU8Vector4(0, 0, 0, 0));
        // Backward, so the finest level writes last over the coarser ones, whose simplified vertices sit elsewhere.
        for (int32 m = MD.Meshlets.Num() - 1; m >= 0; --m)
        {
            const FMeshlet& Meshlet = MD.Meshlets[m];
            const FMeshletBonePalette Palette = bPalettes ? MD.MeshletBonePalettes[m] : FMeshletBonePalette{};
            for (uint32 v = Meshlet.VertexOffset; v < Meshlet.VertexOffset + Meshlet.VertexCount; ++v)
            {
                const FMeshletSkinnedVertex& Vertex = MD.MeshletSkinnedVertices[v];
                const uint32 Source = SourceOf[v];
                Positions[Source] = DecodeMeshPosition(MD.PositionGrid, Vertex.Position);
                Normals[Source]   = Vertex.Normal;
                for (uint32 b = 0; b < 4u; ++b)
                {
                    const uint32 Slot = (Vertex.JointIndices >> (b * 8u)) & 0xFFu;
                    Joints[Source][b]  = static_cast<uint16>(Slot < Palette.Count ? MD.MeshletBoneIndices[Palette.Offset + Slot] : Slot);
                    Weights[Source][b] = static_cast<uint8>(Vertex.JointWeights >> (b * 8u));
                }
            }
        }

        for (const FGeometrySurface& Section : Resource.GeometrySurfaces)
        {
            const uint32 End = Math::Min(Section.LODMeshletOffset[0] + Section.FinestMeshletCount(MD), static_cast<uint32>(MD.Meshlets.Num()));
            for (uint32 m = Section.LODMeshletOffset[0]; m < End; ++m)
            {
                const FMeshlet& Meshlet = MD.Meshlets[m];
                for (uint32 t = 0; t < Meshlet.TriangleCount; ++t)
                {
                    const uint32 Packed = MD.MeshletTriangles[Meshlet.TriangleOffset + t];
                    TriangleSlots.Add(static_cast<int32>(Section.MaterialIndex));
                    for (uint32 Corner = 0; Corner < 3u; ++Corner)
                    {
                        Indices.Add(SourceOf[Meshlet.VertexOffset + ((Packed >> (Corner * 8u)) & 0xFFu)]);
                    }
                }
            }
        }
        if (Indices.IsEmpty())
        {
            return;
        }

        VertexPoint.SetNum(Positions.Num());
        THashMap<uint64, uint32> Points;
        TVector<FUIntVector2>    Owned;
        Owned.Reserve(Positions.Num());
        Bounds = SAABB(Positions[0], Positions[0]);
        for (int32 v = 0; v < Positions.Num(); ++v)
        {
            const uint32 Point = Points.FindOrAdd(Hash::GetHash64(&Positions[v], sizeof(FVector3)), static_cast<uint32>(PointPositions.Num()));
            if (Point == static_cast<uint32>(PointPositions.Num()))
            {
                PointPositions.Add(Positions[v]);
            }
            VertexPoint[v] = Point;
            Owned.Emplace(Point, static_cast<uint32>(v));
            Bounds.Min = Math::Min(Bounds.Min, Positions[v]);
            Bounds.Max = Math::Max(Bounds.Max, Positions[v]);
        }
        Algo::GroupPairs(NumPoints(), Owned, PointStart, PointVertices);
        Size = Math::Max(Math::Length(Bounds.GetSize()), 1.0e-4f);

        Owned.Reset();
        for (int32 i = 0; i < Indices.Num(); i += 3)
        {
            for (int32 Corner = 0; Corner < 3; ++Corner)
            {
                const uint32 A = VertexPoint[Indices[i + Corner]];
                const uint32 B = VertexPoint[Indices[i + (Corner + 1) % 3]];
                if (A != B)
                {
                    Owned.Emplace(A, B);
                    Owned.Emplace(B, A);
                }
            }
        }
        Algo::Sort(Owned, [](const FUIntVector2& A, const FUIntVector2& B) { return A.x != B.x ? A.x < B.x : A.y < B.y; });
        Owned.SetNum(static_cast<int32>(Algo::Unique(Owned) - Owned.begin()));
        Algo::GroupPairs(NumPoints(), Owned, NeighborStart, Neighbors);
    }

    void FSkinnedSurface::FindMirrorPoints()
    {
        const FPointGrid Grid(PointPositions, Size * kMirrorTolerance);
        MirrorPoint.SetNum(PointPositions.Num());
        Jobs::ParallelFor(NumPoints(), [&](uint32 Point) { MirrorPoint[Point] = Grid.FindNearest(Reflect(PointPositions[Point])); }, 1024);
    }

    void FSkinnedSurface::Pose(TSpan<const FMatrix4> BoneTransforms, TSpan<const FVector3> Offsets, TVector<FVector3>& OutPositions) const
    {
        OutPositions.SetNum(Positions.Num());
        Jobs::ParallelFor(NumVertices(), [&](uint32 Vertex)
        {
            const FVector4 At(Offsets.IsEmpty() ? Positions[Vertex] : Positions[Vertex] + Offsets[Vertex], 1.0f);
            FVector3 Sum(0.0f);
            float    Total = 0.0f;
            for (int32 b = 0; b < 4; ++b)
            {
                const float Weight = Weights[Vertex][b] / 255.0f;
                if (Weight > 0.0f && Joints[Vertex][b] < BoneTransforms.Num())
                {
                    Sum   += FVector3(BoneTransforms[Joints[Vertex][b]] * At) * Weight;
                    Total += Weight;
                }
            }
            OutPositions[Vertex] = Total > 0.0f ? Sum / Total : FVector3(At);
        }, 2048);
    }

    FMatrix3 FSkinnedSurface::SkinLinear(TSpan<const FMatrix4> BoneTransforms, uint32 Vertex) const
    {
        FMatrix3 Sum(0.0f);
        float    Total = 0.0f;
        for (int32 b = 0; b < 4; ++b)
        {
            const float Weight = Weights[Vertex][b] / 255.0f;
            if (Weight > 0.0f && Joints[Vertex][b] < BoneTransforms.Num())
            {
                Sum    = Sum + FMatrix3(BoneTransforms[Joints[Vertex][b]]) * Weight;
                Total += Weight;
            }
        }
        return Total > 0.0f && Math::Abs(Math::Determinant(Sum)) > 1.0e-12f ? Sum * (1.0f / Total) : FMatrix3(1.0f);
    }
}
