#include "RuntimePCH.h"
#include "MeshCarve.h"

#include "Containers/Algorithm.h"
#include "Core/Math/AABB.h"
#include "Core/Math/Math.h"
#include "World/Entity/Components/DynamicMeshComponent.h"

namespace Lumina::MeshCarve
{
    namespace
    {
        constexpr float kFlat = 0.94f;
        constexpr float kSamePlane = 0.012f;
        constexpr float kSmallestArea = 1.0e-8f;
        constexpr int32 kSurroundSides = 6;
        constexpr int32 kReachSteps = 12;

        struct FCorner
        {
            FVector3 Position = FVector3(0.0f);
            FVector3 Normal = FVector3(0.0f, 1.0f, 0.0f);
            FVector2 UV = FVector2(0.0f);
            FVector4 Color = FVector4(1.0f);
        };

        FCorner Between(const FCorner& A, const FCorner& B, float T)
        {
            return FCorner{ Math::Mix(A.Position, B.Position, T), Math::Mix(A.Normal, B.Normal, T), Math::Mix(A.UV, B.UV, T), Math::Mix(A.Color, B.Color, T) };
        }

        // A convex polygon, which a triangle stays under every split.
        struct FPolygon
        {
            static constexpr int32 kMost = 24;

            FCorner Corners[kMost];
            int32 Count = 0;

            void Add(const FCorner& Corner)
            {
                if (Count < kMost)
                {
                    Corners[Count++] = Corner;
                }
            }
        };

        // Splits along Dot(Normal, P) = Distance into what lies below it and what lies above.
        void Split(const FPolygon& In, const FVector3& Normal, float Distance, FPolygon& Below, FPolygon& Above)
        {
            constexpr float kOnPlane = 1.0e-5f;
            Below.Count = 0;
            Above.Count = 0;
            for (int32 Index = 0; Index < In.Count; ++Index)
            {
                const FCorner& A = In.Corners[Index];
                const FCorner& B = In.Corners[(Index + 1) % In.Count];
                const float Da = Math::Dot(Normal, A.Position) - Distance;
                const float Db = Math::Dot(Normal, B.Position) - Distance;
                if (Da <= kOnPlane)
                {
                    Below.Add(A);
                }
                if (Da >= -kOnPlane)
                {
                    Above.Add(A);
                }
                if ((Da < -kOnPlane && Db > kOnPlane) || (Da > kOnPlane && Db < -kOnPlane))
                {
                    const FCorner Middle = Between(A, B, Da / (Da - Db));
                    Below.Add(Middle);
                    Above.Add(Middle);
                }
            }
        }

        float AreaOf(const FPolygon& Polygon)
        {
            FVector3 Sum(0.0f);
            for (int32 Index = 2; Index < Polygon.Count; ++Index)
            {
                Sum += Math::Cross(Polygon.Corners[Index - 1].Position - Polygon.Corners[0].Position, Polygon.Corners[Index].Position - Polygon.Corners[0].Position);
            }
            return Math::Length(Sum) * 0.5f;
        }

        bool IsEmpty(const FPolygon& Polygon)
        {
            return Polygon.Count < 3 || AreaOf(Polygon) < kSmallestArea;
        }

        // The planes of a cut, worked out once for every triangle it meets.
        struct FKnife
        {
            struct FSector
            {
                FVector3 First;
                FVector3 Last;
                FVector3 Outer;
                float OuterDistance = 0.0f;
            };

            explicit FKnife(const FCut& InCut)
                : Cut(InCut)
                , Widest(InCut.Widest())
            {
                const FVector3 Up = Math::Cross(Cut.Into, Cut.Across);
                for (int32 Side = 0; Side < kSurroundSides; ++Side)
                {
                    const float Angle = Math::TwoPi<float>() * float(Side) / float(kSurroundSides);
                    Around[Side] = Cut.Across * Math::Cos(Angle) + Up * Math::Sin(Angle);
                }
                const int32 Spokes = Cut.Reach.Num();
                Sectors.Reserve(Spokes);
                for (int32 Index = 0; Index < Spokes; ++Index)
                {
                    const int32 Next = (Index + 1) % Spokes;
                    const FVector3 A = Cut.Spoke(Index);
                    const FVector3 B = Cut.Spoke(Next);
                    const FVector3 Edge = B * Cut.Reach[Next] - A * Cut.Reach[Index];
                    FSector Sector;
                    Sector.First = -Math::Cross(Cut.Into, A);
                    Sector.Last = Math::Cross(Cut.Into, B);
                    // A sector with no reach at all takes nothing, which a plane everything lies beyond says.
                    const FVector3 Outward = Math::Cross(Edge, Cut.Into);
                    const float Length = Math::Length(Outward);
                    Sector.Outer = Length > 1.0e-6f ? Outward * (1.0f / Length) : FVector3(0.0f);
                    Sector.OuterDistance = Length > 1.0e-6f ? Math::Dot(Sector.Outer, Cut.Center + A * Cut.Reach[Index]) : -1.0f;
                    Sectors.Add(Sector);
                }
                const FVector3 Wide(Widest * 1.2f);
                for (const float Depth : { Cut.From, Cut.To })
                {
                    const FVector3 Middle = Cut.Center + Cut.Into * Depth;
                    Min = Math::Min(Min, Middle - Wide);
                    Max = Math::Max(Max, Middle + Wide);
                }
            }

            [[nodiscard]] bool MayMeet(const FVector3& A, const FVector3& B, const FVector3& C) const
            {
                const FVector3 Low = Math::Min(Math::Min(A, B), C);
                const FVector3 High = Math::Max(Math::Max(A, B), C);
                return Low.x <= Max.x && High.x >= Min.x && Low.y <= Max.y && High.y >= Min.y && Low.z <= Max.z && High.z >= Min.z;
            }

            // Emits what is left of a triangle, or returns false when the cut takes nothing off it.
            template<typename TEmit>
            bool Apply(const FPolygon& Triangle, TEmit&& Emit) const
            {
                FPolygon Kept[kSurroundSides + 2];
                int32 KeptCount = 0;
                FPolygon Rest = Triangle;
                FPolygon Below;
                FPolygon Above;
                const auto Trim = [&](const FVector3& Normal, float Distance)
                {
                    Split(Rest, Normal, Distance, Below, Above);
                    if (!IsEmpty(Above))
                    {
                        Kept[KeptCount++] = Above;
                    }
                    Rest = Below;
                    return !IsEmpty(Rest);
                };
                const float At = Math::Dot(Cut.Into, Cut.Center);
                if (!Trim(-Cut.Into, -(At + Cut.From)) || !Trim(Cut.Into, At + Cut.To))
                {
                    return false;
                }
                for (const FVector3& Side : Around)
                {
                    if (!Trim(Side, Math::Dot(Side, Cut.Center) + Widest))
                    {
                        return false;
                    }
                }
                TVector<FPolygon> Outside;
                bool bTaken = false;
                for (const FSector& Sector : Sectors)
                {
                    FPolygon Slice;
                    Split(Rest, Sector.First, Math::Dot(Sector.First, Cut.Center), Below, Above);
                    Split(Below, Sector.Last, Math::Dot(Sector.Last, Cut.Center), Slice, Above);
                    if (IsEmpty(Slice))
                    {
                        continue;
                    }
                    Split(Slice, Sector.Outer, Sector.OuterDistance, Below, Above);
                    bTaken |= !IsEmpty(Below);
                    if (!IsEmpty(Above))
                    {
                        Outside.Add(Above);
                    }
                }
                if (!bTaken)
                {
                    return false;
                }
                for (int32 Index = 0; Index < KeptCount; ++Index)
                {
                    Emit(Kept[Index]);
                }
                for (const FPolygon& Polygon : Outside)
                {
                    Emit(Polygon);
                }
                return true;
            }

            const FCut& Cut;
            float Widest = 0.0f;
            FVector3 Around[kSurroundSides];
            TVector<FSector> Sectors;
            FVector3 Min = FVector3(FLT_MAX);
            FVector3 Max = FVector3(-FLT_MAX);
        };

        FVector4 Unpack(uint32 Color)
        {
            return FVector4(float(Color & 0xFFu), float((Color >> 8) & 0xFFu), float((Color >> 16) & 0xFFu), float(Color >> 24)) * (1.0f / 255.0f);
        }

        uint32 Pack(const FVector4& Color)
        {
            const auto Byte = [](float Value) { return uint32(Math::Saturate(Value) * 255.0f + 0.5f); };
            return Byte(Color.x) | (Byte(Color.y) << 8) | (Byte(Color.z) << 16) | (Byte(Color.w) << 24);
        }

        // Every triangle of a lining, wound to face into the cut.
        template<typename TEmit>
        void ForEachLining(const FCut& Cut, const FLining& Lining, TEmit&& Emit)
        {
            const int32 Spokes = Cut.Reach.Num();
            const auto Point = [&](int32 Ring, int32 Index) { return Cut.PointAt(Index, Lining.Rings[Ring].Reach[Index % Spokes], Lining.Rings[Ring].Depth); };
            for (int32 Index = 0; Index < Spokes; ++Index)
            {
                const int32 Next = (Index + 1) % Spokes;
                for (int32 Ring = 0; Ring + 1 < Lining.Rings.Num(); ++Ring)
                {
                    const uint32 Upper = Lining.Rings[Ring].Color;
                    const uint32 Lower = Lining.Rings[Ring + 1].Color;
                    Emit(Point(Ring, Index), Point(Ring + 1, Next), Point(Ring, Next), Upper, Lower, Upper);
                    Emit(Point(Ring, Index), Point(Ring + 1, Index), Point(Ring + 1, Next), Upper, Lower, Lower);
                }
                if (Lining.bFloor && !Lining.Rings.IsEmpty())
                {
                    const int32 Last = Lining.Rings.Num() - 1;
                    Emit(Point(Last, Index), Cut.Center + Cut.Into * Lining.FloorDepth, Point(Last, Next), Lining.Rings[Last].Color, Lining.FloorColor, Lining.Rings[Last].Color);
                }
            }
        }

        bool Covers(const FVector3& A, const FVector3& B, const FVector3& C, const FVector3& N, const FVector3& P)
        {
            constexpr float kEdge = -1.0e-4f;
            const auto Side = [&](const FVector3& From, const FVector3& To)
            {
                const FVector3 Edge = To - From;
                return Math::Dot(Math::Cross(Edge, P - From), N) / Math::Max(Math::Length(Edge), 1.0e-6f);
            };
            return Side(A, B) >= kEdge && Side(B, C) >= kEdge && Side(C, A) >= kEdge;
        }
    }

    FVector3 FCut::Spoke(int32 Index) const
    {
        const float Angle = Math::TwoPi<float>() * float(Index) / float(Reach.Num());
        return Across * Math::Cos(Angle) + Math::Cross(Into, Across) * Math::Sin(Angle);
    }

    FVector3 FCut::PointAt(int32 Index, float Distance, float Depth) const
    {
        return Center + Spoke(Index) * Distance + Into * Depth;
    }

    float FCut::Widest() const
    {
        float Out = 0.0f;
        for (const float Distance : Reach)
        {
            Out = Math::Max(Out, Distance);
        }
        return Out;
    }

    float FCut::Mean() const
    {
        float Sum = 0.0f;
        for (const float Distance : Reach)
        {
            Sum += Distance;
        }
        return Reach.IsEmpty() ? 0.0f : Sum / float(Reach.Num());
    }

    void KeepOnSurface(const TVector<FVector3>& Positions, const TVector<uint32>& Indices, FCut& Cut, bool bFarFace)
    {
        constexpr float kInsideEdge = 0.97f;
        const FVector3 Facing = bFarFace ? Cut.Into : -Cut.Into;
        const float Widest = Cut.Widest();
        struct FTriangle
        {
            FVector3 A, B, C, N;
        };
        TVector<FTriangle> Near;
        for (int32 Index = 0; Index + 2 < Indices.Num(); Index += 3)
        {
            const FVector3& A = Positions[Indices[Index]];
            const FVector3& B = Positions[Indices[Index + 1]];
            const FVector3& C = Positions[Indices[Index + 2]];
            if (Math::Abs(Math::Dot(Facing, A - Cut.Center)) > kSamePlane + Widest * (1.0f - kFlat))
            {
                continue;
            }
            const FVector3 Normal = Math::Cross(B - A, C - A);
            const float Length = Math::Length(Normal);
            if (Length < kSmallestArea || Math::Dot(Normal, Facing) < kFlat * Length || Math::Abs(Math::Dot(Normal, Cut.Center - A)) > kSamePlane * Length)
            {
                continue;
            }
            Near.Add(FTriangle{ A, B, C, Normal * (1.0f / Length) });
        }
        for (int32 Index = 0; Index < Cut.Reach.Num(); ++Index)
        {
            const FVector3 Way = Cut.Spoke(Index);
            float Reached = 0.0f;
            for (int32 Step = 1; Step <= kReachSteps; ++Step)
            {
                const float Distance = Cut.Reach[Index] * float(Step) / float(kReachSteps);
                const FVector3 At = Cut.Center + Way * Distance;
                if (!Algo::AnyOf(Near, [&](const FTriangle& Triangle) { return Covers(Triangle.A, Triangle.B, Triangle.C, Triangle.N, At); }))
                {
                    break;
                }
                Reached = Distance;
            }
            Cut.Reach[Index] = Reached >= Cut.Reach[Index] ? Reached : Reached * kInsideEdge;
        }
    }

    TOptional<float> SolidDepth(const TVector<FVector3>& Positions, const TVector<uint32>& Indices, const FVector3& At, const FVector3& Into, float Deepest)
    {
        constexpr float kBeneath = 0.012f;
        float Back = Deepest;
        float Front = Deepest;
        for (int32 Index = 0; Index + 2 < Indices.Num(); Index += 3)
        {
            const FVector3& A = Positions[Indices[Index]];
            const FVector3& B = Positions[Indices[Index + 1]];
            const FVector3& C = Positions[Indices[Index + 2]];
            const FVector3 Normal = Math::Cross(B - A, C - A);
            const float Length = Math::Length(Normal);
            const float Facing = Math::Dot(Normal, Into);
            if (Length < kSmallestArea || Math::Abs(Facing) < 0.3f * Length)
            {
                continue;
            }
            const float Depth = Math::Dot(Normal, A - At) / Facing;
            float& Nearest = Facing > 0.0f ? Back : Front;
            if (Depth > kBeneath && Depth < Nearest && Covers(A, B, C, Normal * (1.0f / Length), At + Into * Depth))
            {
                Nearest = Depth;
            }
        }
        return Back < Deepest && Back <= Front ? TOptional<float>(Back) : TOptional<float>();
    }

    bool Cut(FDynamicMeshBuildData& Mesh, const FCut& InCut)
    {
        const FKnife Knife(InCut);
        const bool bColors = Mesh.Colors.Num() == Mesh.Positions.Num();
        const bool bNormals = Mesh.Normals.Num() == Mesh.Positions.Num();
        const bool bUVs = Mesh.UVs.Num() == Mesh.Positions.Num();
        const auto Corner = [&](uint32 Index)
        {
            return FCorner{ Mesh.Positions[Index], bNormals ? Mesh.Normals[Index] : FVector3(0.0f, 1.0f, 0.0f), bUVs ? Mesh.UVs[Index] : FVector2(0.0f), bColors ? Unpack(Mesh.Colors[Index]) : FVector4(1.0f) };
        };
        const auto Append = [&](const FCorner& Kept)
        {
            const uint32 Index = uint32(Mesh.Positions.Num());
            Mesh.Positions.Add(Kept.Position);
            if (bNormals)
            {
                Mesh.Normals.Add(Math::Normalize(Kept.Normal));
            }
            if (bUVs)
            {
                Mesh.UVs.Add(Kept.UV);
            }
            if (bColors)
            {
                Mesh.Colors.Add(Pack(Kept.Color));
            }
            return Index;
        };
        if (Mesh.Sections.IsEmpty())
        {
            Mesh.Sections.Add(FDynamicMeshSection{ 0, 0, int32(Mesh.Indices.Num()) });
        }
        TVector<uint32> Indices;
        Indices.Reserve(Mesh.Indices.Num());
        bool bAny = false;
        for (FDynamicMeshSection& Section : Mesh.Sections)
        {
            const int32 Start = Indices.Num();
            for (int32 Index = Section.StartIndex; Index + 2 < Section.StartIndex + Section.IndexCount; Index += 3)
            {
                const uint32 A = Mesh.Indices[Index];
                const uint32 B = Mesh.Indices[Index + 1];
                const uint32 C = Mesh.Indices[Index + 2];
                bool bCut = false;
                if (Knife.MayMeet(Mesh.Positions[A], Mesh.Positions[B], Mesh.Positions[C]))
                {
                    FPolygon Triangle;
                    Triangle.Add(Corner(A));
                    Triangle.Add(Corner(B));
                    Triangle.Add(Corner(C));
                    bCut = Knife.Apply(Triangle, [&](const FPolygon& Kept)
                    {
                        const uint32 First = Append(Kept.Corners[0]);
                        uint32 Before = Append(Kept.Corners[1]);
                        for (int32 Vertex = 2; Vertex < Kept.Count; ++Vertex)
                        {
                            const uint32 Here = Append(Kept.Corners[Vertex]);
                            Indices.Add(First);
                            Indices.Add(Before);
                            Indices.Add(Here);
                            Before = Here;
                        }
                    });
                }
                if (!bCut)
                {
                    Indices.Add(A);
                    Indices.Add(B);
                    Indices.Add(C);
                }
                bAny |= bCut;
            }
            Section.StartIndex = Start;
            Section.IndexCount = Indices.Num() - Start;
        }
        Mesh.Indices = Move(Indices);
        return bAny;
    }

    bool Cut(TVector<FVector3>& Positions, TVector<uint32>& Indices, TVector<uint8>& Tags, const FCut& InCut)
    {
        const FKnife Knife(InCut);
        const bool bTags = Tags.Num() * 3 == Indices.Num();
        TVector<uint32> Kept;
        TVector<uint8> KeptTags;
        Kept.Reserve(Indices.Num());
        KeptTags.Reserve(Tags.Num());
        bool bAny = false;
        for (int32 Index = 0; Index + 2 < Indices.Num(); Index += 3)
        {
            const uint8 Tag = bTags ? Tags[Index / 3] : uint8(0);
            const auto Keep = [&](uint32 A, uint32 B, uint32 C)
            {
                Kept.Add(A);
                Kept.Add(B);
                Kept.Add(C);
                if (bTags)
                {
                    KeptTags.Add(Tag);
                }
            };
            bool bCut = false;
            if (Knife.MayMeet(Positions[Indices[Index]], Positions[Indices[Index + 1]], Positions[Indices[Index + 2]]))
            {
                FPolygon Triangle;
                for (int32 Vertex = 0; Vertex < 3; ++Vertex)
                {
                    Triangle.Add(FCorner{ Positions[Indices[Index + Vertex]] });
                }
                bCut = Knife.Apply(Triangle, [&](const FPolygon& Polygon)
                {
                    const uint32 First = uint32(Positions.Num());
                    for (int32 Vertex = 0; Vertex < Polygon.Count; ++Vertex)
                    {
                        Positions.Add(Polygon.Corners[Vertex].Position);
                    }
                    for (int32 Vertex = 2; Vertex < Polygon.Count; ++Vertex)
                    {
                        Keep(First, First + uint32(Vertex) - 1, First + uint32(Vertex));
                    }
                });
            }
            if (!bCut)
            {
                Keep(Indices[Index], Indices[Index + 1], Indices[Index + 2]);
            }
            bAny |= bCut;
        }
        Indices = Move(Kept);
        Tags = Move(KeptTags);
        return bAny;
    }

    void Line(FDynamicMeshBuildData& Mesh, const FCut& InCut, const FLining& Lining, int32 MaterialSlot, float MetersPerTile)
    {
        if (Mesh.Sections.IsEmpty() && !Mesh.Indices.IsEmpty())
        {
            Mesh.Sections.Add(FDynamicMeshSection{ 0, 0, int32(Mesh.Indices.Num()) });
        }
        const int32 Start = Mesh.Indices.Num();
        const bool bColors = Mesh.Colors.Num() == Mesh.Positions.Num();
        const bool bNormals = Mesh.Normals.Num() == Mesh.Positions.Num();
        const bool bUVs = Mesh.UVs.Num() == Mesh.Positions.Num();
        ForEachLining(InCut, Lining, [&](const FVector3& A, const FVector3& B, const FVector3& C, uint32 ColorA, uint32 ColorB, uint32 ColorC)
        {
            const FVector3 Normal = Math::Cross(B - A, C - A);
            const float Length = Math::Length(Normal);
            if (Length < kSmallestArea)
            {
                return;
            }
            const FVector3 N = Normal * (1.0f / Length);
            const bool bLevel = Math::Abs(N.y) > 0.7f;
            const FVector3 U = bLevel ? FVector3(1.0f, 0.0f, 0.0f) : Math::Normalize(FVector3(-N.z, 0.0f, N.x));
            const FVector3 V = bLevel ? FVector3(0.0f, 0.0f, 1.0f) : FVector3(0.0f, -1.0f, 0.0f);
            const FVector3 Corners[] = { A, B, C };
            const uint32 Colors[] = { ColorA, ColorB, ColorC };
            for (int32 Index = 0; Index < 3; ++Index)
            {
                Mesh.Indices.Add(uint32(Mesh.Positions.Num()));
                Mesh.Positions.Add(Corners[Index]);
                if (bNormals)
                {
                    Mesh.Normals.Add(N);
                }
                if (bUVs)
                {
                    Mesh.UVs.Add(FVector2(Math::Dot(Corners[Index], U), Math::Dot(Corners[Index], V)) * (1.0f / MetersPerTile));
                }
                if (bColors)
                {
                    Mesh.Colors.Add(Colors[Index]);
                }
            }
        });
        if (Mesh.Indices.Num() > Start)
        {
            Mesh.Sections.Add(FDynamicMeshSection{ MaterialSlot, Start, Mesh.Indices.Num() - Start });
        }
    }

    void Line(TVector<FVector3>& Positions, TVector<uint32>& Indices, TVector<uint8>& Tags, const FCut& InCut, const FLining& Lining, uint8 Tag)
    {
        const bool bTags = Tags.Num() * 3 == Indices.Num();
        ForEachLining(InCut, Lining, [&](const FVector3& A, const FVector3& B, const FVector3& C, uint32, uint32, uint32)
        {
            for (const FVector3& Corner : { A, B, C })
            {
                Indices.Add(uint32(Positions.Num()));
                Positions.Add(Corner);
            }
            if (bTags)
            {
                Tags.Add(Tag);
            }
        });
    }

    void JoinSections(FDynamicMeshBuildData& Mesh)
    {
        TVector<uint32> Indices;
        TVector<FDynamicMeshSection> Sections;
        Indices.Reserve(Mesh.Indices.Num());
        for (int32 First = 0; First < Mesh.Sections.Num(); ++First)
        {
            const int32 Slot = Mesh.Sections[First].MaterialSlot;
            if (Algo::AnyOf(Sections, [Slot](const FDynamicMeshSection& Joined) { return Joined.MaterialSlot == Slot; }))
            {
                continue;
            }
            const int32 Start = Indices.Num();
            for (int32 Each = First; Each < Mesh.Sections.Num(); ++Each)
            {
                const FDynamicMeshSection& Section = Mesh.Sections[Each];
                for (int32 Index = 0; Section.MaterialSlot == Slot && Index < Section.IndexCount; ++Index)
                {
                    Indices.Add(Mesh.Indices[Section.StartIndex + Index]);
                }
            }
            if (Indices.Num() > Start)
            {
                Sections.Add(FDynamicMeshSection{ Slot, Start, Indices.Num() - Start });
            }
        }
        Mesh.Indices = Move(Indices);
        Mesh.Sections = Move(Sections);
    }
}
