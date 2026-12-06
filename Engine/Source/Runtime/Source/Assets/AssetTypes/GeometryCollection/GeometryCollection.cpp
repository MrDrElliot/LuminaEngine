#include "RuntimePCH.h"
#include "Memory/MemoryTracking.h"
#include "GeometryCollection.h"
#include "FractureGeometry.h"

#include <cfloat>
#include <cmath>

#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Core/Object/Package/Package.h"
#include "Memory/SmartPtr.h"
#include "Physics/CollisionGen.h"
#include "Renderer/MeshData.h"
#include "Renderer/Vertex.h"
#include "Log/Log.h"
#include "Platform/Time/PlatformTime.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina
{
    namespace
    {
        // Old blobs open with a piece count, which never reaches these high bits.
        constexpr uint64 kFractureBlobTag     = 0xFEC7000000000000ull;
        constexpr uint64 kFractureBlobTagMask = 0xFFFF000000000000ull;
        constexpr uint64 kFractureBlobVersion = 1;

        // Above this a surface slice would take seconds, so the hull path takes over.
        constexpr int32 kMaxSliceTriangles = 250000;

        struct FLegacyFracturePiece
        {
            TVector<FSourceVertex> Vertices;
            TVector<uint32>        Indices;
            FVector3               Center = FVector3(0.0f);
            SAABB                  Bounds;

            friend FArchive& operator<<(FArchive& Ar, FLegacyFracturePiece& P)
            {
                Ar << P.Vertices;
                Ar << P.Indices;
                Ar << P.Center;
                Ar << P.Bounds.Min;
                Ar << P.Bounds.Max;
                return Ar;
            }
        };

        void ComputeStats(const TVector<FFracturePiece>& Pieces, FFractureStats& Stats)
        {
            Stats.MinVolume = Pieces.IsEmpty() ? 0.0f : FLT_MAX;
            Stats.MaxVolume = 0.0f;
            Stats.TotalVolume = 0.0f;
            for (const FFracturePiece& Piece : Pieces)
            {
                Stats.MinVolume = Math::Min(Stats.MinVolume, Piece.Volume);
                Stats.MaxVolume = Math::Max(Stats.MaxVolume, Piece.Volume);
                Stats.TotalVolume += Piece.Volume;
            }
        }
    }

    void Fracture::ComputeHullPlanes(const TVector<FVector3>& Positions, const TVector<FUIntVector3>& Triangles, float Tol, TVector<FVector4>& OutPlanes)
    {
        LUMINA_PROFILE_SCOPE();
        OutPlanes.Reset();

        // Accepted planes sit in a grid over (normal, distance), so coplanar triangles skip the scan of every position.
        constexpr float MinNormalDot = 0.999f;
        const FVector4 Margin(0.05f, 0.05f, 0.05f, Tol);   // 0.05 bounds each normal component's drift while the dot passes MinNormalDot
        const FVector4 CellSize = Margin * 4.0f;

        THashMap<uint64, int32> CellHeads;
        TVector<int32> NextInCell;

        auto CellKey = [](const int32 (&Cell)[4]) -> uint64
        {
            return (uint64(uint32(Cell[3])) << 32) | (uint64(Cell[0] & 0x3FF) << 20) | (uint64(Cell[1] & 0x3FF) << 10) | uint64(Cell[2] & 0x3FF);
        };

        // NearSide steps toward the neighboring cell a plane within Margin of this one could land in.
        auto CellOf = [&](const FVector4& Plane, int32 (&Cell)[4], int32 (&NearSide)[4])
        {
            for (int32 Axis = 0; Axis < 4; ++Axis)
            {
                const float Scaled = Plane[Axis] / CellSize[Axis];
                Cell[Axis] = static_cast<int32>(std::floor(Scaled));
                const float IntoCell = (Scaled - static_cast<float>(Cell[Axis])) * CellSize[Axis];
                NearSide[Axis] = IntoCell < Margin[Axis] ? -1 : (IntoCell > CellSize[Axis] - Margin[Axis] ? 1 : 0);
            }
        };

        auto IsKnownHullPlane = [&](const FVector4& Plane)
        {
            int32 Base[4];
            int32 NearSide[4];
            CellOf(Plane, Base, NearSide);
            for (uint32 Neighbor = 0; Neighbor < 16; ++Neighbor)
            {
                int32 Cell[4];
                bool bReachable = true;
                for (int32 Axis = 0; Axis < 4; ++Axis)
                {
                    const bool bStep = ((Neighbor >> Axis) & 1u) != 0;
                    bReachable &= !bStep || NearSide[Axis] != 0;
                    Cell[Axis] = Base[Axis] + (bStep ? NearSide[Axis] : 0);
                }
                const int32* Head = bReachable ? CellHeads.Find(CellKey(Cell)) : nullptr;
                for (int32 Index = Head ? *Head : -1; Index != -1; Index = NextInCell[Index])
                {
                    const FVector4& Existing = OutPlanes[Index];
                    if (Math::Dot(FVector3(Existing), FVector3(Plane)) > MinNormalDot && Math::Abs(Existing.w - Plane.w) <= Tol)
                    {
                        return true;
                    }
                }
            }
            return false;
        };

        auto AddHullPlane = [&](const FVector4& Outward)
        {
            if (IsKnownHullPlane(Outward))
            {
                return;
            }
            int32 Cell[4];
            int32 NearSide[4];
            CellOf(Outward, Cell, NearSide);
            int32& Head = CellHeads.FindOrAdd(CellKey(Cell), -1);
            NextInCell.Add(Head);
            Head = OutPlanes.Num();
            OutPlanes.Add(Outward);
        };

        for (const FUIntVector3& Tri : Triangles)
        {
            const FVector3& A = Positions[Tri.x];
            const FVector3& B = Positions[Tri.y];
            const FVector3& C = Positions[Tri.z];

            FVector3 N = Math::Cross(B - A, C - A);
            const float Len = Math::Length(N);
            if (Len < 1e-12f)
            {
                continue;
            }
            N /= Len;
            const float D = Math::Dot(N, A);
            // Only the same facing proves the scan would add nothing; the opposite facing can be the other side of a thin slab.
            if (IsKnownHullPlane(FVector4(N, D)))
            {
                continue;
            }

            float MaxProj = -FLT_MAX;
            float MinProj =  FLT_MAX;
            for (const FVector3& P : Positions)
            {
                const float d = Math::Dot(N, P);
                MaxProj = Math::Max(MaxProj, d);
                MinProj = Math::Min(MinProj, d);
                if (MaxProj > D + Tol && MinProj < D - Tol)
                {
                    break;
                }
            }

            if (MaxProj <= D + Tol)       AddHullPlane(FVector4( N,  D));   // mesh on the negative side -> outward = N
            else if (MinProj >= D - Tol)  AddHullPlane(FVector4(-N, -D));   // mesh on the positive side -> outward = -N
        }
    }

    void Fracture::GenerateConvexFracture(const CMesh* SourceMesh, const FFractureSettings& Settings, TVector<FFracturePiece>& OutPieces)
    {
        using namespace Geometry;
        OutPieces.Reset();
        if (SourceMesh == nullptr)
        {
            return;
        }

        const SAABB Bounds = SourceMesh->GetAABB();
        const FVector3 Mn = Bounds.Min;
        const FVector3 Mx = Bounds.Max;
        const FVector3 Size = Math::Max(Mx - Mn, FVector3(1e-4f));
        const float Diag    = Math::Length(Size);
        const float Eps     = Diag * 1e-5f + 1e-6f;
        const float HullTol = Diag * 1e-3f;

        TVector<FVector4> HullPlanes;
        TVector<FVector3>  Positions;
        TVector<FUIntVector3> Triangles;
        TVector<uint32> Colors;
        GatherMeshGeometry(SourceMesh, Positions, Triangles, &Colors);
        if (Positions.Num() >= 4 && !Triangles.IsEmpty())
        {
            ComputeHullPlanes(Positions, Triangles, HullTol, HullPlanes);
        }
        const FSurfaceColors SurfaceColors(Positions, Triangles, Colors, Size, HullTol * 4.0f);
        const FSurfaceColors* ColorSource = !SurfaceColors.IsEmpty() ? &SurfaceColors : nullptr;

        // Clip the bounds box down to the hull once; every cell starts from this shape.
        FConvexPoly Hull = MakeBox(Mn, Mx);
        for (const FVector4& Plane : HullPlanes)
        {
            ClipPolyByPlane(Hull, FVector3(Plane), Plane.w, Eps);
        }
        if (Hull.Faces.Num() < 4)
        {
            Hull = MakeBox(Mn, Mx);
        }

        auto InsideHull = [&](const FVector3& S) -> bool
        {
            return Algo::AllOf(HullPlanes, [&](const FVector4& Plane) { return Math::Dot(FVector3(Plane), S) <= Plane.w + HullTol; });
        };

        TVector<FVector3> Seeds;
        ScatterSeeds(Settings, Bounds, InsideHull, Seeds);
        const int32 N = Seeds.Num();
        const uint32 InteriorSlot = Math::Max(SourceMesh->GetNumMaterials(), 1u);
        const float UVScale = Math::Max(Settings.InteriorUVScale, 0.01f);

        // Every cell clips against every other seed, so the cells run in parallel into their own slots and keep seed order.
        TVector<FFracturePiece> Cells((size_t)N);
        TVector<uint8> bCellBuilt((size_t)N, 0);
        Jobs::ParallelFor((uint32)N, [&](uint32 CellIndex)
        {
            const int32 i = (int32)CellIndex;
            FConvexPoly Poly = Hull;
            for (int32 j = 0; j < N && !Poly.Faces.IsEmpty(); ++j)
            {
                if (j == i)
                {
                    continue;
                }
                const FVector3 Delta = Seeds[j] - Seeds[i];
                const float Length = Math::Length(Delta);
                if (Length < Eps)
                {
                    continue;
                }
                const FVector3 Normal = Delta / Length;
                const FVector3 Mid = 0.5f * (Seeds[i] + Seeds[j]);
                ClipPolyByPlane(Poly, Normal, Math::Dot(Normal, Mid), Eps);
            }

            bCellBuilt[i] = BuildPieceFromPoly(Poly, Cells[i], ColorSource, InteriorSlot, UVScale) ? 1 : 0;
        });

        OutPieces.Reserve(N);
        for (int32 i = 0; i < Cells.Num(); ++i)
        {
            if (bCellBuilt[i] != 0)
            {
                OutPieces.Add(Move(Cells[i]));
            }
        }
    }

    void Fracture::GenerateFracture(const CMesh* SourceMesh, const FFractureSettings& Settings, FFractureData& OutData, FFractureStats* OutStats)
    {
        using namespace Geometry;
        LUMINA_PROFILE_SCOPE();
        PlatformTime::FStopwatch Watch;

        OutData = FFractureData();
        FFractureStats Stats;
        if (SourceMesh == nullptr)
        {
            Stats.Message = "No source mesh.";
            if (OutStats) *OutStats = Stats;
            return;
        }

        OutData.SourceBounds = SourceMesh->GetAABB();
        OutData.InteriorMaterialSlot = Math::Max(SourceMesh->GetNumMaterials(), 1u);

        bool bSliced = false;
        if (Settings.bPreserveSurface)
        {
            FSourceSurface Surface;
            GatherSourceSurface(SourceMesh, Surface);
            if (Surface.Triangles.IsEmpty())
            {
                Stats.Message = "The source has no readable geometry, so pieces fill its bounds.";
            }
            else if (Surface.Triangles.Num() > kMaxSliceTriangles)
            {
                Stats.Message = Lumina::Format("The source has {} triangles, past the {} a surface slice handles, so pieces fill its convex hull.", Surface.Triangles.Num(), kMaxSliceTriangles);
            }
            else if (!Surface.IsClosedManifold())
            {
                Stats.Message = "The source is not closed, so pieces fill its convex hull.";
            }
            else
            {
                TVector<FVector3> Positions;
                TVector<FUIntVector3> Triangles;
                TVector<uint32> Colors;
                GatherMeshGeometry(SourceMesh, Positions, Triangles, &Colors);
                const FVector3 Size = Math::Max(OutData.SourceBounds.GetSize(), FVector3(1e-4f));
                const FSurfaceColors SurfaceColors(Positions, Triangles, Colors, Size, Math::Length(Size) * 4e-3f);

                TVector<FVector3> Seeds;
                ScatterSeeds(Settings, OutData.SourceBounds, [&](const FVector3& P) { return Surface.ContainsPoint(P); }, Seeds);

                FString Reason;
                OutData.InteriorMaterialSlot = Surface.NumMaterials;
                bSliced = GenerateSurfaceFracture(Surface, SurfaceColors.IsEmpty() ? nullptr : &SurfaceColors, Seeds, OutData.SourceBounds, Settings, OutData.Pieces, Reason);
                if (!bSliced)
                {
                    Stats.Message = Reason + " Pieces fill its convex hull instead.";
                    OutData.InteriorMaterialSlot = Math::Max(SourceMesh->GetNumMaterials(), 1u);
                }
            }
        }

        if (!bSliced)
        {
            GenerateConvexFracture(SourceMesh, Settings, OutData.Pieces);
        }

        OutData.Mode = bSliced ? EFractureMode::Surface : EFractureMode::Hull;
        Stats.Mode = OutData.Mode;
        ComputeStats(OutData.Pieces, Stats);
        Stats.Milliseconds = Watch.ElapsedMilliseconds();
        if (OutStats)
        {
            *OutStats = Move(Stats);
        }
    }

    TStrongObjectPtr<CStaticMesh> Fracture::BuildPieceMesh(const FFracturePiece& Piece, const TVector<TStrongObjectPtr<CMaterialInterface>>& Materials, const char* DebugName)
    {
        if (Piece.Vertices.IsEmpty() || Piece.Indices.IsEmpty())
        {
            return nullptr;
        }

        TUniquePtr<FMeshResource> Resource = MakeUnique<FMeshResource>();
        Resource->ReserveVertices(Piece.Vertices.Num());
        for (const FSourceVertex& V : Piece.Vertices)
        {
            // Callers place the entity at the piece center to reconstruct the original position.
            FSourceVertex Centered = V;
            Centered.Position -= Piece.Center;
            Resource->AppendVertex(Centered);
        }
        Resource->Indices = Piece.Indices;

        auto AddSurface = [&](uint32 MaterialIndex, uint32 FirstIndex, uint32 IndexCount)
        {
            FGeometrySurface Surface;
            Surface.ID            = "Piece";
            Surface.IndexCount    = IndexCount;
            Surface.StartIndex    = FirstIndex;
            Surface.MaterialIndex = (int16)MaterialIndex;
            Resource->GeometrySurfaces.Add(Surface);
        };
        if (Piece.Sections.IsEmpty())
        {
            AddSurface(0, 0, (uint32)Piece.Indices.Num());
        }
        for (const FFracturePieceSection& Section : Piece.Sections)
        {
            AddSurface(Section.MaterialIndex, Section.FirstIndex, Section.IndexCount);
        }

        TStrongObjectPtr<CStaticMesh> Mesh = NewObject<CStaticMesh>(CPackage::GetTransientPackage(), DebugName);
        Mesh->Materials = Materials;
        uint32 MaxSlot = 0;
        for (const FFracturePieceSection& Section : Piece.Sections)
        {
            MaxSlot = Math::Max(MaxSlot, Section.MaterialIndex);
        }
        if ((uint32)Mesh->Materials.Num() <= MaxSlot)
        {
            Mesh->Materials.SetNum(MaxSlot + 1);
        }

        // Its own hull, so the body builds without the render upload and no shape cache keys on a mesh that dies with the fragment.
        TVector<FVector3> HullPoints = Piece.HullPoints;
        if (HullPoints.IsEmpty())
        {
            TVector<FVector3> Positions;
            for (const FSourceVertex& V : Piece.Vertices)
            {
                Positions.Add(V.Position);
            }
            Physics::CollisionGen::BuildHullPoints(Positions, HullPoints);
        }
        if (HullPoints.Num() >= 4)
        {
            SCollisionPrimitive& Hull = Mesh->Collision.Primitives.EmplaceGetRef();
            Hull.Type = ECollisionPrimitiveType::ConvexHull;
            Hull.HullPoints.Reserve(HullPoints.Num());
            for (const FVector3& P : HullPoints)
            {
                Hull.HullPoints.Add(P - Piece.Center);
            }
        }

        Mesh->SetMeshResource(Move(Resource));
        return Mesh;
    }

    void CGeometryCollection::Serialize(FArchive& Ar)
    {
        LUMINA_MEMORY_SCOPE("Geometry Collection");
        Super::Serialize(Ar);
        SerializeFractureData(Ar);
    }

    void CGeometryCollection::SerializeFractureData(FArchive& Ar)
    {
        uint64 Head = kFractureBlobTag | kFractureBlobVersion;
        Ar << Head;

        if (Ar.IsReading() && (Head & kFractureBlobTagMask) != kFractureBlobTag)
        {
            // Old pieces drew one material and carried no hull, so both are rebuilt from the geometry.
            Data = FFractureData();
            Data.Pieces.Reserve(IntCastChecked<int32>(Math::Min<uint64>(Head, 4096)));
            for (uint64 i = 0; i < Head && !Ar.HasError(); ++i)
            {
                FLegacyFracturePiece Legacy;
                Ar << Legacy;
                FFracturePiece& Piece = Data.Pieces.EmplaceGetRef();
                Piece.Vertices = Move(Legacy.Vertices);
                Piece.Indices = Move(Legacy.Indices);
                Piece.Sections.Add({ 0, 0, (uint32)Piece.Indices.Num() });
                Fracture::Geometry::FinalizePiece(Piece);
            }
            Ar << Data.SourceBounds.Min;
            Ar << Data.SourceBounds.Max;
            Data.InteriorMaterialSlot = Math::Max((uint32)Materials.Num(), 1u);
            Data.Mode = EFractureMode::Hull;
            return;
        }

        uint8 Mode = (uint8)Data.Mode;
        Ar << Data.Pieces;
        Ar << Data.SourceBounds.Min;
        Ar << Data.SourceBounds.Max;
        Ar << Data.InteriorMaterialSlot;
        Ar << Mode;
        Data.Mode = (EFractureMode)Mode;
    }

    void CGeometryCollection::PostLoad()
    {
        LUMINA_MEMORY_SCOPE("Geometry Collection");
        Super::PostLoad();
        BuildPieceMeshes();
    }

    TVector<TStrongObjectPtr<CMaterialInterface>> CGeometryCollection::GetPieceMaterials() const
    {
        // Matches the runtime fracture's choice, the baked collection materials else the source mesh's.
        TVector<TStrongObjectPtr<CMaterialInterface>> Out =
            (!Materials.IsEmpty() || SourceMesh.Get() == nullptr) ? Materials : SourceMesh->Materials;

        const uint32 Slot = Data.InteriorMaterialSlot;
        if ((uint32)Out.Num() <= Slot)
        {
            Out.SetNum(Slot + 1);
        }
        Out[Slot] = InteriorMaterial.IsValid() ? InteriorMaterial : (Out.IsEmpty() ? TStrongObjectPtr<CMaterialInterface>() : Out[0]);
        return Out;
    }

    void CGeometryCollection::BuildPieceMeshes()
    {
        if (!PieceMeshes.IsEmpty() || Data.Pieces.IsEmpty())
        {
            return;
        }

        const TVector<TStrongObjectPtr<CMaterialInterface>> Mats = GetPieceMaterials();
        PieceMeshes.Reserve(Data.Pieces.Num());
        for (const FFracturePiece& Piece : Data.Pieces)
        {
            PieceMeshes.Add(Fracture::BuildPieceMesh(Piece, Mats, "GCPiece"));
        }
    }

    const TVector<TStrongObjectPtr<CStaticMesh>>& CGeometryCollection::GetPieceMeshes()
    {
        BuildPieceMeshes();
        return PieceMeshes;
    }

    FFractureSettings CGeometryCollection::MakeSettings() const
    {
        FFractureSettings Settings;
        Settings.NumPieces        = NumPieces;
        Settings.Seed             = static_cast<uint32>(Seed);
        Settings.Pattern          = Pattern;
        Settings.ImpactPoint      = ImpactPoint;
        Settings.Clustering       = Clustering;
        Settings.bPreserveSurface = bPreserveSurface;
        Settings.InteriorUVScale  = InteriorUVScale;
        return Settings;
    }

    int32 CGeometryCollection::Rebuild()
    {
        PieceMeshes.Reset();

        CStaticMesh* Source = SourceMesh.Get();
        if (Source == nullptr)
        {
            Data = FFractureData();
            LastStats = FFractureStats();
            LastStats.Message = "Pick a source mesh to fracture.";
            return 0;
        }

        Fracture::GenerateFracture(Source, MakeSettings(), Data, &LastStats);
        Materials = Source->Materials;
        return GetNumPieces();
    }

    TStrongObjectPtr<CGeometryCollection> CGeometryCollection::GenerateFromMesh(CStaticMesh* Source, const FFractureSettings& Settings, CObject* Outer)
    {
        if (Source == nullptr)
        {
            return nullptr;
        }

        CPackage* Package = Outer ? Outer->GetPackage() : CPackage::GetTransientPackage();
        TStrongObjectPtr<CGeometryCollection> Collection = NewObject<CGeometryCollection>(Package, "GeometryCollection");

        Collection->SourceMesh       = Source;
        Collection->NumPieces        = Settings.NumPieces;
        Collection->Seed             = static_cast<int32>(Settings.Seed);
        Collection->Pattern          = Settings.Pattern;
        Collection->ImpactPoint      = Settings.ImpactPoint;
        Collection->Clustering       = Settings.Clustering;
        Collection->bPreserveSurface = Settings.bPreserveSurface;
        Collection->InteriorUVScale  = Settings.InteriorUVScale;
        Collection->Rebuild();
        return Collection;
    }
}
