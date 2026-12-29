#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/AABB.h"
#include "Core/Math/Math.h"
#include "Core/Serialization/Archiver.h"

namespace Lumina
{
    struct FMeshResource;
    struct FMeshletData;
    struct FSkinnedSurface;

    // One group of lanes solves a whole piece in its shared memory, which is what bounds it.
    constexpr uint32 kMaxClothParticles = 1024;
    constexpr uint32 kMaxClothPieces    = 16;

    // Which vertices of a mesh are cloth, by the same source vertices blend shapes name.
    struct RUNTIME_API FClothMap
    {
        static constexpr uint8 kNoPiece = 0xFF;

        // How far each vertex may leave the animation. 0 follows the bones and is not cloth, 255 swings freely.
        TVector<uint8>  Looseness;
        // Which piece of cloth each vertex belongs to, which one held still can too, or kNoPiece.
        TVector<uint8>  Pieces;
        // The most particles each piece is simulated with.
        TVector<uint16> Budgets;

        NODISCARD bool   IsEmpty() const { return Budgets.IsEmpty(); }
        NODISCARD uint32 NumVertices() const { return static_cast<uint32>(Looseness.Num()); }

        void Resize(uint32 NumVertices);

        // Renumbers source vertices after a pass moved or merged them, dropping any mapped to ~0.
        void Remap(TSpan<const uint32> OldToNew, uint32 NewCount);

        // Adds another mesh's cloth as pieces of its own, whose vertices start at FirstVertex here.
        void Append(const FClothMap& Source, uint32 FirstVertex);

        // Takes a piece out, leaving its vertices to the bones.
        void RemovePiece(uint32 Piece);

        // Paints To as From was painted, for a mesh that was imported again. Returns how many painted points found no place.
        uint32 Transfer(const FSkinnedSurface& From, const FClothMap& Source, const FSkinnedSurface& To);

        // OutReason names the first check that failed.
        NODISCARD bool IsConsistent(const FMeshletData& Meshlets, const char*& OutReason) const;

        bool operator==(const FClothMap&) const = default;

        friend RUNTIME_API FArchive& operator<<(FArchive& Ar, FClothMap& Data);
    };

    //~ Mirrored in Common.slang. Particles, and the numbers naming them, are counted within their piece unless said otherwise.

    struct FClothPiece
    {
        uint32 FirstParticle;
        // Pinned particles come first and only follow the bones.
        uint32 NumPinned;
        uint32 NumParticles;
        uint32 FirstBatch;
        uint32 NumStretchBatches;
        uint32 NumBatches;
        // The piece it was painted as, which its settings are kept under.
        uint32 Slot;
        // How far apart its particles are at rest.
        float  Spacing;
    };
    static_assert(sizeof(FClothPiece) == 32, "FClothPiece must match the GPU mirror (Common.slang)");

    struct FClothParticle
    {
        FVector3 Position;
        // 0 when pinned, 1 when free.
        float    Looseness;
        uint32   Joints[2];
        uint32   Weights;
        // The nearest pin along the cloth and how far off it is, which the particle can never exceed.
        uint32   Tether;
        float    TetherLength;
        uint32   FirstFan;
        uint32   NumFans;
        // Together with the normal it gives the particle a direction to turn by.
        uint32   Heading;
    };
    static_assert(sizeof(FClothParticle) == 48, "FClothParticle must match the GPU mirror (Common.slang)");

    // Holds two particles at their distance at rest.
    struct FClothConstraint
    {
        uint16 A;
        uint16 B;
        float  Rest;
    };
    static_assert(sizeof(FClothConstraint) == 8, "FClothConstraint must match the GPU mirror (Common.slang)");

    // Constraints that share no particle, so they can all be solved at once.
    struct FClothBatch
    {
        uint32 First;
        uint32 Count;
    };

    // The other two corners of a triangle around a particle, in winding order.
    struct FClothFan
    {
        uint16 B;
        uint16 C;
    };

    // Hangs one meshlet vertex on a triangle of particles, which are counted within the mesh.
    struct FClothBinding
    {
        static constexpr uint16 kNone = 0xFFFF;

        uint16 Particles[3] = { kNone, kNone, kNone };
        // UNORM16 weights of the last two particles, the first taking the rest.
        uint16 Weights[2] = {};
        uint16 Pad = 0;
    };
    static_assert(sizeof(FClothBinding) == 12, "FClothBinding must match the GPU mirror (Common.slang)");

    // The bindings of one meshlet, one to a vertex.
    struct FClothRange
    {
        static constexpr uint32 kNone = ~0u;

        uint32 FirstBinding = kNone;
        // The farthest any vertex sits from the particles that carry it.
        float  Reach = 0.0f;
    };

    // Points at the arrays below, and is what FMeshletHeaderGPU::ClothAddress names.
    struct alignas(16) FClothHeaderGPU
    {
        uint64 PiecesAddress;
        uint64 ParticlesAddress;
        uint64 ConstraintsAddress;
        uint64 BatchesAddress;
        uint64 FansAddress;
        uint64 RangesAddress;
        uint64 BindingsAddress;
        uint32 NumPieces;
        uint32 NumParticles;
    };
    static_assert(sizeof(FClothHeaderGPU) == 64, "FClothHeaderGPU must match the GPU mirror (Common.slang)");

    // Derived from the map at upload, so painting never touches the meshlets.
    struct FClothGpuData
    {
        TVector<FClothPiece>      Pieces;
        TVector<FClothParticle>   Particles;
        TVector<FClothConstraint> Constraints;
        TVector<FClothBatch>      Batches;
        TVector<FClothFan>        Fans;
        TVector<FClothRange>      Ranges;
        TVector<FClothBinding>    Bindings;
        // Everywhere the particles can be reached to from their pins, in bind pose.
        SAABB                     Bounds;
        // Loose vertices left to the bones because nothing they hang together with is pinned.
        uint32                    NumUnpinned = 0;

        NODISCARD bool IsEmpty() const { return Pieces.IsEmpty(); }
    };

    RUNTIME_API FClothGpuData BakeCloth(const FMeshResource& Resource);
}
