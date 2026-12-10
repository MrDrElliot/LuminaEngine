#include "RuntimePCH.h"
#include "DynamicMeshComponent.h"

#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Core/Math/SIMD/PackHalf.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Renderer/MeshData.h"
#include "Renderer/Vertex.h"
#include "Renderer/VertexOps.h"
#include "Tools/Import/ImportHelpers.h"
#include <cfloat>
#include "TaskSystem/TaskSystem.h"

#include <atomic>

#include "Memory/MemoryTracking.h"
#include "Containers/StringFormat.h"

namespace Lumina
{
    namespace DynamicMeshComponentInternal
    {
        constexpr uint32 kCommitGrain = 4096;
        
        void ComputeSmoothNormals(const TVector<FVector3>& Positions, const TVector<uint32>& Indices, TVector<FVector3>& OutNormals)
        {
            LUMINA_PROFILE_SCOPE();

            const uint32 VertexCount   = (uint32)Positions.Num();
            const uint32 TriangleCount = (uint32)(Indices.Num() / 3);

            OutNormals.Init(FVector3(0.0f), VertexCount);
            if (VertexCount == 0)
            {
                return;
            }

            const FVector3* Pos = Positions.GetData();
            const uint32*   Idx = Indices.GetData();
            
            auto IsTriangleValid = [Idx, VertexCount](uint32 Tri)
            {
                return Idx[Tri * 3 + 0] < VertexCount
                    && Idx[Tri * 3 + 1] < VertexCount
                    && Idx[Tri * 3 + 2] < VertexCount;
            };
            
            TVector<FVector3> FaceNormals;
            FaceNormals.SetNum(TriangleCount);
            Jobs::ParallelFor(TriangleCount, [&](const Jobs::FRange& Range)
            {
                for (uint32 Tri = Range.Start; Tri < Range.End; ++Tri)
                {
                    if (!IsTriangleValid(Tri))
                    {
                        FaceNormals[Tri] = FVector3(0.0f);
                        continue;
                    }

                    const FVector3& P0 = Pos[Idx[Tri * 3 + 0]];
                    const FVector3& P1 = Pos[Idx[Tri * 3 + 1]];
                    const FVector3& P2 = Pos[Idx[Tri * 3 + 2]];
                    FaceNormals[Tri] = Math::Cross(P1 - P0, P2 - P0);
                }
            }, kCommitGrain);

            TVector<uint32> Offsets;
            Offsets.Init(0u, VertexCount + 1u);
            Jobs::ParallelFor(TriangleCount, [&](const Jobs::FRange& Range)
            {
                for (uint32 Tri = Range.Start; Tri < Range.End; ++Tri)
                {
                    if (!IsTriangleValid(Tri))
                    {
                        continue;
                    }
                    for (uint32 Corner = 0; Corner < 3u; ++Corner)
                    {
                        (void)std::atomic_ref<uint32>(Offsets[Idx[Tri * 3 + Corner]]).fetch_add(1u, std::memory_order_relaxed);
                    }
                }
            }, kCommitGrain);
            
            uint32 Running = 0;
            for (uint32 Vertex = 0; Vertex <= VertexCount; ++Vertex)
            {
                const uint32 Count = Offsets[Vertex];
                Offsets[Vertex] = Running;
                Running += Count;
            }

            TVector<uint32> Cursor(Offsets.begin(), Offsets.begin() + VertexCount);
            TVector<uint32> Adjacency;
            Adjacency.SetNum(Running);
            Jobs::ParallelFor(TriangleCount, [&](const Jobs::FRange& Range)
            {
                for (uint32 Tri = Range.Start; Tri < Range.End; ++Tri)
                {
                    if (!IsTriangleValid(Tri))
                    {
                        continue;
                    }
                    for (uint32 Corner = 0; Corner < 3u; ++Corner)
                    {
                        const uint32 Slot = std::atomic_ref<uint32>(Cursor[Idx[Tri * 3 + Corner]]).fetch_add(1u, std::memory_order_relaxed);
                        Adjacency[Slot] = Tri;
                    }
                }
            }, kCommitGrain);

            Jobs::ParallelFor(VertexCount, [&](const Jobs::FRange& Range)
            {
                for (uint32 Vertex = Range.Start; Vertex < Range.End; ++Vertex)
                {
                    FVector3 Sum(0.0f);
                    const uint32 Begin = Offsets[Vertex];
                    const uint32 End   = Offsets[Vertex + 1u];
                    for (uint32 Entry = Begin; Entry < End; ++Entry)
                    {
                        Sum += FaceNormals[Adjacency[Entry]];
                    }

                    const float Len = Math::Length(Sum);
                    OutNormals[Vertex] = (Len > 1e-8f) ? (Sum / Len) : FVector3(0.0f, 1.0f, 0.0f);
                }
            }, kCommitGrain);
        }
    }

    FDynamicMeshBuildData& SDynamicMeshComponent::EnsureBuildData()
    {
        if (!BuildData)
        {
            BuildData = MakeShared<FDynamicMeshBuildData>();
        }
        return *BuildData;
    }

    CMaterialInstance* SDynamicMeshComponent::CreateDynamicMaterialInstance(uint32 Slot)
    {
        const TStrongObjectPtr<CMaterialInstance> Dynamic = MeshComponentUtils::MakeDynamicMaterialInstance(GetMaterialForSlot(Slot));
        if (Dynamic != nullptr)
        {
            SetMaterialAtSlot(Dynamic.Get(), Slot);
        }
        return Dynamic.Get();
    }

    CMaterialInterface* SDynamicMeshComponent::GetMaterialForSlot(uint32 Slot) const
    {
        if (Slot < static_cast<uint32>(MaterialOverrides.Num()))
        {
            return MaterialOverrides[Slot].Get();
        }
        return nullptr;
    }

    TSharedPtr<FDynamicMeshRenderData> SDynamicMeshComponent::LoadRenderData() const
    {
        return AtomicLoad(&RenderData);
    }

    uint32 SDynamicMeshComponent::LoadRenderDataVersion() const
    {
        // atomic_ref needs a non-const lvalue; this access is a pure read.
        return std::atomic_ref<uint32>(const_cast<uint32&>(RenderDataVersion)).load(std::memory_order_acquire);
    }

    FDynamicMeshRenderData::FDynamicMeshRenderData()
        : SharedResource(MakeShared<FMeshResource>())
        , Resource(SharedResource.Get())
    {}

    FDynamicMeshRenderData::FDynamicMeshRenderData(const FDynamicMeshRenderData& Other)
        : SharedResource(Other.SharedResource)
        , Resource(SharedResource.Get())
        , Surfaces(Other.Surfaces)
        , LocalMin(Other.LocalMin)
        , LocalMax(Other.LocalMax)
        , LocalCenter(Other.LocalCenter)
        , LocalRadius(Other.LocalRadius)
        , MeshletHeaderSlot(Other.MeshletHeaderSlot)
        , bAllMaterialsReady(Other.bAllMaterialsReady)
    {}

    void SDynamicMeshComponent::PublishRenderData(TSharedPtr<FDynamicMeshRenderData> NewData)
    {
        AtomicStore(&RenderData, Move(NewData));
        (void)std::atomic_ref<uint32>(RenderDataVersion).fetch_add(1u, std::memory_order_release);
    }

    SAABB SDynamicMeshComponent::GetAABB() const
    {
        const TSharedPtr<FDynamicMeshRenderData> Data = LoadRenderData();
        if (!Data)
        {
            return SAABB();
        }

        return SAABB(Data->LocalMin, Data->LocalMax);
    }

    void SDynamicMeshComponent::ResolveMaterialsInto(FDynamicMeshRenderData& Data) const
    {
        bool bAllReady = true;
        const TVector<FGeometrySurface>& Geometry = Data.Resource->GeometrySurfaces;

        for (int32 i = 0; i < Data.Surfaces.Num() && i < Geometry.Num(); ++i)
        {
            // -1 means unassigned, and reading it unsigned keeps it out of range of any slot.
            const uint32 Slot = (uint32)Geometry[i].MaterialIndex;
            if (!MeshResolve::ResolveSurfaceMaterial(Data.Surfaces[i], GetMaterialForSlot(Slot), Data.Resource->UsesDerivedTangents()))
            {
                bAllReady = false;
            }
        }

        Data.bAllMaterialsReady = bAllReady;
    }

    void SDynamicMeshComponent::RefreshResolvedMaterials()
    {
        const TSharedPtr<FDynamicMeshRenderData> Current = LoadRenderData();
        if (!Current)
        {
            return;
        }

        // The resolve pass is reading this component right now, so the swap needs no queueing.
        TSharedPtr<FDynamicMeshRenderData> Refreshed = MakeShared<FDynamicMeshRenderData>(*Current);
        ResolveMaterialsInto(*Refreshed);
        PublishRenderData(Move(Refreshed));
    }

    bool SDynamicMeshComponent::NeedsUploadOnShow() const
    {
        if (RenderLayers.Bits == 0)
        {
            return false;
        }
        const TSharedPtr<FDynamicMeshRenderData> Current = LoadRenderData();
        return Current && Current->MeshletHeaderSlot == 0 && !Current->Resource->MeshletData.IsEmpty();
    }

    void SDynamicMeshComponent::UploadOnShow()
    {
        if (!NeedsUploadOnShow())
        {
            return;
        }

        const TSharedPtr<FDynamicMeshRenderData> Current = LoadRenderData();

        // A copy, so the sync waits on its batch instead of drawing the slot the moment it is written.
        TSharedPtr<FDynamicMeshRenderData> Shown = MakeShared<FDynamicMeshRenderData>(*Current);
        MeshBuffers::CreateForResource(*Shown->Resource);
        Shown->MeshletHeaderSlot = Shown->Resource->MeshBuffers.MeshletHeaderSlot;
        if (!bKeepCPUMeshletData)
        {
            Shown->Resource->MeshletData.ClearAndShrink();
        }
        PublishRenderData(Move(Shown));
    }

    void SDynamicMeshComponent::AddSection(int32 MaterialSlot, int32 StartIndex, int32 IndexCount)
    {
        FDynamicMeshSection& Section = EnsureBuildData().Sections.EmplaceGetRef();
        Section.MaterialSlot = Math::Max(0, MaterialSlot);
        Section.StartIndex   = Math::Max(0, StartIndex);
        Section.IndexCount   = Math::Max(0, IndexCount);
    }

    void SDynamicMeshComponent::ClearMesh()
    {
        BuildData.reset();
        QueuedData.reset();
        SettleSource.reset();
        BuildJob.reset();
        // GPU buffers retire through ~FMeshBuffers' deferred free, once the last reader drops its ref.
        PublishRenderData(nullptr);
        CommittedVertexCount   = 0;
        CommittedTriangleCount = 0;
    }

    bool SDynamicMeshComponent::IsBuilt() const
    {
        const TSharedPtr<FDynamicMeshRenderData> Data = LoadRenderData();
        return Data && Data->MeshletHeaderSlot != 0;
    }

    int32 SDynamicMeshComponent::GetVertexCount() const
    {
        const FDynamicMeshBuildData* Pending = BuildData ? BuildData.get() : QueuedData.get();
        return Pending ? Pending->Positions.Num() : CommittedVertexCount;
    }

    int32 SDynamicMeshComponent::GetTriangleCount() const
    {
        const FDynamicMeshBuildData* Pending = BuildData ? BuildData.get() : QueuedData.get();
        return Pending ? (Pending->Indices.Num() / 3) : CommittedTriangleCount;
    }

    void SDynamicMeshComponent::SetPositionsData(const float* Data, int32 FloatCount)
    {
        FDynamicMeshBuildData& BD = EnsureBuildData();
        const int32 Count = FloatCount / 3;
        BD.Positions.SetNum(Count);
        for (int32 i = 0; i < Count; ++i)
        {
            BD.Positions[i] = FVector3(Data[i * 3 + 0], Data[i * 3 + 1], Data[i * 3 + 2]);
        }
    }

    void SDynamicMeshComponent::SetNormalsData(const float* Data, int32 FloatCount)
    {
        FDynamicMeshBuildData& BD = EnsureBuildData();
        const int32 Count = FloatCount / 3;
        BD.Normals.SetNum(Count);
        for (int32 i = 0; i < Count; ++i)
        {
            BD.Normals[i] = FVector3(Data[i * 3 + 0], Data[i * 3 + 1], Data[i * 3 + 2]);
        }
    }

    void SDynamicMeshComponent::SetUVsData(const float* Data, int32 FloatCount)
    {
        FDynamicMeshBuildData& BD = EnsureBuildData();
        const int32 Count = FloatCount / 2;
        BD.UVs.SetNum(Count);
        for (int32 i = 0; i < Count; ++i)
        {
            BD.UVs[i] = FVector2(Data[i * 2 + 0], Data[i * 2 + 1]);
        }
    }

    void SDynamicMeshComponent::SetColorsFloatData(const float* Data, int32 FloatCount)
    {
        FDynamicMeshBuildData& BD = EnsureBuildData();
        const int32 Count = FloatCount / 4;
        BD.Colors.SetNum(Count);
        for (int32 i = 0; i < Count; ++i)
        {
            BD.Colors[i] = PackColor(FVector4(Data[i * 4 + 0], Data[i * 4 + 1], Data[i * 4 + 2], Data[i * 4 + 3]));
        }
    }

    void SDynamicMeshComponent::SetColorsPackedData(const uint32* Data, int32 Count)
    {
        FDynamicMeshBuildData& BD = EnsureBuildData();
        BD.Colors.Reset();
        BD.Colors.Append(Data, Data + Math::Max(0, Count));
    }

    void SDynamicMeshComponent::SetIndicesData(const uint32* Data, int32 Count)
    {
        FDynamicMeshBuildData& BD = EnsureBuildData();
        BD.Indices.Reset();
        BD.Indices.Append(Data, Data + Math::Max(0, Count));
    }

    void SDynamicMeshComponent::SetBuildData(FDynamicMeshBuildData&& Data)
    {
        BuildData = MakeShared<FDynamicMeshBuildData>(Move(Data));
    }

    TUniquePtr<FMeshResource> BuildMeshResource(FDynamicMeshBuildData& BD, const FMeshBuildOptions& Options)
    {
        LUMINA_PROFILE_SCOPE();

        const int32 VertexCount = BD.Positions.Num();

        TUniquePtr<FMeshResource> Resource = MakeUnique<FMeshResource>();
        Resource->bSkinnedMesh          = false;
        Resource->bLODHierarchy         = Options.bLODHierarchy;
        Resource->bGenerateTangents     = Options.bGenerateTangents;
        Resource->bMeshletConeCulling   = Options.bMeshletConeCulling;
        Resource->bOptimizeMeshlets     = Options.bOptimizeMeshlets;
        Resource->bFastMeshletBuild     = Options.bFastMeshletBuild;

        const bool bPackedNormals = BD.PackedNormals.Num() == VertexCount;
        const bool bPackedUVs     = BD.PackedUVs.Num() == VertexCount;

        // Normals derive first because that is the only stage reading Positions and Indices.
        const TVector<FVector3>* SourceNormals = &BD.Normals;
        TVector<FVector3> DerivedNormals;
        if (bPackedNormals)
        {
            Resource->Normals = Move(BD.PackedNormals);
            SourceNormals = nullptr;
        }
        else
        {
            if (BD.Normals.Num() != VertexCount)
            {
                DynamicMeshComponentInternal::ComputeSmoothNormals(BD.Positions, BD.Indices, DerivedNormals);
                SourceNormals = &DerivedNormals;
            }
            Resource->Normals.SetNum(VertexCount);
        }

        // Tangents are generated inside GenerateMeshlets; start them zeroed.
        Resource->Tangents.Init(0u, VertexCount);

        const FVector2* InUVs    = (!bPackedUVs && BD.UVs.Num() == VertexCount) ? BD.UVs.GetData() : nullptr;
        const uint32*   InColors = (BD.Colors.Num() == VertexCount) ? BD.Colors.GetData() : nullptr;

        // An absent stream is one constant for the whole mesh, so it fills instead of packing per vertex.
        if (InColors != nullptr)
        {
            Resource->Colors = Move(BD.Colors);
        }
        else
        {
            Resource->Colors.Init(0xFFFFFFFFu, VertexCount);
        }

        if (bPackedUVs)
        {
            Resource->UVs = Move(BD.PackedUVs);
        }
        else if (InUVs != nullptr)
        {
            Resource->UVs.SetNum(VertexCount);
        }
        else
        {
            // A zero UV packs to zero.
            Resource->UVs.Init(0u, VertexCount);
        }

        if (SourceNormals != nullptr || InUVs != nullptr)
        {
            LUMINA_PROFILE_SECTION("Pack Normals");
            static_assert(sizeof(FVector2) == 2 * sizeof(float), "PackHalf2x16Array reads UVs as a flat float stream");

            const FVector3* InNormals  = SourceNormals != nullptr ? SourceNormals->GetData() : nullptr;
            uint32*         OutNormals = Resource->Normals.GetData();
            uint32*         OutUVs     = Resource->UVs.GetData();

            Jobs::ParallelFor((uint32)VertexCount, [=](const Jobs::FRange& Range)
            {
                if (InNormals != nullptr)
                {
                    VertexOps::PackNormals(InNormals + Range.Start, OutNormals + Range.Start, Range.End - Range.Start);
                }

                if (InUVs != nullptr)
                {
                    SIMD::PackHalf2x16Array(&InUVs[Range.Start].x, OutUVs + Range.Start, Range.End - Range.Start);
                }
            }, DynamicMeshComponentInternal::kCommitGrain);
        }

        Resource->UVs1 = Resource->UVs;

        Resource->Positions = Move(BD.Positions);
        Resource->Indices   = Move(BD.Indices);

        if (BD.Sections.IsEmpty())
        {
            FGeometrySurface& Surface = Resource->GeometrySurfaces.EmplaceGetRef();
            Surface.ID            = "Section0";
            Surface.StartIndex    = 0;
            Surface.IndexCount    = (uint32)Resource->Indices.Num();
            Surface.MaterialIndex = 0;
        }
        else
        {
            uint32 SurfaceIndex = 0;
            for (const FDynamicMeshSection& Section : BD.Sections)
            {
                FGeometrySurface& Surface = Resource->GeometrySurfaces.EmplaceGetRef();
                Surface.ID            = FName(Format("Section{}", SurfaceIndex++));
                Surface.StartIndex    = (uint32)Section.StartIndex;
                Surface.IndexCount    = (uint32)Section.IndexCount;
                Surface.MaterialIndex = (int16)Section.MaterialSlot;
            }
        }

        // Local bounds from the staged positions, before GenerateMeshlets drops the scratch streams.
        FVector3 Min(FLT_MAX), Max(-FLT_MAX);
        for (const FVector3& P : Resource->Positions)
        {
            Min = Math::Min(Min, P);
            Max = Math::Max(Max, P);
        }

        // Handed down so CreateForResource does not walk the positions a second time for the header.
        Resource->LocalBounds = SAABB(Min, Max);
        return Resource;
    }

    namespace DynamicMeshComponentInternal
    {
        // Settle gives its first, fast build here.
        FMeshBuildOptions MakeBuildOptions(EDynamicMeshBuildProfile Profile, bool bGenerateTangents)
        {
            FMeshBuildOptions Options;
            Options.bGenerateTangents = bGenerateTangents;
            if (Profile == EDynamicMeshBuildProfile::Quality)
            {
                Options.bLODHierarchy       = true;
                Options.bMeshletConeCulling = true;
                Options.bFastMeshletBuild   = false;
            }
            return Options;
        }

        // Touches no component, so a worker can run it while the component it was staged on moves or dies.
        TSharedPtr<FDynamicMeshRenderData> BuildRenderData(FDynamicMeshBuildData& Data, const FMeshBuildOptions& Options, bool bUpload, bool bKeepCPUMeshletData,
                                                           int32& OutVertexCount, int32& OutTriangleCount)
        {
            LUMINA_PROFILE_SCOPE();
            LUMINA_MEMORY_SCOPE("Meshes");

            TUniquePtr<FMeshResource> Resource = BuildMeshResource(Data, Options);

            OutVertexCount   = Resource->Positions.Num();
            OutTriangleCount = Resource->Indices.Num() / 3;

            const FVector3 Min = Resource->LocalBounds.Min;
            const FVector3 Max = Resource->LocalBounds.Max;

            TSharedPtr<FDynamicMeshRenderData> NewData = MakeShared<FDynamicMeshRenderData>();
            NewData->LocalMin    = Min;
            NewData->LocalMax    = Max;
            NewData->LocalCenter = (Min + Max) * 0.5f;
            NewData->LocalRadius = Math::Length(Max - NewData->LocalCenter);

            Import::Mesh::GenerateMeshlets(*Resource);
            *NewData->Resource = Move(*Resource);

            // A hidden mesh uploads when shown, keeping its meshlets until then.
            if (bUpload)
            {
                MeshBuffers::CreateForResource(*NewData->Resource);
                NewData->MeshletHeaderSlot = NewData->Resource->MeshBuffers.MeshletHeaderSlot;
            }

            // Geometry half of each surface, straight off the built resource; the material half is the owner's.
            const TVector<FGeometrySurface>& Geometry = NewData->Resource->GeometrySurfaces;
            NewData->Surfaces.SetNum(Geometry.Num());
            for (int32 i = 0; i < Geometry.Num(); ++i)
            {
                FResolvedSurface& R = NewData->Surfaces[i];
                R.NumLODs     = Geometry[i].NumLODs;
                R.TexelFactor = Geometry[i].TexelFactor;
                R.LODFlags    = Geometry[i].LODFlags;
                for (uint32 LOD = 0; LOD < MAX_MESH_LODS; ++LOD)
                {
                    R.LODMeshletOffset[LOD] = Geometry[i].LODMeshletOffset[LOD];
                    R.LODMeshletCount[LOD]  = Geometry[i].LODMeshletCount[LOD];
                    R.LODError[LOD]         = Geometry[i].LODError[LOD];
                    R.LODParentError[LOD]   = Geometry[i].LODParentError[LOD];
                }
            }

            NewData->Resource->ClearVertices();
            NewData->Resource->Indices.Reset();
            NewData->Resource->Indices.Shrink();

            if (bUpload && !bKeepCPUMeshletData)
            {
                NewData->Resource->MeshletData.ClearAndShrink();
            }
            return NewData;
        }

        // Low priority, so the frame's own jobs run first.
        TSharedPtr<FDynamicMeshBuildJob> SpawnBuild(TSharedPtr<FDynamicMeshBuildData> Data, const FMeshBuildOptions& Options, bool bUpload, bool bKeepCPUMeshletData,
                                                    bool bKeepSettleSource)
        {
            // A copied component shares its queued data, which the build consumes in place.
            if (!Data.IsUnique())
            {
                Data = MakeShared<FDynamicMeshBuildData>(*Data);
            }

            TSharedPtr<FDynamicMeshBuildJob> Job = MakeShared<FDynamicMeshBuildJob>();
            Job->SourceTriangles = Data->Indices.Num() / 3;
            Jobs::Spawn(Jobs::EJobPriority::Low,
                [](TSharedPtr<FDynamicMeshBuildJob> Target, TSharedPtr<FDynamicMeshBuildData> Source, FMeshBuildOptions InOptions, bool bInUpload, bool bInKeepCPU,
                   bool bInKeepSettle) -> Jobs::TTask<void>
                {
                    if (bInKeepSettle)
                    {
                        Target->SettleSource = MakeShared<FDynamicMeshBuildData>(*Source);
                    }
                    Target->Built = BuildRenderData(*Source, InOptions, bInUpload, bInKeepCPU, Target->VertexCount, Target->TriangleCount);
                    Target->bDone.store(true, std::memory_order_release);
                    co_return;
                }, Job, Move(Data), Options, bUpload, bKeepCPUMeshletData, bKeepSettleSource);
            return Job;
        }
    }

    bool SDynamicMeshComponent::HasStagedMesh() const
    {
        return BuildData && !BuildData->Positions.IsEmpty() && !BuildData->Indices.IsEmpty();
    }

    bool SDynamicMeshComponent::Commit()
    {
        if (!HasStagedMesh())
        {
            return false;
        }
        // Taken whole, so staging after this starts fresh and a second commit this frame replaces the first.
        QueuedData = Move(BuildData);
        return true;
    }

    bool SDynamicMeshComponent::CommitImmediate()
    {
        using namespace DynamicMeshComponentInternal;

        if (!HasStagedMesh())
        {
            return false;
        }

        BuildJob.reset();
        QueuedData.reset();
        SettleSource = BuildProfile == EDynamicMeshBuildProfile::Settle ? MakeShared<FDynamicMeshBuildData>(*BuildData) : nullptr;

        int32 VertexCount   = 0;
        int32 TriangleCount = 0;
        TSharedPtr<FDynamicMeshRenderData> Built = BuildRenderData(
            *BuildData, MakeBuildOptions(BuildProfile, bGenerateTangents), RenderLayers.Bits != 0, bKeepCPUMeshletData, VertexCount, TriangleCount);
        PublishBuilt(Move(Built), VertexCount, TriangleCount);

        // Staging is consumed; the next edit re-stages from scratch.
        BuildData.reset();
        return true;
    }

    bool SDynamicMeshComponent::IsCommitPending() const
    {
        return QueuedData || (BuildJob && !BuildJob->bDone.load(std::memory_order_acquire));
    }

    TSharedPtr<FDynamicMeshBuildJob> SDynamicMeshComponent::StartQueuedBuild()
    {
        using namespace DynamicMeshComponentInternal;

        if (!QueuedData)
        {
            return nullptr;
        }

        SettleSource.reset();
        BuildJob = SpawnBuild(Move(QueuedData), MakeBuildOptions(BuildProfile, bGenerateTangents),
                              RenderLayers.Bits != 0, bKeepCPUMeshletData, BuildProfile == EDynamicMeshBuildProfile::Settle);
        return BuildJob;
    }

    TSharedPtr<FDynamicMeshBuildJob> SDynamicMeshComponent::StartSettleBuild()
    {
        using namespace DynamicMeshComponentInternal;

        if (!SettleSource)
        {
            return nullptr;
        }

        BuildJob = SpawnBuild(Move(SettleSource), MakeBuildOptions(EDynamicMeshBuildProfile::Quality, bGenerateTangents),
                              RenderLayers.Bits != 0, bKeepCPUMeshletData, false);
        return BuildJob;
    }

    bool SDynamicMeshComponent::FinishBuild(const TSharedPtr<FDynamicMeshBuildJob>& Job)
    {
        if (BuildJob != Job || !Job->Built)
        {
            return false;
        }

        BuildJob.reset();
        SettleSource = Move(Job->SettleSource);
        PublishBuilt(Move(Job->Built), Job->VertexCount, Job->TriangleCount);
        return true;
    }

    void SDynamicMeshComponent::PublishBuilt(TSharedPtr<FDynamicMeshRenderData> Built, int32 VertexCount, int32 TriangleCount)
    {
        CommittedVertexCount   = VertexCount;
        CommittedTriangleCount = TriangleCount;
        ResolveMaterialsInto(*Built);
        PublishRenderData(Move(Built));
    }
}
