#include "EditorPCH.h"
#include "FBXMeshBuilder.h"

#include <bit>
#include <cmath>

#include "Containers/StringFormat.h"
#include "Core/Math/SIMD/PackHalf.h"
#include "Core/Math/SIMD/VInt8.h"
#include "MorphImport.h"
#include "Renderer/Vertex.h"
#include "Renderer/VertexOps.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina::Import
{
    using namespace SIMD;
    using FMesh = FFbxFile::FMesh;

    namespace
    {
        // Cuts polygons into triangles, keeping its working memory from one to the next.
        class FPolygonCutter
        {
        public:

            // Adds the triangles as indices into Polygon, wound the way it is.
            void Cut(TSpan<const FDVector3> Polygon, TVector<int32>& OutCorners)
            {
                const int32 Count = Polygon.Num();
                if (Count == 3)
                {
                    OutCorners.Append({ 0, 1, 2 });
                }
                else if (Count == 4)
                {
                    CutQuad(Polygon, OutCorners);
                }
                else if (Count > 4)
                {
                    Flatten(Polygon);
                    ClipEars();
                    for (int32 i = 0; i < Count; ++i)
                    {
                        if (Corners[i].bClipped)
                        {
                            OutCorners.Append({ Corners[i].Previous, i, Corners[i].Next });
                        }
                    }
                }
            }

        private:

            struct FCorner
            {
                FDVector2 At;
                int32     Previous;
                int32     Next;
                bool      bClipped;
            };

            // Splits along the shorter diagonal, unless that folds one of the triangles over.
            static void CutQuad(TSpan<const FDVector3> Quad, TVector<int32>& OutCorners)
            {
                const FDVector3 A   = Quad[2] - Quad[0];
                const FDVector3 B   = Quad[3] - Quad[1];
                const FDVector3 A1  = Math::Cross(A, Quad[1] - Quad[0]);
                const FDVector3 A3  = Math::Cross(A, Quad[0] - Quad[3]);
                const FDVector3 B0  = Math::Cross(B, Quad[1] - Quad[0]);
                const FDVector3 B2  = Math::Cross(B, Quad[2] - Quad[1]);
                const double    OnA = Math::Dot(A1, A3);
                const double    OnB = Math::Dot(B0, B2);

                bool bAlongA = Math::Dot(A, A) <= Math::Dot(B, B);
                if (OnA < 0.0 || OnB < 0.0)
                {
                    bAlongA = Math::Dot(Math::Normalize(A1), Math::Normalize(A3)) >= Math::Dot(Math::Normalize(B0), Math::Normalize(B2));
                }
                if (bAlongA)
                {
                    OutCorners.Append({ 0, 1, 2, 2, 3, 0 });
                }
                else
                {
                    OutCorners.Append({ 1, 2, 3, 3, 0, 1 });
                }
            }

            // Lays the polygon out on the plane it faces.
            void Flatten(TSpan<const FDVector3> Polygon)
            {
                const int32 Count = Polygon.Num();
                FDVector3 Normal(0.0);
                for (int32 i = 0; i < Count; ++i)
                {
                    const FDVector3& A = Polygon[i];
                    const FDVector3& B = Polygon[i + 1 < Count ? i + 1 : 0];
                    Normal += FDVector3((A.y - B.y) * (A.z + B.z), (A.z - B.z) * (A.x + B.x), (A.x - B.x) * (A.y + B.y));
                }
                Normal = Math::Normalize(Normal);
                Normal = Normal != FDVector3(0.0) ? Normal : FDVector3(1.0, 0.0, 0.0);

                const FDVector3 Aside = Normal.x * Normal.x < 0.5 ? FDVector3(1.0, 0.0, 0.0) : FDVector3(0.0, 1.0, 0.0);
                const FDVector3 U     = Math::Normalize(Math::Cross(Aside, Normal));
                const FDVector3 V     = Math::Normalize(Math::Cross(Normal, U));
                Corners.SetNumUninitialized(Count);
                for (int32 i = 0; i < Count; ++i)
                {
                    Corners[i] = { FDVector2(Math::Dot(U, Polygon[i]), Math::Dot(V, Polygon[i])), i > 0 ? i - 1 : Count - 1, i + 1 < Count ? i + 1 : 0, false };
                }

                Reflex.Reset();
                for (int32 i = 0; i < Count; ++i)
                {
                    if (Turn(Corners[Corners[i].Previous].At, Corners[i].At, Corners[Corners[i].Next].At) <= 0.0)
                    {
                        Reflex.Add(i);
                    }
                }
            }

            // Above zero where going from A over B to C turns the way the polygon does.
            static double Turn(const FDVector2& A, const FDVector2& B, const FDVector2& C)
            {
                return (B.x - A.x) * (C.y - A.y) - (B.y - A.y) * (C.x - A.x);
            }

            // How far from a sliver a triangle is, or below zero when it faces the wrong way.
            static double Quality(const FDVector2& P0, const FDVector2& P1, const FDVector2& P2)
            {
                if (Turn(P0, P1, P2) <= 0.0)
                {
                    return -1.0;
                }
                const double A  = Math::Dot(P0 - P1, P0 - P1);
                const double B  = Math::Dot(P1 - P2, P1 - P2);
                const double C  = Math::Dot(P2 - P0, P2 - P0);
                const double AB = (A + B - C) / std::sqrt(4.0 * A * B);
                const double BC = (B + C - A) / std::sqrt(4.0 * B * C);
                const double CA = (C + A - B) / std::sqrt(4.0 * C * A);
                return Math::Max(TNumericLimits<double>::Epsilon(), 2.0 - Math::Max(Math::Max(AB, BC), CA));
            }

            // Only a corner that turns the other way can be inside an ear.
            bool HoldsReflex(int32 A, int32 B, int32 C) const
            {
                for (const int32 Other : Reflex)
                {
                    const FDVector2& At = Corners[Other].At;
                    const double     U  = Turn(At, Corners[A].At, Corners[B].At);
                    const double     V  = Turn(At, Corners[B].At, Corners[C].At);
                    const double     W  = Turn(At, Corners[C].At, Corners[A].At);
                    const bool       bInside = (U <= 0.0 && V <= 0.0 && W <= 0.0) || (U >= 0.0 && V >= 0.0 && W >= 0.0);
                    if (bInside && Other != A && Other != B && Other != C)
                    {
                        return true;
                    }
                }
                return false;
            }

            void Clip(int32 Corner)
            {
                Corners[Corners[Corner].Previous].Next = Corners[Corner].Next;
                Corners[Corners[Corner].Next].Previous = Corners[Corner].Previous;
                Corners[Corner].bClipped = true;
            }

            // Goes around the polygon with four corners in a row, clipping the better of the two ears they make.
            void ClipEars()
            {
                const int32 Count = Corners.Num();
                int32 Left   = Count;
                int32 Steps  = 0;
                int32 Row[4] = { 0, 1, 2, 3 };
                while (Left > 3 && Steps < Count * 2)
                {
                    const double Qualities[2] =
                    {
                        Quality(Corners[Row[0]].At, Corners[Row[1]].At, Corners[Row[2]].At),
                        Quality(Corners[Row[1]].At, Corners[Row[2]].At, Corners[Row[3]].At),
                    };
                    const int32 Better = Qualities[1] > Qualities[0] ? 1 : 0;
                    int32 Ear = Constants::kIndexNone;
                    for (const int32 Side : { Better, 1 - Better })
                    {
                        if (!(Qualities[Side] >= 0.0))
                        {
                            break;
                        }
                        if (!HoldsReflex(Row[Side], Row[Side + 1], Row[Side + 2]))
                        {
                            Ear = Side;
                            break;
                        }
                    }

                    if (Ear == Constants::kIndexNone)
                    {
                        Row[0] = Row[1];
                        Row[1] = Row[2];
                        Row[2] = Row[3];
                        Row[3] = Corners[Row[3]].Next;
                        ++Steps;
                        continue;
                    }
                    Clip(Row[Ear + 1]);
                    --Left;
                    Steps = 0;
                    if (Ear == 1)
                    {
                        Row[2] = Row[3];
                        Row[3] = Corners[Row[3]].Next;
                    }
                    else
                    {
                        Row[1] = Row[0];
                        Row[0] = Corners[Row[0]].Previous;
                    }
                }

                // A polygon that crosses itself runs out of ears, and is closed with whatever triangles are left.
                int32 Corner = Row[1];
                for (; Left > 3; --Left)
                {
                    Clip(Corner);
                    Corner = Corners[Corner].Next;
                }
                Corners[Corner].bClipped = true;
            }

            TVector<FCorner> Corners;
            TVector<int32>   Reflex;
        };

        constexpr int32 kLanes = VInt8::Width;
        // How many values are turned at once before they are packed, which keeps them in the fastest cache.
        constexpr int32 kBatch = 256;

        // Calls Func with the first of every batch and how many it holds, on other threads as well when there are many.
        template <typename TFunc>
        void ForBatches(int32 Count, TFunc&& Func)
        {
            constexpr uint32 kWorthSharing = 32;
            Jobs::ParallelFor(static_cast<uint32>((Count + kBatch - 1) / kBatch), [&](uint32 Batch)
            {
                const int32 First = static_cast<int32>(Batch) * kBatch;
                Func(First, Math::Min(Count - First, kBatch));
            }, kWorthSharing);
        }

        // Every axis of the engine is one of the file's, with or without its sign flipped.
        struct FAxisMap
        {
            int32  From[3];
            double Sign[3];

            explicit FAxisMap(const FDoubleMatrix3& Axes)
            {
                for (int32 To = 0; To < 3; ++To)
                {
                    From[To] = Axes[0][To] != 0.0 ? 0 : Axes[1][To] != 0.0 ? 1 : 2;
                    Sign[To] = Axes[From[To]][To];
                }
            }

            NODISCARD FVector3 Turn(const FDVector3& V) const
            {
                return FVector3(FDVector3(V[From[0]] * Sign[0], V[From[1]] * Sign[1], V[From[2]] * Sign[2]));
            }

            // Out needs room for the count rounded up to four.
            void Split(const FDVector3* In, int32 Count, float* const (&Out)[3]) const
            {
                int32 i = 0;
                for (; i + 4 <= Count; i += 4)
                {
                    const __m256d A = _mm256_loadu_pd(&In[i].x);
                    const __m256d B = _mm256_loadu_pd(&In[i + 1].y);
                    const __m256d C = _mm256_loadu_pd(&In[i + 2].z);

                    const __m256d XY = _mm256_blend_pd(A, B, 0b1100);
                    const __m256d ZX = _mm256_permute2f128_pd(A, C, 0x21);
                    const __m256d YZ = _mm256_blend_pd(B, C, 0b1100);
                    const __m256d Axis[3] = { _mm256_shuffle_pd(XY, ZX, 0b1010), _mm256_shuffle_pd(XY, YZ, 0b0101), _mm256_shuffle_pd(ZX, YZ, 0b1010) };
                    for (int32 To = 0; To < 3; ++To)
                    {
                        _mm_storeu_ps(Out[To] + i, _mm256_cvtpd_ps(_mm256_mul_pd(Axis[From[To]], _mm256_set1_pd(Sign[To]))));
                    }
                }
                for (; i < Count; ++i)
                {
                    for (int32 To = 0; To < 3; ++To)
                    {
                        Out[To][i] = static_cast<float>(In[i][From[To]] * Sign[To]);
                    }
                }
            }
        };

        void PackNormalValues(const TVector<FDVector3>& Normals, const FAxisMap& Axes, TVector<uint32>& Out)
        {
            Out.SetNumUninitialized(Normals.Num());
            ForBatches(Normals.Num(), [&](int32 First, int32 Count)
            {
                alignas(32) float X[kBatch], Y[kBatch], Z[kBatch];
                FVector3 Unit[kBatch];
                Axes.Split(Normals.GetData() + First, Count, { X, Y, Z });
                for (int32 i = 0; i < Count; ++i)
                {
                    Unit[i] = Math::Normalize(FVector3(X[i], Y[i], Z[i]));
                }
                VertexOps::PackNormals(Unit, Out.GetData() + First, static_cast<size_t>(Count));
            });
        }

        // The format starts at the bottom of an image where the engine starts at the top.
        void PackUVValues(const TVector<FDVector2>& UVs, TVector<uint32>& Out)
        {
            const __m128 Top   = _mm_setr_ps(0.0f, 1.0f, 0.0f, 1.0f);
            const __m128 VOnly = _mm_castsi128_ps(_mm_setr_epi32(0, -1, 0, -1));
            Out.SetNumUninitialized(UVs.Num());
            ForBatches(UVs.Num(), [&](int32 First, int32 Count)
            {
                alignas(32) float Flipped[kBatch * 2];
                int32 i = 0;
                for (; i + 2 <= Count; i += 2)
                {
                    const __m128 UV = _mm256_cvtpd_ps(_mm256_loadu_pd(&UVs[First + i].x));
                    _mm_store_ps(Flipped + i * 2, _mm_blendv_ps(UV, _mm_sub_ps(Top, UV), VOnly));
                }
                if (i < Count)
                {
                    Flipped[i * 2]     = static_cast<float>(UVs[First + i].x);
                    Flipped[i * 2 + 1] = 1.0f - static_cast<float>(UVs[First + i].y);
                }
                PackHalf2x16Array(Flipped, Out.GetData() + First, static_cast<uint32>(Count));
            });
        }

        void PackColorValues(const TVector<FDVector4>& Colors, TVector<uint32>& Out)
        {
            Out.SetNumUninitialized(Colors.Num());
            for (int32 i = 0; i < Colors.Num(); ++i)
            {
                Out[i] = PackColor(FVector4(Colors[i]));
            }
        }

        // Rows of words, a column at a time.
        using FColumns = TInlineVector<const uint32*, 6>;

        // Numbers the rows that differ by where each first shows up, which OutFirst holds, and gives every row its number.
        void NumberRows(const FColumns& Columns, int32 Count, TVector<uint32>& OutNumbers, TVector<int32>& OutFirst)
        {
            constexpr int32 kMix     = static_cast<int32>(0x9E3779B1u);
            constexpr int32 kFinish  = static_cast<int32>(0x85EBCA77u);
            const uint32    Slots    = std::bit_ceil(static_cast<uint32>(Count) * 2 + 1);
            const uint32    SlotMask = Slots - 1;
            TVector<uint32> Table(static_cast<int32>(Slots), Constants::kIndexNoneU32);

            OutNumbers.SetNumUninitialized(Count);
            OutFirst.Reserve(Count);
            const auto Same = [&](int32 A, int32 B)
            {
                for (const uint32* Column : Columns)
                {
                    if (Column[A] != Column[B])
                    {
                        return false;
                    }
                }
                return true;
            };

            // Holds where each row starts looking, until its number takes the place of that.
            ForBatches(Count, [&](int32 First, int32 BatchCount)
            {
                for (int32 Row = First; Row < First + BatchCount; Row += kLanes)
                {
                    const size_t Bytes = static_cast<size_t>(Math::Min(Count - Row, kLanes)) * sizeof(int32);
                    VInt8 Hash = VInt8::Zero();
                    for (const uint32* Column : Columns)
                    {
                        alignas(32) int32 Words[kLanes] = {};
                        Memory::Memcpy(Words, Column + Row, Bytes);
                        Hash = Xor(Hash, VInt8::Load(Words)) * VInt8::Broadcast(kMix);
                        Hash = Xor(Hash, ShiftRightLogical<15>(Hash));
                    }
                    Hash = Hash * VInt8::Broadcast(kFinish);
                    alignas(32) int32 Hashes[kLanes];
                    Xor(Hash, ShiftRightLogical<16>(Hash)).StoreAligned(Hashes);
                    Memory::Memcpy(OutNumbers.GetData() + Row, Hashes, Bytes);
                }
            });

            constexpr int32 kLookAhead = 16;
            for (int32 Row = 0; Row < Count; ++Row)
            {
                if (Row + kLookAhead < Count)
                {
                    _mm_prefetch(reinterpret_cast<const char*>(&Table[OutNumbers[Row + kLookAhead] & SlotMask]), _MM_HINT_T0);
                }
                uint32 Slot = OutNumbers[Row] & SlotMask;
                while (Table[Slot] != Constants::kIndexNoneU32 && !Same(OutFirst[Table[Slot]], Row))
                {
                    Slot = (Slot + 1) & SlotMask;
                }
                if (Table[Slot] == Constants::kIndexNoneU32)
                {
                    Table[Slot] = static_cast<uint32>(OutFirst.Num());
                    OutFirst.Add(Row);
                }
                OutNumbers[Row] = Table[Slot];
            }
        }

        // The four clusters that move a point the most, strongest first.
        struct FInfluences
        {
            int32 Clusters[4] = { Constants::kIndexNone, Constants::kIndexNone, Constants::kIndexNone, Constants::kIndexNone };
            double Weights[4] = {};

            void Add(int32 Cluster, double Weight)
            {
                int32 At = 4;
                while (At > 0 && Weight > Weights[At - 1])
                {
                    --At;
                    if (At < 3)
                    {
                        Clusters[At + 1] = Clusters[At];
                        Weights[At + 1]  = Weights[At];
                    }
                }
                if (At < 4)
                {
                    Clusters[At] = Cluster;
                    Weights[At]  = Weight;
                }
            }
        };

        struct FPoints
        {
            TVector<float>       Axis[3];
            TVector<FU16Vector4> Joints;
            TVector<FU8Vector4>  Weights;
        };

        void BindPoints(const FFbxFile& File, const FMesh& Mesh, TSpan<const int32> NodeToBone, FPoints& Points)
        {
            const int32 Count = Mesh.Positions.Num();
            TVector<FInfluences> Influences(Count);
            const FFbxFile::FSkin& Skin = File.Skins[Mesh.Skins[0]];
            for (int32 Cluster = 0; Cluster < Skin.Clusters.Num(); ++Cluster)
            {
                const FFbxFile::FCluster& Source = File.Clusters[Skin.Clusters[Cluster]];
                for (int32 i = 0; i < Source.Vertices.Num(); ++i)
                {
                    if (static_cast<uint32>(Source.Vertices[i]) < static_cast<uint32>(Count))
                    {
                        Influences[Source.Vertices[i]].Add(Cluster, Source.Weights[i]);
                    }
                }
            }

            TVector<int32> Bones;
            for (const int32 Cluster : Skin.Clusters)
            {
                const int32 Node = File.Clusters[Cluster].Bone;
                Bones.Add(Node != Constants::kIndexNone ? NodeToBone[Node] : Constants::kIndexNone);
            }
            Points.Joints.SetNumUninitialized(Count);
            Points.Weights.SetNumUninitialized(Count);
            for (int32 Point = 0; Point < Count; ++Point)
            {
                FU16Vector4 Joints{};
                FVector4    Weights(0.0f);
                for (int32 i = 0; i < 4; ++i)
                {
                    const int32 Cluster = Influences[Point].Clusters[i];
                    if (Cluster != Constants::kIndexNone && Bones[Cluster] != Constants::kIndexNone)
                    {
                        Joints[i]  = static_cast<uint16>(Math::Min(Bones[Cluster], kMaxJointIndex));
                        Weights[i] = static_cast<float>(Influences[Point].Weights[i]);
                    }
                }
                Points.Joints[Point]  = Joints;
                Points.Weights[Point] = PackSkinWeights(Weights);
            }
        }

        // The blend shapes of a mesh, as they move its positions.
        FMorphTargetSet ReadBlendShapes(const FFbxFile& File, const FMesh& Mesh, const FAxisMap& Axes)
        {
            FMorphTargetSet Morphs;
            Morphs.NumVertices = static_cast<uint32>(Mesh.Positions.Num());
            for (const int32 Index : Mesh.BlendChannels)
            {
                const FFbxFile::FBlendChannel& Channel = File.BlendChannels[Index];
                if (Channel.Shapes.IsEmpty())
                {
                    continue;
                }

                const FName Name = Morphs.MakeUniqueName(MorphTargetName(Channel.Name, static_cast<uint32>(Index)));
                FMorphTarget& Target = Morphs.Targets.AddDefaultedGetRef();
                Target.Name = Name;
                for (int32 i = 0; i < Channel.Shapes.Num(); ++i)
                {
                    const FFbxFile::FShape& Shape = File.Shapes[Channel.Shapes[i]];
                    TVector<FMorphOffset> Offsets;
                    Offsets.Reserve(Shape.Positions.Num());
                    for (int32 v = 0; v < Shape.Positions.Num(); ++v)
                    {
                        const uint32 Position = static_cast<uint32>(Shape.Positions[v]);
                        if (Position < Morphs.NumVertices)
                        {
                            Offsets.Add({ Position, Axes.Turn(Shape.Offsets[v]), Shape.Normals.IsEmpty() ? FVector3(0.0f) : Axes.Turn(Shape.Normals[v]) });
                        }
                    }

                    constexpr float kSmallestWeight = 0.01f;
                    FMorphFrame& Frame = Target.Frames.AddDefaultedGetRef();
                    Frame.Weight = Math::Max(static_cast<float>(Channel.FullWeights[i] / 100.0), kSmallestWeight);
                    Frame.Pack(Move(Offsets));
                }
                Algo::StableSort(Target.Frames, [](const FMorphFrame& A, const FMorphFrame& B) { return A.Weight < B.Weight; });
            }
            return Morphs;
        }

        struct FSurface
        {
            int32 Material;
            int32 First;
        };

        // The corners of every triangle, with those of each material together and in the order the materials come in.
        void CutFaces(const FMesh& Mesh, bool bMirrored, TVector<int32>& OutCorners, TVector<FSurface>& OutSurfaces)
        {
            const int32 FaceCount     = Mesh.FaceEnds.Num();
            const int32 MaterialCount = Mesh.FaceMaterials.IsEmpty() ? 1 : Math::Max(Mesh.Materials.Num(), 1);

            // Counting first puts the faces in order without sorting them.
            TVector<int32> Starts(MaterialCount + 1, 0);
            const auto MaterialOf = [&](int32 Face) { return Mesh.FaceMaterials.IsEmpty() ? 0 : Mesh.FaceMaterials[Face]; };
            const auto FirstOf    = [&](int32 Face) { return Face > 0 ? Mesh.FaceEnds[Face - 1] : 0; };
            for (int32 Face = 0; Face < FaceCount; ++Face)
            {
                Starts[MaterialOf(Face) + 1] += Math::Max(Mesh.FaceEnds[Face] - FirstOf(Face) - 2, 0) * 3;
            }
            for (int32 Material = 0; Material < MaterialCount; ++Material)
            {
                if (Starts[Material + 1] > 0)
                {
                    OutSurfaces.Add({ Material, Starts[Material] });
                }
                Starts[Material + 1] += Starts[Material];
            }

            OutCorners.SetNumUninitialized(Starts[MaterialCount]);
            FPolygonCutter     Cutter;
            TVector<FDVector3> Polygon;
            TVector<int32>     Triangles;
            for (int32 Face = 0; Face < FaceCount; ++Face)
            {
                const int32 First = FirstOf(Face);
                const int32 Count = Mesh.FaceEnds[Face] - First;
                if (Count < 3)
                {
                    continue;
                }
                // Mirroring turns faces inside out, so they are gone around the other way.
                const auto CornerAt = [&](int32 i) { return bMirrored && i > 0 ? First + Count - i : First + i; };
                int32& Next = Starts[MaterialOf(Face)];
                if (Count == 3)
                {
                    OutCorners[Next++] = First;
                    OutCorners[Next++] = CornerAt(1);
                    OutCorners[Next++] = CornerAt(2);
                    continue;
                }

                Polygon.SetNumUninitialized(Count);
                for (int32 i = 0; i < Count; ++i)
                {
                    Polygon[i] = Mesh.Positions[Mesh.Corners[CornerAt(i)]];
                }
                Triangles.Reset();
                Cutter.Cut(Polygon, Triangles);
                for (const int32 i : Triangles)
                {
                    OutCorners[Next++] = CornerAt(i);
                }
            }
        }

        // The value every one of Corners has in a layer.
        template <typename T>
        void Spread(const TVector<uint32>& Values, const FFbxFile::TLayer<T>& Layer, const TVector<int32>& Corners, TVector<uint32>& Out)
        {
            const int32* Source = reinterpret_cast<const int32*>(Values.GetData());
            const int32* Of     = Layer.Corners.IsEmpty() ? nullptr : Layer.Corners.GetData();
            Out.SetNumUninitialized(Corners.Num());
            ForBatches(Corners.Num(), [&](int32 First, int32 Count)
            {
                int32 i = First;
                for (; i + kLanes <= First + Count; i += kLanes)
                {
                    VInt8 At = VInt8::Load(Corners.GetData() + i);
                    At = Of != nullptr ? VInt8(_mm256_i32gather_epi32(Of, At, 4)) : At;
                    VInt8(_mm256_i32gather_epi32(Source, At, 4)).Store(reinterpret_cast<int32*>(Out.GetData() + i));
                }
                for (; i < First + Count; ++i)
                {
                    Out[i] = Values[Layer.ValueOf(Corners[i])];
                }
            });
        }
    }

    void BuildFbxMesh(const FFbxFile& File, const FMesh& Mesh, TSpan<const int32> NodeToBone, FStringView Name, bool bBlendShapes,
                      TFunctionRef<int16(int32 Material)> MaterialSlot, FMeshResource& Resource)
    {
        const FAxisMap     Axes(File.Axes);
        const bool         bMirrored = Math::Determinant(File.Axes) < 0.0;
        TVector<int32>     Corners;
        TVector<FSurface>  Surfaces;
        CutFaces(Mesh, bMirrored, Corners, Surfaces);
        if (Corners.IsEmpty())
        {
            return;
        }

        // Positions that hold the same thing get the same number, so corners compare it in place of all of that.
        const int32 PointCount = Mesh.Positions.Num();
        FPoints  Points;
        FColumns PointColumns;
        for (TVector<float>& Axis : Points.Axis)
        {
            Axis.SetNumUninitialized(PointCount);
            PointColumns.Add(reinterpret_cast<const uint32*>(Axis.GetData()));
        }
        Axes.Split(Mesh.Positions.GetData(), PointCount, { Points.Axis[0].GetData(), Points.Axis[1].GetData(), Points.Axis[2].GetData() });
        FMorphTargetSet Morphs;
        TVector<uint32> MorphKeys[2];
        if (bBlendShapes && !Mesh.BlendChannels.IsEmpty())
        {
            Morphs = ReadBlendShapes(File, Mesh, Axes);
            const TVector<uint64> Keys = Morphs.BuildVertexKeys(static_cast<uint32>(PointCount));
            for (int32 Half = 0; Half < 2; ++Half)
            {
                MorphKeys[Half].SetNumUninitialized(PointCount);
                PointColumns.Add(MorphKeys[Half].GetData());
                for (int32 i = 0; i < PointCount; ++i)
                {
                    MorphKeys[Half][i] = static_cast<uint32>(Keys[i] >> (32 * Half));
                }
            }
        }

        const bool      bHasSkin = Resource.bSkinnedMesh && !Mesh.Skins.IsEmpty();
        TVector<uint32> Bindings[3];
        if (bHasSkin)
        {
            BindPoints(File, Mesh, NodeToBone, Points);
            for (TVector<uint32>& Binding : Bindings)
            {
                Binding.SetNumUninitialized(PointCount);
                PointColumns.Add(Binding.GetData());
            }
            for (int32 i = 0; i < PointCount; ++i)
            {
                const FU16Vector4& Joints = Points.Joints[i];
                Bindings[0][i] = Joints.x | static_cast<uint32>(Joints.y) << 16;
                Bindings[1][i] = Joints.z | static_cast<uint32>(Joints.w) << 16;
                Bindings[2][i] = std::bit_cast<uint32>(Points.Weights[i]);
            }
        }
        TVector<uint32> PointNumbers;
        TVector<int32>  FirstPoints;
        NumberRows(PointColumns, PointCount, PointNumbers, FirstPoints);

        enum EColumn : int32 { Point, Normal, UV, UV1, Color, ColumnCount };
        TVector<uint32> Columns[ColumnCount];
        TVector<uint32> Values;
        Spread(PointNumbers, FFbxFile::TLayer<FDVector3>{ {}, Mesh.Corners }, Corners, Columns[Point]);
        PackNormalValues(Mesh.Normals.Values, Axes, Values);
        Spread(Values, Mesh.Normals, Corners, Columns[Normal]);
        for (int32 Set = 0; Set < 2; ++Set)
        {
            if (!Mesh.UVs[Set].IsEmpty())
            {
                PackUVValues(Mesh.UVs[Set].Values, Values);
                Spread(Values, Mesh.UVs[Set], Corners, Columns[UV + Set]);
            }
        }
        if (!Mesh.Colors.IsEmpty())
        {
            PackColorValues(Mesh.Colors.Values, Values);
            Spread(Values, Mesh.Colors, Corners, Columns[Color]);
        }

        FColumns CornerColumns;
        for (const TVector<uint32>& Column : Columns)
        {
            if (!Column.IsEmpty())
            {
                CornerColumns.Add(Column.GetData());
            }
        }
        TVector<int32> FirstCorners;
        NumberRows(CornerColumns, Corners.Num(), Resource.Indices, FirstCorners);

        Resource.ResizeVertices(FirstCorners.Num());
        const uint32 NoUV = Math::PackHalf2x16(FVector2(0.0f));
        TVector<uint32> SourcePoints(FirstCorners.Num(), 0u);
        for (int32 i = 0; i < FirstCorners.Num(); ++i)
        {
            const int32 Row   = FirstCorners[i];
            const int32 From  = FirstPoints[Columns[Point][Row]];
            SourcePoints[i]       = static_cast<uint32>(From);
            Resource.Positions[i] = FVector3(Points.Axis[0][From], Points.Axis[1][From], Points.Axis[2][From]);
            Resource.Normals[i]   = Columns[Normal][Row];
            Resource.UVs[i]       = Columns[UV].IsEmpty() ? NoUV : Columns[UV][Row];
            // Mirroring the first set makes a material asking for the second render like the first rather than one texel.
            Resource.UVs1[i]      = Columns[UV1].IsEmpty() ? Resource.UVs[i] : Columns[UV1][Row];
            Resource.Colors[i]    = Columns[Color].IsEmpty() ? Constants::kIndexNoneU32 : Columns[Color][Row];
            if (bHasSkin)
            {
                Resource.JointIndices[i] = Points.Joints[From];
                Resource.JointWeights[i] = Points.Weights[From];
            }
        }
        if (!Morphs.IsEmpty())
        {
            Morphs.Expand(SourcePoints);
            Resource.Morphs = Move(Morphs);
        }

        Resource.GeometrySurfaces.Reserve(Surfaces.Num());
        for (int32 i = 0; i < Surfaces.Num(); ++i)
        {
            const int32 End = i + 1 < Surfaces.Num() ? Surfaces[i + 1].First : Corners.Num();
            FFixedString SurfaceName(Name);
            if (Surfaces.Num() > 1)
            {
                SurfaceName.Append("_").Append(Format("{}", i));
            }
            FGeometrySurface& Surface = Resource.GeometrySurfaces.EmplaceGetRef();
            Surface.ID            = SurfaceName;
            Surface.StartIndex    = static_cast<uint32>(Surfaces[i].First);
            Surface.IndexCount    = static_cast<uint32>(End - Surfaces[i].First);
            Surface.MaterialIndex = Surfaces[i].Material < Mesh.Materials.Num() ? MaterialSlot(Mesh.Materials[Surfaces[i].Material]) : static_cast<int16>(Constants::kIndexNone);
        }
    }
}
