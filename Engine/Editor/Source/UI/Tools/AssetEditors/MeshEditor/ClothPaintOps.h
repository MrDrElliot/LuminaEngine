#pragma once

#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "ModuleAPI.h"
#include "Renderer/Cloth.h"
#include "Renderer/SkinnedSurface.h"
#include "World/Subsystems/TerrainSculptSystem.h"

namespace Lumina
{
    class CMesh;
    class CSkeletalMesh;
    class CSkeleton;
    struct FSkeletonResource;
    struct SPhysicsBodySetup;

    enum class EClothBrush : uint8
    {
        Loosen,
        Pin,
        Smooth,
        Erase,
        Count,
    };

    struct FClothBrushSettings
    {
        EClothBrush          Brush     = EClothBrush::Loosen;
        // What Loosen paints toward, from held still at 0 to swinging freely at 1.
        float                Looseness = 1.0f;
        float                Radius    = 0.1f;
        float                Strength  = 0.5f;
        float                Falloff   = 1.0f;
        ETerrainBrushFalloff Curve     = ETerrainBrushFalloff::Smooth;
        bool                 bSymmetric = false;
    };

    // One drag of a brush over a piece of cloth, holding every point's looseness while it lasts.
    class EDITOR_API FClothStroke
    {
    public:

        // Surface must outlive the stroke.
        FClothStroke(const FSkinnedSurface& InSurface, const FClothMap& Map, uint32 InPiece, const FClothBrushSettings& InSettings);

        // Reaches only the skin it can walk to from the triangle, so painting a skirt leaves the leg behind it alone.
        void Dab(uint32 Triangle, const FVector3& Center, float Seconds);

        // Writes what the stroke changed into Map.
        void Apply(FClothMap& Map) const;

    private:

        void Reach(TSpan<const uint32> From, const FVector3& Center);

        const FSkinnedSurface& Surface;
        FClothBrushSettings    Settings;
        uint32                 Piece;
        TVector<float>         Looseness;
        TVector<uint8>         Pieces;
        TVector<uint8>         Touched;
        // How strongly the dab in progress reaches each point, and the points it does.
        TVector<float>         Reached;
        TVector<uint32>        Under;
    };

    namespace ClothOps
    {
        enum class EEdge : uint8 { Top, Bottom, Left, Right, Front, Back, Count };

        // Makes every triangle of a material slot cloth of Piece.
        EDITOR_API void FillSlot(FClothMap& Map, const FSkinnedSurface& Surface, int32 Slot, uint32 Piece);

        // Holds still the part of each connected patch of Piece nearest to an edge and lets the rest go over Blend, both as parts of the patch's length.
        EDITOR_API void HangFrom(FClothMap& Map, const FSkinnedSurface& Surface, uint32 Piece, EEdge Edge, float Held, float Blend);

        // Turns a flag, a curtain or any other static mesh into one piece of cloth hung from its top, on a skeleton of a single bone.
        EDITOR_API bool BuildClothMesh(const CMesh& Source, CSkeletalMesh& Mesh, CSkeleton& Skeleton);

        // A capsule around the skin each bone moves, the largest first, leaving out the cloth that is to rest on them.
        EDITOR_API TVector<SPhysicsBodySetup> FitBody(const FSkinnedSurface& Surface, const FClothMap& Map, const FSkeletonResource& Skeleton);
    }
}
