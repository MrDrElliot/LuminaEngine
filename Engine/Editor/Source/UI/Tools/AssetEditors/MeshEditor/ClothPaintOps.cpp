#include "EditorPCH.h"
#include "ClothPaintOps.h"

#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Animation/Pose.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/PhysicsAsset/PhysicsAsset.h"
#include "Containers/Algorithm.h"
#include "Renderer/MeshData.h"
#include "Renderer/SkeletonResource.h"

namespace Lumina
{
    namespace
    {
        // At full strength in the middle of the brush.
        constexpr float kPaintPerSecond = 12.0f;

        // How much of a new cloth mesh its top edge holds, as a part of its height.
        constexpr float kHungEdge = 0.02f;

        // Bones that move less skin than this get no body, nor do those as thin as a finger is on a person.
        constexpr int32 kMinBodySkin   = 12;
        constexpr float kMinBodyRadius = 0.006f;

        // The direction the points are spread along the most.
        FVector3 LongestAxis(TSpan<const FVector3> Points, const FVector3& Middle)
        {
            FMatrix3 Spread(0.0f);
            FVector3 Farthest(0.0f, 1.0e-6f, 0.0f);
            for (const FVector3& P : Points)
            {
                const FVector3 Out = P - Middle;
                for (int32 i = 0; i < 3; ++i)
                {
                    Spread[i] += Out * Out[i];
                }
                Farthest = Math::LengthSquared(Out) > Math::LengthSquared(Farthest) ? Out : Farthest;
            }

            constexpr int32 kIterations = 24;
            FVector3 Axis = Math::Normalize(Farthest);
            for (int32 i = 0; i < kIterations; ++i)
            {
                const FVector3 Next = Spread * Axis;
                Axis = Math::Length(Next) > 0.0f ? Math::Normalize(Next) : Axis;
            }
            return Axis;
        }

        // A capsule that lies in the skin rather than around it, so cloth rests where it was modeled to.
        SPhysicsBodySetup FitCapsule(TSpan<const FVector3> Skin)
        {
            FVector3 Middle(0.0f);
            for (const FVector3& P : Skin)
            {
                Middle += P / static_cast<float>(Skin.Num());
            }

            const FVector3 Axis = LongestAxis(Skin, Middle);
            float Low = 0.0f, High = 0.0f;
            TVector<float> FromAxis;
            for (const FVector3& P : Skin)
            {
                const float Along = Math::Dot(P - Middle, Axis);
                Low    = Math::Min(Low, Along);
                High   = Math::Max(High, Along);
                FromAxis.Add(Math::Length(P - Middle - Axis * Along));
            }

            // Three quarters of the way up, past the caps at its ends that draw in toward the axis.
            Algo::Sort(FromAxis);
            const float Radius = FromAxis[FromAxis.Num() * 3 / 4];

            SPhysicsBodySetup Body;
            Body.Radius            = Radius;
            Body.HalfHeight        = Math::Max((High - Low) * 0.5f - Radius, 0.0f);
            Body.TranslationOffset = Middle + Axis * ((High + Low) * 0.5f);
            Body.RotationOffset    = Math::Degrees(Math::EulerAngles(Math::RotationBetween(FVector3(0.0f, 1.0f, 0.0f), Axis)));
            return Body;
        }

        TSpan<const uint32> VerticesOf(const FSkinnedSurface& Surface, uint32 Point)
        {
            const uint32 First = Surface.PointStart[Point];
            return TSpan<const uint32>(Surface.PointVertices.GetData() + First, Surface.PointStart[Point + 1u] - First);
        }

        TSpan<const uint32> NeighborsOf(const FSkinnedSurface& Surface, uint32 Point)
        {
            const uint32 First = Surface.NeighborStart[Point];
            return TSpan<const uint32>(Surface.Neighbors.GetData() + First, Surface.NeighborStart[Point + 1u] - First);
        }

        void SetPoint(FClothMap& Map, const FSkinnedSurface& Surface, uint32 Point, uint8 Looseness, uint32 Piece)
        {
            for (const uint32 Vertex : VerticesOf(Surface, Point))
            {
                Map.Looseness[Vertex] = Looseness;
                Map.Pieces[Vertex]    = static_cast<uint8>(Piece);
            }
        }

        uint8 PackLooseness(float Looseness)
        {
            return static_cast<uint8>(Math::RoundToInt(Math::Saturate(Looseness) * 255.0f));
        }

        FVector3 DirectionOf(ClothOps::EEdge Edge)
        {
            switch (Edge)
            {
            case ClothOps::EEdge::Bottom: return FVector3(0.0f, -1.0f, 0.0f);
            case ClothOps::EEdge::Left:   return FVector3(-1.0f, 0.0f, 0.0f);
            case ClothOps::EEdge::Right:  return FVector3(1.0f, 0.0f, 0.0f);
            case ClothOps::EEdge::Front:  return FVector3(0.0f, 0.0f, 1.0f);
            case ClothOps::EEdge::Back:   return FVector3(0.0f, 0.0f, -1.0f);
            default:                      return FVector3(0.0f, 1.0f, 0.0f);
            }
        }
    }

    FClothStroke::FClothStroke(const FSkinnedSurface& InSurface, const FClothMap& Map, uint32 InPiece, const FClothBrushSettings& InSettings)
        : Surface(InSurface)
        , Settings(InSettings)
        , Piece(InPiece)
    {
        const int32 NumPoints = static_cast<int32>(Surface.NumPoints());
        Looseness.SetNum(NumPoints);
        Pieces.SetNum(NumPoints);
        Touched.SetNum(NumPoints, 0);
        Reached.SetNum(NumPoints, 0.0f);
        for (int32 Point = 0; Point < NumPoints; ++Point)
        {
            const uint32 Vertex = Surface.PointVertices[Surface.PointStart[Point]];
            Looseness[Point] = Map.Looseness[Vertex] / 255.0f;
            Pieces[Point]    = Map.Pieces[Vertex];
        }
    }

    void FClothStroke::Reach(TSpan<const uint32> From, const FVector3& Center)
    {
        const auto Visit = [&](uint32 Point)
        {
            const float Weight = FTerrainSculptSystem::FalloffWeight(Math::Length(Surface.PointPositions[Point] - Center), Settings.Radius, Settings.Falloff, Settings.Curve);
            if (Weight > Reached[Point])
            {
                if (Reached[Point] == 0.0f)
                {
                    Under.Add(Point);
                }
                Reached[Point] = Weight;
                return true;
            }
            return false;
        };

        TVector<uint32> Open;
        for (const uint32 Point : From)
        {
            // The corners start it even from outside the brush, which may be smaller than the triangle.
            Visit(Point);
            Open.Add(Point);
        }
        for (int32 Next = 0; Next < Open.Num(); ++Next)
        {
            for (const uint32 Neighbor : NeighborsOf(Surface, Open[Next]))
            {
                if (Visit(Neighbor))
                {
                    Open.Add(Neighbor);
                }
            }
        }
    }

    void FClothStroke::Dab(uint32 Triangle, const FVector3& Center, float Seconds)
    {
        uint32 Corners[3];
        uint32 Across[3];
        int32  NumAcross = 0;
        for (uint32 c = 0; c < 3u; ++c)
        {
            Corners[c] = Surface.VertexPoint[Surface.Indices[Triangle + c]];
            const uint32 Mirrored = Surface.MirrorPoint.IsEmpty() ? FSkinnedSurface::kNoPoint : Surface.MirrorPoint[Corners[c]];
            if (Settings.bSymmetric && Mirrored != FSkinnedSurface::kNoPoint)
            {
                Across[NumAcross++] = Mirrored;
            }
        }
        Reach(Corners, Center);
        Reach(TSpan<const uint32>(Across, NumAcross), FSkinnedSurface::Reflect(Center));

        TVector<float> Next(Under.Num(), 0.0f);
        for (int32 i = 0; i < Under.Num(); ++i)
        {
            const uint32 Point = Under[i];
            float Target = Settings.Brush == EClothBrush::Loosen ? Settings.Looseness : 0.0f;
            if (Settings.Brush == EClothBrush::Smooth)
            {
                const TSpan<const uint32> Around = NeighborsOf(Surface, Point);
                for (const uint32 Neighbor : Around)
                {
                    Target += Looseness[Neighbor];
                }
                Target /= static_cast<float>(Math::Max<int32>(static_cast<int32>(Around.Num()), 1));
            }
            // Only Loosen takes cloth away from another piece.
            const bool bTheirs = Pieces[Point] != Piece && Looseness[Point] > 0.0f && Settings.Brush != EClothBrush::Loosen;
            Next[i] = bTheirs ? Looseness[Point] : Math::Mix(Looseness[Point], Target, Math::Min(Reached[Point] * Settings.Strength * Seconds * kPaintPerSecond, 1.0f));
        }
        for (int32 i = 0; i < Under.Num(); ++i)
        {
            const uint32 Point = Under[i];
            // Skin can change hands without getting any looser or tighter.
            const bool bErased = Settings.Brush == EClothBrush::Erase && Pieces[Point] == Piece;
            const bool bTaken  = Settings.Brush == EClothBrush::Loosen && Pieces[Point] != Piece;
            Touched[Point]    |= bErased || bTaken || Looseness[Point] != Next[i] ? 1u : 0u;
            Looseness[Point]   = Next[i];
            Reached[Point]     = 0.0f;
        }
        Under.Reset();
    }

    void FClothStroke::Apply(FClothMap& Map) const
    {
        for (uint32 Point = 0; Point < Surface.NumPoints(); ++Point)
        {
            if (Touched[Point] != 0u)
            {
                const uint8 Packed = PackLooseness(Looseness[Point]);
                SetPoint(Map, Surface, Point, Packed, Settings.Brush == EClothBrush::Erase && Packed == 0u ? FClothMap::kNoPiece : Piece);
            }
        }
    }

    namespace ClothOps
    {
        void FillSlot(FClothMap& Map, const FSkinnedSurface& Surface, int32 Slot, uint32 Piece)
        {
            for (int32 t = 0; t < Surface.TriangleSlots.Num(); ++t)
            {
                for (int32 c = 0; c < 3 && Surface.TriangleSlots[t] == Slot; ++c)
                {
                    SetPoint(Map, Surface, Surface.VertexPoint[Surface.Indices[t * 3 + c]], 255, Piece);
                }
            }
        }

        void HangFrom(FClothMap& Map, const FSkinnedSurface& Surface, uint32 Piece, EEdge Edge, float Held, float Blend)
        {
            const uint32   NumPoints = Surface.NumPoints();
            TVector<uint8> Part(static_cast<int32>(NumPoints), 0);
            for (uint32 Point = 0; Point < NumPoints; ++Point)
            {
                Part[Point] = Map.Pieces[Surface.PointVertices[Surface.PointStart[Point]]] == Piece ? 1u : 0u;
            }

            const FVector3  Toward = DirectionOf(Edge);
            TVector<uint32> Patch;
            for (uint32 First = 0; First < NumPoints; ++First)
            {
                if (Part[First] == 0u)
                {
                    continue;
                }

                Patch.Reset();
                Patch.Add(First);
                Part[First] = 0;
                float Near = -FLT_MAX;
                float Far  = FLT_MAX;
                for (int32 i = 0; i < Patch.Num(); ++i)
                {
                    const float Along = Math::Dot(Surface.PointPositions[Patch[i]], Toward);
                    Near = Math::Max(Near, Along);
                    Far  = Math::Min(Far, Along);
                    for (const uint32 Neighbor : NeighborsOf(Surface, Patch[i]))
                    {
                        if (Part[Neighbor] != 0u)
                        {
                            Part[Neighbor] = 0;
                            Patch.Add(Neighbor);
                        }
                    }
                }

                const float Length = Math::Max(Near - Far, 1.0e-6f);
                for (const uint32 Point : Patch)
                {
                    // A hair past the held part, so the edge itself is pinned even when nothing else is.
                    const float From = (Near - Math::Dot(Surface.PointPositions[Point], Toward)) / Length - Held - 1.0e-4f;
                    SetPoint(Map, Surface, Point, PackLooseness(Math::SmoothStep(0.0f, Math::Max(Blend, 1.0e-4f), From)), Piece);
                }
            }
        }

        bool BuildClothMesh(const CMesh& Source, CSkeletalMesh& Mesh, CSkeleton& Skeleton)
        {
            const FMeshResource*      Resource = Source.TryGetMeshResource();
            TUniquePtr<FMeshResource> Geometry = Resource != nullptr ? MakeOneBoneMesh(*Resource) : nullptr;
            if (Geometry == nullptr)
            {
                return false;
            }

            TUniquePtr<FSkeletonResource> Bones = MakeUnique<FSkeletonResource>();
            Bones->Name = Skeleton.GetName();
            Bones->Bones.Add({ FName("Root"), Constants::kIndexNone, FMatrix4::Identity(), FMatrix4::Identity() });
            Bones->BoneNameToIndex[FName("Root")] = 0;
            Skeleton.SetSkeletonResource(Move(Bones));
            Skeleton.PreviewMesh = &Mesh;

            const FSkinnedSurface Surface(*Geometry);
            SClothSettings Settings;
            Settings.Name = FName("Cloth");
            FClothMap Map;
            Map.Resize(Surface.NumVertices());
            Map.Budgets.Add(static_cast<uint16>(Settings.MaxParticles));
            Algo::Fill(Map.Pieces, uint8(0));
            HangFrom(Map, Surface, 0u, EEdge::Top, kHungEdge, kHungEdge);
            Geometry->Name = Mesh.GetName();
            if (!PaintCloth(*Geometry, Move(Map)))
            {
                return false;
            }

            Mesh.ClothPieces = { Settings };
            Mesh.Skeleton    = &Skeleton;
            Mesh.Materials   = Source.Materials;
            Mesh.SetJointIndicesSkeleton(&Skeleton);
            Mesh.SetMeshResource(Move(Geometry));
            return true;
        }

        TVector<SPhysicsBodySetup> FitBody(const FSkinnedSurface& Surface, const FClothMap& Map, const FSkeletonResource& Skeleton)
        {
            TVector<TVector<FVector3>> SkinOfBone;
            SkinOfBone.SetNum(Skeleton.HasBindGlobalMatrices() ? Skeleton.GetNumBones() : 0);
            for (uint32 v = 0; v < Surface.NumVertices(); ++v)
            {
                if (Map.Pieces.IsValidIndex(v) && Map.Pieces[v] != FClothMap::kNoPiece)
                {
                    continue;
                }
                int32 Strongest = 0;
                for (int32 i = 1; i < 4; ++i)
                {
                    Strongest = Surface.Weights[v][i] > Surface.Weights[v][Strongest] ? i : Strongest;
                }
                const int32 Bone = Surface.Joints[v][Strongest];
                if (SkinOfBone.IsValidIndex(Bone))
                {
                    SkinOfBone[Bone].Add(Surface.Positions[v]);
                }
            }

            TVector<SPhysicsBodySetup> Bodies;
            for (int32 Bone = 0; Bone < SkinOfBone.Num(); ++Bone)
            {
                TVector<FVector3>& Skin = SkinOfBone[Bone];
                if (Skin.Num() < kMinBodySkin)
                {
                    continue;
                }

                // A body sits in its bone's frame without the bone's scale.
                FVector3 Position, Scale;
                FQuat    Rotation;
                AnimPose::DecomposeTRS(Skeleton.BindGlobalMatrices[Bone], Position, Rotation, Scale);
                const FQuat ToBone = Math::Inverse(Rotation);
                for (FVector3& P : Skin)
                {
                    P = ToBone * (P - Position);
                }

                SPhysicsBodySetup Body = FitCapsule(Skin);
                if (Body.Radius >= Surface.Size * kMinBodyRadius)
                {
                    Body.BoneName = Skeleton.GetBone(Bone).Name;
                    Bodies.Add(Move(Body));
                }
            }

            Algo::StableSort(Bodies, [](const SPhysicsBodySetup& A, const SPhysicsBodySetup& B)
            {
                return A.Radius * (A.Radius + A.HalfHeight) > B.Radius * (B.Radius + B.HalfHeight);
            });
            Bodies.SetNum(Math::Min(Bodies.Num(), CLOTH_MAX_COLLIDERS));
            return Bodies;
        }
    }
}
