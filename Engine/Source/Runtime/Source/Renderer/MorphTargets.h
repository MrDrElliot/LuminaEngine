#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Serialization/Archiver.h"

namespace Lumina
{
    struct FMeshletData;

    // One vertex's packed offsets, as SNORM16 position fractions of the frame's Scale and halved normal deltas. Mirrored in Common.slang.
    struct FMorphDelta
    {
        int16 Position[3];
        int16 Normal[3];

        bool operator==(const FMorphDelta&) const = default;
    };
    static_assert(sizeof(FMorphDelta) == 12, "FMorphDelta must match the GPU mirror (Common.slang)");
    static_assert(TCanBulkSerialize<FMorphDelta>::value);

    struct FMorphOffset
    {
        uint32   Vertex;
        FVector3 Position;
        FVector3 Normal;
    };

    // One sculpted shape, holding only the vertices it moves.
    struct RUNTIME_API FMorphFrame
    {
        // The target weight this shape is fully reached at, 1 unless it is an in-between.
        float                Weight = 1.0f;
        // The largest position component, which every delta is a fraction of so a vertex shared by meshlets decodes to identical bits.
        float                Scale = 0.0f;
        // Source vertices in ascending order, in step with Deltas.
        TVector<uint32>      Vertices;
        TVector<FMorphDelta> Deltas;

        // Offsets may come in any order, and those too small to see are dropped.
        void Pack(TVector<FMorphOffset>&& Offsets);

        NODISCARD FMorphOffset Unpack(int32 Index) const;
        NODISCARD TVector<FMorphOffset> UnpackAll() const;

        bool operator==(const FMorphFrame&) const = default;

        friend RUNTIME_API FArchive& operator<<(FArchive& Ar, FMorphFrame& Data);
    };

    struct RUNTIME_API FMorphTarget
    {
        FName                Name;
        // In ascending weight, with the full shape last.
        TVector<FMorphFrame> Frames;

        // One weight per frame, so an in-between fades into the next shape instead of adding to it.
        void GetFrameWeights(float Weight, float* OutWeights) const;

        // The offsets the target adds at Weight, summed over the frames it passes through.
        NODISCARD TVector<FMorphOffset> Sample(float Weight) const;

        bool operator==(const FMorphTarget&) const = default;

        friend RUNTIME_API FArchive& operator<<(FArchive& Ar, FMorphTarget& Data);
    };

    // Every blend shape of one mesh. Deltas name source vertices, and FMeshletData::MeshletSourceVertices ties those to the meshlets of every LOD.
    struct RUNTIME_API FMorphTargetSet
    {
        TVector<FMorphTarget> Targets;
        uint32                NumVertices = 0;

        NODISCARD bool IsEmpty() const { return Targets.IsEmpty(); }

        // Hint is where the name is likely to be, so names walked in the set's own order each cost one compare.
        NODISCARD int32 Find(FName Name, int32 Hint = 0) const;

        // Every target's frames in order, which is how the GPU numbers shapes.
        NODISCARD uint32 GetNumShapes() const;

        // Renumbers source vertices after a pass moved or merged them, dropping any mapped to ~0.
        void Remap(TSpan<const uint32> OldToNew, uint32 NewCount);

        // Gives every new vertex the offsets of the one it was split from, which SourceOf names.
        void Expand(TSpan<const uint32> SourceOf);

        // Follows the mesh through a scale, a turn or a mirror. A NormalSign of -1 turns its normals over as well.
        void Transform(const FMatrix3& Linear, float NormalSign = 1.0f);

        // Wanted, with a number added when a target already has the name.
        NODISCARD FName MakeUniqueName(FName Wanted) const;

        // One key per vertex, equal only for vertices every target moves alike.
        NODISCARD TVector<uint64> BuildVertexKeys(uint32 VertexCount) const;

        // Adds another mesh's targets, whose vertices start at FirstVertex here. Targets of one name become one.
        void Append(const FMorphTargetSet& Source, uint32 FirstVertex);

        // How far each source vertex can move along each axis with every target at once.
        NODISCARD TVector<FVector3> GetVertexReach() const;

        // OutReason names the first check that failed.
        NODISCARD bool IsConsistent(const FMeshletData& Meshlets, const char*& OutReason) const;

        friend RUNTIME_API FArchive& operator<<(FArchive& Ar, FMorphTargetSet& Data);
    };

    // Names the source vertex of every meshlet vertex for a mesh that was imported without blend shapes, telling them apart by what they hold. Returns how many there are.
    RUNTIME_API uint32 WeldMeshletVertices(const FMeshletData& Meshlets, TVector<uint32>& OutSourceVertices);

    // The weights a mesh can be posed with, which its cull bounds are sized for.
    constexpr float kMaxMorphWeight = 1.0f;

    // Weights reach the GPU ahead of the bones in the pose's own slice, eight 32-bit words to a bone's record. The first word is the shape count.
    constexpr uint32 kMorphWordsPerRecord = 8;

    constexpr uint32 GetMorphWeightRecords(uint32 NumShapes)
    {
        return NumShapes == 0u ? 0u : (NumShapes + kMorphWordsPerRecord) / kMorphWordsPerRecord;
    }

    // Turns one weight per target into the records the GPU reads, sized by GetMorphWeightRecords.
    RUNTIME_API void PackMorphWeights(const FMorphTargetSet& Set, TSpan<const float> TargetWeights, uint32* OutWords);

    // The shapes of one meshlet, as a run of FMorphGpuData::Blocks.
    struct FMorphRange
    {
        uint32 FirstBlock = 0;
        uint32 NumBlocks  = 0;
    };

    // What one shape does to one meshlet.
    struct alignas(16) FMorphBlock
    {
        uint32 Shape;
        float  Scale;
        // The farthest any of the meshlet's vertices moves, which grows its cull sphere.
        float  Reach;
        // The first moved vertex's delta, the rest following in the order of the mask's bits.
        uint32 FirstDelta;
        uint32 MovedMask[2];
        uint32 Pad[2];
    };
    static_assert(sizeof(FMorphBlock) == 32, "FMorphBlock must match the GPU mirror (Common.slang)");

    // Points at the arrays below, and is what FMeshletHeaderGPU::MorphAddress names.
    struct alignas(16) FMorphHeaderGPU
    {
        uint64 RangesAddress;
        uint64 BlocksAddress;
        uint64 DeltasAddress;
        uint32 NumShapes;
        uint32 WeightRecords;
    };
    static_assert(sizeof(FMorphHeaderGPU) == 32, "FMorphHeaderGPU must match the GPU mirror (Common.slang)");

    // Derived from the set at upload, so an edit never touches the meshlets.
    struct FMorphGpuData
    {
        TVector<FMorphRange> Ranges;
        TVector<FMorphBlock> Blocks;
        TVector<FMorphDelta> Deltas;
    };

    RUNTIME_API FMorphGpuData BakeMorphTargets(const FMorphTargetSet& Set, const FMeshletData& Meshlets);

    // Finds the normals a sculpted or imported shape needs by turning each authored normal with the faces around it.
    class RUNTIME_API FMorphNormalSolver
    {
    public:

        FMorphNormalSolver(TSpan<const FVector3> InPositions, TSpan<const uint32> InNormals, TSpan<const uint32> InIndices);

        // Replaces the normal offsets, adding vertices that stay put next to ones that move. Safe from any thread.
        void Solve(TVector<FMorphOffset>& Offsets) const;

    private:

        NODISCARD FVector3 GroupNormal(uint32 Group, const TVector<FVector3>& At) const;

        TVector<FVector3> Positions;
        TVector<FVector3> Normals;
        TVector<uint32>   Indices;

        // Vertices sharing a position and a normal turn together, so a UV seam stays smooth and a hard edge stays hard.
        TVector<uint32>   VertexGroup;
        TVector<uint32>   GroupVertexStart;
        TVector<uint32>   GroupVertices;
        TVector<uint32>   GroupTriangleStart;
        TVector<uint32>   GroupTriangles;
        TVector<FVector3> GroupNormals;
    };
}
