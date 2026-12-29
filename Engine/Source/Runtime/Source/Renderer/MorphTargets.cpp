#include "RuntimePCH.h"
#include "Renderer/MorphTargets.h"

#include <cfloat>
#include <cmath>

#include "Containers/Grouping.h"
#include "Containers/HashTable.h"
#include "Containers/StringFormat.h"
#include "Renderer/MeshData.h"
#include "Renderer/Vertex.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina
{
    namespace
    {
        constexpr float kSNorm16Max = 32767.0f;
        // Unit normals differ by at most 2, so deltas are stored halved.
        constexpr float kNormalDeltaRange = 2.0f;
        // A move below this fraction of the frame's largest is export noise.
        constexpr float kSmallestMove = 1.0f / 4096.0f;
        constexpr float kSmallestTurn = 1.0f / 512.0f;

        constexpr uint32 kDroppedVertex = ~0u;

        FVector3 DecodeSNorm3(const int16 (&Packed)[3], float Range)
        {
            return FVector3(Math::SNorm16ToFloat(Packed[0]), Math::SNorm16ToFloat(Packed[1]), Math::SNorm16ToFloat(Packed[2])) * Range;
        }

        void EncodeSNorm3(const FVector3& Value, float Range, int16 (&Out)[3])
        {
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                Out[Axis] = static_cast<int16>(Math::Round(Math::Clamp(Value[Axis] / Range, -1.0f, 1.0f) * kSNorm16Max));
            }
        }

        float LargestAxis(const FVector3& Value)
        {
            return Math::Max(Math::Abs(Value.x), Math::Max(Math::Abs(Value.y), Math::Abs(Value.z)));
        }

        // Adds up offsets naming the same vertex and leaves the list in ascending vertex order.
        void SortAndCombine(TVector<FMorphOffset>& Offsets)
        {
            Algo::StableSort(Offsets, [](const FMorphOffset& A, const FMorphOffset& B) { return A.Vertex < B.Vertex; });
            int32 Kept = 0;
            for (int32 i = 0; i < Offsets.Num(); ++i)
            {
                if (Kept > 0 && Offsets[Kept - 1].Vertex == Offsets[i].Vertex)
                {
                    Offsets[Kept - 1].Position += Offsets[i].Position;
                    Offsets[Kept - 1].Normal   += Offsets[i].Normal;
                }
                else
                {
                    Offsets[Kept++] = Offsets[i];
                }
            }
            Offsets.SetNum(Kept);
        }

        FMorphFrame* FindFrame(FMorphTarget& Target, float Weight)
        {
            const auto Found = Algo::FindIf(Target.Frames, [Weight](const FMorphFrame& Frame) { return Math::IsNearlyEqual(Frame.Weight, Weight); });
            return Found != Target.Frames.end() ? &*Found : nullptr;
        }
    }

    void FMorphFrame::Pack(TVector<FMorphOffset>&& Offsets)
    {
        SortAndCombine(Offsets);

        Scale = 0.0f;
        for (const FMorphOffset& Offset : Offsets)
        {
            Scale = Math::Max(Scale, LargestAxis(Offset.Position));
        }

        Vertices.Reset();
        Deltas.Reset();
        for (const FMorphOffset& Offset : Offsets)
        {
            const bool bMoves = Scale > 0.0f && LargestAxis(Offset.Position) > Scale * kSmallestMove;
            if (!bMoves && LargestAxis(Offset.Normal) < kSmallestTurn)
            {
                continue;
            }
            FMorphDelta Delta{};
            if (bMoves)
            {
                EncodeSNorm3(Offset.Position, Scale, Delta.Position);
            }
            EncodeSNorm3(Offset.Normal, kNormalDeltaRange, Delta.Normal);
            Vertices.Add(Offset.Vertex);
            Deltas.Add(Delta);
        }
    }

    FMorphOffset FMorphFrame::Unpack(int32 Index) const
    {
        return { Vertices[Index], DecodeSNorm3(Deltas[Index].Position, Scale), DecodeSNorm3(Deltas[Index].Normal, kNormalDeltaRange) };
    }

    TVector<FMorphOffset> FMorphFrame::UnpackAll() const
    {
        TVector<FMorphOffset> Offsets;
        Offsets.Reserve(Vertices.Num());
        for (int32 i = 0; i < Vertices.Num(); ++i)
        {
            Offsets.Add(Unpack(i));
        }
        return Offsets;
    }

    FArchive& operator<<(FArchive& Ar, FMorphFrame& Data)
    {
        Ar << Data.Weight;
        Ar << Data.Scale;
        Ar << Data.Vertices;
        Ar << Data.Deltas;
        return Ar;
    }

    void FMorphTarget::GetFrameWeights(float Weight, float* OutWeights) const
    {
        const int32 Last = Frames.Num() - 1;
        for (int32 i = 0; i <= Last; ++i)
        {
            OutWeights[i] = 0.0f;
        }

        // Below the first in-between and past the last shape there is nothing to fade with, so one shape carries on alone.
        for (int32 i = 0; i <= Last; ++i)
        {
            const float End = Frames[i].Weight;
            if (Weight > End && i < Last)
            {
                continue;
            }
            if (i == 0 || Weight > End)
            {
                OutWeights[i] = Weight / End;
                return;
            }
            const float Start = Frames[i - 1].Weight;
            const float Alpha = (Weight - Start) / (End - Start);
            OutWeights[i - 1] = 1.0f - Alpha;
            OutWeights[i]     = Alpha;
            return;
        }
    }

    TVector<FMorphOffset> FMorphTarget::Sample(float Weight) const
    {
        TInlineVector<float, 8> FrameWeights;
        FrameWeights.SetNum(Frames.Num());
        GetFrameWeights(Weight, FrameWeights.GetData());

        TVector<FMorphOffset> Offsets;
        for (int32 f = 0; f < Frames.Num(); ++f)
        {
            for (int32 i = 0; FrameWeights[f] != 0.0f && i < Frames[f].Vertices.Num(); ++i)
            {
                FMorphOffset& Offset = Offsets.AddGetRef(Frames[f].Unpack(i));
                Offset.Position *= FrameWeights[f];
                Offset.Normal   *= FrameWeights[f];
            }
        }
        SortAndCombine(Offsets);
        return Offsets;
    }

    FArchive& operator<<(FArchive& Ar, FMorphTarget& Data)
    {
        Ar << Data.Name;
        Ar << Data.Frames;
        return Ar;
    }

    int32 FMorphTargetSet::Find(FName Name, int32 Hint) const
    {
        if (Targets.IsValidIndex(Hint) && Targets[Hint].Name == Name)
        {
            return Hint;
        }
        return Algo::IndexOf(Targets, Name, &FMorphTarget::Name);
    }

    uint32 FMorphTargetSet::GetNumShapes() const
    {
        uint32 Shapes = 0;
        for (const FMorphTarget& Target : Targets)
        {
            Shapes += static_cast<uint32>(Target.Frames.Num());
        }
        return Shapes;
    }

    namespace
    {
        // Moves every delta to the vertices NewVerticesOf calls back with for its old one.
        void Renumber(FMorphTargetSet& Set, uint32 NewCount, auto&& NewVerticesOf)
        {
            Set.NumVertices = NewCount;
            for (FMorphTarget& Target : Set.Targets)
            {
                for (FMorphFrame& Frame : Target.Frames)
                {
                    // Pairs are sorted together, since the new numbering keeps no order.
                    TVector<FUIntVector2> Order;
                    Order.Reserve(Frame.Vertices.Num());
                    for (int32 i = 0; i < Frame.Vertices.Num(); ++i)
                    {
                        NewVerticesOf(Frame.Vertices[i], [&](uint32 New) { Order.Emplace(New, static_cast<uint32>(i)); });
                    }
                    Algo::Sort(Order, [](const FUIntVector2& A, const FUIntVector2& B) { return A.x != B.x ? A.x < B.x : A.y < B.y; });

                    TVector<uint32>      Vertices;
                    TVector<FMorphDelta> Deltas;
                    Vertices.Reserve(Order.Num());
                    Deltas.Reserve(Order.Num());
                    for (const FUIntVector2& Entry : Order)
                    {
                        // Vertices that merged carried the same delta, so the first stands for all of them.
                        if (Vertices.IsEmpty() || Vertices.Last() != Entry.x)
                        {
                            Vertices.Add(Entry.x);
                            Deltas.Add(Frame.Deltas[static_cast<int32>(Entry.y)]);
                        }
                    }
                    Frame.Vertices = Move(Vertices);
                    Frame.Deltas   = Move(Deltas);
                }
            }
        }
    }

    void FMorphTargetSet::Remap(TSpan<const uint32> OldToNew, uint32 NewCount)
    {
        Renumber(*this, NewCount, [&](uint32 Old, auto&& Add)
        {
            if (OldToNew[Old] != kDroppedVertex)
            {
                Add(OldToNew[Old]);
            }
        });
    }

    void FMorphTargetSet::Expand(TSpan<const uint32> SourceOf)
    {
        const uint32 NewCount = static_cast<uint32>(SourceOf.Num());
        TVector<uint32> Start;
        TVector<uint32> Copies;
        Algo::GroupByKey(NumVertices, NewCount, [&](uint32 New) { return SourceOf[New]; }, Start, Copies);
        Renumber(*this, NewCount, [&](uint32 Old, auto&& Add)
        {
            for (uint32 i = Start[Old]; i < Start[Old + 1u]; ++i)
            {
                Add(Copies[i]);
            }
        });
    }

    void FMorphTargetSet::Transform(const FMatrix3& Linear, float NormalSign)
    {
        // Normals only turn, so the size is taken back out of the matrix that keeps them square to the surface.
        const float    Size         = std::cbrt(Math::Abs(Math::Determinant(Linear)));
        const FMatrix3 NormalMatrix = Math::Transpose(Math::Inverse(Linear)) * (Size * NormalSign);
        for (FMorphTarget& Target : Targets)
        {
            for (FMorphFrame& Frame : Target.Frames)
            {
                TVector<FMorphOffset> Offsets = Frame.UnpackAll();
                for (FMorphOffset& Offset : Offsets)
                {
                    Offset.Position = Linear * Offset.Position;
                    Offset.Normal   = NormalMatrix * Offset.Normal;
                }
                Frame.Pack(Move(Offsets));
            }
        }
    }

    FName FMorphTargetSet::MakeUniqueName(FName Wanted) const
    {
        FName Name = Wanted;
        for (int32 Suffix = 2; Find(Name) != Constants::kIndexNone; ++Suffix)
        {
            Name = FName(Format("{}_{}", Wanted, Suffix));
        }
        return Name;
    }

    TVector<uint64> FMorphTargetSet::BuildVertexKeys(uint32 VertexCount) const
    {
        TVector<uint64> Keys(static_cast<int32>(VertexCount), 0ull);
        uint32 Shape = 0;
        for (const FMorphTarget& Target : Targets)
        {
            for (const FMorphFrame& Frame : Target.Frames)
            {
                for (int32 i = 0; i < Frame.Vertices.Num(); ++i)
                {
                    struct { uint64 Key; uint32 Shape; FMorphDelta Delta; } Link{ Keys[Frame.Vertices[i]], Shape, Frame.Deltas[i] };
                    static_assert(sizeof(Link) == 24, "Padding would hash as noise.");
                    Keys[Frame.Vertices[i]] = Containers::HashBytes(&Link, sizeof(Link));
                }
                ++Shape;
            }
        }
        return Keys;
    }

    void FMorphTargetSet::Append(const FMorphTargetSet& Source, uint32 FirstVertex)
    {
        const auto Shifted = [FirstVertex](TVector<FMorphOffset>&& Offsets)
        {
            for (FMorphOffset& Offset : Offsets)
            {
                Offset.Vertex += FirstVertex;
            }
            return Move(Offsets);
        };

        for (const FMorphTarget& Added : Source.Targets)
        {
            const int32 Existing = Find(Added.Name);
            if (Existing == Constants::kIndexNone)
            {
                FMorphTarget& Copy = Targets.AddGetRef(Added);
                for (FMorphFrame& Frame : Copy.Frames)
                {
                    for (uint32& Vertex : Frame.Vertices)
                    {
                        Vertex += FirstVertex;
                    }
                }
                continue;
            }

            // Both sides are read at every weight either has a shape for, so an in-between one of them lacks still bends the other's way.
            const FMorphTarget Before = Move(Targets[Existing]);
            FMorphTarget Combined;
            Combined.Name = Before.Name;
            for (const FMorphTarget* Side : { &Before, &Added })
            {
                for (const FMorphFrame& Frame : Side->Frames)
                {
                    if (FindFrame(Combined, Frame.Weight) == nullptr)
                    {
                        TVector<FMorphOffset> Offsets = Before.Sample(Frame.Weight);
                        Offsets.Append(Shifted(Added.Sample(Frame.Weight)));
                        FMorphFrame& Out = Combined.Frames.AddDefaultedGetRef();
                        Out.Weight = Frame.Weight;
                        Out.Pack(Move(Offsets));
                    }
                }
            }
            Algo::Sort(Combined.Frames, [](const FMorphFrame& A, const FMorphFrame& B) { return A.Weight < B.Weight; });
            Targets[Existing] = Move(Combined);
        }
        NumVertices = Math::Max(NumVertices, FirstVertex + Source.NumVertices);
    }

    TVector<FVector3> FMorphTargetSet::GetVertexReach() const
    {
        TVector<FVector3> Reach(static_cast<int32>(NumVertices), FVector3(0.0f));
        TVector<FVector3> TargetReach(static_cast<int32>(NumVertices), FVector3(0.0f));
        for (const FMorphTarget& Target : Targets)
        {
            for (const FMorphFrame& Frame : Target.Frames)
            {
                for (int32 i = 0; i < Frame.Vertices.Num(); ++i)
                {
                    // An in-between is overdriven by a negative weight, up to its own weight's inverse.
                    const FVector3 Move = Math::Abs(Frame.Unpack(i).Position) * (kMaxMorphWeight / Frame.Weight);
                    FVector3& Widest = TargetReach[static_cast<int32>(Frame.Vertices[i])];
                    Widest = Math::Max(Widest, Move);
                }
            }
            for (const FMorphFrame& Frame : Target.Frames)
            {
                for (const uint32 Vertex : Frame.Vertices)
                {
                    Reach[static_cast<int32>(Vertex)] += TargetReach[static_cast<int32>(Vertex)];
                    TargetReach[static_cast<int32>(Vertex)] = FVector3(0.0f);
                }
            }
        }
        return Reach;
    }

    bool FMorphTargetSet::IsConsistent(const FMeshletData& Meshlets, const char*& OutReason) const
    {
        OutReason = nullptr;
        if (IsEmpty())
        {
            return true;
        }
        if (!Meshlets.NamesSourceVertices(NumVertices, OutReason))
        {
            return false;
        }
        for (const FMorphTarget& Target : Targets)
        {
            float Previous = 0.0f;
            for (const FMorphFrame& Frame : Target.Frames)
            {
                if (!(Frame.Weight > Previous))
                {
                    OutReason = "shape weights do not ascend from zero";
                    return false;
                }
                Previous = Frame.Weight;

                if (Frame.Vertices.Num() != Frame.Deltas.Num() || !std::isfinite(Frame.Scale))
                {
                    OutReason = "a shape's vertices and offsets differ in count";
                    return false;
                }
                for (int32 i = 0; i < Frame.Vertices.Num(); ++i)
                {
                    if (Frame.Vertices[i] >= NumVertices || (i > 0 && Frame.Vertices[i] <= Frame.Vertices[i - 1]))
                    {
                        OutReason = "a shape's vertices are out of order or out of range";
                        return false;
                    }
                }
            }
            if (Target.Frames.IsEmpty())
            {
                OutReason = "a target without a shape";
                return false;
            }
        }
        return true;
    }

    FArchive& operator<<(FArchive& Ar, FMorphTargetSet& Data)
    {
        Ar << Data.Targets;
        Ar << Data.NumVertices;
        return Ar;
    }

    void PackMorphWeights(const FMorphTargetSet& Set, TSpan<const float> TargetWeights, uint32* OutWords)
    {
        const uint32 NumShapes = Set.GetNumShapes();
        const uint32 NumWords  = GetMorphWeightRecords(NumShapes) * kMorphWordsPerRecord;
        for (uint32 Word = 0; Word < NumWords; ++Word)
        {
            OutWords[Word] = 0u;
        }
        OutWords[0] = NumShapes;

        float* ShapeWeights = reinterpret_cast<float*>(OutWords + 1);
        for (int32 i = 0; i < Set.Targets.Num(); ++i)
        {
            Set.Targets[i].GetFrameWeights(Math::Clamp(TargetWeights[i], -kMaxMorphWeight, kMaxMorphWeight), ShapeWeights);
            ShapeWeights += Set.Targets[i].Frames.Num();
        }
    }

    FMorphGpuData BakeMorphTargets(const FMorphTargetSet& Set, const FMeshletData& Meshlets)
    {
        LUMINA_PROFILE_SCOPE();

        FMorphGpuData Out;
        const char* Reason = nullptr;
        if (Set.IsEmpty() || !Set.IsConsistent(Meshlets, Reason))
        {
            return Out;
        }

        // Every meshlet vertex copied from a source vertex, at any LOD.
        const uint32 NumMeshlets = static_cast<uint32>(Meshlets.Meshlets.Num());
        const uint32 NumCopies   = static_cast<uint32>(Meshlets.MeshletSourceVertices.Num());
        TVector<uint32> CopyStart;
        TVector<uint32> Copies;
        Algo::GroupByKey(Set.NumVertices, NumCopies, [&](uint32 Copy) { return Meshlets.MeshletSourceVertices[Copy]; }, CopyStart, Copies);

        TVector<uint32> CopyMeshlet(NumCopies, kDroppedVertex);
        for (uint32 m = 0; m < NumMeshlets; ++m)
        {
            const FMeshlet& Meshlet = Meshlets.Meshlets[m];
            for (uint32 Local = 0; Local < Meshlet.VertexCount; ++Local)
            {
                CopyMeshlet[Meshlet.VertexOffset + Local] = m;
            }
        }

        struct FShapeBake
        {
            const FMorphFrame*   Frame = nullptr;
            TVector<uint32>      Meshlets;
            TVector<FMorphBlock> Blocks;
            TVector<FMorphDelta> Deltas;
        };
        TVector<FShapeBake> Shapes;
        for (const FMorphTarget& Target : Set.Targets)
        {
            for (const FMorphFrame& Frame : Target.Frames)
            {
                Shapes.EmplaceGetRef().Frame = &Frame;
            }
        }

        Jobs::ParallelFor(static_cast<uint32>(Shapes.Num()), [&](uint32 ShapeIndex)
        {
            FShapeBake& Shape = Shapes[ShapeIndex];
            const FMorphFrame& Frame = *Shape.Frame;

            // A meshlet's vertices are contiguous, so ordering copies by index orders them by meshlet and then by place in it.
            TVector<FUIntVector2> Moved;
            Moved.Reserve(Frame.Vertices.Num() * 2);
            for (int32 i = 0; i < Frame.Vertices.Num(); ++i)
            {
                const uint32 Vertex = Frame.Vertices[i];
                for (uint32 c = CopyStart[Vertex]; c < CopyStart[Vertex + 1u]; ++c)
                {
                    if (CopyMeshlet[Copies[c]] != kDroppedVertex)
                    {
                        Moved.Emplace(Copies[c], static_cast<uint32>(i));
                    }
                }
            }
            Algo::Sort(Moved, [](const FUIntVector2& A, const FUIntVector2& B) { return A.x < B.x; });

            Shape.Deltas.Reserve(Moved.Num());
            for (const FUIntVector2& Entry : Moved)
            {
                const uint32 Meshlet = CopyMeshlet[Entry.x];
                if (Shape.Meshlets.IsEmpty() || Shape.Meshlets.Last() != Meshlet)
                {
                    Shape.Meshlets.Add(Meshlet);
                    FMorphBlock Block{};
                    Block.Shape      = ShapeIndex;
                    Block.Scale      = Frame.Scale;
                    Block.FirstDelta = static_cast<uint32>(Shape.Deltas.Num());
                    Shape.Blocks.Add(Block);
                }

                FMorphBlock& Block = Shape.Blocks.Last();
                const uint32 Local = Entry.x - Meshlets.Meshlets[Meshlet].VertexOffset;
                Block.MovedMask[Local / 32u] |= 1u << (Local % 32u);
                Block.Reach = Math::Max(Block.Reach, Math::Length(Frame.Unpack(static_cast<int32>(Entry.y)).Position));
                Shape.Deltas.Add(Frame.Deltas[static_cast<int32>(Entry.y)]);
            }
        });

        Out.Ranges.SetNum(NumMeshlets);
        for (const FShapeBake& Shape : Shapes)
        {
            for (const uint32 Meshlet : Shape.Meshlets)
            {
                ++Out.Ranges[Meshlet].NumBlocks;
            }
        }
        uint32 NumBlocks = 0;
        for (FMorphRange& Range : Out.Ranges)
        {
            Range.FirstBlock = NumBlocks;
            NumBlocks += Range.NumBlocks;
        }

        // Shapes are placed in order, so every meshlet sums a shared vertex the same way and no crack can open.
        TVector<uint32> Cursor(static_cast<int32>(NumMeshlets));
        for (uint32 m = 0; m < NumMeshlets; ++m)
        {
            Cursor[m] = Out.Ranges[m].FirstBlock;
        }
        Out.Blocks.SetNum(static_cast<int32>(NumBlocks));
        for (const FShapeBake& Shape : Shapes)
        {
            const uint32 FirstDelta = static_cast<uint32>(Out.Deltas.Num());
            Out.Deltas.Append(Shape.Deltas);
            for (int32 i = 0; i < Shape.Blocks.Num(); ++i)
            {
                FMorphBlock& Block = Out.Blocks[Cursor[Shape.Meshlets[i]]++];
                Block = Shape.Blocks[i];
                Block.FirstDelta += FirstDelta;
            }
        }
        return Out;
    }

    uint32 WeldMeshletVertices(const FMeshletData& Meshlets, TVector<uint32>& OutSourceVertices)
    {
        const bool bPalettes = Meshlets.MeshletBonePalettes.Num() == Meshlets.Meshlets.Num();
        OutSourceVertices.Reset();
        OutSourceVertices.SetNum(Meshlets.MeshletSkinnedVertices.Num());

        THashMap<uint64, uint32> Welded;
        for (int32 m = 0; m < Meshlets.Meshlets.Num(); ++m)
        {
            const FMeshlet& Meshlet = Meshlets.Meshlets[m];
            for (uint32 v = Meshlet.VertexOffset; v < Meshlet.VertexOffset + Meshlet.VertexCount; ++v)
            {
                // Bone slots mean something only within their meshlet, so they are compared as the bones they stand for.
                struct FContents
                {
                    FMeshletSkinnedVertex Vertex;
                    uint32                Bones[4];
                };
                static_assert(sizeof(FContents) == 52, "Padding would hash as noise.");

                FContents Contents{ Meshlets.MeshletSkinnedVertices[v], {} };
                const FMeshletBonePalette Palette = bPalettes ? Meshlets.MeshletBonePalettes[m] : FMeshletBonePalette{};
                for (uint32 b = 0; b < 4u; ++b)
                {
                    const uint32 Slot = (Contents.Vertex.JointIndices >> (b * 8u)) & 0xFFu;
                    Contents.Bones[b] = Slot < Palette.Count ? Meshlets.MeshletBoneIndices[Palette.Offset + Slot] : Slot;
                }
                Contents.Vertex.JointIndices = 0;
                OutSourceVertices[v] = Welded.FindOrAdd(Containers::HashBytes(&Contents, sizeof(Contents)), static_cast<uint32>(Welded.Num()));
            }
        }
        return static_cast<uint32>(Welded.Num());
    }

    // As a part of how far the mesh reaches from its origin.
    static constexpr float kSeamTolerance = 1.0e-5f;

    FMorphNormalSolver::FMorphNormalSolver(TSpan<const FVector3> InPositions, TSpan<const uint32> InNormals, TSpan<const uint32> InIndices)
        : Positions(InPositions.begin(), InPositions.end())
        , Indices(InIndices.begin(), InIndices.end())
    {
        const uint32 NumVertices = static_cast<uint32>(Positions.Num());
        Normals.SetNum(Positions.Num());
        VertexGroup.SetNum(Positions.Num());

        struct FCorner
        {
            int32  X, Y, Z;
            uint32 Normal;
        };
        static_assert(sizeof(FCorner) == 16, "Padding would hash as noise.");

        float Reach = 0.0f;
        for (const FVector3& Position : Positions)
        {
            Reach = Math::Max(Reach, Math::Length(Position));
        }
        const float Grid = Math::Max(Reach * kSeamTolerance, FLT_MIN);

        THashMap<uint64, uint32> Groups;
        for (uint32 v = 0; v < NumVertices; ++v)
        {
            Normals[v] = UnpackNormal(InNormals[v]);
            // Both sides of a seam rarely survive an exporter's math bit for bit, so they are matched on a fine grid.
            const FVector3 Snapped = Positions[v] / Grid;
            const FCorner  Corner{ Math::RoundToInt(Snapped.x), Math::RoundToInt(Snapped.y), Math::RoundToInt(Snapped.z), InNormals[v] };
            VertexGroup[v] = Groups.FindOrAdd(Containers::HashBytes(&Corner, sizeof(Corner)), static_cast<uint32>(Groups.Num()));
        }

        const uint32 NumGroups = static_cast<uint32>(Groups.Num());
        Algo::GroupByKey(NumGroups, NumVertices, [this](uint32 Vertex) { return VertexGroup[Vertex]; }, GroupVertexStart, GroupVertices);
        Algo::GroupByKey(NumGroups, static_cast<uint32>(Indices.Num()), [this](uint32 Corner) { return VertexGroup[Indices[Corner]]; }, GroupTriangleStart, GroupTriangles);
        for (uint32& Corner : GroupTriangles)
        {
            Corner /= 3u;
        }

        GroupNormals.SetNum(static_cast<int32>(NumGroups));
        for (uint32 Group = 0; Group < NumGroups; ++Group)
        {
            GroupNormals[Group] = GroupNormal(Group, Positions);
        }
    }

    FVector3 FMorphNormalSolver::GroupNormal(uint32 Group, const TVector<FVector3>& At) const
    {
        FVector3 Sum(0.0f);
        for (uint32 i = GroupTriangleStart[Group]; i < GroupTriangleStart[Group + 1u]; ++i)
        {
            const uint32* Corner = &Indices[GroupTriangles[i] * 3u];
            const FVector3 A = At[Corner[0]];
            Sum += Math::Cross(At[Corner[1]] - A, At[Corner[2]] - A);
        }
        return Sum;
    }

    void FMorphNormalSolver::Solve(TVector<FMorphOffset>& Offsets) const
    {
        LUMINA_PROFILE_SCOPE();

        TVector<FVector3> Moved = Positions;
        TVector<uint8>    Touched(GroupNormals.Num(), 0);
        for (const FMorphOffset& Offset : Offsets)
        {
            Moved[Offset.Vertex] += Offset.Position;
        }

        // A moved vertex turns its own faces, and with them every other corner of those faces.
        TVector<uint32> Affected;
        for (const FMorphOffset& Offset : Offsets)
        {
            const uint32 Group = VertexGroup[Offset.Vertex];
            for (uint32 i = GroupTriangleStart[Group]; i < GroupTriangleStart[Group + 1u]; ++i)
            {
                for (uint32 Corner = 0; Corner < 3u; ++Corner)
                {
                    const uint32 Neighbor = VertexGroup[Indices[GroupTriangles[i] * 3u + Corner]];
                    if (!Touched[Neighbor])
                    {
                        Touched[Neighbor] = 1;
                        Affected.Add(Neighbor);
                    }
                }
            }
        }

        for (FMorphOffset& Offset : Offsets)
        {
            Offset.Normal = FVector3(0.0f);
        }
        for (const uint32 Group : Affected)
        {
            const FVector3 Before = GroupNormals[Group];
            const FVector3 After  = GroupNormal(Group, Moved);
            if (Math::Dot(Before, Before) <= 0.0f || Math::Dot(After, After) <= 0.0f)
            {
                continue;
            }
            const FQuat Turn = Math::RotationBetween(Math::Normalize(Before), Math::Normalize(After));
            for (uint32 i = GroupVertexStart[Group]; i < GroupVertexStart[Group + 1u]; ++i)
            {
                const uint32 Vertex = GroupVertices[i];
                Offsets.Add({ Vertex, FVector3(0.0f), Turn * Normals[Vertex] - Normals[Vertex] });
            }
        }
        SortAndCombine(Offsets);
    }
}
