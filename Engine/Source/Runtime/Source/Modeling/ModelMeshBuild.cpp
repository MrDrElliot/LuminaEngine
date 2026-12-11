#include "RuntimePCH.h"
#include "ModelMeshBuild.h"

#include <cstring>

#include "Containers/Algorithm.h"
#include "PolyGeometry.h"
#include "World/Entity/Components/DynamicMeshComponent.h"

namespace Lumina
{
    namespace
    {
        struct FCornerSets
        {
            TVector<int32> Parent;

            explicit FCornerSets(int32 Count)
            {
                Parent.SetNum(Count);
                Algo::Iota(Parent, 0);
            }

            int32 Find(int32 Corner)
            {
                while (Parent[Corner] != Corner)
                {
                    Parent[Corner] = Parent[Parent[Corner]];
                    Corner = Parent[Corner];
                }
                return Corner;
            }

            void Join(int32 A, int32 B)
            {
                A = Find(A);
                B = Find(B);
                if (A != B)
                {
                    Parent[Math::Max(A, B)] = Math::Min(A, B);
                }
            }
        };

        int32 CornerAtVertex(const SPolyMesh& Mesh, int32 Face, uint32 Vertex)
        {
            const TSpan<const uint32> Loop = Mesh.FaceVertices(Face);
            for (int32 k = 0; k < Loop.Num(); ++k)
            {
                if (Loop[k] == Vertex)
                {
                    return (int32)Mesh.FaceStart(Face) + k;
                }
            }
            return -1;
        }

        float CornerAngle(const SPolyMesh& Mesh, int32 Face, int32 Local)
        {
            const TSpan<const uint32> Loop = Mesh.FaceVertices(Face);
            const int32 Count = Loop.Num();
            const FVector3& P = Mesh.Positions[Loop[Local]];
            const FVector3 ToPrev = Mesh.Positions[Loop[(Local + Count - 1) % Count]] - P;
            const FVector3 ToNext = Mesh.Positions[Loop[(Local + 1) % Count]] - P;
            const float Lengths = Math::Length(ToPrev) * Math::Length(ToNext);
            if (Lengths < 1e-20f)
            {
                return 0.0f;
            }
            return Math::Acos(Math::Clamp(Math::Dot(ToPrev, ToNext) / Lengths, -1.0f, 1.0f));
        }

        struct FRenderCorner
        {
            int32  Vertex;
            uint32 UBits;
            uint32 VBits;
            int32  Corner;
        };
    }

    void ModelMeshBuild::TriangulateFaces(const SPolyMesh& Mesh, TVector<uint32>& OutCornerTriangles, TVector<int32>* OutTriangleFaces)
    {
        OutCornerTriangles.Reset();
        if (OutTriangleFaces != nullptr)
        {
            OutTriangleFaces->Reset();
        }

        TVector<FVector3> Loop;
        TVector<uint32> Local;
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            Mesh.GatherFacePositions(Face, Loop);
            Local.Reset();
            PolyGeometry::TriangulatePolygon(Loop, Local);

            const uint32 Start = Mesh.FaceStart(Face);
            for (uint32 Index : Local)
            {
                OutCornerTriangles.Add(Start + Index);
            }
            if (OutTriangleFaces != nullptr)
            {
                for (int32 Tri = 0; Tri < Local.Num() / 3; ++Tri)
                {
                    OutTriangleFaces->Add(Face);
                }
            }
        }
    }

    FVector2 ModelMeshBuild::PlanarUV(const FVector3& Position, const FVector3& N, float UVScale)
    {
        const FVector3 Tangent = Math::Abs(N.y) > 0.99f
                               ? FVector3(1.0f, 0.0f, 0.0f)
                               : Math::Normalize(Math::Cross(FVector3(0.0f, 1.0f, 0.0f), N));
        const FVector3 Bitangent = Math::Cross(N, Tangent);
        const float InvScale = 1.0f / Math::Max(UVScale, 0.001f);
        return FVector2(Math::Dot(Position, Tangent) * InvScale, Math::Dot(Position, Bitangent) * InvScale);
    }

    void ModelMeshBuild::ComputeCornerNormals(const SPolyMesh& Mesh, float SmoothAngleDegrees, TVector<FVector3>& OutNormals)
    {
        const int32 CornerCount = Mesh.NumCorners();
        TVector<FVector3> FaceNormals;
        FaceNormals.SetNum(Mesh.NumFaces());
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            FaceNormals[Face] = Mesh.FaceNormal(Face);
        }

        FPolyTopology Topology;
        Topology.Build(Mesh);

        const float SmoothCos = Math::Cos(Math::Radians(Math::Clamp(SmoothAngleDegrees, 0.0f, 180.0f)));
        FCornerSets Sets(CornerCount);
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            const TSpan<const uint32> Loop = Mesh.FaceVertices(Face);
            const uint32 Start = Mesh.FaceStart(Face);
            for (int32 k = 0; k < Loop.Num(); ++k)
            {
                const int32 Edge = Topology.CornerEdges[Start + k];
                const int32 Other = Topology.OtherFace(Edge, Face);
                if (Other <= Face)
                {
                    continue;
                }

                const uint32 A = Loop[k];
                const uint32 B = Loop[(k + 1) % Loop.Num()];
                if (Mesh.IsHardEdge(A, B) || Math::Dot(FaceNormals[Face], FaceNormals[Other]) < SmoothCos - 1e-5f)
                {
                    continue;
                }

                const int32 OtherA = CornerAtVertex(Mesh, Other, A);
                const int32 OtherB = CornerAtVertex(Mesh, Other, B);
                if (OtherA >= 0 && OtherB >= 0)
                {
                    Sets.Join((int32)(Start + k), OtherA);
                    Sets.Join((int32)(Start + (k + 1) % Loop.Num()), OtherB);
                }
            }
        }

        TVector<FVector3> Sums;
        Sums.SetNum(CornerCount, FVector3(0.0f));
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            const uint32 Start = Mesh.FaceStart(Face);
            for (int32 k = 0; k < Mesh.FaceSize(Face); ++k)
            {
                Sums[Sets.Find((int32)(Start + k))] += FaceNormals[Face] * CornerAngle(Mesh, Face, k);
            }
        }

        OutNormals.SetNum(CornerCount);
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            const uint32 Start = Mesh.FaceStart(Face);
            for (int32 k = 0; k < Mesh.FaceSize(Face); ++k)
            {
                const FVector3& Sum = Sums[Sets.Find((int32)(Start + k))];
                const float Length = Math::Length(Sum);
                OutNormals[Start + k] = Length > 1e-12f ? Sum / Length : FaceNormals[Face];
            }
        }
    }

    void ModelMeshBuild::BuildRender(const SPolyMesh& Mesh, float SmoothAngleDegrees, float UVScale, FDynamicMeshBuildData& Out)
    {
        Out = FDynamicMeshBuildData();
        if (Mesh.IsEmpty() || !Mesh.IsValid())
        {
            return;
        }

        TVector<FVector3> CornerNormals;
        ComputeCornerNormals(Mesh, SmoothAngleDegrees, CornerNormals);

        const int32 CornerCount = Mesh.NumCorners();
        TVector<FVector2> CornerUVs;
        CornerUVs.SetNum(CornerCount);
        for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
        {
            const uint32 Start = Mesh.FaceStart(Face);
            const TSpan<const uint32> Loop = Mesh.FaceVertices(Face);
            if (Mesh.HasAutoUV(Face))
            {
                const FVector3 N = Mesh.FaceNormal(Face);
                for (int32 k = 0; k < Loop.Num(); ++k)
                {
                    CornerUVs[Start + k] = PlanarUV(Mesh.Positions[Loop[k]], N, UVScale);
                }
            }
            else
            {
                for (int32 k = 0; k < Loop.Num(); ++k)
                {
                    CornerUVs[Start + k] = Mesh.CornerUVs[Start + k];
                }
            }
        }

        // Corners weld when they share a vertex, a normal and a UV, so seams and hard edges split and nothing else does.
        TVector<FRenderCorner> Keys;
        Keys.Reserve(CornerCount);
        for (int32 Corner = 0; Corner < CornerCount; ++Corner)
        {
            FRenderCorner& Key = Keys.AddDefaultedGetRef();
            Key.Vertex = (int32)Mesh.Corners[Corner];
            Key.Corner = Corner;
            std::memcpy(&Key.UBits, &CornerUVs[Corner].x, sizeof(uint32));
            std::memcpy(&Key.VBits, &CornerUVs[Corner].y, sizeof(uint32));
        }

        const auto SameNormal = [&](int32 A, int32 B) { return Math::Dot(CornerNormals[A], CornerNormals[B]) > 0.99999f; };
        Algo::Sort(Keys, [](const FRenderCorner& A, const FRenderCorner& B)
        {
            if (A.Vertex != B.Vertex) { return A.Vertex < B.Vertex; }
            if (A.UBits != B.UBits) { return A.UBits < B.UBits; }
            if (A.VBits != B.VBits) { return A.VBits < B.VBits; }
            return A.Corner < B.Corner;
        });

        TVector<uint32> RenderVertexOfCorner;
        RenderVertexOfCorner.SetNum(CornerCount, 0u);
        for (int32 i = 0; i < Keys.Num(); ++i)
        {
            const FRenderCorner& Key = Keys[i];
            int32 Match = -1;
            for (int32 j = i - 1; j >= 0; --j)
            {
                const FRenderCorner& Prior = Keys[j];
                if (Prior.Vertex != Key.Vertex || Prior.UBits != Key.UBits || Prior.VBits != Key.VBits)
                {
                    break;
                }
                if (SameNormal(Prior.Corner, Key.Corner))
                {
                    Match = (int32)RenderVertexOfCorner[Prior.Corner];
                    break;
                }
            }

            if (Match < 0)
            {
                Match = Out.Positions.Add(Mesh.Positions[Mesh.Corners[Key.Corner]]);
                Out.Normals.Add(CornerNormals[Key.Corner]);
                Out.UVs.Add(CornerUVs[Key.Corner]);
            }
            RenderVertexOfCorner[Key.Corner] = (uint32)Match;
        }

        TVector<uint32> CornerTriangles;
        TVector<int32> TriangleFaces;
        TriangulateFaces(Mesh, CornerTriangles, &TriangleFaces);

        TVector<int32> TriangleOrder;
        TriangleOrder.SetNum(TriangleFaces.Num());
        Algo::Iota(TriangleOrder, 0);
        Algo::StableSort(TriangleOrder, [&](int32 A, int32 B) { return Mesh.FaceMaterials[TriangleFaces[A]] < Mesh.FaceMaterials[TriangleFaces[B]]; });

        Out.Indices.Reserve(CornerTriangles.Num());
        for (int32 Order = 0; Order < TriangleOrder.Num(); ++Order)
        {
            const int32 Tri = TriangleOrder[Order];
            const int32 Slot = (int32)Mesh.FaceMaterials[TriangleFaces[Tri]];
            if (Out.Sections.IsEmpty() || Out.Sections.Last().MaterialSlot != Slot)
            {
                Out.Sections.Add(FDynamicMeshSection{ Slot, Out.Indices.Num(), 0 });
            }

            for (int32 k = 0; k < 3; ++k)
            {
                Out.Indices.Add(RenderVertexOfCorner[CornerTriangles[Tri * 3 + k]]);
            }
            Out.Sections.Last().IndexCount += 3;
        }
    }

    void ModelMeshBuild::BuildCollision(const SPolyMesh& Mesh, TVector<FVector3>& OutPositions, TVector<uint32>& OutIndices)
    {
        OutPositions.Reset();
        OutIndices.Reset();
        if (Mesh.IsEmpty() || !Mesh.IsValid())
        {
            return;
        }

        TVector<uint32> CornerTriangles;
        TriangulateFaces(Mesh, CornerTriangles);

        OutPositions = Mesh.Positions;
        OutIndices.Reserve(CornerTriangles.Num());
        for (uint32 Corner : CornerTriangles)
        {
            OutIndices.Add(Mesh.Corners[Corner]);
        }
    }
}
