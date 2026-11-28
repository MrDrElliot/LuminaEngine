#pragma once

#include "GeometryCollection.h"
#include "Containers/FunctionRef.h"

namespace Lumina::Fracture::Geometry
{
    using FFace = TVector<FVector3>;

    // Each face remembers the cutting plane that made it, or kBoundsPlane for the starting box.
    struct FConvexPoly
    {
        static constexpr int32 kBoundsPlane = -1;

        TVector<FFace> Faces;
        TVector<int32> FacePlanes;
    };

    FConvexPoly MakeBox(const FVector3& Min, const FVector3& Max);

    // Clips the polyhedron to Dot(N, P) <= D and caps the cut with a face tagged PlaneId.
    void ClipPolyByPlane(FConvexPoly& Poly, const FVector3& N, float D, float Eps, int32 PlaneId = FConvexPoly::kBoundsPlane);

    // One source triangle with its full vertex attributes and the material slot of its surface.
    struct FSourceTriangle
    {
        FSourceVertex   Vertices[3];
        uint32          Welded[3] = { 0, 0, 0 };
        uint32          MaterialIndex = 0;
    };

    // The source surface with coincident positions welded, so cuts can follow its topology.
    struct FSourceSurface
    {
        TVector<FSourceTriangle>    Triangles;
        TVector<FVector3>           WeldedPositions;
        uint32                      NumMaterials = 1;

        // True when every edge is shared by exactly two triangles winding it opposite ways.
        bool IsClosedManifold() const;

        // Odd crossings of a ray mean the point is inside a closed surface.
        bool ContainsPoint(const FVector3& Point) const;
    };

    // Dequantizes the finest meshlets, since the scratch vertex streams are dropped after upload.
    void GatherSourceSurface(const CMesh* Mesh, FSourceSurface& Out);

    // Positions, triangles and colors only, which the hull path needs.
    void GatherMeshGeometry(const CMesh* Mesh, TVector<FVector3>& OutPositions, TVector<FUIntVector3>& OutTriangles, TVector<uint32>* OutColors = nullptr);

    // The source's colors, sorted along its widest axis so a lookup visits only the slab that can hold its nearest triangle.
    class FSurfaceColors
    {
    public:

        FSurfaceColors(const TVector<FVector3>& Positions, const TVector<FUIntVector3>& Triangles, const TVector<uint32>& Colors, const FVector3& Size, float Tolerance);

        // The color of a coplanar source triangle, or the nearest one darkened like broken material. Sets bOnSurface accordingly.
        uint32 ColorFor(const FVector3& FaceCenter, const FVector3& Normal, bool& bOnSurface) const;

        bool IsEmpty() const { return Triangles.IsEmpty(); }

    private:

        struct FTriangle
        {
            FVector3 Centroid;
            FVector3 Normal;
            FVector3 Corner;
            uint32   Color = 0u;
            uint32   Index = 0u;
        };

        TVector<FTriangle> Triangles;
        int32              Axis = 0;
        float              Tolerance = 0.0f;
    };

    // Flat-shaded triangles of the polyhedron with outward winding, splitting surface faces from cut faces into two sections.
    bool BuildPieceFromPoly(const FConvexPoly& Poly, FFracturePiece& Out, const FSurfaceColors* Colors, uint32 InteriorSlot, float InteriorUVScale);

    // Triangulates closed 2D loops, counterclockwise outers and clockwise holes, into indices over the concatenated loop points.
    bool TriangulateLoops(const TVector<TVector<FVector2>>& Loops, TVector<uint32>& OutIndices);

    // Volume, center of mass, bounds and collision hull of a closed piece, and its triangles grouped into one section per material.
    void FinalizePiece(FFracturePiece& Piece);

    // Seed points of the chosen pattern, kept inside the source where Inside accepts them.
    void ScatterSeeds(const FFractureSettings& Settings, const SAABB& Bounds, const TFunctionRef<bool(const FVector3&)>& Inside, TVector<FVector3>& OutSeeds);

    // The surface-preserving fracture, false when the source cannot be sliced so the caller falls back to hull pieces.
    bool GenerateSurfaceFracture(const FSourceSurface& Surface, const FSurfaceColors* Colors, const TVector<FVector3>& Seeds, const SAABB& Bounds, const FFractureSettings& Settings, TVector<FFracturePiece>& OutPieces, FString& OutReason);
}
