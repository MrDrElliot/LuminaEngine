#include "ModelingPicking.h"

#include "Modeling/ModelMeshBuild.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"

namespace Lumina
{
    namespace
    {
        constexpr float kVertexPickPixels = 12.0f;
        constexpr float kEdgePickPixels   = 8.0f;

        FVector3 TransformPoint(const FMatrix4& M, const FVector3& P)
        {
            const FVector4 R = M * FVector4(P, 1.0f);
            return FVector3(R.x, R.y, R.z);
        }

        bool RayTriangle(const FVector3& Origin, const FVector3& Dir, const FVector3& A, const FVector3& B, const FVector3& C, float& OutT)
        {
            const FVector3 E1 = B - A;
            const FVector3 E2 = C - A;
            const FVector3 P = Math::Cross(Dir, E2);
            const float Det = Math::Dot(E1, P);
            if (Math::Abs(Det) < 1e-12f)
            {
                return false;
            }
            const float InvDet = 1.0f / Det;
            const FVector3 S = Origin - A;
            const float U = Math::Dot(S, P) * InvDet;
            if (U < 0.0f || U > 1.0f)
            {
                return false;
            }
            const FVector3 Q = Math::Cross(S, E1);
            const float V = Math::Dot(Dir, Q) * InvDet;
            if (V < 0.0f || U + V > 1.0f)
            {
                return false;
            }
            OutT = Math::Dot(E2, Q) * InvDet;
            return OutT > 0.0f;
        }

        float DistanceSq(ImVec2 A, ImVec2 B)
        {
            const float X = A.x - B.x;
            const float Y = A.y - B.y;
            return X * X + Y * Y;
        }

        // Screen distance from P to segment AB, and where along it the closest point sits.
        float SegmentDistance(ImVec2 P, ImVec2 A, ImVec2 B, float& OutT)
        {
            const float Dx = B.x - A.x;
            const float Dy = B.y - A.y;
            const float LengthSq = Dx * Dx + Dy * Dy;
            OutT = LengthSq > 1e-6f ? Math::Clamp(((P.x - A.x) * Dx + (P.y - A.y) * Dy) / LengthSq, 0.0f, 1.0f) : 0.0f;
            const ImVec2 Closest(A.x + Dx * OutT, A.y + Dy * OutT);
            return std::sqrt(DistanceSq(P, Closest));
        }

        bool Inside(ImVec2 P, ImVec2 Min, ImVec2 Max)
        {
            return P.x >= Min.x && P.x <= Max.x && P.y >= Min.y && P.y <= Max.y;
        }
    }

    FModelingPickMesh::FModelingPickMesh(const SPolyMesh& InMesh, const FMatrix4& InLocalToWorld)
        : Mesh(InMesh)
        , LocalToWorld(InLocalToWorld)
    {
        World.Reserve(Mesh.NumVertices());
        for (const FVector3& P : Mesh.Positions)
        {
            World.Add(TransformPoint(LocalToWorld, P));
        }
        ModelMeshBuild::TriangulateFaces(Mesh, Triangles, &TriangleFaces);
    }

    bool FModelingPickMesh::Raycast(const FVector3& Origin, const FVector3& Direction, float& OutDistance, int32& OutFace) const
    {
        bool bHit = false;
        OutDistance = FLT_MAX;
        for (int32 Tri = 0; Tri + 2 < Triangles.Num(); Tri += 3)
        {
            float T = 0.0f;
            const FVector3& A = World[Mesh.Corners[Triangles[Tri]]];
            const FVector3& B = World[Mesh.Corners[Triangles[Tri + 1]]];
            const FVector3& C = World[Mesh.Corners[Triangles[Tri + 2]]];
            if (RayTriangle(Origin, Direction, A, B, C, T) && T < OutDistance)
            {
                OutDistance = T;
                OutFace = TriangleFaces[Tri / 3];
                bHit = true;
            }
        }
        return bHit;
    }

    bool FModelingPickMesh::IsVisible(const FVisualizerView& View, const FVector3& WorldPoint) const
    {
        const FVector3 Origin = View.bOrthographic ? WorldPoint - View.CameraForward * 1e4f : View.CameraLocation;
        const FVector3 ToPoint = WorldPoint - Origin;
        const float Distance = Math::Length(ToPoint);
        if (Distance < 1e-5f)
        {
            return true;
        }
        float Hit = 0.0f;
        int32 Face = -1;
        const float Tolerance = Math::Max(Distance * 1e-3f, View.WorldPerPixelAt(WorldPoint) * 2.0f);
        return !Raycast(Origin, ToPoint / Distance, Hit, Face) || Hit >= Distance - Tolerance;
    }

    FModelingHit FModelingPickMesh::Pick(const FVisualizerView& View, ImVec2 Mouse, EPolyElement Kind, bool bXRay) const
    {
        FModelingHit Result;
        Result.Kind = Kind;

        FVector3 RayOrigin, RayDir;
        View.ScreenToRay(Mouse, RayOrigin, RayDir);
        float SurfaceDistance = 0.0f;
        int32 SurfaceFace = -1;
        const bool bSurface = Raycast(RayOrigin, RayDir, SurfaceDistance, SurfaceFace);
        if (bSurface)
        {
            Result.WorldPoint = RayOrigin + RayDir * SurfaceDistance;
        }

        if (Kind == EPolyElement::Face)
        {
            Result.bValid = bSurface;
            Result.Face = SurfaceFace;
            return Result;
        }

        if (Kind == EPolyElement::Vertex)
        {
            float Best = kVertexPickPixels * kVertexPickPixels;
            for (int32 Vertex = 0; Vertex < World.Num(); ++Vertex)
            {
                ImVec2 Screen;
                if (!View.WorldToScreen(World[Vertex], Screen))
                {
                    continue;
                }
                const float D = DistanceSq(Screen, Mouse);
                if (D < Best && (bXRay || IsVisible(View, World[Vertex])))
                {
                    Best = D;
                    Result.Vertex = (uint32)Vertex;
                    Result.bValid = true;
                }
            }
            return Result;
        }

        float Best = kEdgePickPixels;
        for (const uint64 Key : PolyOps::AllEdges(Mesh))
        {
            const uint32 A = SPolyMesh::EdgeLow(Key);
            const uint32 B = SPolyMesh::EdgeHigh(Key);
            ImVec2 SA, SB;
            if (!View.WorldToScreen(World[A], SA) || !View.WorldToScreen(World[B], SB))
            {
                continue;
            }
            float T = 0.0f;
            const float D = SegmentDistance(Mouse, SA, SB, T);
            if (D < Best && (bXRay || IsVisible(View, Math::Lerp(World[A], World[B], T))))
            {
                Best = D;
                Result.Edge = Key;
                Result.bValid = true;
            }
        }
        return Result;
    }

    void FModelingPickMesh::Marquee(const FVisualizerView& View, ImVec2 Min, ImVec2 Max, EPolyElement Kind, bool bXRay, FPolySelection& Out) const
    {
        const auto Accept = [&](const FVector3& P)
        {
            ImVec2 Screen;
            return View.WorldToScreen(P, Screen) && Inside(Screen, Min, Max) && (bXRay || IsVisible(View, P));
        };

        switch (Kind)
        {
            case EPolyElement::Vertex:
                for (int32 Vertex = 0; Vertex < World.Num(); ++Vertex)
                {
                    if (Accept(World[Vertex]))
                    {
                        Out.Vertices.Add((uint32)Vertex);
                    }
                }
                break;
            case EPolyElement::Edge:
                for (const uint64 Key : PolyOps::AllEdges(Mesh))
                {
                    if (Accept(Math::Lerp(World[SPolyMesh::EdgeLow(Key)], World[SPolyMesh::EdgeHigh(Key)], 0.5f)))
                    {
                        Out.Edges.Add(Key);
                    }
                }
                break;
            case EPolyElement::Face:
                for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
                {
                    FVector3 Center(0.0f);
                    for (uint32 Vertex : Mesh.FaceVertices(Face))
                    {
                        Center += World[Vertex];
                    }
                    Center /= (float)Mesh.FaceSize(Face);
                    if (Accept(Center))
                    {
                        Out.Faces.Add(Face);
                    }
                }
                break;
        }
        Out.Normalize();
    }
}
