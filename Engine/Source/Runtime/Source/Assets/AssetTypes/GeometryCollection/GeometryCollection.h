#pragma once

#include "Core/Object/Object.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Math/AABB.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Renderer/Vertex.h"
#include "GeometryCollection.generated.h"

namespace Lumina
{
    class CMesh;
    class CStaticMesh;
    class CMaterialInterface;

    REFLECT()
    enum class EFracturePattern : uint8
    {
        // Pieces of similar size everywhere.
        Uniform,
        // Small pieces around the impact point, growing larger away from it.
        Clustered,
        // Shells of shards around the impact point, like struck glass or stone.
        Radial,
    };

    enum class EFractureMode : uint8
    {
        // Pieces keep the source surface, with capped interior faces where the cells cut it.
        Surface,
        // Pieces fill the source's convex hull, for meshes that are not closed.
        Hull,
    };

    // A run of a piece's indices drawn with one material slot.
    struct FFracturePieceSection
    {
        uint32 MaterialIndex = 0;
        uint32 FirstIndex    = 0;
        uint32 IndexCount    = 0;

        friend FArchive& operator<<(FArchive& Ar, FFracturePieceSection& S)
        {
            Ar << S.MaterialIndex;
            Ar << S.FirstIndex;
            Ar << S.IndexCount;
            return Ar;
        }
    };

    // One chunk of a fractured mesh in the source's local space, with Center as its center of mass.
    struct FFracturePiece
    {
        TVector<FSourceVertex>          Vertices;
        TVector<uint32>                 Indices;
        TVector<FFracturePieceSection>  Sections;
        TVector<FVector3>               HullPoints;
        FVector3                        Center = FVector3(0.0f);
        SAABB                           Bounds;
        float                           Volume = 0.0f;

        friend FArchive& operator<<(FArchive& Ar, FFracturePiece& P)
        {
            Ar << P.Vertices;
            Ar << P.Indices;
            Ar << P.Sections;
            Ar << P.HullPoints;
            Ar << P.Center;
            Ar << P.Bounds.Min;
            Ar << P.Bounds.Max;
            Ar << P.Volume;
            return Ar;
        }
    };

    struct FFractureData
    {
        TVector<FFracturePiece> Pieces;
        SAABB                   SourceBounds;
        // Cut faces draw with the slot after the source's own materials.
        uint32                  InteriorMaterialSlot = 1;
        EFractureMode           Mode = EFractureMode::Surface;

        FORCEINLINE bool IsEmpty() const { return Pieces.IsEmpty(); }
    };

    struct FFractureSettings
    {
        int32               NumPieces    = 16;
        uint32              Seed         = 1337u;
        EFracturePattern    Pattern      = EFracturePattern::Uniform;
        // In the source bounds, where 0 is the min corner and 1 the max.
        FVector3            ImpactPoint  = FVector3(0.5f);
        // How strongly Clustered and Radial pack pieces toward the impact point.
        float               Clustering   = 0.6f;
        bool                bPreserveSurface = true;
        // Meters of interior texture per UV unit on cut faces.
        float               InteriorUVScale = 1.0f;
    };

    struct FFractureStats
    {
        EFractureMode   Mode = EFractureMode::Surface;
        FString         Message;
        double          Milliseconds = 0.0;
        float           MinVolume = 0.0f;
        float           MaxVolume = 0.0f;
        float           TotalVolume = 0.0f;
    };

    // Pre-fractured asset of baked pieces, pure data with piece meshes built on demand.
    REFLECT()
    class RUNTIME_API CGeometryCollection : public CObject
    {
        GENERATED_BODY()

    public:

        bool IsAsset() const override { return true; }
        void Serialize(FArchive& Ar) override;

        // Builds the shared piece meshes at load, so the first fracture does not hitch.
        void PostLoad() override;

        FORCEINLINE int32 GetNumPieces() const { return Data.Pieces.Num(); }
        FORCEINLINE const FFractureData& GetFractureData() const { return Data; }
        FORCEINLINE const FFracturePiece& GetPiece(int32 Index) const { return Data.Pieces[Index]; }
        FORCEINLINE const FFractureStats& GetLastStats() const { return LastStats; }

        // One mesh per piece, shared by every fracture of this collection.
        const TVector<TStrongObjectPtr<CStaticMesh>>& GetPieceMeshes();

        // Source materials then the interior one, in the slots the piece sections index.
        TVector<TStrongObjectPtr<CMaterialInterface>> GetPieceMaterials() const;

        FFractureSettings MakeSettings() const;

        // Re-bakes the pieces from SourceMesh with the settings below. Returns the piece count.
        int32 Rebuild();

        void SerializeFractureData(FArchive& Ar);

        void InvalidatePieceMeshes() { PieceMeshes.Reset(); }

        static TStrongObjectPtr<CGeometryCollection> GenerateFromMesh(CStaticMesh* Source, const FFractureSettings& Settings, CObject* Outer = nullptr);

        PROPERTY(Editable, Category = "Fracture")
        TStrongObjectPtr<CStaticMesh> SourceMesh;

        PROPERTY(Editable, ClampMin = 2, ClampMax = 512, Category = "Fracture")
        int32 NumPieces = 16;

        // The same seed reproduces the same break.
        PROPERTY(Editable, Category = "Fracture")
        int32 Seed = 1337;

        PROPERTY(Editable, Category = "Fracture")
        EFracturePattern Pattern = EFracturePattern::Uniform;

        // Where Clustered and Radial center their pieces, from 0 at the bounds' min corner to 1 at the max.
        PROPERTY(Editable, ClampMin = 0.0f, ClampMax = 1.0f, Category = "Fracture")
        FVector3 ImpactPoint = FVector3(0.5f);

        PROPERTY(Editable, ClampMin = 0.0f, ClampMax = 1.0f, Category = "Fracture")
        float Clustering = 0.6f;

        // Keeps the source surface and its UVs, falling back to hull pieces when the mesh is not closed.
        PROPERTY(Editable, Category = "Fracture")
        bool bPreserveSurface = true;

        // Copied from the source mesh at bake time.
        PROPERTY(Editable, NoResize, Category = "Materials")
        TVector<TStrongObjectPtr<CMaterialInterface>> Materials;

        // Drawn on cut faces, and null reuses the first source material.
        PROPERTY(Editable, Category = "Materials")
        TStrongObjectPtr<CMaterialInterface> InteriorMaterial;

        PROPERTY(Editable, ClampMin = 0.01f, Category = "Materials")
        float InteriorUVScale = 1.0f;

    private:

        void BuildPieceMeshes();

        FFractureData Data;
        FFractureStats LastStats;
        TVector<TStrongObjectPtr<CStaticMesh>> PieceMeshes;
    };

    namespace Fracture
    {
        // Picks surface slicing or hull filling per the settings and the source, reporting what it did in OutStats.
        RUNTIME_API void GenerateFracture(const CMesh* SourceMesh, const FFractureSettings& Settings, FFractureData& OutData, FFractureStats* OutStats = nullptr);

        // Pieces that fill the mesh's convex hull, falling back to its bounds for degenerate or dense meshes.
        RUNTIME_API void GenerateConvexFracture(const CMesh* SourceMesh, const FFractureSettings& Settings, TVector<FFracturePiece>& OutPieces);

        // Outward planes (normal, distance) of the triangles that have every position on one side.
        RUNTIME_API void ComputeHullPlanes(const TVector<FVector3>& Positions, const TVector<FUIntVector3>& Triangles, float Tol, TVector<FVector4>& OutPlanes);

        // A transient mesh for one piece, recentered on its center of mass and carrying its convex collision.
        RUNTIME_API TStrongObjectPtr<CStaticMesh> BuildPieceMesh(const FFracturePiece& Piece, const TVector<TStrongObjectPtr<CMaterialInterface>>& Materials, const char* DebugName);
    }
}
