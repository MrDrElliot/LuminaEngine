#pragma once

#include "Containers/Vector.h"
#include "Core/Math/Vector/Vector.h"
#include "Core/Templates/Optional.h"

namespace Lumina
{
    struct FDynamicMeshBuildData;

    // Takes rough pits and holes out of triangle geometry, for bullets, blasts and tools that dig into what they hit.
    namespace MeshCarve
    {
        // An outline around a point on a surface, and the stretch of depth it is cut through.
        struct RUNTIME_API FCut
        {
            FVector3 Center = FVector3(0.0f);
            // Unit vectors at right angles, the way the cut goes in and the direction of its first spoke.
            FVector3 Into = FVector3(0.0f, 0.0f, 1.0f);
            FVector3 Across = FVector3(1.0f, 0.0f, 0.0f);
            // How far the outline reaches along each of at least three evenly spread spokes.
            TVector<float> Reach;
            float From = -0.04f;
            float To = 0.1f;

            [[nodiscard]] FVector3 Spoke(int32 Index) const;
            [[nodiscard]] FVector3 PointAt(int32 Index, float Distance, float Depth) const;
            [[nodiscard]] float Widest() const;
            [[nodiscard]] float Mean() const;
        };

        // One outline of the new surface inside a cut, on the spokes of the cut it lines.
        struct FRing
        {
            float Depth = 0.0f;
            TVector<float> Reach;
            uint32 Color = 0xFFFFFFFFu;
        };

        // What closes the inside of a cut, from the surface to the last ring and across it unless the cut goes right through.
        struct FLining
        {
            TVector<FRing> Rings;
            bool bFloor = true;
            float FloorDepth = 0.0f;
            uint32 FloorColor = 0xFFFFFFFFu;
        };

        // Pulls the spokes in to where the flat surface around the center ends, on the near face or the one facing away.
        RUNTIME_API void KeepOnSurface(const TVector<FVector3>& Positions, const TVector<uint32>& Indices, FCut& Cut, bool bFarFace = false);

        // How deep the solid behind a point on its surface is, or none when it is open or deeper than Deepest.
        [[nodiscard]] RUNTIME_API TOptional<float> SolidDepth(const TVector<FVector3>& Positions, const TVector<uint32>& Indices, const FVector3& At, const FVector3& Into, float Deepest);

        // Takes away everything inside a cut, leaving the rest as it looked. False when nothing was in it.
        RUNTIME_API bool Cut(FDynamicMeshBuildData& Mesh, const FCut& Cut);

        // The same for bare triangles, whose Tags name what each is made of when there are any.
        RUNTIME_API bool Cut(TVector<FVector3>& Positions, TVector<uint32>& Indices, TVector<uint8>& Tags, const FCut& Cut);

        // Draws the inside of a cut with one material slot, textured flat along each face at so many meters to a tile.
        RUNTIME_API void Line(FDynamicMeshBuildData& Mesh, const FCut& Cut, const FLining& Lining, int32 MaterialSlot, float MetersPerTile);

        RUNTIME_API void Line(TVector<FVector3>& Positions, TVector<uint32>& Indices, TVector<uint8>& Tags, const FCut& Cut, const FLining& Lining, uint8 Tag);

        // Joins the sections drawn with the same material slot, which every lined cut leaves another of.
        RUNTIME_API void JoinSections(FDynamicMeshBuildData& Mesh);
    }
}
