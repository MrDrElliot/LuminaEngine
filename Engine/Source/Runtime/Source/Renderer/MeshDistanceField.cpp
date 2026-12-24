#include "RuntimePCH.h"
#include "MeshDistanceField.h"

#include <cfloat>
#include <limits>
#include "MeshData.h"
#include "Core/Math/Math.h"
#include "Core/Math/SIMD/VTransform8.h"
#include "Core/Progress/SlowTask.h"
#include "Log/Log.h"
#include "Memory/MemoryTracking.h"
#include "TaskSystem/TaskSystem.h"
#include "Renderer/MeshQuantization.h"

namespace Lumina::DistanceField
{
    namespace
    {
        using namespace SIMD;

        constexpr uint32 kSignRayCount = 16;

        constexpr uint32 kWidth = VFloat8::Width;

        // Set on a child that is a leaf rather than a node.
        constexpr uint32 kLeafBit = 1u << 31;

        // Ten levels hold any triangle count a child index can name, and each leaves at most seven siblings waiting.
        constexpr uint32 kMaxStack = 80;

        struct FTriangle
        {
            FVector3 V0;
            FVector3 V1;
            FVector3 V2;
        };

        // The boxes of up to eight children, with infinity in the unused lanes so nothing ever reaches them.
        struct FNode8
        {
            VVector8 Min;
            VVector8 Max;
            uint32   Children[kWidth] = {};
        };

        // Each triangle as a corner and the two edges leaving it.
        struct FTriangle8
        {
            VVector8 V0;
            VVector8 E1;
            VVector8 E2;
        };

        // What the build sorts in place of the triangles, which are twice the size.
        struct FTriangleKey
        {
            // The three corners added up, which orders triangles as their centers would.
            FVector3 CornerSum;
            uint32   Index;
        };

        struct FBVH
        {
            TVector<FNode8>       Nodes;
            TVector<FTriangle8>   Leaves;
            TVector<FTriangle>    Triangles;
            TVector<FTriangleKey> Keys;
            uint32                Root = 0;
        };

        struct FSignRay
        {
            VVector8 Dir;
            VVector8 InvDir;
        };

        FORCEINLINE void GrowBounds(FVector3& Min, FVector3& Max, const FVector3& P)
        {
            Min = Math::Min(Min, P);
            Max = Math::Max(Max, P);
        }

        // Reorders the range about its longest axis and returns the middle, rounded so that leaves fill up.
        uint32 SplitRange(FBVH& BVH, uint32 Begin, uint32 End)
        {
            FVector3 Min(FLT_MAX);
            FVector3 Max(-FLT_MAX);
            for (uint32 i = Begin; i < End; ++i)
            {
                GrowBounds(Min, Max, BVH.Keys[i].CornerSum);
            }

            const FVector3 Spread = Max - Min;
            int32 Axis = 0;
            if (Spread.y > Spread[Axis]) { Axis = 1; }
            if (Spread.z > Spread[Axis]) { Axis = 2; }

            const uint32 Mid = Begin + Math::AlignUp((End - Begin) / 2u, kWidth);
            Algo::NthElement(BVH.Keys.begin() + Begin, BVH.Keys.begin() + Mid, BVH.Keys.begin() + End,
                [Axis](const FTriangleKey& A, const FTriangleKey& B) { return A.CornerSum[Axis] < B.CornerSum[Axis]; });
            return Mid;
        }

        template<typename TVectorAt>
        FORCEINLINE VVector8 LoadVectors8(TVectorAt&& VectorAt)
        {
            alignas(32) float X[kWidth], Y[kWidth], Z[kWidth];
            for (uint32 Lane = 0; Lane < kWidth; ++Lane)
            {
                const FVector3 V = VectorAt(Lane);
                X[Lane] = V.x;
                Y[Lane] = V.y;
                Z[Lane] = V.z;
            }
            return { VFloat8::LoadAligned(X), VFloat8::LoadAligned(Y), VFloat8::LoadAligned(Z) };
        }

        uint32 BuildLeaf(FBVH& BVH, uint32 Begin, uint32 End, FVector3& OutMin, FVector3& OutMax)
        {
            // A short leaf repeats its last triangle, which changes no answer.
            const auto At = [&BVH, Begin, End](uint32 Lane) -> const FTriangle& { return BVH.Triangles[BVH.Keys[Math::Min(Begin + Lane, End - 1u)].Index]; };
            for (uint32 Lane = 0; Lane < kWidth; ++Lane)
            {
                GrowBounds(OutMin, OutMax, At(Lane).V0);
                GrowBounds(OutMin, OutMax, At(Lane).V1);
                GrowBounds(OutMin, OutMax, At(Lane).V2);
            }
            BVH.Leaves.Add(FTriangle8{
                LoadVectors8([&At](uint32 Lane) { return At(Lane).V0; }),
                LoadVectors8([&At](uint32 Lane) { return At(Lane).V1 - At(Lane).V0; }),
                LoadVectors8([&At](uint32 Lane) { return At(Lane).V2 - At(Lane).V0; }) });
            return ((uint32)BVH.Leaves.Num() - 1u) | kLeafBit;
        }

        // Returns the child index of what it built and grows the bounds to hold it.
        uint32 BuildNode(FBVH& BVH, uint32 Begin, uint32 End, FVector3& OutMin, FVector3& OutMax)
        {
            if (End - Begin <= kWidth)
            {
                return BuildLeaf(BVH, Begin, End, OutMin, OutMax);
            }

            // Halves the longest range until there are eight, or until every one fits a leaf.
            FUIntVector2 Ranges[kWidth] = { FUIntVector2(Begin, End) };
            uint32 NumRanges = 1;
            while (NumRanges < kWidth)
            {
                FUIntVector2& Longest = *Algo::MaxElement(Ranges, Ranges + NumRanges,
                    [](const FUIntVector2& A, const FUIntVector2& B) { return A.y - A.x < B.y - B.x; });
                if (Longest.y - Longest.x <= kWidth)
                {
                    break;
                }
                const uint32 Mid = SplitRange(BVH, Longest.x, Longest.y);
                Ranges[NumRanges++] = FUIntVector2(Mid, Longest.y);
                Longest.y = Mid;
            }

            FVector3 Min[kWidth];
            FVector3 Max[kWidth];
            Algo::Fill(Min, FVector3(std::numeric_limits<float>::infinity()));
            Algo::Fill(Max, FVector3(std::numeric_limits<float>::infinity()));

            FNode8 Node;
            for (uint32 Child = 0; Child < NumRanges; ++Child)
            {
                Max[Child] = FVector3(-FLT_MAX);
                Node.Children[Child] = BuildNode(BVH, Ranges[Child].x, Ranges[Child].y, Min[Child], Max[Child]);
                GrowBounds(OutMin, OutMax, Min[Child]);
                GrowBounds(OutMin, OutMax, Max[Child]);
            }
            Node.Min = LoadVectors8([&Min](uint32 Lane) { return Min[Lane]; });
            Node.Max = LoadVectors8([&Max](uint32 Lane) { return Max[Lane]; });
            BVH.Nodes.Add(Node);
            return (uint32)BVH.Nodes.Num() - 1u;
        }

        void BuildBVH(FBVH& BVH)
        {
            LUMINA_PROFILE_SCOPE();

            const uint32 NumTriangles = (uint32)BVH.Triangles.Num();
            BVH.Leaves.Reserve(NumTriangles / kWidth + 1u);
            BVH.Keys.SetNumUninitialized(NumTriangles);
            for (uint32 i = 0; i < NumTriangles; ++i)
            {
                const FTriangle& T = BVH.Triangles[i];
                BVH.Keys[i] = { T.V0 + T.V1 + T.V2, i };
            }

            FVector3 Min(FLT_MAX);
            FVector3 Max(-FLT_MAX);
            BVH.Root = BuildNode(BVH, 0u, NumTriangles, Min, Max);
        }

        // Visits leaves nearest first, skipping any whose key is not below Best, which TestLeaf lowers as it finds something closer.
        template<typename TBoxKeys, typename TTestLeaf>
        FORCEINLINE void Traverse(const FBVH& BVH, const float& Best, TBoxKeys&& BoxKeys, TTestLeaf&& TestLeaf)
        {
            struct FEntry
            {
                float  Key;
                uint32 Child;
            };
            FEntry Stack[kMaxStack];
            Stack[0] = { 0.0f, BVH.Root };
            uint32 StackSize = 1;

            while (StackSize > 0)
            {
                const FEntry Entry = Stack[--StackSize];
                if (Entry.Key >= Best)
                {
                    continue;
                }
                if ((Entry.Child & kLeafBit) != 0u)
                {
                    TestLeaf(BVH.Leaves[Entry.Child & ~kLeafBit]);
                    continue;
                }

                const FNode8& Node = BVH.Nodes[Entry.Child];
                const VFloat8 Keys = BoxKeys(Node);
                alignas(32) float KeyLanes[kWidth];
                Keys.StoreAligned(KeyLanes);

                const uint32 First = StackSize;
                for (uint32 Hits = (uint32)MoveMask(CmpLt(Keys, VFloat8::Broadcast(Best))); Hits != 0u; Hits &= Hits - 1u)
                {
                    const uint32 Lane = (uint32)Math::CountTrailingZeros64(Hits);
                    uint32 At = StackSize++;
                    for (; At > First && Stack[At - 1u].Key < KeyLanes[Lane]; --At)
                    {
                        Stack[At] = Stack[At - 1u];
                    }
                    Stack[At] = { KeyLanes[Lane], Node.Children[Lane] };
                }
            }
        }

        // Ericson's closest point on a triangle, with every region worked out and the right one selected.
        FORCEINLINE VFloat8 DistanceSquared8(const FTriangle8& T, const VVector8& P)
        {
            const VFloat8 Zero = VFloat8::Zero();
            const VFloat8 One  = VFloat8::Broadcast(1.0f);

            const VVector8 AP = P - T.V0;
            const VVector8 BP = AP - T.E1;
            const VVector8 CP = AP - T.E2;
            const VFloat8 D1 = Dot(T.E1, AP);
            const VFloat8 D2 = Dot(T.E2, AP);
            const VFloat8 D3 = Dot(T.E1, BP);
            const VFloat8 D4 = Dot(T.E2, BP);
            const VFloat8 D5 = Dot(T.E1, CP);
            const VFloat8 D6 = Dot(T.E2, CP);
            const VFloat8 VA = D3 * D6 - D5 * D4;
            const VFloat8 VB = D5 * D2 - D1 * D6;
            const VFloat8 VC = D1 * D4 - D3 * D2;

            const VFloat8 InvArea = Reciprocal(VA + VB + VC);
            VFloat8 V = VB * InvArea;
            VFloat8 W = VC * InvArea;

            // The regions share borders, so the ones that take precedence are selected last.
            const auto SelectRegion = [&V, &W](VFloat8 Inside, VFloat8 RegionV, VFloat8 RegionW)
            {
                V = Select(Inside, RegionV, V);
                W = Select(Inside, RegionW, W);
            };
            const VFloat8 FromB = D4 - D3;
            const VFloat8 FromC = D5 - D6;
            const VFloat8 AlongBC = FromB / (FromB + FromC);
            SelectRegion(And(CmpLe(VA, Zero), And(CmpGe(FromB, Zero), CmpGe(FromC, Zero))), One - AlongBC, AlongBC);
            SelectRegion(And(CmpLe(VB, Zero), And(CmpGe(D2, Zero), CmpLe(D6, Zero))), Zero, D2 / (D2 - D6));
            SelectRegion(And(CmpGe(D6, Zero), CmpLe(D5, D6)), Zero, One);
            SelectRegion(And(CmpLe(VC, Zero), And(CmpGe(D1, Zero), CmpLe(D3, Zero))), D1 / (D1 - D3), Zero);
            SelectRegion(And(CmpGe(D3, Zero), CmpLe(D4, D3)), One, Zero);
            SelectRegion(And(CmpLe(D1, Zero), CmpLe(D2, Zero)), Zero, Zero);

            const VVector8 ToClosest = T.E1 * V + T.E2 * W - AP;
            return Dot(ToClosest, ToClosest);
        }

        // The squared distance to the nearest triangle, or Limit when none is nearer.
        float ClosestDistanceSquared(const FBVH& BVH, const FVector3& Point, float Limit)
        {
            const VVector8 P = BroadcastVector8(Point);
            float Best = Limit;
            Traverse(BVH, Best,
                [&P](const FNode8& Node)
                {
                    const VVector8 Zero = BroadcastVector8(FVector3(0.0f));
                    const VVector8 Outside = Max(Max(Node.Min - P, P - Node.Max), Zero);
                    return Dot(Outside, Outside);
                },
                [&P, &Best](const FTriangle8& Leaf)
                {
                    // A degenerate edge divides to NaN, and Min answers that with its second argument.
                    Best = HorizontalMin(Min(DistanceSquared8(Leaf, P), VFloat8::Broadcast(Best)));
                });
            return Best;
        }

        // True when the first surface the ray meets is a backface, i.e. this ray votes "inside".
        bool RayHitsBackface(const FBVH& BVH, const FVector3& Point, const FSignRay& Ray)
        {
            const VVector8 Origin   = BroadcastVector8(Point);
            const VFloat8  Zero     = VFloat8::Zero();
            const VFloat8  One      = VFloat8::Broadcast(1.0f);
            const VFloat8  Infinity = VFloat8::Broadcast(std::numeric_limits<float>::infinity());

            float Best = FLT_MAX;
            bool  bBackface = false;
            Traverse(BVH, Best,
                [&](const FNode8& Node)
                {
                    const VVector8 T0 = (Node.Min - Origin) * Ray.InvDir;
                    const VVector8 T1 = (Node.Max - Origin) * Ray.InvDir;
                    const VVector8 Lo = Min(T0, T1);
                    const VVector8 Hi = Max(T0, T1);
                    const VFloat8 Near = Max(Max(Lo.X, Lo.Y), Max(Lo.Z, Zero));
                    const VFloat8 Far  = Min(Min(Hi.X, Hi.Y), Hi.Z);
                    return Select(CmpLe(Near, Far), Near, Infinity);
                },
                [&](const FTriangle8& Leaf)
                {
                    const VVector8 Pv     = Cross(Ray.Dir, Leaf.E2);
                    const VFloat8  Det    = Dot(Leaf.E1, Pv);
                    const VFloat8  InvDet = Reciprocal(Det);
                    const VVector8 Tv     = Origin - Leaf.V0;
                    const VVector8 Qv     = Cross(Tv, Leaf.E1);
                    const VFloat8  U      = Dot(Tv, Pv) * InvDet;
                    const VFloat8  V      = Dot(Ray.Dir, Qv) * InvDet;
                    const VFloat8  T      = Dot(Leaf.E2, Qv) * InvDet;

                    const VFloat8 InTriangle = And(CmpGe(U, Zero), And(CmpGe(V, Zero), CmpLe(U + V, One)));
                    const VFloat8 InReach    = And(CmpGt(T, VFloat8::Broadcast(1e-6f)), CmpLt(T, VFloat8::Broadcast(Best)));
                    const VFloat8 Hit        = And(CmpGe(Abs(Det), VFloat8::Broadcast(1e-12f)), And(InTriangle, InReach));
                    if (None(Hit))
                    {
                        return;
                    }

                    const VFloat8 Reached = Select(Hit, T, Infinity);
                    Best = HorizontalMin(Reached);
                    // The determinant is negative where the ray leaves through the back.
                    const uint32 Nearest = (uint32)MoveMask(CmpEq(Reached, VFloat8::Broadcast(Best)));
                    bBackface = ((uint32)MoveMask(Det) & Nearest & (0u - Nearest)) != 0u;
                });
            return bBackface;
        }

        void BuildSignRays(FSignRay (&OutRays)[kSignRayCount])
        {
            constexpr float GoldenAngle = 2.39996322972865332f;   // pi * (3 - sqrt(5))
            // Finite, so a ray running along a box face multiplies out to zero there instead of NaN.
            constexpr float MaxInverse = 1e30f;

            for (uint32 i = 0; i < kSignRayCount; ++i)
            {
                const float Z     = 1.0f - (2.0f * (float)i + 1.0f) / (float)kSignRayCount;
                const float Rad   = Math::Sqrt(Math::Max(0.0f, 1.0f - Z * Z));
                const float Theta = GoldenAngle * (float)i;
                const FVector3 Dir(Math::Cos(Theta) * Rad, Math::Sin(Theta) * Rad, Z);
                OutRays[i].Dir    = BroadcastVector8(Dir);
                OutRays[i].InvDir = BroadcastVector8(Math::Clamp(FVector3(1.0f) / Dir, FVector3(-MaxInverse), FVector3(MaxInverse)));
            }
        }

        // Whether most of the rays leave through a backface, stopping once the rest cannot change that.
        bool IsInside(const FBVH& BVH, const FVector3& Point, const FSignRay (&Rays)[kSignRayCount])
        {
            uint32 Inside = 0;
            for (uint32 Ray = 0; Ray < kSignRayCount; ++Ray)
            {
                Inside += RayHitsBackface(BVH, Point, Rays[Ray]) ? 1u : 0u;
                const uint32 Outside = Ray + 1u - Inside;
                if (Inside * 2u > kSignRayCount || Outside * 2u >= kSignRayCount)
                {
                    break;
                }
            }
            return Inside * 2u > kSignRayCount;
        }

        void GatherTriangles(const FMeshResource& Resource, TVector<FTriangle>& Out)
        {
            const FMeshletData& MD = Resource.MeshletData;
            const bool bSkinned    = Resource.bSkinnedMesh;

            const size_t VertexCount = bSkinned ? MD.MeshletSkinnedVertices.Num() : MD.VertexPositions.Num();
            if (MD.Meshlets.IsEmpty() || VertexCount == 0)
            {
                return;
            }

            for (const FGeometrySurface& Surface : Resource.GeometrySurfaces)
            {
                const uint32 Offset = Surface.LODMeshletOffset[0];
                const uint32 Count  = Surface.FinestMeshletCount(MD);

                for (uint32 m = 0; m < Count; ++m)
                {
                    if (Offset + m >= static_cast<unsigned int>(MD.Meshlets.Num()))
                    {
                        break;
                    }

                    const FMeshlet& Meshlet = MD.Meshlets[Offset + m];
                    for (uint32 t = 0; t < Meshlet.TriangleCount; ++t)
                    {
                        const uint32 DwordIndex = Meshlet.TriangleOffset + t;
                        if (DwordIndex >= static_cast<uint32>(MD.MeshletTriangles.Num()))
                        {
                            break;
                        }

                        const uint32 Packed = MD.MeshletTriangles[DwordIndex];
                        const uint32 L0 = Packed & 0xFFu;
                        const uint32 L1 = (Packed >> 8) & 0xFFu;
                        const uint32 L2 = (Packed >> 16) & 0xFFu;

                        if (L0 >= Meshlet.VertexCount || L1 >= Meshlet.VertexCount || L2 >= Meshlet.VertexCount)
                        {
                            continue;
                        }

                        Out.Emplace(GetMeshletVertexPosition(MD, Meshlet, L0, bSkinned),
                                    GetMeshletVertexPosition(MD, Meshlet, L1, bSkinned),
                                    GetMeshletVertexPosition(MD, Meshlet, L2, bSkinned));
                    }
                }
            }
        }
    }

    bool Build(const FMeshResource& Resource, const SDistanceFieldBuildSettings& Settings,
               FDistanceFieldVolume& OutVolume, FScopedSlowTask* Progress)
    {
        LUMINA_PROFILE_SCOPE();
        LUMINA_MEMORY_SCOPE("Meshes");

        OutVolume = FDistanceFieldVolume{};

        if (!Settings.bEnabled)
        {
            return false;
        }

        if (Resource.bSkinnedMesh)
        {
            LOG_WARN("Distance field skipped for skeletal mesh '{}': a baked field cannot follow skinning, "
                     "so it would describe the bind pose regardless of the current animation.",
                     *Resource.Name);
            return false;
        }

        if (Progress)
        {
            Progress->UpdateMessage("Building distance field...");
        }

        FBVH BVH;
        GatherTriangles(Resource, BVH.Triangles);
        if (BVH.Triangles.IsEmpty())
        {
            LOG_WARN("Distance field skipped for mesh '{}': no triangles.", *Resource.Name);
            return false;
        }

        FVector3 BoundsMin(FLT_MAX);
        FVector3 BoundsMax(-FLT_MAX);
        for (const FTriangle& T : BVH.Triangles)
        {
            GrowBounds(BoundsMin, BoundsMax, T.V0);
            GrowBounds(BoundsMin, BoundsMax, T.V1);
            GrowBounds(BoundsMin, BoundsMax, T.V2);
        }

        const FVector3 MeshSize  = BoundsMax - BoundsMin;
        const float    MaxExtent = Math::Max(MeshSize.x, Math::Max(MeshSize.y, MeshSize.z));
        if (!(MaxExtent > 0.0f))
        {
            LOG_WARN("Distance field skipped for mesh '{}': degenerate bounds.", *Resource.Name);
            return false;
        }

        const uint32 Resolution  = Math::Clamp(Settings.Resolution, 4u, 256u);
        const float  BandScale   = Math::Clamp(Settings.NarrowBandScale, 0.01f, 1.0f);
        const float  MaxDistance = MaxExtent * BandScale;

        const FVector3 PaddedMin  = BoundsMin - FVector3(MaxDistance);
        const FVector3 PaddedSize = MeshSize + FVector3(MaxDistance * 2.0f);

        const float VoxelSize = Math::Max(PaddedSize.x, Math::Max(PaddedSize.y, PaddedSize.z)) / (float)Resolution;

        FUIntVector3 Dimensions;
        for (int32 Axis = 0; Axis < 3; ++Axis)
        {
            const uint32 Steps = (uint32)Math::Ceil(PaddedSize[Axis] / VoxelSize);
            Dimensions[Axis] = Math::Clamp(Steps, 2u, Resolution);
        }

        const FVector3 VolumeSize(Dimensions.x * VoxelSize, Dimensions.y * VoxelSize, Dimensions.z * VoxelSize);
        const FVector3 VolumeMin = PaddedMin + (PaddedSize - VolumeSize) * 0.5f;

        BuildBVH(BVH);

        FSignRay SignRays[kSignRayCount];
        BuildSignRays(SignRays);

        const size_t VoxelCount = (size_t)Dimensions.x * Dimensions.y * Dimensions.z;

        OutVolume.Dimensions  = Dimensions;
        OutVolume.VolumeMin   = VolumeMin;
        OutVolume.VolumeSize  = VolumeSize;
        OutVolume.MaxDistance = MaxDistance;
        OutVolume.bTwoSided   = Settings.bTwoSided;
        OutVolume.Distances.SetNum(IntCastChecked<int32>(VoxelCount));

        const bool  bTwoSided  = Settings.bTwoSided;
        const float EncodeRcp  = 1.0f / MaxDistance;
        uint8* const Distances = OutVolume.Distances.GetData();

        Jobs::ParallelFor(Dimensions.z, [&](uint32 Z)
        {
            LUMINA_PROFILE_SECTION("Distance Field Slice");

            for (uint32 Y = 0; Y < Dimensions.y; ++Y)
            {
                float Distance = MaxDistance;
                for (uint32 X = 0; X < Dimensions.x; ++X)
                {
                    const FVector3 P = VolumeMin + FVector3(
                        ((float)X + 0.5f) * VoxelSize,
                        ((float)Y + 0.5f) * VoxelSize,
                        ((float)Z + 0.5f) * VoxelSize);

                    // No surface is farther than the last voxel's plus the step between them, and past the band every distance encodes alike.
                    const float Limit = Math::Min(Math::Abs(Distance) + VoxelSize * 1.001f, MaxDistance);
                    Distance = Math::Sqrt(ClosestDistanceSquared(BVH, P, Limit * Limit));

                    if (!bTwoSided)
                    {
                        const bool bMayBeInside =
                               P.x >= BoundsMin.x && P.x <= BoundsMax.x
                            && P.y >= BoundsMin.y && P.y <= BoundsMax.y
                            && P.z >= BoundsMin.z && P.z <= BoundsMax.z;

                        if (bMayBeInside && IsInside(BVH, P, SignRays))
                        {
                            Distance = -Distance;
                        }
                    }

                    const float Normalized = bTwoSided
                        ? Math::Clamp(Distance * EncodeRcp, 0.0f, 1.0f)
                        : Math::Clamp(Distance * EncodeRcp * 0.5f + 0.5f, 0.0f, 1.0f);

                    const size_t Index = ((size_t)Z * Dimensions.y + Y) * Dimensions.x + X;
                    Distances[Index] = (uint8)(Normalized * 255.0f + 0.5f);
                }
            }
        });

        LOG_INFO("Built distance field for mesh '{}': {}x{}x{} ({} KB) from {} triangles.",
                 *Resource.Name, Dimensions.x, Dimensions.y, Dimensions.z,
                 VoxelCount / 1024, BVH.Triangles.Num());

        return true;
    }
}
