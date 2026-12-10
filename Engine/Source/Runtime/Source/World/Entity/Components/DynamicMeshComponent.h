#pragma once


#include "MeshComponent.h"
#include "Core/Math/AABB.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Memory/SmartPtr.h"
#include "Renderer/MeshData.h"
#include "World/Scene/RenderScene/MeshResolveCache.h"
#include <atomic>
#include "DynamicMeshComponent.generated.h"

namespace Lumina
{
    // One material-tagged slice of the index buffer.
    struct FDynamicMeshSection
    {
        int32 MaterialSlot = 0;
        int32 StartIndex   = 0;
        int32 IndexCount   = 0;
    };

    // CPU-side streams for a mesh built from data, consumed by BuildMeshResource.
    struct FDynamicMeshBuildData
    {
        TVector<FVector3>            Positions;
        TVector<FVector3>            Normals;   // unpacked; octahedral-packed when the resource is built
        TVector<FVector2>            UVs;
        // Already packed by PackNormal and Math::PackHalf2x16, taken as they are in place of Normals and UVs.
        TVector<uint32>              PackedNormals;
        TVector<uint32>              PackedUVs;
        TVector<uint32>              Colors;    // RGBA8 packed
        TVector<uint32>              Indices;
        TVector<FDynamicMeshSection> Sections;
    };

    // How much a dynamic mesh's build spends on culling and level of detail against how fast it rebuilds.
    REFLECT()
    enum class EDynamicMeshBuildProfile : uint8
    {
        // Meshlets scanned in index order with no cones or hierarchy, for geometry that keeps changing.
        Fast,

        // The build an imported mesh gets, with clustered meshlets, backface cones and a level of detail hierarchy.
        Quality,

        // Fast while it keeps changing, then rebuilt at Quality in the background once it has stayed still.
        Settle,
    };

    struct FMeshBuildOptions
    {
        bool   bLODHierarchy       = false;
        bool   bGenerateTangents   = false;
        bool   bMeshletConeCulling = false;
        bool   bOptimizeMeshlets   = true;
        bool   bFastMeshletBuild   = true;
    };

    // Packs the streams into a resource ready for meshlet generation, deriving normals when absent. Consumes positions, indices and colors.
    RUNTIME_API TUniquePtr<FMeshResource> BuildMeshResource(FDynamicMeshBuildData& Data, const FMeshBuildOptions& Options);
    
    // A copy shares the geometry, so a material refresh republishes without touching the data readers already hold.
    struct RUNTIME_API FDynamicMeshRenderData
    {
        FDynamicMeshRenderData();
        FDynamicMeshRenderData(const FDynamicMeshRenderData& Other);
        FDynamicMeshRenderData& operator = (const FDynamicMeshRenderData&) = delete;
        TSharedPtr<FMeshResource>   SharedResource;
        FMeshResource*              Resource;
        TVector<FResolvedSurface>   Surfaces;
        // The sphere circumscribes the box, so a box rebuilt from the radius would inflate every axis by up to sqrt(3).
        FVector3                    LocalMin             = FVector3(0.0f);
        FVector3                    LocalMax             = FVector3(0.0f);
        FVector3                    LocalCenter          = FVector3(0.0f);
        float                       LocalRadius          = 0.0f;
        uint32                      MeshletHeaderSlot = 0;
        // False while a material is still compiling; the resolve pass refreshes the material half until they settle.
        bool                        bAllMaterialsReady   = false;
    };

    // A build running on a worker, which CDynamicMeshCommitSystem publishes on the owning thread once done.
    struct FDynamicMeshBuildJob
    {
        std::atomic<bool>                  bDone           = false;
        TSharedPtr<FDynamicMeshRenderData> Built;
        // A copy of the input for a Settle build's later Quality pass, taken on the worker before the build consumes it.
        TSharedPtr<FDynamicMeshBuildData>  SettleSource;
        int32                              VertexCount     = 0;
        int32                              TriangleCount   = 0;
        int32                              SourceTriangles = 0;
    };

    // A mesh built entirely from data at runtime (from C# or C++) rather than loaded from an asset.
    REFLECT(Component, Category = "Rendering")
    struct RUNTIME_API CACHE_ALIGN SDynamicMeshComponent : SMeshComponent
    {
        GENERATED_BODY()

        // The render path resolves materials through this (override beats the built mesh's slot).
        FUNCTION()
        CMaterialInterface* GetMaterialForSlot(uint32 Slot) const;

        /** Installs a transient instance over this slot so its parameters diverge for this component only. */
        FUNCTION()
        CMaterialInstance* CreateDynamicMaterialInstance(uint32 Slot);

        /** World-local bounds of the committed mesh (empty until the first Commit). */
        FUNCTION()
        SAABB GetAABB() const;

        /** Declare a sub-range of the index buffer that draws with one material slot. Optional: with no
         *  sections, Commit() makes a single section covering every index on slot 0. */
        FUNCTION()
        void AddSection(int32 MaterialSlot, int32 StartIndex, int32 IndexCount);

        /** Drop all staged data and the built mesh, returning the component to an empty state. */
        FUNCTION()
        void ClearMesh();

        /** Queue the staged data for CDynamicMeshCommitSystem, which builds it on the workers and publishes it a
         *  frame or so later while the previous mesh keeps drawing. Several commits in one frame build once.
         *  Returns false if there is nothing renderable (no positions or no indices). Collision is the
         *  collider's own Commit. Call through write access to the component, which is how the queue finds it. */
        FUNCTION()
        bool Commit();

        // Builds and publishes on the calling thread, for a tool that needs the mesh this frame; any queued or running build is dropped.
        FUNCTION()
        bool CommitImmediate();

        // A commit is queued or building, so the published mesh is not the latest staged one yet.
        FUNCTION()
        bool IsCommitPending() const;

        /** True once Commit() has produced a renderable mesh. */
        FUNCTION()
        bool IsBuilt() const;

        /** Number of vertices in the staged (pre-Commit) or committed mesh. */
        FUNCTION()
        int32 GetVertexCount() const;

        /** Number of triangles in the staged (pre-Commit) or committed mesh. */
        FUNCTION()
        int32 GetTriangleCount() const;

        // Bulk stream setters taking element counts, such as 3 floats per vertex position and 1 per index.

        FUNCTION()
        void SetPositionsData(const float* Data, int32 FloatCount);

        FUNCTION()
        void SetNormalsData(const float* Data, int32 FloatCount);

        FUNCTION()
        void SetUVsData(const float* Data, int32 FloatCount);

        FUNCTION()
        void SetColorsFloatData(const float* Data, int32 FloatCount);

        FUNCTION()
        void SetColorsPackedData(const uint32* Data, int32 Count);

        FUNCTION()
        void SetIndicesData(const uint32* Data, int32 Count);

        // Takes every stream and section without copying, replacing whatever was staged.
        void SetBuildData(FDynamicMeshBuildData&& Data);

        // Settle suits most generated geometry; Fast suits geometry that never stops changing, such as voxel chunks.
        PROPERTY(Editable, Category = "Rendering")
        EDynamicMeshBuildProfile BuildProfile = EDynamicMeshBuildProfile::Settle;

        // Real UV-space tangents at Commit; off substitutes a cheap basis that shaders derive instead of storing.
        PROPERTY(Editable, Category = "Rendering")
        bool bGenerateTangents = true;

        // Keeps the CPU meshlet streams after upload for a caller that samples the geometry; a hidden mesh keeps them until shown.
        PROPERTY(Editable, Category = "Rendering")
        bool bKeepCPUMeshletData = false;

        /// Takes a ref on the currently published data (null until the first successful Commit). Every
        /// reader outside this component goes through this rather than touching the pointer: Commit can
        /// swap it from a worker, and copying a shared_ptr while another thread reassigns that same
        /// shared_ptr object is a data race, not a ref-count that happens to work out.
        ///
        /// The returned data is immutable from the renderer's side and outlives the swap, so a gather can
        /// hold it across a commit. Commit finishes and drops scratch BEFORE publishing for that reason.
        TSharedPtr<FDynamicMeshRenderData> LoadRenderData() const;

        /// Acquire-load of RenderDataVersion, paired with the release in PublishRenderData: a reader that
        /// observes a new version is guaranteed to observe the pointer that goes with it.
        uint32 LoadRenderDataVersion() const;

        // Swaps in fully built data, null clearing it. The render scene learns of it from the change tick of the write access the caller holds.
        void PublishRenderData(TSharedPtr<FDynamicMeshRenderData> NewData);

        // Bumped every time RenderData is replaced or cleared; a counter, since a freed address can come back as new data.
        uint32 RenderDataVersion = 0;

        /// Last RenderDataVersion the render scene's primitive sync observed. Owned by that pass, not by
        /// this component. Equal to RenderDataVersion means "the scene is up to date with this mesh".
        /// Transient, never serialized.
        uint32 SyncedRenderDataVersion = 0;

        // Last RenderDataVersion whose materials the resolve pass examined. Transient, never serialized.
        uint32 ResolvedRenderDataVersion = 0;

        // Game thread, for the resolve pass. Republishes a copy with the material half re-resolved against the current overrides.
        void RefreshResolvedMaterials();

    private:

        friend class CDynamicMeshCommitSystem;

        FDynamicMeshBuildData& EnsureBuildData();

        bool HasStagedMesh() const;

        // Data committed with no render layers is uploaded once it has some, and republished with its GPU slot.
        bool NeedsUploadOnShow() const;
        void UploadOnShow();

        // Owning thread. Hands the staged data to a job on the workers, or the Settle copy for its Quality pass.
        TSharedPtr<FDynamicMeshBuildJob> StartQueuedBuild();
        TSharedPtr<FDynamicMeshBuildJob> StartSettleBuild();

        // Publishes the job unless a later CommitImmediate or ClearMesh replaced it.
        bool FinishBuild(const TSharedPtr<FDynamicMeshBuildJob>& Job);

        void PublishBuilt(TSharedPtr<FDynamicMeshRenderData> Built, int32 VertexCount, int32 TriangleCount);

        /// Resolve the material half of Data's surfaces against the current overrides. Takes the data
        /// rather than reading the member so Commit can run it on the not-yet-published snapshot.
        void ResolveMaterialsInto(FDynamicMeshRenderData& Data) const;

        // Reached only through the atomic load and store, and never mutated once published.
        TSharedPtr<FDynamicMeshRenderData> RenderData;

        TSharedPtr<FDynamicMeshBuildData> BuildData;

        // The data a Settle build was made from, kept until its Quality pass replaces it.
        TSharedPtr<FDynamicMeshBuildData> SettleSource;

        // A copy of this component shares the job but never matches it at FinishBuild, so it waits only until the job is done.
        TSharedPtr<FDynamicMeshBuildJob> BuildJob;

        // What the last Commit took from staging, waiting for CDynamicMeshCommitSystem to start its build.
        TSharedPtr<FDynamicMeshBuildData> QueuedData;

        // Cached at publish so the count getters stay valid after the CPU scratch streams are dropped on upload.
        int32 CommittedVertexCount   = 0;
        int32 CommittedTriangleCount = 0;
    };
}
