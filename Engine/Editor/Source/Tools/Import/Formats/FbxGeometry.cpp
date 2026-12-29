#include "EditorPCH.h"
#include "FbxReader.h"

#include <atomic>
#include <bit>

#include "Containers/Algorithm.h"
#include "Core/Math/SIMD/VInt8.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina::Import
{
    using FMesh = FFbxFile::FMesh;

    namespace
    {
        ELayerMapping FindMapping(FStringView Name)
        {
            return Name == "ByPolygonVertex"                    ? ELayerMapping::Corner
                 : Name == "ByVertex" || Name == "ByVertice"    ? ELayerMapping::Vertex
                 : Name == "ByPolygon"                          ? ELayerMapping::Face
                 : Name == "AllSame"                            ? ELayerMapping::Same
                                                                : ELayerMapping::None;
        }

        int32 FirstCorner(const FMesh& Mesh, int32 Face)
        {
            return Face > 0 ? Mesh.FaceEnds[Face - 1] : 0;
        }

        // The last corner of each face is stored inverted. Returns false when a corner uses a position the mesh does not have.
        bool SplitFaces(FMesh& Mesh)
        {
            const int32 Count   = Mesh.Corners.Num();
            int32*      Corners = Mesh.Corners.GetData();
            if (Count == 0)
            {
                return true;
            }
            Corners[Count - 1] = Corners[Count - 1] >= 0 ? ~Corners[Count - 1] : Corners[Count - 1];

            const int32 Whole = Count - Count % SIMD::VInt8::Width;
            int32 Faces = 0;
            for (int32 i = 0; i < Whole; i += SIMD::VInt8::Width)
            {
                Faces += std::popcount(static_cast<uint32>(MoveMask(SIMD::VInt8::Load(Corners + i))));
            }
            for (int32 i = Whole; i < Count; ++i)
            {
                Faces += Corners[i] < 0 ? 1 : 0;
            }
            Mesh.FaceEnds.AddUninitialized(Faces);

            int32* FaceEnd = Mesh.FaceEnds.GetData();
            SIMD::VInt8 Largest = SIMD::VInt8::Zero();
            for (int32 i = 0; i < Whole; i += SIMD::VInt8::Width)
            {
                const SIMD::VInt8 Stored = SIMD::VInt8::Load(Corners + i);
                const SIMD::VInt8 Corner = Xor(Stored, SIMD::ShiftRightArithmetic<31>(Stored));
                Corner.Store(Corners + i);
                Largest = MaxUnsigned(Largest, Corner);
                for (uint32 Ends = static_cast<uint32>(MoveMask(Stored)); Ends != 0; Ends &= Ends - 1)
                {
                    *FaceEnd++ = i + std::countr_zero(Ends) + 1;
                }
            }

            int32 Last[SIMD::VInt8::Width];
            Largest.Store(Last);
            int32 Highest = *Algo::MaxElement(Last);
            for (int32 i = Whole; i < Count; ++i)
            {
                if (Corners[i] < 0)
                {
                    Corners[i] = ~Corners[i];
                    *FaceEnd++ = i + 1;
                }
                Highest = Math::Max(Highest, Corners[i]);
            }
            return Highest < Mesh.Positions.Num();
        }

        // Works out which value of a layer each corner uses. One that is not there reads as zero.
        template <typename T>
        void SpreadLayer(const FMesh& Mesh, FLayerSource& Source, FFbxFile::TLayer<T>& Layer)
        {
            constexpr int32 kMissing = Constants::kIndexNone;
            const int32 CornerCount = Mesh.Corners.Num();
            const int32 ValueCount  = Layer.Values.Num();
            const int32 Given       = Source.bIndexed ? Source.Indices.Num() : ValueCount;
            if (ValueCount == 0 || CornerCount == 0)
            {
                return;
            }
            if (Source.Mapping == ELayerMapping::Face && Given == CornerCount)
            {
                Source.Mapping = ELayerMapping::Corner;
            }

            TVector<int32>& Corners = Layer.Corners;
            const auto IndexAt = [&](int32 At) { return !Source.bIndexed ? At : At < Given ? Source.Indices[At] : kMissing; };
            switch (Source.Mapping)
            {
            case ELayerMapping::Corner:
                if (!Source.bIndexed && ValueCount >= CornerCount)
                {
                    return;
                }
                if (Source.bIndexed)
                {
                    Corners = Move(Source.Indices);
                    Corners.SetNum(CornerCount, kMissing);
                }
                else
                {
                    Corners.SetNumUninitialized(CornerCount);
                    Algo::Iota(Corners, 0);
                }
                break;
            case ELayerMapping::Vertex:
                Corners = Mesh.Corners;
                if (Source.bIndexed)
                {
                    Algo::Transform(Corners, Corners.begin(), IndexAt);
                }
                break;
            case ELayerMapping::Face:
                Corners.SetNumUninitialized(CornerCount);
                for (int32 Face = 0; Face < Mesh.FaceEnds.Num(); ++Face)
                {
                    const int32 Value = IndexAt(Face);
                    for (int32 Corner = FirstCorner(Mesh, Face); Corner < Mesh.FaceEnds[Face]; ++Corner)
                    {
                        Corners[Corner] = Value;
                    }
                }
                break;
            default:
                Corners.SetNum(CornerCount, 0);
                return;
            }

            const SIMD::VInt8 Zero(ValueCount);
            SIMD::VInt8 Outside = SIMD::VInt8::Zero();
            int32* Corner = Corners.GetData();
            int32  i      = 0;
            for (; i + SIMD::VInt8::Width <= CornerCount; i += SIMD::VInt8::Width)
            {
                const SIMD::VInt8 Value = MinUnsigned(SIMD::VInt8::Load(Corner + i), Zero);
                Value.Store(Corner + i);
                Outside = Or(Outside, CmpEq(Value, Zero));
            }
            bool bOutside = MoveMask(Outside) != 0;
            for (; i < CornerCount; ++i)
            {
                Corner[i] = static_cast<int32>(Math::Min(static_cast<uint32>(Corner[i]), static_cast<uint32>(ValueCount)));
                bOutside |= Corner[i] == ValueCount;
            }
            if (bOutside)
            {
                Layer.Values.Add(T(0.0));
            }
        }

        // Longer the larger the face is, so that large faces count for more where several meet.
        FDVector3 WeightedNormal(const FMesh& Mesh, int32 First, int32 Count)
        {
            const auto At = [&](int32 Corner) -> const FDVector3& { return Mesh.Positions[Mesh.Corners[First + Corner]]; };
            if (Count < 3)
            {
                return FDVector3(0.0);
            }
            if (Count <= 4)
            {
                return Count == 3 ? Math::Cross(At(1) - At(0), At(2) - At(0)) : Math::Cross(At(2) - At(0), At(3) - At(1));
            }
            FDVector3 Normal(0.0);
            for (int32 i = 0; i < Count; ++i)
            {
                const FDVector3& A = At(i);
                const FDVector3& B = At(i + 1 < Count ? i + 1 : 0);
                Normal.x += (A.y - B.y) * (A.z + B.z);
                Normal.y += (A.z - B.z) * (A.x + B.x);
                Normal.z += (A.x - B.x) * (A.y + B.y);
            }
            return Normal;
        }

        // The faces of a mesh by the edges they share, with an edge for every corner leading to the next one.
        class FSmoothFaces
        {
        public:

            FSmoothFaces(const FMesh& InMesh, const FMeshArrays& Arrays)
                : Mesh(InMesh)
            {
                const int32 CornerCount = Mesh.Corners.Num();
                Next.SetNumUninitialized(CornerCount);
                Previous.SetNumUninitialized(CornerCount);
                Twin.SetNum(CornerCount, Constants::kIndexNone);
                bSmooth.SetNum(CornerCount, 0);

                TVector<FEdge> Edges;
                Edges.Reserve(CornerCount);
                for (int32 Face = 0; Face < Mesh.FaceEnds.Num(); ++Face)
                {
                    const int32 First = FirstCorner(Mesh, Face);
                    const int32 End   = Mesh.FaceEnds[Face];
                    for (int32 Corner = First; Corner < End; ++Corner)
                    {
                        Next[Corner]     = Corner + 1 < End ? Corner + 1 : First;
                        Previous[Corner] = Corner > First ? Corner - 1 : End - 1;
                        const uint32 From = static_cast<uint32>(Mesh.Corners[Corner]);
                        const uint32 To   = static_cast<uint32>(Mesh.Corners[Next[Corner]]);
                        Edges.Add({ static_cast<uint64>(Math::Min(From, To)) << 32 | Math::Max(From, To), Corner });
                    }
                }
                Algo::Sort(Edges, [](const FEdge& A, const FEdge& B) { return A.Ends != B.Ends ? A.Ends < B.Ends : A.Corner < B.Corner; });

                TVector<uint8> Smoothing;
                TVector<int32> First;
                First.SetNumUninitialized(CornerCount);
                Smoothing.SetNum(CornerCount, 0);
                ForEachShared(Edges, [&](int32 Begin, int32 End)
                {
                    for (int32 i = Begin; i < End; ++i)
                    {
                        First[Edges[i].Corner] = Begin;
                    }
                    if (End - Begin == 2)
                    {
                        Twin[Edges[Begin].Corner]     = Edges[Begin + 1].Corner;
                        Twin[Edges[Begin + 1].Corner] = Edges[Begin].Corner;
                    }
                });

                // Edges past the last one with a flag take on that flag.
                int32 Known = 0;
                for (const int32 Corner : Arrays.Edges)
                {
                    if (Corner >= 0 && Corner < CornerCount && !Arrays.EdgeSmoothing.IsEmpty())
                    {
                        Smoothing[First[Corner]] = Arrays.EdgeSmoothing[Math::Min(Known++, Arrays.EdgeSmoothing.Num() - 1)];
                    }
                }
                const auto IsFaceSmooth = [&](int32 Face) { return !Arrays.FaceSmoothing.IsEmpty() && Arrays.FaceSmoothing[Math::Min(Face, Arrays.FaceSmoothing.Num() - 1)] != 0; };
                for (int32 Face = 0; Face < Mesh.FaceEnds.Num(); ++Face)
                {
                    const uint8 bFace = IsFaceSmooth(Face) ? 1 : 0;
                    for (int32 Corner = FirstCorner(Mesh, Face); Corner < Mesh.FaceEnds[Face]; ++Corner)
                    {
                        bSmooth[Corner] |= bFace | (Smoothing[First[Corner]] != 0 ? 1 : 0);
                        if (Twin[Corner] != Constants::kIndexNone)
                        {
                            bSmooth[Twin[Corner]] |= bFace;
                        }
                    }
                }
            }

            // Gives corners the same number when they meet around a position without a hard edge between them.
            int32 NumberNormals(TVector<int32>& Normals) const
            {
                Normals.Reset();
                Normals.SetNum(Mesh.Corners.Num(), Constants::kIndexNone);
                TVector<int32> FirstOf(Mesh.Positions.Num(), Constants::kIndexNone);
                for (int32 Corner = Mesh.Corners.Num() - 1; Corner >= 0; --Corner)
                {
                    FirstOf[Mesh.Corners[Corner]] = Corner;
                }

                int32 Count = 0;
                for (const int32 Origin : FirstOf)
                {
                    if (Origin == Constants::kIndexNone)
                    {
                        continue;
                    }
                    int32 Start = Origin;
                    for (int32 Corner = Origin;;)
                    {
                        const int32 Neighbor = Twin[Corner] != Constants::kIndexNone ? Next[Twin[Corner]] : Constants::kIndexNone;
                        Start = bSmooth[Corner] == 0 || Neighbor == Constants::kIndexNone ? Corner : Start;
                        if (Neighbor == Constants::kIndexNone || Neighbor == Origin)
                        {
                            break;
                        }
                        Corner = Neighbor;
                    }

                    Normals[Start] = Count++;
                    for (int32 Corner = Twin[Previous[Start]]; Corner != Constants::kIndexNone && Corner != Start; Corner = Twin[Previous[Corner]])
                    {
                        Count += bSmooth[Corner] == 0 ? 1 : 0;
                        Normals[Corner] = Count - 1;
                    }
                }
                for (int32& Normal : Normals)
                {
                    Normal = Normal == Constants::kIndexNone ? Count++ : Normal;
                }
                return Count;
            }

        private:

            struct FEdge
            {
                uint64 Ends;
                int32  Corner;
            };

            template <typename TVisitor>
            static void ForEachShared(const TVector<FEdge>& Edges, TVisitor&& Visit)
            {
                for (int32 Begin = 0, End = 0; Begin < Edges.Num(); Begin = End)
                {
                    while (End < Edges.Num() && Edges[End].Ends == Edges[Begin].Ends)
                    {
                        ++End;
                    }
                    Visit(Begin, End);
                }
            }

            const FMesh&   Mesh;
            TVector<int32> Next;
            TVector<int32> Previous;
            // The one other edge between the same two positions, when there is exactly one.
            TVector<int32> Twin;
            TVector<uint8> bSmooth;
        };

        void GenerateNormals(FMesh& Mesh, const FMeshArrays& Arrays)
        {
            const int32 FaceCount = Mesh.FaceEnds.Num();
            const bool  bFlat     = !Arrays.bEdgeSmoothing && !Arrays.bFaceSmoothing;
            TVector<int32>&     Corners = Mesh.Normals.Corners;
            TVector<FDVector3>& Normals = Mesh.Normals.Values;
            Normals.SetNum(bFlat ? FaceCount : FSmoothFaces(Mesh, Arrays).NumberNormals(Corners), FDVector3(0.0));
            Corners.SetNum(Mesh.Corners.Num(), 0);
            for (int32 Face = 0; Face < FaceCount; ++Face)
            {
                const int32     First  = FirstCorner(Mesh, Face);
                const FDVector3 Normal = WeightedNormal(Mesh, First, Mesh.FaceEnds[Face] - First);
                if (bFlat)
                {
                    Normals[Face] = Normal;
                }
                for (int32 Corner = First; Corner < Mesh.FaceEnds[Face]; ++Corner)
                {
                    if (bFlat)
                    {
                        Corners[Corner] = Face;
                    }
                    else
                    {
                        Normals[Corners[Corner]] = Normals[Corners[Corner]] + Normal;
                    }
                }
            }
            for (FDVector3& Normal : Normals)
            {
                const double Length = Math::Length(Normal);
                Normal = Length > 0.0 ? Normal / Length : FDVector3(0.0);
            }
        }

        void SpreadMaterials(FMesh& Mesh, ELayerMapping Mapping)
        {
            const int32 FaceCount = Mesh.FaceEnds.Num();
            if (Mesh.Materials.Num() <= 1 || Mesh.FaceMaterials.IsEmpty() || Mapping == ELayerMapping::None)
            {
                Mesh.FaceMaterials.Reset();
                return;
            }
            const int32 Fill = Mapping == ELayerMapping::Same ? Mesh.FaceMaterials[0] : Mesh.FaceMaterials.Last();
            Mesh.FaceMaterials.SetNum(Mapping == ELayerMapping::Same ? 0 : Math::Min(FaceCount, Mesh.FaceMaterials.Num()));
            Mesh.FaceMaterials.SetNum(FaceCount, Fill);
            for (int32& Material : Mesh.FaceMaterials)
            {
                Material = Material >= 0 && Material < Mesh.Materials.Num() ? Material : 0;
            }
        }

        // The file keeps each axis of a matrix after the other, with a fourth number that is not used.
        FDoubleMatrix4 MatrixFrom(const TVector<double>& Numbers)
        {
            FDoubleMatrix4 Matrix(1.0);
            for (int32 Axis = 0; Axis < 4; ++Axis)
            {
                Matrix[Axis] = FDVector4(Numbers[Axis * 4], Numbers[Axis * 4 + 1], Numbers[Axis * 4 + 2], Axis == 3 ? 1.0 : 0.0);
            }
            return Matrix;
        }

        bool IsZero(const TVector<double>& Numbers)
        {
            constexpr int32 kAxes[] = { 0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14 };
            return Algo::AllOf(kAxes, [&](int32 At) { return Numbers[At] == 0.0; });
        }
    }

    void FFbxReader::CollectMesh(int32 Object)
    {
        const int32 Source = Objects[Object].Source;
        FMesh&       Mesh   = File.Meshes[ItemOf(Object)];
        FMeshArrays& Arrays = MeshArrays[ItemOf(Object)];
        Mesh.Name = Objects[Object].Name;
        if (Document.Find(Source, "Vertices") == Constants::kIndexNone)
        {
            return;
        }
        Reads.Add(Document.Find(Source, "Vertices"), Mesh.Positions);
        Reads.Add(Document.Find(Source, "PolygonVertexIndex"), Mesh.Corners);

        const auto MappingOf = [&](int32 Layer) { return FindMapping(Document.Text(Document.Find(Layer, "MappingInformationType"))); };
        const auto HasValues = [&](int32 Layer, FStringView Values) { const int32 Node = Document.Find(Layer, Values); return Node != Constants::kIndexNone && Document.ReadCost(Node) > 0 && MappingOf(Layer) != ELayerMapping::None; };
        const auto AddLayer  = [&](int32 Layer, FStringView Values, FStringView Indices, FLayerSource& From, auto& Into)
        {
            From.Mapping  = MappingOf(Layer);
            From.bIndexed = Document.Find(Layer, Indices) != Constants::kIndexNone;
            Reads.Add(Document.Find(Layer, Values), Into.Values);
            Reads.Add(Document.Find(Layer, Indices), From.Indices);
        };

        TInlineVector<int32, 8> UVLayers;
        TInlineVector<int32, 8> ColorLayers;
        for (const int32 Layer : Document.Children(Source))
        {
            const FStringView   Name    = Document.Name(Layer);
            const ELayerMapping Mapping = Name.StartsWith("LayerElement") ? MappingOf(Layer) : ELayerMapping::None;
            if (Name == "LayerElementNormal" && Arrays.Normals.Mapping == ELayerMapping::None && HasValues(Layer, "Normals"))
            {
                AddLayer(Layer, "Normals", "NormalsIndex", Arrays.Normals, Mesh.Normals);
            }
            else if (Name == "LayerElementUV" && HasValues(Layer, "UV"))
            {
                UVLayers.Add(Layer);
            }
            else if (Name == "LayerElementColor" && HasValues(Layer, "Colors"))
            {
                ColorLayers.Add(Layer);
            }
            else if (Name == "LayerElementMaterial" && Arrays.Materials == ELayerMapping::None && (Mapping == ELayerMapping::Face || Mapping == ELayerMapping::Same))
            {
                Arrays.Materials = Document.Find(Layer, "Materials") != Constants::kIndexNone ? Mapping : ELayerMapping::None;
                Reads.Add(Document.Find(Layer, "Materials"), Mesh.FaceMaterials);
            }
        }

        const auto BySet = [&](int32 A, int32 B) { return Document.Integer(A) < Document.Integer(B); };
        Algo::StableSort(UVLayers, BySet);
        Algo::StableSort(ColorLayers, BySet);
        for (const int32 Layer : UVLayers)
        {
            const int32 Set = Mesh.UVSets.Num();
            Mesh.UVSets.Add({ Document.Text(Document.Find(Layer, "Name")), static_cast<int32>(Document.Integer(Layer)) });
            if (Set < static_cast<int32>(std::size(Mesh.UVs)))
            {
                AddLayer(Layer, "UV", "UVIndex", Arrays.UVs[Set], Mesh.UVs[Set]);
            }
        }
        if (!ColorLayers.IsEmpty())
        {
            AddLayer(ColorLayers[0], "Colors", "ColorIndex", Arrays.Colors, Mesh.Colors);
        }
        if (Arrays.Normals.Mapping != ELayerMapping::None)
        {
            return;
        }

        Reads.Add(Document.Find(Source, "Edges"), Arrays.Edges);
        for (const int32 Layer : Document.Children(Source))
        {
            const FStringView Mapping = Document.Name(Layer) == "LayerElementSmoothing" ? Document.Text(Document.Find(Layer, "MappingInformationType")) : FStringView();
            const int32       Values  = Document.Find(Layer, "Smoothing");
            if (Mapping == "ByEdge" && !Arrays.bEdgeSmoothing && Values != Constants::kIndexNone)
            {
                Arrays.bEdgeSmoothing = true;
                Reads.Add(Values, Arrays.EdgeSmoothing);
            }
            else if (Mapping == "ByPolygon" && !Arrays.bFaceSmoothing && Values != Constants::kIndexNone)
            {
                Arrays.bFaceSmoothing = true;
                Reads.Add(Values, Arrays.FaceSmoothing);
            }
        }
    }

    bool FFbxReader::ReadMeshes()
    {
        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            if (Objects[Object].Kind == EKind::Mesh)
            {
                for (const int32 Material : HeldByMesh(Object, EKind::Material))
                {
                    File.Meshes[ItemOf(Object)].Materials.Add(ItemOf(Material));
                }
            }
        }

        std::atomic<bool> bIntact = true;
        Jobs::ParallelFor(static_cast<uint32>(File.Meshes.Num()), [&](uint32 i)
        {
            FMesh&       Mesh   = File.Meshes[i];
            FMeshArrays& Arrays = MeshArrays[i];
            if (!SplitFaces(Mesh))
            {
                bIntact = false;
                return;
            }
            SpreadLayer(Mesh, Arrays.Normals, Mesh.Normals);
            SpreadLayer(Mesh, Arrays.UVs[0], Mesh.UVs[0]);
            SpreadLayer(Mesh, Arrays.UVs[1], Mesh.UVs[1]);
            SpreadLayer(Mesh, Arrays.Colors, Mesh.Colors);
            SpreadMaterials(Mesh, Arrays.Materials);
            if (Mesh.Normals.IsEmpty())
            {
                GenerateNormals(Mesh, Arrays);
            }
        });
        return bIntact || Fail("a mesh uses points it does not have.");
    }

    TVector<int32> FFbxReader::HeldByMesh(int32 Object, EKind Kind) const
    {
        TVector<int32> Held;
        int32 Owner = Object;
        while (Owner != Constants::kIndexNone && Held.IsEmpty())
        {
            Objects.ForEachInto(Owner, [&](const FFbxObjects::FLink& Link)
            {
                if (Link.ToProperty.IsEmpty() && Objects[Link.From].Kind == Kind)
                {
                    Held.Add(Link.From);
                }
            });
            const bool bHelper = Owner != Object && NodeSources[Items[Owner]].bGeometryHelper;
            Owner = Owner == Object ? Objects.FirstFrom(Object, EKind::Node) : bHelper ? NodeSources[NodeSources[Items[Owner]].Parent].Object : Constants::kIndexNone;
        }
        return Held;
    }

    void FFbxReader::CollectCluster(int32 Object)
    {
        const int32 Source = Objects[Object].Source;
        FFbxFile::FCluster& Cluster = File.Clusters[ItemOf(Object)];
        FClusterArrays&     Arrays  = ClusterArrays[ItemOf(Object)];
        const int32 Vertices      = Document.Find(Source, "Indexes");
        const int32 Weights       = Document.Find(Source, "Weights");
        const int32 Transform     = Document.Find(Source, "Transform");
        const int32 TransformLink = Document.Find(Source, "TransformLink");
        if (Vertices != Constants::kIndexNone && Weights != Constants::kIndexNone)
        {
            Reads.Add(Vertices, Cluster.Vertices);
            Reads.Add(Weights, Cluster.Weights);
        }
        if (Transform != Constants::kIndexNone && TransformLink != Constants::kIndexNone)
        {
            Reads.Add(Transform, Arrays.Transform);
            Reads.Add(TransformLink, Arrays.TransformLink);
        }
    }

    void FFbxReader::CollectShape(int32 Object)
    {
        const int32       Source = Objects[Object].Source;
        FFbxFile::FShape& Shape  = File.Shapes[ItemOf(Object)];
        Reads.Add(Document.Find(Source, "Indexes"), Shape.Positions);
        Reads.Add(Document.Find(Source, "Vertices"), Shape.Offsets);
        Reads.Add(Document.Find(Source, "Normals"), Shape.Normals);
    }

    bool FFbxReader::ReadBlendShapes()
    {
        const auto ForEachHeld = [this](int32 Object, EKind Kind, auto&& Visit)
        {
            Objects.ForEachInto(Object, [&](const FFbxObjects::FLink& Link)
            {
                if (Link.FromProperty.IsEmpty() && Objects[Link.From].Kind == Kind)
                {
                    Visit(Link.From);
                }
            });
        };

        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            if (Objects[Object].Kind == EKind::Mesh)
            {
                ForEachHeld(Object, EKind::Blend, [&](int32 Blend)
                {
                    ForEachHeld(Blend, EKind::BlendChannel, [&](int32 Channel) { File.Meshes[ItemOf(Object)].BlendChannels.Add(ItemOf(Channel)); });
                });
            }
            else if (Objects[Object].Kind == EKind::BlendChannel)
            {
                FFbxFile::FBlendChannel& Channel = File.BlendChannels[ItemOf(Object)];
                Channel.Name    = Objects[Object].Name;
                Channel.Percent = Objects.Real(Object, "DeformPercent", 0.0);
                ForEachHeld(Object, EKind::Shape, [&](int32 Shape) { Channel.Shapes.Add(ItemOf(Shape)); });

                // Without a percentage for every shape they are spread evenly.
                const int32 Count = Channel.Shapes.Num();
                if (Channel.FullWeights.Num() < Count)
                {
                    Channel.FullWeights.SetNum(Count);
                    for (int32 i = 0; i < Count; ++i)
                    {
                        Channel.FullWeights[i] = 100.0 * (i + 1) / Count;
                    }
                }
            }
            else if (Objects[Object].Kind == EKind::Shape)
            {
                FFbxFile::FShape& Shape = File.Shapes[ItemOf(Object)];
                if (Shape.Positions.Num() != Shape.Offsets.Num())
                {
                    return Fail("a blend shape is damaged.");
                }
                if (Shape.Normals.Num() != Shape.Offsets.Num())
                {
                    Shape.Normals.Reset();
                }
            }
        }
        return true;
    }

    bool FFbxReader::ReadSkins()
    {
        constexpr int32 kMatrixSize = 16;
        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            if (Objects[Object].Kind == EKind::Mesh)
            {
                Objects.ForEachInto(Object, [&](const FFbxObjects::FLink& Link)
                {
                    if (Link.FromProperty.IsEmpty() && Objects[Link.From].Kind == EKind::Skin)
                    {
                        File.Meshes[ItemOf(Object)].Skins.Add(ItemOf(Link.From));
                    }
                });
            }
            else if (Objects[Object].Kind == EKind::Skin)
            {
                Objects.ForEachInto(Object, [&](const FFbxObjects::FLink& Link)
                {
                    if (Link.ToProperty.IsEmpty() && Objects[Link.From].Kind == EKind::Cluster)
                    {
                        File.Skins[ItemOf(Object)].Clusters.Add(ItemOf(Link.From));
                    }
                });
            }
            else if (Objects[Object].Kind == EKind::Cluster)
            {
                FFbxFile::FCluster& Cluster = File.Clusters[ItemOf(Object)];
                FClusterArrays&     Arrays  = ClusterArrays[ItemOf(Object)];
                const bool bMatrices = !Arrays.Transform.IsEmpty() || !Arrays.TransformLink.IsEmpty();
                if (Cluster.Vertices.Num() != Cluster.Weights.Num() || (bMatrices && (Arrays.Transform.Num() < kMatrixSize || Arrays.TransformLink.Num() < kMatrixSize)))
                {
                    return Fail("the weights of a bone are damaged.");
                }

                const int32 Bone = Objects.FirstInto(Object, EKind::Node);
                const int32 Skin = Objects.FirstFrom(Object, EKind::Skin);
                const int32 Mesh = Skin != Constants::kIndexNone ? Objects.FirstFrom(Skin, EKind::Mesh) : Constants::kIndexNone;
                int32       Node = Mesh != Constants::kIndexNone ? Objects.FirstFrom(Mesh, EKind::Node) : Constants::kIndexNone;
                Node = Node != Constants::kIndexNone ? ItemOf(Node) : Node;
                Cluster.Bone = Bone != Constants::kIndexNone ? ItemOf(Bone) : Bone;

                const FDoubleMatrix4 BoneToWorld = bMatrices && !IsZero(Arrays.TransformLink) ? MatrixFrom(Arrays.TransformLink) : FindBindPose(Cluster.Bone);
                FDoubleMatrix4 MeshToBone = bMatrices ? MatrixFrom(Arrays.Transform) : FDoubleMatrix4(1.0);
                if (Node != Constants::kIndexNone)
                {
                    const bool  bHelper = NodeSources[Node].bGeometryHelper;
                    const int32 Holder  = bHelper ? NodeSources[Node].Parent : Node;
                    MeshToBone = bMatrices && !IsZero(Arrays.Transform) ? MeshToBone : Math::Inverse(BoneToWorld) * File.Nodes[Holder].World;
                    Cluster.GeometryToBone = bHelper ? MeshToBone * File.Nodes[Node].Local.ToMatrix() : MeshToBone;
                }
                else
                {
                    Cluster.GeometryToBone = MeshToBone;
                }
                Cluster.GeometryToWorld = (Cluster.Bone != Constants::kIndexNone ? File.Nodes[Cluster.Bone].World : BoneToWorld) * Cluster.GeometryToBone;
            }
        }
        return true;
    }

    FDoubleMatrix4 FFbxReader::FindBindPose(int32 Bone) const
    {
        FDoubleMatrix4 BoneToWorld(1.0);
        if (Bone == Constants::kIndexNone)
        {
            return BoneToWorld;
        }
        const int32 Wanted = NodeSources[NodeSources[Bone].bScaleHelper ? NodeSources[Bone].Parent : Bone].Object;
        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            if (Objects[Object].Kind != EKind::Pose)
            {
                continue;
            }
            for (const int32 Entry : Document.Children(Objects[Object].Source))
            {
                const int32 Node = Document.Name(Entry) == "PoseNode" ? Document.Find(Entry, "Node") : Constants::kIndexNone;
                TVector<double> Numbers;
                if (Node != Constants::kIndexNone && Objects.Named(Node, 0) == Wanted && Document.Read(Document.Find(Entry, "Matrix"), Numbers) && Numbers.Num() >= 16)
                {
                    return MatrixFrom(Numbers);
                }
            }
        }
        return BoneToWorld;
    }
}
