#pragma once

#include "Lumina.h"
#include "World/ECS/Registry.h"


#include "Renderer/ShaderHandle.h"
#include "SceneBuffer.h"
#include "Core/Delegates/Delegate.h"
#include "Memory/Allocators/Allocator.h"
#include "Memory/SmartPtr.h"
#include "Renderer/DebugDrawRenderer.h"
#include "Renderer/RHI.h"
#include "Renderer/RHICore.h"
#include "Core/Threading/Thread.h"
#include "Renderer/Vertex.h"
#include "Containers/Optional.h"
#include "TaskSystem/TaskSystem.h"
#include "World/Entity/Components/TextComponent.h"
#include "World/Scene/RenderScene/EnvironmentRenderTypes.h"
#include "World/Scene/RenderScene/MeshDrawCommand.h"
#include "World/Scene/RenderScene/RenderScene.h"
#include "World/Scene/RenderScene/SceneUpscaler.h"
#include "World/Scene/RenderScene/SceneCullContext.h"
#if USING(WITH_EDITOR)
#include "World/Scene/RenderScene/EditorGridRequest.h"
#endif
#include "World/Scene/RenderScene/ScenePrimitiveSet.h"
#include "World/Scene/RenderScene/SceneLightSet.h"
#include "World/Scene/RenderScene/Default/ClothSimulation.h"
#include "World/Scene/RenderScene/Default/GpuPoseEvaluation.h"
#include "World/Scene/RenderScene/Default/SceneRecordSources.h"
#include "World/Scene/RenderScene/Default/ShadowRedrawReport.h"
#include "World/Scene/RenderScene/Default/SunShadowCache.h"
#include "World/Scene/RenderScene/Default/WorldDistanceField.h"
#include "World/Scene/RenderScene/TerrainPages.h"
#include "World/Scene/RenderScene/TerrainRenderTypes.h"
#include "World/Scene/RenderScene/TexturePaintTypes.h"
#include "World/Scene/RenderScene/VirtualTextureTypes.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/ParticleSystem/ParticleSystem.h"
#include "Core/Threading/Sync.h"
#include "World/Entity/Components/PostProcessSettings.h"
#include "World/Entity/Components/CloudComponent.h"
#include "World/Entity/Components/WaterComponent.h"
#include "World/Entity/Components/ViewCaptureComponent.h"
#include "World/Entity/Systems/WeatherState.h"

namespace Lumina
{
    class CMesh;
    enum class EAntiAliasingMethod : uint8;
    struct SDirectionalLightComponent;
    struct SSpotLightComponent;
    struct SPointLightComponent;
    struct SAreaLightComponent;
    struct SExponentialHeightFogComponent;
    struct SEnvironmentComponent;
    class CWorld;
    struct SStaticMeshComponent;
    struct SDynamicMeshComponent;
    struct SFoliageComponent;
    struct SFoliageType;
    struct FFoliageBakedInstance;
    struct SSkeletalMeshComponent;
    struct SGlobalTransformComponent;
    struct STerrainComponent;
    struct SDecalComponent;
    struct SSplineComponent;
    struct SReflectionProbeComponent;
    struct FSplineSample;
    class CMaterialInterface;
    class CStaticMesh;
    class CGrassType;
    class CMaterial;
    enum class EMaterialShaderStage : uint8;

    // Followers that borrow one pose for one mesh at one LOD skin to identical vertices, so the first to claim a key keeps its slice and the rest point at it.
    struct FPreSkinShareTable
    {
        // Open addressed, each key tagged with the frame that wrote it, so nothing is cleared between frames.
        TVector<uint64> Keys;
        TVector<uint64> Owners;
        uint64          FrameBits = 0;

        void   Prepare(uint32 MinEntries);
        uint32 Claim(uint64 Key, uint32 SkinnedIndex);
    };

    class FDefaultSceneRenderer;

    // The engine's own TAA, owned per renderer because the registry hands one instance to every renderer and this keeps its history in the renderer's images.
    class FBuiltInTemporalAA final : public IUpscaler
    {
    public:
        explicit FBuiltInTemporalAA(FDefaultSceneRenderer& InRenderer) : Renderer(&InRenderer) {}

        EAntiAliasingMethod GetMethod() const override;
        bool IsSupported() const override { return true; }
        void Evaluate(RHI::FCmdListH CL, const FUpscaleInputs& Inputs) override;

    private:
        FDefaultSceneRenderer* Renderer;
    };

    // One frame's distance-field casters and the cells they are binned into, sized by what the last frames asked for.
    struct FDistanceFieldGrid
    {
        FSceneBuffer Objects;
        FSceneBuffer CellCounts;
        FSceneBuffer CellItems;
        FSceneBuffer Counters;
        FSceneBuffer LargeObjects;
        // The cell items, casters and large casters each frame's binning asked for, read back to grow the buffers to the demand.
        TArray<FSceneBuffer, RHI::kFramesInFlight> DemandReadback;
        bool bReady = false;

        void Release()
        {
            Objects.Release();
            CellCounts.Release();
            CellItems.Release();
            Counters.Release();
            LargeObjects.Release();
            for (FSceneBuffer& Readback : DemandReadback)
            {
                Readback.Release();
            }
            bReady = false;
        }
    };

    // Which distance-field casters a grid gathers, matching kDFGrid*Casters in DistanceFieldGridCull.slang.
    enum class EDistanceFieldGridCasters : uint32
    {
        // Every caster the world distance field holds, which leaves out the ones still moving.
        Settled,
        // Only the casters still moving, which DF AO traces at this frame's transform instead.
        Moving,
    };

    // A square grid spanned by Right and Up, binning each caster over its bounding sphere grown by SpherePad.
    struct FDistanceFieldGridPlacement
    {
        FVector3 Right;
        FVector3 Up;
        FVector2 Origin;
        float    CellSize  = 1.0f;
        uint32   Dimension = 1u;
        float    MinRadius = 0.0f;
        float    SpherePad = 0.0f;
    };

    // RenderSceneFactory falls back to this whenever no override is installed.
    class FDefaultSceneRenderer : public IRenderScene
    {
        friend class FBuiltInTemporalAA;

    public:

        FDefaultSceneRenderer(CWorld* InWorld);
        ~FDefaultSceneRenderer() override;
        LE_NO_COPYMOVE(FDefaultSceneRenderer);

        // A skinned index past the frame data's current size, written by the merge once it has grown the array.
        struct FDeferredSkinnedSlot
        {
            uint32              SkinnedIndex;
            FSkinnedFrameData   Data;
        };

        struct CACHE_ALIGN FThreadLocalDrawData
        {
            TVector<uint32>                     SkinnedIndices;
            TVector<FDeferredSkinnedSlot>       DeferredSlots;
            TVector<FUIntVector2>               BoneUploadRanges;
            TVector<FGpuPoseRequest>            GpuPoseRequests;
            TVector<FAnimWeightedSample>        GpuPoseSamples;
            TVector<FClothRequest>              ClothRequests;

            bool                                bTouched = false;

            FThreadLocalDrawData() = default;
            ~FThreadLocalDrawData() = default;
            FThreadLocalDrawData(const FThreadLocalDrawData&) = delete;
            FThreadLocalDrawData& operator=(const FThreadLocalDrawData&) = delete;

            FThreadLocalDrawData(FThreadLocalDrawData&&) = default;
            FThreadLocalDrawData& operator=(FThreadLocalDrawData&&) noexcept = default;

            void ResetForFrame()
            {
                SkinnedIndices.Reset();
                DeferredSlots.Reset();
                BoneUploadRanges.Reset();
                GpuPoseRequests.Reset();
                GpuPoseSamples.Reset();
                ClothRequests.Reset();
                bTouched = false;
            }
        };

        // Gathered by the light tasks and resolved serially, since resolving touches the material.
        struct FLightFunctionRequest
        {
            CMaterialInterface* Material = nullptr;
            uint32      LightIndex = 0;
            ELightFlags Type = ELightFlags::None;
            FVector3    Position = FVector3(0.0f);
            // The way the light travels, so a spot's aim and the sun's opposite of its to-light direction.
            FVector3    Forward = FVector3(0.0f, 0.0f, -1.0f);
            FVector3    Right = FVector3(1.0f, 0.0f, 0.0f);
            FVector3    Up = FVector3(0.0f, 1.0f, 0.0f);
            float       ProjectionScale = 1.0f;
        };

        // The cube faces of a point light whose region reaches any relevance view, since the rest shadow nothing on screen.
        uint32 VisibleCubeFaces(const FVector3& Position, float Radius) const;

        // This frame's gathered scene. Extract writes it, RenderView reads it, same frame.
        struct FFrameData
        {
            struct FDecalBatch
            {
                FRenderMaterialShaders Shaders;
                uint32      FirstInstance;
                uint32      Count;
            };

            // A run of sprite instances sharing one texture and render state; one instanced draw per batch.
            struct FSpriteBatch
            {
                uint32 TextureIndex  = 0;
                uint32 FirstInstance = 0;
                uint32 Count         = 0;
                bool   bDepthTest    = true;
                bool   bDoubleSided  = true;
            };

            // A run of glyph instances sharing one font atlas; one instanced draw per batch.
            struct FTextBatch
            {
                uint32      AtlasIndex   = 0;   // global-heap ResourceID of the font atlas
                uint32      AtlasWidth   = 0;
                uint32      AtlasHeight  = 0;
                float       DistanceRange = 0.0f; // px range baked into the MSDF (drives shader AA)
                uint32      FirstInstance = 0;
                uint32      Count         = 0;
                bool        bDepthTest    = false; // occluded by + writes scene depth, vs. always-on-top
            };

            struct FGrassSpeciesExtract
            {
                const CGrassType* Type = nullptr;
                // Which repeat of this type and layer in the material's list, so duplicates keep separate blocks.
                uint32 Occurrence      = 0;
                CStaticMesh* Mesh      = nullptr;
                // Resolved during extraction, since worlds render in parallel and the cache is not safe to mutate there.
                uint32  ResolveHandle  = INVALID_MESH_RESOLVE_HANDLE;
                uint32  LayerIndex     = 0;
                float   CellSize       = 1.0f;   // world units between candidates, from density
                float   MinWeight      = 0.25f;
                float   ScaleMin       = 1.0f;
                float   ScaleMax       = 1.0f;
                float   ZOffset        = 0.0f;
                float   AlignToNormal  = 0.0f;
                float   MaxSlopeCos    = 0.0f;
                float   CullDistance   = 0.0f;
                uint32  Seed           = 0;
                bool    bRandomYaw     = true;
                bool    bReceiveShadow = true;
                bool    bContactShadows = false;
                float   FullDensityDistance = 0.0f;
                float   ThinnedWidening = 0.0f;
                float   TerrainNormalDistance = 0.0f;
                float   RootDarkening  = 0.0f;
                uint32  MaskTexture    = Constants::kIndexNoneU32;
                uint32  MaskChannel    = 0;
                float   MaskStrength   = 0.0f;
            };

            enum class EHeightChange : uint8
            {
                None,
                Full,
                Rect,
            };

            struct FTerrainExtract
            {
                ECS::FEntity        Entity;
                FMatrix4            WorldMatrix;

                int32               Resolution      = 0;
                float               TileWorldSize   = 0.0f;
                float               MaxHeight       = 0.0f;
                int32               LayerCount       = 0;
                // The material's VisBuffer raster for this device's geometry path, and its deferred shading.
                FShaderH            VisBufferShader;
                FShaderH            DeferredShader;
                // The material drawn from above into the terrain's virtual texture outputs.
                FShaderH            VirtualTextureShader;
                uint32              MaterialIndex   = 0;
                bool                bCastShadow     = true;
                bool                bReceiveShadow  = true;

                bool                bStructuralChange = false;

                // Empty unless the terrain carries SGrassComponent and its material declares species.
                TVector<FGrassSpeciesExtract> Grass;
                uint32              GrassMaxInstances = 0;

                // What the heights changed by this frame, which the world distance field rebuilds under.
                EHeightChange       HeightChange    = EHeightChange::None;
                FIntVector2         HeightRectMin   = FIntVector2(0);
                FIntVector2         HeightRectMax   = FIntVector2(0);

                // Heights, weights and node bounds, which the renderer reads while recording since edits wait for the next frame.
                TSharedPtr<FTerrainStore> Store;
            };

            struct FParticleExtract
            {
                ECS::FEntity            Entity;
                int32                   EmitterIndex        = 0;
                int32                   EmitterCount        = 1;
                FMatrix4                WorldMatrix;

                FVector3                EmitterOffset       = FVector3(0.0f);
                float                   TimeScale           = 1.0f;
                float                   SpawnRateMultiplier = 1.0f;
                bool                    bEmit               = true;
                bool                    bBurstOnSpawn       = true;
                bool                    bOnDrawnLayer       = true;

                // Extract-phase Activate()/Deactivate() intents, applied once then cleared.
                bool                    bForceBurst         = false;
                bool                    bForceReset         = false;

                // Asset+override params resolved on Extract.
                FResolvedParticleParams Resolved;

                bool                    bReady              = false;  // asset ready to simulate
                bool                    bUsesCustomShader   = false;
                FShaderH     CustomComputeShader = {};  // set iff bUsesCustomShader
                uint32                  TextureIndex        = 0u;     // heap ResourceID, resolved game-side

                // Particle-domain material stages; both null leaves the emitter on the built-in sprite pair.
                FShaderH                MaterialVertexShader = {};
                FShaderH                MaterialPixelShader  = {};
                // Materials() slot the stages read, or -1 when this emitter has no material.
                int32                   MaterialIndex        = -1;
                // Authored on the material, so a Particle material draws the same way from every emitter.
                EBlendMode              MaterialBlendMode    = EBlendMode::Translucent;
                bool                    bMaterialWritesDepth = false;

                TVector<FVector4>       ModuleParamValues;

                // Floats per particle in the declared-attribute buffer; sizes the parallel allocation.
                uint32                  AttributeFloatCount = 1u;

                int32                   RenderAttrSlots[ParticleRenderAttribute::Count];

                // Meshlet header slots of the render and emission meshes, zero when absent or not resident.
                uint32                  MeshletHeaderSlot   = 0u;
                uint32                  MeshletCount        = 0u;
                uint32                  EmissionMeshSlot    = 0u;
                // The parent emitter in the same entity when this one is a sub-emitter, else -1.
                int32                   SourceEmitterIndex  = -1;
                // Event lists this emitter's particles raise because a sub-emitter consumes them or scripts read them.
                uint32                  RaisedEventMask     = 0u;
                bool                    bReportCollisions   = false;
                float                   RaisedEventRate     = 0.0f;
                TVector<FParticleEventGPU> ScriptEmits;

                // Zero channels when the emitter has no grid, in which case the fields after it are unset.
                uint32                  GridChannels        = 0u;
                FUIntVector2            GridResolution      = FUIntVector2(0u);
                FVector2                GridWorldSize       = FVector2(0.0f);
                bool                    bGridWraps          = false;
                TVector<int32>          GridStageIterations;
                uint32                  GridTargetSlot      = RHI::kInvalidHeapSlot;
                FUIntVector2            GridTargetExtent    = FUIntVector2(0u);
                bool                    bReadBackGrid       = false;

                // Every array the emitter declares packed back to back, with an offset and count per array.
                TVector<FVector4>       ArrayData;
                TVector<FUIntVector2>   ArrayRanges;

                // Zero cells when no module looks particles up by their neighbors.
                uint32                  NeighborResolution  = 0u;
                uint32                  NeighborsPerCell    = 0u;
                float                   NeighborCellSize    = 0.0f;
            };

            // The passes a capture runs, all of them for an editor preview and what its component asks for otherwise.
            enum class ECaptureFeature : uint32
            {
                None         = 0,
                AntiAliasing = 1u << 0,
                PostProcess  = 1u << 1,
                Volumetrics  = 1u << 2,
                Reflections  = 1u << 3,
                Translucency = 1u << 4,
                Decals       = 1u << 5,
                Sky          = 1u << 6,
                Terrain      = 1u << 7,
                All          = 0xFFFFFFFFu,
            };

            struct FCaptureViewData
            {
                FSceneGlobalData    SceneGlobalData = {};
                FViewVolume         ViewVolume      = {};
                uint32              CameraViewIndex = Constants::kIndexNoneU32;   // its cull-view index (frustum-only)
                int32               SceneViewIndex  = -1;    // index into FDefaultSceneRenderer::SceneViews
                ECaptureFeature     Features        = ECaptureFeature::All;
                uint32              LayerMask       = RenderLayers::kAllMask;
                uint32              CaptureInclude  = 0u;
                uint32              CaptureExclude  = 0u;

                // Set only for an SViewCaptureComponent capture, which resolves into its target after it renders.
                uint32                  TargetUAV    = RHI::kInvalidHeapSlot;
                // What the capture's state takes on once its image lands, kept here so a capture the frame skipped stays due.
                ECS::FEntity            Entity          = ECS::NullEntity;
                uint64                  ChangeHash      = 0;
                uint32                  CaptureRequests = 0;
                double                  CaptureTime     = 0.0;
                EViewCaptureBackground  Background   = EViewCaptureBackground::Scene;
                FVector4                BackgroundColor = FVector4(0.0f);
                float                   AmbientScale = 1.0f;
                SPostProcessSettings    PostProcess  = {};
                // Its depth image still holds the frame its previous camera drew, so shadow pages can be asked for from it.
                bool                    bHasLastDepth = false;

                bool Has(ECaptureFeature Feature) const { return ((uint32)Features & (uint32)Feature) != 0u; }
            };

            // World space, for the extract's own culling and picks against the scene.
            FViewVolume                      ViewVolume = {};
            // The same camera in render space, which is what every matrix sent to the GPU is built from.
            FViewVolume                      RenderView = {};
            FRenderOrigin                    Origin = {};
            // Added to a render space position kept from last frame to bring it into this frame's, zero unless the origin moved.
            FVector3                         OriginShift = FVector3(0.0f);
            FViewLayerSettings               ViewLayers = {};
            // World space like ViewVolume.
            FFrustum                         CameraFrustum = {};
            FSceneGlobalData                 SceneGlobalData = {};
            float                            CachedWorldDeltaTime = 0.0f;
            bool                             bExtractedThisFrame = false;

            struct FDeferredMaterialEntry
            {
                uint32              MaterialIndex;
                FShaderH DeferredShader;
                // EVertexKinds of the instances that bind this material.
                uint8               InstanceKinds = 0;
            };

            struct FGeometry
            {
                // CPU mirror, COMPACTED to this frame's gathered skeletons. 48B/bone (last row dropped).
                TVector<FBoneTransform>          BonesData;
                // Extent of the bone arena this frame; only the ranges below are actually uploaded.
                uint32                           BoneCount = 0;
                // Slices whose pose or base moved this frame. Everything else is already resident.
                TVector<FUIntVector2>            BoneUploadRanges;
                // Meshes the GPU crowd tier poses, whose slices the GPU writes every frame instead of the upload.
                TVector<FGpuPoseRequest>         GpuPoseRequests;
                TVector<FAnimWeightedSample>     GpuPoseSamples;
                FClothFrame                      Cloth;
                // Indexed by skinned index, only gathered entries are written, and stale ones fail their frame tag.
                TVector<FSkinnedFrameData>       SkinnedFrameData;
                TVector<uint32>                  SkinnedIndices;
                TVector<FMeshDrawCommand>        DrawCommands;
                TVector<uint32>                  OpaqueDrawList;
                TVector<uint32>                  TranslucentDrawList;
                bool                             bHasBlendedTranslucency   = false;   // drawn by the WBOIT pass and its resolve
                bool                             bHasUnorderedTranslucency = false;   // additive or modulate
                TVector<FDeferredMaterialEntry>  DeferredMaterials;   // distinct opaque slots for the deferred pass
                FSceneCullContext                SceneCullContext;

                struct FRetainedUpload
                {
                    bool                        bFull = false;
                    bool                        bFullStatic = false;
                    uint32                      SlotCount = 0;

                    TVector<uint32>             DirtySlots;
                    TVector<uint32>             DirtyStaticSlots;
                    TVector<uint32>             DeactivatedSlots;
                    TVector<FUIntVector2>       ZeroedSlotRanges;

                    bool                        bSurfaceDescsChanged = false;
                    uint32                      SurfaceDescCount = 0;

                    uint32                      MaxSurfaceDescMeshlets = 0;

                    uint32                      MeshletVisibilityWords = 0;
                    uint64                      LargestLODMeshlets = 0;
                    FScenePrimitiveSet::FMeshletDemand GrassMeshlets;
                    uint32                      GrassSlotCount = 0;

                    // Impostor points, types and point blocks written since the last publish, as (first, count) runs over the live extents.
                    uint32                      ImpostorPointCount = 0;
                    uint32                      ImpostorTypeCount = 0;
                    uint32                      ImpostorBlockCount = 0;
                    TVector<FUIntVector2>       ImpostorPointRuns;
                    TVector<FUIntVector2>       ImpostorTypeRuns;
                    TVector<FUIntVector2>       ImpostorBlockRuns;

                    // Moved instances the extract wrote straight to GPU-visible memory, scattered after the uploads above.
                    RHI::FGPURange              StreamRecords;
                    RHI::FGPURange              StreamSlots;
                    uint32                      StreamCount = 0;
                } RetainedUpload;
            } Geometry;

            struct FViews
            {
                TVector<FCullView>               CullViews;
                // The primary camera's LOD inputs, ready before the skinned gather that reads them on workers.
                FCullView                        CameraLODView       = {};
                uint32                           NumDrawsPerView     = 0;
                TVector<uint32>                  PointShadowCullViewBases;
                TVector<uint32>                  SpotShadowCullViewBases;
                TVector<FCaptureViewData>        CaptureViews;
                // One per capture, with its layers and filter, which the skinned gather widens each mesh's LOD slice for.
                TVector<FCullView>               CaptureLODViews;
                TVector<FFrustum>                CaptureLODFrusta;
                // Every layer some capture draws, so the lights on them are extracted even when the camera skips them.
                uint32                           CaptureLightLayers = 0u;
                // The camera again, holding only custom depth instances, and kIndexNoneU32 while none exist.
                uint32                           CustomDepthCullView = Constants::kIndexNoneU32;
            } Views;

            struct FLighting
            {
                FSceneLightData                  LightData = {};
                // The sun in slot 0 when there is one, then the shadow casters and light-function lights the CPU resolves this frame.
                TVector<FLight>                  Lights;
                // The render layers of each, which a view's CullMask must share for the light to reach it.
                TVector<uint32>                  LightLayers;
                // The retained slot behind each entry, and kIndexNoneU32 for the sun.
                TVector<uint32>                  LightSlots;
                // Retained records changed this frame, uploaded once before the first view culls.
                TVector<FSceneLightSet::FUpload> RetainedUploads;
                uint32                           RetainedCapacity = 0;
                uint32                           NumLocalLights = 0;
                bool                             bRetainedUploadPending = false;
                bool                             bAnyLocalContact = false;
                TArray<FLightShadowData, MAX_SHADOWS> Shadows = {};
                TArray<TVector<FLightShadow>, (uint32)ELightType::Num> PackedShadows = {};
                TAtomic<uint32>                  ShadowDataCount = 0;
                // Camera, captures and the baking probe's faces. Rebuilt each extract before the light tasks.
                TVector<FFrustum>                RelevanceFrusta;
                TVector<FShadowRequest>          ShadowRequests;

                struct FLightFunctionDraw
                {
                    FRenderMaterialShaders       Shaders;
                    FLightFunctionRequest        Request;
                    uint32                       MaterialIndex = 0;
                    uint32                       Slot = 0;
                };
                TVector<FLightFunctionRequest>   LightFunctionRequests;
                TVector<FLightFunctionDraw>      LightFunctionDraws;
                TArray<FLightFunction, MAX_LIGHT_FUNCTIONS> LightFunctions = {};
                TVector<FShadowTile>             AtlasTiles;

                // What the sun's screen-space far shadow pass traces this frame.
                struct FSunFarShadow
                {
                    bool                         bTerrain = false;
                    FVector3                     ToSun = FVector3(0.0f, 1.0f, 0.0f);
                    float                        TanHalfAngle = 0.0f;
                    float                        TerrainDistance = 0.0f;

                    bool                         bDistanceField = false;
                    float                        DFNear = 0.0f;
                    float                        DFFar = 0.0f;

                    // Zero steps leaves the contact march off.
                    uint32                       ContactSteps = 0u;
                    float                        ContactLength = 0.0f;
                } SunFarShadow;

                // The light on the clouds, which stand kilometers up and so keep the sun for a while after it sets on the ground.
                FVector3                         CloudLightDirection = FVector3(0.0f, 1.0f, 0.0f);
                // Untinted, since each cloud sample takes the air between it and the light from the transmittance LUT.
                FVector3                         CloudLightColor = FVector3(0.0f);
                // Where the sky draws the moon, whose half of the sky view LUT is laid out around it.
                FVector3                         SkyMoonDirection = FVector3(0.0f, -1.0f, 0.0f);

                // The sun's shadow cache as this frame sees it, empty bits while it is off.
                struct FShadowCache
                {
                    TVector<uint32>              SlotBits;
                } ShadowCache;

                // The sun's virtual shadow as this frame sees it, inactive while the sun casts no shadow.
                struct FVirtualShadow
                {
                    bool                         bActive = false;
                    uint32                       FirstLevel = 0u;
                    uint32                       LastLevel = 0u;
                    uint32                       PoolPages = 0u;
                    uint32                       Frame = 0u;
                    int32                        ShadowDataBase = Constants::kIndexNone;
                    // The static view of every active level, then their dynamic views, from ViewBase on.
                    uint32                       ViewBase = Constants::kIndexNoneU32;
                    uint32                       NumLevelViews = 0u;
                    float                        LODTexels = 1.0f;
                    FVirtualShadowLevelGPU       Levels[VSM_MAX_LEVELS];
                    // Where still casters changed, so the pages under them draw again.
                    TVector<FVirtualShadowTouch> Touches;
                } VirtualShadow;
            } Lighting;

            struct FPrimitives
            {
                TArray<FDebugDrawRenderer::FFrame, kNumSceneOverlays> DebugDraw;
                TVector<FBillboardInstance>      BillboardInstances;
                float                            DecalWorldTime = 0.0f;
                TVector<FDecalBatch>             DecalBatches;
                TVector<FWidgetInstance>         WidgetInstances;
                TVector<FTextBatch>              TextBatches;

                TVector<FSpriteBatch>            SpriteBatches;

                // Every view's debug text, each drawing the run its FSceneView::DebugText names.
                TVector<FGPUGlyph>               DebugTextGlyphs;
            } Primitives;

            struct FVolumetrics
            {
                FEnvironmentParams               EnvironmentParams = {};
                // HDRI env map (heap ResourceID + width for the equirect LOD); -1 = none.
                int32                            EnvironmentMapID    = -1;
                uint32                           EnvironmentMapWidth = 0;
                FExponentialHeightFogParams      FogParams           = {};
                bool                             bHasFog             = false;
                bool                             bVolumetricFog      = false;
                bool                             bIBLDirty            = false;
                bool                             bIBLConvolutionDirty = false;
                FIBLBakeResolution               IBLResolution        = {};
                bool                             bAerialPerspective   = false;
                float                            AerialRange          = 8000.0f;
                // The moonlight against the sun's, times the phase, which the moonlit sky matches so it agrees with the ground.
                float                            MoonlitSkyRatio      = 0.0f;
                float                            AerialIntensity      = 1.0f;

                bool                             bClouds              = false;
                SCloudComponent                  Clouds               = {};
                // Weather wind drift added on top of the cloud component's own.
                FVector2                         CloudWindOffset      = FVector2(0.0f);

                uint32                           FarShaftSteps        = 0;
                // How much of the scene light the fog scatters out comes back as a glow, and how far that glow spreads.
                float                            ScreenScatterIntensity = 0.0f;
                float                            ScreenScatterRadius    = 0.0f;
                // Any local light this frame scatters through fog, which is what the froxel inject walks cluster lists for.
                bool                             bLocalVolumetricLights = false;
                float                            FarShaftDistance     = 4000.0f;
            } Volumetrics;

            // Inactive unless a weather component is playing, which leaves every weather pass and allocation idle.
            struct FWeather
            {
                bool                             bActive                  = false;
                bool                             bDrops                   = false;
                SWeatherState                    State                    = {};
                int32                            OcclusionShadowDataIndex = Constants::kIndexNone;
                uint32                           OcclusionCullView        = Constants::kIndexNoneU32;
                uint32                           OcclusionResolution      = 0;
                FMatrix4                         OcclusionViewProjection  = FMatrix4(1.0f);
                float                            OcclusionDepthRange      = 1.0f;
                float                            OcclusionTexelWorld      = 0.1f;
                FVector3                         FallDirection            = FVector3(0.0f, -1.0f, 0.0f);
                uint32                           NumDrops                 = 0;
                uint32                           NumSplashes              = 0;
                uint32                           NumFlakes                = 0;
                // Roof edges looked for this frame, which keep dripping while the rain falls or surfaces stay wet.
                uint32                           NumDripSpawns            = 0;
            } Weather;

            // Wind blocker boxes nearest the camera, cleared rather than reassigned so the array keeps its capacity.
            TVector<FWindBlockerGPU> WindBlockers;

            // What Weather Interactors did to the world, cleared rather than reassigned so its arrays keep their capacity.
            struct FWeatherInteraction
            {
                // The field simulates while contacts disturb it and for a while after, so ripples settle rather than freeze.
                bool                             bField                   = false;
                // The field was idle, so its images hold stale ripples and are cleared before this frame's step.
                bool                             bReset                   = false;
                // The first of this frame's passes also advances the waves, rather than only taking this frame's contacts.
                bool                             bFirstPassSteps          = false;
                // Snow lies on the ground, so prints fade over minutes rather than seconds.
                bool                             bSnow                    = false;
                uint32                           Passes                   = 0;
                // Images the first pass reads and the last one writes.
                uint32                           InputImage               = 0;
                uint32                           OutputImage              = 0;
                uint32                           Resolution               = 0;
                float                            TexelWorld               = 0.0f;
                // The window's corner in render space, in meters.
                FVector2                         Origin                   = FVector2(0.0f);
                // Texels the window moved since the last frame, which the first pass reads its input through.
                FIntVector2                      Shift                    = FIntVector2(0);
                uint32                           Serial                   = 0;
                TVector<FWeatherContactGPU>      Contacts;
                TVector<FWeatherImpactGPU>       Impacts;
                TVector<FUIntVector2>            InteractorTable;
                TVector<FVector4>                InteractorRecords;
                TVector<FWeatherWaterBodyGPU>    WaterBodies;
            } WeatherInteraction;

            // Ground fog layers the camera can see, and what this frame does to the flow parting them.
            struct FGroundFog
            {
                TVector<FGPUGroundFogLayer>      Layers;
                // An interactive layer overlaps the window around the camera, so the flow runs.
                bool                             bSimulate                = false;
                // The flow was idle or its window changed shape, so its images are cleared before this frame's steps.
                bool                             bReset                   = false;
                uint32                           Steps                    = 0;
                TVector<FGPUGroundFogForce>      Forces;
                // State images the first step reads and the last step writes.
                uint32                           InputParity              = 0;
                uint32                           OutputParity             = 0;
                FGPUGroundFogSim                 Sim                      = {};
                int32                            ObstacleShadowDataIndex  = Constants::kIndexNone;
                uint32                           ObstacleCullView         = Constants::kIndexNoneU32;
                FMatrix4                         ObstacleViewProjection   = FMatrix4(1.0f);
            } GroundFog;

            // The bricks of the world distance field this frame writes, while DF AO or far sun shadows read it.
            struct FWorldDF
            {
                bool                             bActive  = false;
                // Idle long enough that its textures go back to the pool.
                bool                             bRelease = false;
                FWorldDistanceField::FFrame      Update;
            } WorldDF;

            // World space throughout: SSplineComponent authors in entity-local space and the extract bakes the transform in.
            struct FSplines
            {
                TVector<FGPUSpline>              Splines;
                TVector<FGPUSplinePoint>         Points;
                TVector<FGPUSplineSample>        Samples;
            } Splines;

            struct FReflectionProbes
            {
                TVector<FGPUReflectionProbe>     Probes;
                // Per-probe capture parameters, parallel to Probes. Only the bake reads these.
                TVector<FReflectionProbeCapture> Captures;
                bool                             bNeedsRebake = false;
                bool                             bLayoutChanged = false;
                // What the shared prefiltered array must hold this frame, its face size and how many probes it has slices for.
                uint32                           ArrayFaceSize  = 0;
                uint32                           ArrayProbes    = 0;

                int32                            BakingProbe    = -1;
                int32                            BakeViewIndex  = -1;      // FSceneView the faces render through
                uint32                           BakeFaceSize   = 0;
                TArray<uint32, 6>                FaceCullViews  = {};      // per-face cull-view index
                TArray<FViewVolume, 6>           FaceVolumes    = {};
                TArray<FSceneGlobalData, 6>      FaceGlobals    = {};
            } ReflectionProbes;

            struct FPostProcessMaterial
            {
                FRenderMaterialShaders Shaders;
                uint32                 MaterialIndex = 0;
            };

            struct FPostProcess
            {
                SPostProcessSettings             ActivePostProcessStorage = {};
                bool                             bHasActivePostProcess = false;
                // The capture being rendered grades with its own settings, null for every other view.
                const SPostProcessSettings*      ViewOverride = nullptr;
                TVector<FPostProcessMaterial>    ActivePostProcessMaterials;
                float                            DisplayHeadroomStops = 0.0f;
            } PostProcess;

            // One runtime virtual texture's writes this frame, all in world texels.
            struct FVirtualTextureExtract
            {
                struct FCapture
                {
                    int32 TerrainExtract = -1;
                    uint32 Layout        = 0;
                };

                RHI::FTextureH  Texture;
                uint32          UAV        = RHI::kInvalidHeapSlot;
                uint32          SRV        = Constants::kIndexNoneU32;
                uint32          Resolution = 0;
                float           TexelSize  = 1.0f;
                FIntVector2     Origin     = FIntVector2(0);
                FVector4        Clear      = FVector4(0.0f);
                // The share of the way back to Clear this frame, zero for none.
                float           DecayAmount = 0.0f;

                // Newly uncovered texels, which clear and then take any capture.
                TVector<FIntVector4> ClearRects;
                TVector<FIntVector4> CaptureRects;
                TVector<FCapture>    Captures;
                TVector<FVirtualTextureStampGPU> Stamps;
                uint32          StampTiles = 0;
            };

            struct FExtracts
            {
                TVector<FTerrainExtract>         TerrainExtracts;
                TVector<ECS::FEntity>            LiveTerrainEntities;
                TVector<FParticleExtract>        ParticleExtracts;
                TVector<ECS::FEntity>            LiveParticleEntities;
                TVector<FTexturePaintOp>         PaintOps;
                TVector<FVirtualTextureExtract>  VirtualTextures;

                #if USING(WITH_EDITOR)
                TVector<uint32>                  SelectionBits;
                FEditorGridRequest               Grid;
                #endif
            } Extracts;

            struct FWater
            {
                // One per retained water body, in table order.
                TVector<uint32>                  GridResolutions;
                bool                             bUnderwaterActive = false;
                FWaterUnderwaterParams           Underwater = {};
            } Water;
        };

        enum class ENamedImage : uint8
        {
            HDR,
            LDR,
            PostProcessScratch,
            SMAAEdges,
            SMAABlend,
            SMAAEdgeMask,
            SMAAArea,
            SMAASearch,
            GTAOWorkingDepth,
            GTAOEdges,
            GTAO,
            GTAODenoise,
            GTAOBlur,
            ScreenSpaceGITrace,
            ScreenSpaceGIBlur,
            ScreenSpaceGI,
            ScreenSpaceGIHistory,
            // The trace accumulated over frames and the depth and frame count it was taken at, ping-ponged by ScreenSpaceGIFrameIndex.
            ScreenSpaceGIAccumA,
            ScreenSpaceGIAccumB,
            ScreenSpaceGIDepthA,
            ScreenSpaceGIDepthB,
            SunFarShadowMask,
            DistanceFieldAOTrace,
            DistanceFieldAO,
            SSRTrace,
            SSRPyramid,
            SSRSurface,
            SSRMipLevel,
            FogShaft,
            FogShaftDepth,
            GroundFog,
            GroundFogDepth,
            GroundFogRaw,
            DepthAttachment,
            DepthPyramid,
            Picker,
            PickerFoliage,
            VisBuffer,
            GBufferA,
            GBufferB,
            GBufferC,
            GBufferD,
            // Extended lobes, written and read only where GBufferC's extended flag is set.
            GBufferE,
            GBufferF,
            MaterialSlot,
            Accum,
            Revealage,
            WaterRefraction,
            SceneDepthCopy,
            DBufferA,
            DBufferB,
            DBufferC,
            DBufferD,
            AdaptedLuminance,
            BloomChain,
            FroxelScatter,
            // Last frame's scatter volume, swapped with FroxelScatter each frame the fog accumulates.
            FroxelScatterHistory,
            FroxelIntegrated,
            AerialInScatter,
            AerialTransmittance,
            AtmosphereTransmittance,
            AtmosphereMultiScatter,
            SkyView,
            CloudNoise,
            CloudWeather,
            CloudScatter,
            CloudDepth,
            CloudScatterHistory,
            CloudDepthHistory,
            CloudMarch,
            CloudShadow,
            BRDFLut,
            SkyCube,
            SkyIrradiance,
            SkyPrefilter,
            ProbeCaptureCube,
            ProbePrefiltered,
            Velocity,
            TemporalHistoryA,
            TemporalHistoryB,
            TemporalAAHistoryA,
            TemporalAAHistoryB,
            UpscaledHDR,
            CustomDepth,
            CustomDepthVis,
            CustomStencil,

            #if USING(WITH_EDITOR)
            PointLightIcon,
            DirectionalLightIcon,
            SkyLightIcon,
            SpotLightIcon,
            CameraIcon,
            CharacterIcon,
            ParticleSystemIcon,
            AudioSourceIcon,
            AudioListenerIcon,
            TerrainModifierIcon,
            #endif

            Num,
        };

        // Per-output-view rendering state.
        struct FSceneView
        {
            FSceneImage                                     Output;
            // The render resolution, which every scene pass and ScreenSize use.
            FUIntVector2                                    Size = FUIntVector2(0);
            // The most Size may be, which the shared memory of every render target is made for.
            FUIntVector2                                    MaxSize = FUIntVector2(0);
            // Size follows the GPU's load frame by frame, so the render targets keep an image per size.
            bool                                            bDynamicSize = false;
            // What Output and every pass after the upscale draw at.
            FUIntVector2                                    DisplaySize = FUIntVector2(0);
            // Resolved each extract, since a plugin can register or drop one between frames.
            IUpscaler*                                      Upscaler = nullptr;
            bool                                            bIsPrimary = false;
            // Shared by every view capture of its size, which render one after another and resolve before the next starts.
            bool                                            bCapturePool = false;
            bool                                            bReleasePending = false;
            // Resolves and reads back its own picker.
            bool                                            bInteractive = false;
            // What the frame being drawn shows, refreshed each extract and plain for a view nobody gave settings.
            SSceneViewSettings                              Settings = SSceneViewSettings::Plain();
            TOptional<SSceneViewSettings>                   PendingSettings;
            float                                           DebugTextTopInset = 0.0f;
            FFrameData::FTextBatch                          DebugText;
            uint64                                          CapturePoolLastUsed = 0;
            FViewVolume                                     PendingViewVolume;
            bool                                            bEnabled = false;
            bool                                            bReservedForProbeBake = false;
            TArray<FSceneImage, (int)ENamedImage::Num>      Images = {};
            // Owns the images whose size follows the view, which Images then borrows at the size in use.
            TArray<FSceneImageSizes, (int)ENamedImage::Num> SizedImages = {};
            // Shares memory another size has written since, so the next frame opens it with a discard.
            TArray<bool, (int)ENamedImage::Num>             bImageStale = {};
            // What the last frame left behind, stretched to the new size before the next one reads it.
            struct FHistoryCarry
            {
                RHI::FTextureH From;
                RHI::FTextureH To;
                RHI::EFilter   Filter;
            };
            TVector<FHistoryCarry>                          HistoryCarries;
            /// Tick each on-demand image was last needed; only the optional entries are read (see EnsureOptionalViewImages).
            TArray<uint64, (int)ENamedImage::Num>           ImageLastUsedTick = {};
            // CloudNoise is per-view, so a renderer-wide flag leaves view two sampling an unbaked volume.
            bool                                            bCloudNoiseBaked = false;
            // The aerosol the transmittance and multiple scattering LUTs were built for, negative while unbuilt.
            float                                           AtmosphereLUTAerosol = -1.0f;
            // What the sky view LUT was last built from, zero while unbuilt.
            uint64                                          SkyViewLUTKey = 0;
            // Picks which texel of each 2x2 block the clouds march this frame, the rest keeping their last march.
            uint32                                          CloudFrame = 0;
            bool                                            bCloudHistoryValid = false;
            // False while the adapted luminance holds whatever its memory last did.
            bool                                            bAdaptedLuminanceValid = false;
            FVector2                                        CloudHistoryWindOffset = FVector2(0.0f);
            // Steps the froxel fog's sample jitter, and whether last frame's scatter volume is worth reprojecting.
            uint32                                          FroxelFrame = 0;
            bool                                            bFroxelHistoryValid = false;
            RHI::EQueueType                                 CloudNoiseQueue  = RHI::EQueueType::Graphics;
            // This view's depth-sorted visible lights, their tile masks and the grid the light cull writes.
            FSceneBuffer                                    ViewLightBuffer     = FSceneBuffer("View.Lights", kSceneBufferGrowth);
            FSceneBuffer                                    LightTileMaskBuffer = FSceneBuffer("View.LightTileMasks", kSceneBufferGrowth);
            FSceneBuffer                                    LightGridBuffer     = FSceneBuffer("View.LightGrid", kSceneBufferGrowth);
            // A new grid buffer holds garbage counters, so it is zeroed before its first cull.
            bool                                            bLightGridFresh     = true;
            // Set once a full cull has left the grid empty of local lights, which holds until one appears.
            bool                                            bLightGridSunOnly   = false;
            // Drives both the jitter parity and the history ping-pong, so the two cannot disagree.
            uint32                                          TemporalFrameIndex       = 0;
            uint32                                          PendingTemporalFrameIndex = 0;
            bool                                            bTemporalHistoryValid    = false;
            FMatrix4                                        PrevViewProjection       = FMatrix4(1.0f);
            bool                                            bPrevViewProjectionValid = false;
            // Committed with the frame index, so a bailed extract cannot leave the two describing different frames.
            FMatrix4                                        PendingViewProjection    = FMatrix4(1.0f);
            // How the primary view drew its Foreground layer last frame, in this frame's render space.
            FForegroundLens                                 PrevForeground;
            // A debug view skips the capture, so the history reprojects through the camera it was taken with.
            bool                                            bScreenSpaceGIHistoryValid = false;
            FMatrix4                                        ScreenSpaceGIHistoryViewProjection = FMatrix4(1.0f);
            // Counts traced frames, which both picks the accumulation pair and steps the trace noise even without a temporal upscaler.
            uint32                                          ScreenSpaceGIFrameIndex = 0;
            bool                                            bScreenSpaceGIAccumValid = false;

            void SwapImages(ENamedImage A, ENamedImage B)
            {
                Memory::Swap(Images[(int)A], Images[(int)B]);
                Memory::Swap(SizedImages[(int)A], SizedImages[(int)B]);
                Memory::Swap(bImageStale[(int)A], bImageStale[(int)B]);
            }
        };

        void Init() override;

        void Extract(const FViewVolume& ViewVolume, const SPostProcessSettings* PostProcess, const FViewLayerSettings& Layers) override;
        void PrepareRender(uint8 FrameIndex) override;
        void RenderView(uint8 FrameIndex) override;
        void SetActivePostProcessMaterials(const TVector<CMaterialInterface*>& Materials) override { PendingPostProcessMaterials = Materials; }
        void SwapchainResized(FVector2 NewSize);
        void Resize(const FUIntVector2& NewSize) override { ResizePrimaryView(NewSize); }
        void SetPrimaryViewSize(const FUIntVector2& SizePixels) override;

        int32 RegisterCaptureView(const FUIntVector2& Size) override;
        bool  SetCaptureView(int32 Handle, const FViewVolume& View, bool bEnabled, const SSceneViewSettings* Settings, bool bInteractive) override;
        int32 GetCaptureDisplayResourceID(int32 Handle) const override;
        void  ReleaseCaptureView(int32 Handle) override;

        void DrawBillboard(int32 ResourceID, const FVector3& Location, float Scale) override;

        FDebugDrawRenderer* GetDebugDraw(ESceneOverlay Overlay) override;
        void BeginDebugDraw() override;
        void CloseDebugDraw() override;
        void ForEachExtraView(TFunctionRef<void(const FViewVolume&, const SSceneViewSettings&)> Visit) const override;
        void SetDebugTextTopInset(float Pixels, int32 ViewHandle) override;

        RHI::FGPUAllocation GetPreSkinnedVerticesBuffer() const { return PreSkinnedVerticesBuffer; }
        const FSceneImage& GetNamedImage(ENamedImage Image) const { return CurrentView ? CurrentView->Images[(int)Image] : NamedImages[(int)Image]; }

        RHI::FGPUAllocation GetRenderBuckets()    const { return RenderBucketRing[CurrentFrameSlot]; }
        RHI::FGPUAllocation GetViewDrawBases()    const { return ViewDrawBaseRing[CurrentFrameSlot]; }
        RHI::FGPUAllocation GetMeshletDrawList()  const { return MeshletDrawListRing[CurrentFrameSlot]; }
        RHI::FGPUAllocation GetMeshDrawArgs()     const { return MeshDrawArgsRing[CurrentFrameSlot]; }
        RHI::FGPUAllocation GetMeshletBlocks()    const { return MeshletBlockRing[CurrentFrameSlot]; }
        // Read by both meshlet-cull dispatches and written by neither: that is what makes them partition.
        RHI::FGPUAllocation GetInstanceVisibilityPrev()  const { return InstanceVisibilityBuffers[InstanceVisibilityWriteIndex ^ 1u]; }
        RHI::FGPUAllocation GetInstanceVisibilityWrite() const { return InstanceVisibilityBuffers[InstanceVisibilityWriteIndex]; }
        RHI::FGPUAllocation GetMeshletVisibility() const       { return MeshletVisibilityBuffer; }
        RHI::FGPUAllocation GetBlockDispatchArgs() const { return BlockDispatchArgsRing[CurrentFrameSlot]; }
        RHI::FGPUAllocation GetSkinDispatchArgs()  const { return SkinDispatchArgsRing[CurrentFrameSlot]; }
        RHI::FGPUAllocation GetMeshletCullDispatchArgs() const { return MeshletCullDispatchArgsRing[CurrentFrameSlot]; }
        // (base, count) per (visible instance, view); CullInstances writes it on reserve, BuildMeshletBlocks reads it to append.
        RHI::FGPUAllocation GetInstanceViewRanges() const { return InstanceViewRangeRing[CurrentFrameSlot]; }
        // Every counter a pass accumulates into this frame lives in one scratch block, zeroed once in RenderView.
        RHI::FGPURange GetCullCounters()      const { return FrameScratchRange(kScratchCullCountersOffset, sizeof(uint32) * 4); }
        RHI::FGPURange GetSpdCounter(uint32 Index) const { return FrameScratchRange(kScratchSpdCountersOffset + Index * sizeof(uint32), sizeof(uint32)); }
        RHI::FGPURange GetLuminanceHistogram() const { return FrameScratchRange(kScratchHistogramOffset, sizeof(uint32) * kLuminanceHistogramBins); }
        RHI::FGPURange GetGrassCursor(uint32 Index) const { return FrameScratchRange(kScratchGrassCursorsOffset + Index * sizeof(uint32), sizeof(uint32)); }

        RHI::FGPUAllocation GetMaterialClassify()  const { return MaterialClassifyRing[CurrentFrameSlot]; }
        RHI::FGPUAllocation GetMaterialPairList() const { return MaterialPairList; }

        uint32 GetDisplayResourceID() const override;
        bool HasCompositedFrame() const override { return FramesComposited > 0; }
        void SetDisplayHeadroom(float Stops) override { DisplayHeadroomStops = Stops; }

        RUNTIME_API void SettleResolveWork(int32 MaxIterations = 8);

        // Editor-only tripwire: warns about, and queues, any mesh component a resolve pass left stale.
        void ValidateNoStaleResolves(ECS::FRegistry& Registry);
        RHI::FTextureH GetDisplayTexture() const override { return SceneViews[0].Output.Texture; }
        const FSceneImage& GetDisplayImage() const { return SceneViews[0].Output; }
        const FSceneImage& GetPrimaryNamedImage(ENamedImage Image) const { return SceneViews[0].Images[(int)Image]; }
        FUIntVector2 GetRenderExtent() const override;
        ECS::FEntity GetEntityAtPixel(uint32 X, uint32 Y, int32 ViewHandle) const override;
        bool GetSurfaceAtPixel(uint32 X, uint32 Y, TSpan<const ECS::FEntity> Ignored, FVector3& OutPosition, FVector3& OutNormal) const override;
        #if USING(WITH_EDITOR)
        void RequestSurfaceSnapshot() override;
        void ReleaseSurfaceSnapshot() override;
        bool IsSurfaceSnapshotReady() const override;
        void SetPickerCursor(uint32 X, uint32 Y, bool bOverViewport, int32 ViewHandle) override;
        #endif
        const FShadowAtlas* GetShadowAtlas() const override { return &ShadowAtlas; }

        RHI::FPipelineH GetCallbackPipeline(const FRenderPipelineDesc& Desc, TSpan<const RHI::FColorTarget> ColorTargets, EFormat DepthFormat) override;
        RHI::FPipelineH GetCallbackComputePipeline(FShaderH ComputeShader) override;

    private:
        
        void InitBuffers();
        void InitViewImages(FSceneView& View);

        void NameOwnedImages(TArray<FSceneImage, (int)ENamedImage::Num>& Images);
        void ReleaseViewImages(FSceneView& View);
        void InitFrameResources();

        // Unconditional: callers decide whether the new size is worth the WaitDeviceIdle this costs.
        RUNTIME_API void ResizePrimaryView(const FUIntVector2& NewSize);

        // Applies a deferred SetPrimaryViewSize. Called from Extract, which only runs for a ticking world.
        void ApplyPendingPrimarySize();

        // The primary view's render size for its display size, from the screen percentage and the upscaler.
        static Upscaling::FUpscaleRequest GetPrimaryRequest(const FUIntVector2& DisplaySize);
        FRenderScaleRange ComputeRenderScales(const FUIntVector2& DisplaySize, const IUpscaler* Upscaler) const;
        bool WantsDynamicSize() const;
        // The registered upscaler the settings name, else this renderer's own TAA when they name that.
        IUpscaler* SelectUpscaler();
        FBuiltInTemporalAA BuiltInTemporalAA{ *this };

        // Resolves the primary view's upscaler and reallocates when the screen percentage or upscaler changed it.
        void RefreshPrimaryRenderSize();

        // Editor clicks arrive in display pixels and the picker is drawn at render resolution.
        FUIntVector2 DisplayToPickerTexel(uint32 X, uint32 Y, int32 ViewHandle = 0) const;
        // The view the cursor was latched for this frame, which alone resolves hovers and copies a pick window.
        bool IsPickerTargetView() const;

        // Cleared the first time something sizes the primary view explicitly (an editor tool panel).
        bool bPrimaryTracksSwapchain = true;

        FSceneView& AddSceneView(const FUIntVector2& Size, bool bPrimary);
        
        void RenderCaptureView(RHI::FCmdListH CL);

        //~ The primary view's frame, recorded segment by segment so the queue plumbing stays out of the pass lists.

        // What RenderView threads from one segment to the next, rebuilt every frame.
        struct FFrameSegments
        {
            RHI::FCmdListH      CL;
            RHI::FCmdListH      CullCL;
            RHI::FCmdListH      ComputeCL;
            // Held until the overlap has recorded, so the staging fills run under the whole recording rather than its head.
            RHI::FCmdListH      GeometryCL;
            RHI::FSemaphoreInfo AsyncComputeWait = {};
            // Released by graphics before the compute segment, then by compute back to graphics before shading.
            TInlineVector<RHI::FTextureH, 4> ToCompute;
            TInlineVector<RHI::FTextureH, 4> ToGraphics;
            bool bAsyncCompute         = false;
            bool bCullOnCompute        = false;
            // Captures and probe bakes draw the scene again past the upscale, and a callback there may read anything.
            bool bLateSceneReaders     = false;
            bool bShadingWaitSubmitted = false;
            bool bGTAOPrefiltered      = false;
        };

        FFrameSegments BeginFrameSegments(const FFrameData& Frame);
        void RenderGeometrySegment(FFrameSegments& Segments);
        void BeginComputeSegment(FFrameSegments& Segments);
        void RenderComputeSegment(FFrameSegments& Segments);
        void BeginOverlapSegment(FFrameSegments& Segments);
        void RenderOverlapSegment(FFrameSegments& Segments);
        void BeginShadingSegment(FFrameSegments& Segments);
        void RenderShadingSegment(FFrameSegments& Segments);
        void BeginPostSegment(FFrameSegments& Segments);
        void RenderPostSegment(FFrameSegments& Segments);
        void SubmitFrameSegments(FFrameSegments& Segments);

        //~ Render callbacks, which run on the primary view only.

        FRenderContext MakeRenderContext(RHI::FCmdListH CL, ERenderStage Stage);
        void RunRenderCallbacks(RHI::FCmdListH CL, ERenderStage Stage);
        void CallbackDepthPass(RHI::FCmdListH CL);
        void RunShadowRenderCallbacks(RHI::FCmdListH CL, EShadowViewType Type, uint32 Index, const FMatrix4& ViewProjection,
                                      const RHI::FRect& Tile, EFormat DepthFormat);
        bool HasRenderCallbacks(ERenderStage Stage) const;
        void PrepareSceneColorForCallbacks(RHI::FCmdListH CL);

        // Set when a scene with nothing else writing HDR had it cleared for callbacks, so later passes load it.
        bool bSceneColorClearedForCallbacks = false;
        void RestoreAfterRenderCallbacks(RHI::FCmdListH CL);

        FSceneGlobalData MakeSecondaryViewGlobals(const FSceneGlobalData& ViewGlobals);

        // Every rendered view passes through here, so no pass can see a view with a missing optional target.
        void PointAtView(FSceneView& View);

        // On-demand (~230 MB/view at 1080p); an absent FSceneImage reports id -1, which shaders already test for as 0xFFFFFFFF.
        static bool IsOptionalNamedImage(ENamedImage Image);
        // For every image whose size follows the view's.
        static bool MakeViewImageDesc(ENamedImage Image, const FUIntVector2& Extent, RHI::FTextureDesc& OutDesc);
        // Points the slot at the image for the view's render size.
        static void SelectViewImage(FSceneView& View, ENamedImage Image);
        static void CarryHistory(FSceneView& View, ENamedImage Written, ENamedImage Spare, RHI::EFilter Filter);
        // Moves the view to another size within MaxSize, which allocates nothing and keeps every history.
        void ChangeRenderSize(FSceneView& View, const FUIntVector2& Size);
        // Recorded before anything else touches the view's images.
        static void OpenResizedImages(RHI::FCmdListH CL, FSceneView& View);
        void        EnsureOptionalViewImages(FSceneView& View);
        void        ReleaseIdleOptionalImages(FSceneView& View);

        /// Advances once per RenderView; the clock ImageLastUsedTick is stamped against.
        uint64      OptionalImageTick = 0;

        void InitSharedResources();

        void BakeBRDFLUT();

        void InitSkyCube(uint32 FaceSize);
        // Set once the sky targets hold the no-environment black, so later frames without one skip the clears.
        bool bSkyTargetsBlack = false;

        void InitIBLConvolutionTargets(const FIBLBakeResolution& Resolution);
        
        void SyncIBLResolution(const FIBLBakeResolution& Resolution);

        //~ Begin Render Passes
        void ResetPass_Extract();

        void ResetGeometry_Extract();

        void ResetPass_Render(RHI::FCmdListH CL);
        void SkinningPass(RHI::FCmdListH CL);
        void TexturePaintPass(RHI::FCmdListH CL);
        void DepthPyramidPass(RHI::FCmdListH CL);
        bool BuildDepthPyramid(RHI::FCmdListH CL, const FSceneImage& Source, const FSceneImage& Pyramid, bool bReduceMax,
                               uint32 SpdCounterIndex, uint32 SourceScale = 2);

        // Sizes and zeroes this frame's scratch counters, the one fill and barrier the counters share.
        void BeginFrameScratch(RHI::FCmdListH CL, const FFrameData& Frame);
        RHI::FGPURange FrameScratchRange(uint64 Offset, uint64 Size) const
        {
            return { FrameScratchRing[CurrentFrameSlot].Gpu + Offset, Size };
        }
        void LightCullPass(RHI::FCmdListH CL);
        // Once a frame, ahead of the first view's cull, which every view then reads.
        void UploadRetainedLights(RHI::FCmdListH CL);
        void PointShadowPass(RHI::FCmdListH CL);
        void SpotShadowPass(RHI::FCmdListH CL);
        // Requests, allocates and invalidates the sun's virtual pages from the finished depth, then builds the masks the deferred shadow cull reads.
        void VirtualShadowPagePass(RHI::FCmdListH CL);
        // Draws the still casters into fresh static pages and the movers over a copy of them in every requested page.
        void VirtualShadowRasterPass(RHI::FCmdListH CL);
        void DecalPass(RHI::FCmdListH CL);
        void VisBufferPass(RHI::FCmdListH CL, uint32 ViewIndex, bool bClear,
                           ECullPhase::Type Phase = ECullPhase::Early);

        // Custom depth instances drawn again from the camera with nothing occluding them, then their stencil values resolved.
        void CustomDepthStencilPass(RHI::FCmdListH CL);
        void DrawVisBufferBatches(RHI::FCmdListH CL, uint32 ViewIndex, EMeshletSlice Slice, const FUIntVector2& Extent, EFormat VisFormat);
        static bool IsTwoPhaseView(const FFrameData& Frame, uint32 ViewIndex);
        bool HasFarProxies() const;
        // Early sizes the dispatch from the listed proxies; Late compacts the ones its pyramid leaves visible into the second half of the list and draw args.
        void OcclusionCullFarProxies(RHI::FCmdListH CL, ECullPhase::Type Phase);
        // Splats the far proxies the cull listed this frame into the open VisBuffer pass, once per frame after the meshlets.
        void DrawFarProxies(RHI::FCmdListH CL, const FUIntVector2& Extent, EFormat VisFormat, bool bOcclusionCulled);
        static FShaderH GetVisBufferPixelShader();
        const char* FindMissingMeshletDrawBuffer() const;
        void VisBufferClassifyPass(RHI::FCmdListH CL);
        void MaterialGBufferPass(RHI::FCmdListH CL);
        void DeferredLightingPass(RHI::FCmdListH CL);
        void LightFunctionPass(RHI::FCmdListH CL);
        #if USING(WITH_EDITOR)
        void PickerResolvePass(RHI::FCmdListH CL);
        void EditorGridPass(RHI::FCmdListH CL);
        void SelectionOutlinePass(RHI::FCmdListH CL);
        FSceneBuffer SelectionTileStampBuffer { "Editor.SelectionOutlineTiles", 1.5f, EBufferInit::Zeroed };
        FSceneBuffer SelectionTileListBuffer { "Editor.SelectionOutlineTileList", 1.5f };
        FSceneBuffer SelectionOutlineDrawArgsBuffer { "Editor.SelectionOutlineDrawArgs", 1.0f, EBufferInit::Zeroed };
        uint32       SelectionTileStamp = 0;
        #endif
        #if !defined(LE_SHIPPING)
        void SceneDebugViewPass(RHI::FCmdListH CL);
        #endif
        // Meshes or terrain wrote the VisBuffer this frame, so classify, deferred shading and picking have pixels to read.
        bool HasVisBufferGeometry() const
        {
            return !RenderFrame->Geometry.DrawCommands.IsEmpty() || !RenderFrame->Extracts.TerrainExtracts.IsEmpty();
        }

        // Sets bOutStandIn when the batch casts the default material's shadow because its own pipeline is still compiling.
        bool BindShadowBatchPipeline(RHI::FCmdListH CL, const FMeshDrawCommand& Batch,
                                    FShaderH PixelShader, bool* bOutStandIn = nullptr, EFormat DepthFormat = EFormat::D32,
                                    bool bBothFaces = false);

        void DrawShadowBatch(RHI::FCmdListH CL, const FMeshDrawCommand& Batch, bool bUseMesh,
                             uint32 CullViewIndex, int32 ShadowDataIndex, int32 ShadowViewIndex,
                             const FUIntVector2& ViewportExtent);

        // The Vulkan minimum for maxViewports under multiViewport, and the size of the RHI's fixed viewport array.
        static constexpr uint32 kMaxShadowViewportsPerDraw = 16;

        struct FShadowViewRun
        {
            TVector<FShadowRasterViewGPU> Views;
            TVector<RHI::FRect>           Tiles;
            uint32                        FirstCullView = Constants::kIndexNoneU32;
            bool                          bContiguous   = true;

            void Add(uint32 CullView, int32 ShadowDataIndex, int32 ViewIndex, const RHI::FRect& Tile)
            {
                if (Views.IsEmpty())
                {
                    FirstCullView = CullView;
                }
                bContiguous = bContiguous && CullView == FirstCullView + (uint32)Views.Num();
                Views.Add({ ShadowDataIndex, ViewIndex, { (float)(Tile.MaxX - Tile.MinX), (float)(Tile.MaxY - Tile.MinY) } });
                Tiles.Add(Tile);
            }

            void Reset()
            {
                Views.Reset();
                Tiles.Reset();
                FirstCullView = Constants::kIndexNoneU32;
                bContiguous   = true;
            }
        };
        FShadowViewRun ShadowViewRunScratch;

        // One indirect draw per batch for each group of up to 16 views, or false when the run cannot be drawn that way.
        bool DrawShadowViewsTogether(RHI::FCmdListH CL, const FShadowViewRun& Run, FShaderH PixelShader, EFormat DepthFormat = EFormat::D32);
        

        void ApplyCullFreeze(FFrameData& Frame);
        void DrawFrozenCullFrustum(const FFrameData& Frame);
        void DropStaleFrozenOcclusion(FFrameData& Frame) const;

        void BillboardPass(RHI::FCmdListH CL);
        void WidgetPass(RHI::FCmdListH CL);
        void SpritePass(RHI::FCmdListH CL);
        void TextPass(RHI::FCmdListH CL);
        void DebugTextPass(RHI::FCmdListH CL);
        void WidgetPickerPass(RHI::FCmdListH CL);
        const FSceneImage& GetWidgetDepth(RHI::FCmdListH CL, const FUIntVector2& Extent);
        FSceneImage WidgetDepth;

        // Clear for the first overlay pass to write this view's HDR and Load after; bAfterParticles counts particles as a writer.
        RHI::ELoadOp TakeHDRLoadOp(bool bAfterParticles);
        uint64 HDRWrittenTick = 0;
        const FSceneView* HDRWrittenView = nullptr;
        void ParticleSimulatePass(RHI::FCmdListH CL);
        void ParticleSortPass(RHI::FCmdListH CL);
        void ParticleRenderPass(RHI::FCmdListH CL);
        void ParticleShadowCasters(RHI::FCmdListH CL, int32 SunShadowDataIndex, uint32 FirstLevel, uint32 LastLevel);

        // Exact-size free lists, so effects that come and go reuse their buffers instead of reallocating.
        RHI::FUniqueGPUAllocation AcquireParticleBuffer(uint64 Size, const char* DebugName);
        void ReleaseParticleBuffer(RHI::FUniqueGPUAllocation& Allocation, uint64 Size);
        void ReleaseParticleState(FParticleGPUState& State);
        bool EnsureParticleBuffers(RHI::FCmdListH CL, const FFrameData::FParticleExtract& Item, FParticleGPUState& State);
        bool IsParticleEmitterCulled(const FFrameData::FParticleExtract& Item, bool bForDraw) const;
        void SortParticlesGlobal(RHI::FCmdListH CL, FParticleGPUState& State, uint32 SortMode, uint32 VertsPerParticle);
        void TerrainUpdatePass(RHI::FCmdListH CL);
        void PruneTerrainStates();
        void TerrainCullPass(RHI::FCmdListH CL);

        // Every terrain pass asks the same question, so a terrain skipped by the cull is never drawn with last frame's count.
        bool IsTerrainInView(const FFrameData::FTerrainExtract& Terrain) const;

        void GrassScatterPass(RHI::FCmdListH CL);
        void RetireGrassBlades(RHI::FCmdListH CL, bool bSnapshotMotion);
        // Draws every terrain in view into the open VisBuffer pass, one indirect draw per terrain.
        void DrawTerrainVisBuffer(RHI::FCmdListH CL, EFormat VisFormat);
        // Fills the frame's terrain record table once the terrain buffers for this frame exist.
        void PublishTerrainRecords();
        // The host side of FSceneRoot::Terrains, allocated with the root and written once the terrain update has run.
        FTerrainRecord*                         TerrainRecords = nullptr;
        uint32                                  TerrainRecordCount = 0;
        // The prefilter reads scene depth into GTAO's own working depth, and the trace reads only that.
        enum class EGTAOStage : uint8 { Prefilter, Trace };
        bool GTAOPass(RHI::FCmdListH CL, EGTAOStage Stage);
        struct FGTAOParams
        {
            uint32 Width                    = 0;
            uint32 Height                   = 0;
            bool   bHalfTrace               = false;
            int32  DepthSlot                = -1;
            float  EffectRadius             = 0.0f;
            float  FalloffRange             = 0.615f;
            float  SampleDistributionPower  = 2.0f;
            float  ThinOccluderCompensation = 0.0f;
            float  FinalValuePower          = 2.2f;
            float  DepthMipSamplingOffset   = 3.3f;
            float  Intensity                = 1.0f;
            int32  QualityLevel             = 3;
            int32  DenoisePasses            = 1;
        };
        bool MakeGTAOParams(FGTAOParams& P) const;
        bool GTAOPrefilterDepth(RHI::FCmdListH CL, const FGTAOParams& P, FShaderH PrefilterCS);
        bool GTAOMain(RHI::FCmdListH CL, const FGTAOParams& P, FShaderH MainCS);
        bool GTAODenoise(RHI::FCmdListH CL, const FGTAOParams& P, FShaderH DenoiseCS);
        // Upsamples a half size Source into Output against HalfDepth, sized DepthScale times Source and linear unless bRawHalfDepth.
        bool BilateralUpsample(RHI::FCmdListH CL, FShaderH UpsampleCS, const FSceneImage& Source, const FSceneImage& Output,
            const FSceneImage& HalfDepth, uint32 DepthScale, bool bRawHalfDepth);
        // Marches GTAO's working depth, so it needs GTAO on, and only the primary view keeps the color history it gathers.
        bool WantsScreenSpaceGI(const FSceneView& View) const;
        bool IsScreenSpaceGITraced() const;
        void ScreenSpaceGIPass(RHI::FCmdListH CL);
        void CaptureScreenSpaceGIHistory(RHI::FCmdListH CL);
        // The mask exists for either writer, the far trace or the contact march.
        bool WantsSunFarShadowMask() const;
        bool WantsSunFarShadowTrace() const;
        bool SunFarShadowPass(RHI::FCmdListH CL);
        void SunContactShadowPass(RHI::FCmdListH CL);
        // Writes this frame's world distance field bricks, ahead of every pass that traces it.
        void WorldDistanceFieldPass(RHI::FCmdListH CL);
        FWorldDistanceFieldGPU MakeWorldDistanceFieldArgs() const;
        // Culls this frame's distance-field casters of the given kind overlapping Placement's grid and bins them, leaving Grid.bReady on success.
        bool BuildDistanceFieldGrid(RHI::FCmdListH CL, FDistanceFieldGrid& Grid, const FDistanceFieldGridPlacement& Placement, EDistanceFieldGridCasters Casters);
        // Large scale sky visibility from the world distance field around each pixel, primary view only.
        bool WantsDistanceFieldAO(const FSceneView& View) const;
        bool IsDistanceFieldAOTraced() const;
        void DistanceFieldAOPass(RHI::FCmdListH CL);
        void TransparentPass(RHI::FCmdListH CL);
        void OITResolvePass(RHI::FCmdListH CL);
        void UnorderedTranslucentPass(RHI::FCmdListH CL);
        // Single source of truth for every fog consumer, including the translucent material pass.
        void PublishFogGlobals(FSceneGlobalData& Globals) const;
        // The extract-time globals of the view being recorded, before its fog and weather terms were published.
        const FSceneGlobalData& GetCurrentViewGlobals() const;
        NODISCARD bool CurrentViewHasFog() const;
        NODISCARD static bool IsOrthographicView(const FSceneGlobalData& Globals);
        bool CloudShadowMapPass(RHI::FCmdListH CL);
        bool BakeCloudNoiseIfNeeded(RHI::FCmdListH CL);
        void FroxelInjectPass(RHI::FCmdListH CL);
        void FroxelIntegratePass(RHI::FCmdListH CL);
        bool AerialPerspectivePass(RHI::FCmdListH CL);
        bool VolumetricCloudPass(RHI::FCmdListH CL);
        // One HDR read-modify-write for every term the three passes above produced a volume for.
        void FogShaftPass(RHI::FCmdListH CL);
        // Blurs the scene light the fog scatters out of the view, which the composite adds back as a glow around its source.
        void FogScatterPass(RHI::FCmdListH CL);
        void AtmosphereCompositePass(RHI::FCmdListH CL);
        void ScreenSpaceReflectionsPass(RHI::FCmdListH CL);
        struct FSSRParams
        {
            uint32 ScreenW        = 0;
            uint32 ScreenH        = 0;
            uint32 TraceW         = 0;
            uint32 TraceH         = 0;
            uint32 Scale          = 1;
            uint32 MipCount       = 1;
            uint32 HDRUAV         = 0;
            float  DepthTolerance = 0.01f;
            float  FadeIn         = 0.0f;
            float  FadeOut        = 0.0f;
            float  MaxRoughness   = 0.0f;
            float  Intensity      = 0.0f;
        };
        void SSRDownsample(RHI::FCmdListH CL, const FSSRParams& P, FShaderH DownsampleCS);
        void SSRBuildChain(RHI::FCmdListH CL, const FSSRParams& P, FShaderH LevelCS, const FSceneImage& ChainImage);
        void SSRTrace(RHI::FCmdListH CL, const FSSRParams& P, FShaderH TraceCS);
        void SSRResolve(RHI::FCmdListH CL, const FSSRParams& P, FShaderH ResolveCS);
        void WaterPass(RHI::FCmdListH CL);
        void UnderwaterPass(RHI::FCmdListH CL);
        void EnvironmentPass(RHI::FCmdListH CL);
        // The direction the sky is lit from, which stands in for a missing sun so the sky never goes undefined.
        FVector3 GetSkySunDirection() const;
        void AtmosphereLUTPass(RHI::FCmdListH CL);
        void SkyCubeCapturePass(RHI::FCmdListH CL);
        void IrradianceConvolutionPass(RHI::FCmdListH CL);
        void PrefilterEnvMapPass(RHI::FCmdListH CL);
        void DispatchPrefilterMips(RHI::FCmdListH CL, const FSceneImage& Source, const FSceneImage& Target, uint32 DstLayerOffset);
        void DebugDrawPass(RHI::FCmdListH CL);
        void DrawDebugFrame(RHI::FCmdListH CL, const FDebugDrawRenderer::FFrame& Debug);
        void DepthOfFieldPass(RHI::FCmdListH CL);
        void BloomPass(RHI::FCmdListH CL);
        // Levels of a half resolution chain worth blurring, which stops before the mips get too small to filter.
        static uint32 GetBlurChainMipCount(const FSceneImage& Chain);
        // Filters mip 0 of a chain down NumMips levels and back up, adding each coarser level or crossfading toward it.
        void BlurMipChain(RHI::FCmdListH CL, const FSceneImage& Chain, uint32 NumMips, float Scatter, bool bBlend, uint32 TopMip = 0);
        void AutoExposurePass(RHI::FCmdListH CL);
        void UpscalePass(RHI::FCmdListH CL);
        void SpatialUpscalePass(RHI::FCmdListH CL);
        void ToneMappingPass(RHI::FCmdListH CL);
        void PostProcessMaterialPass(RHI::FCmdListH CL);
        void SMAAEdgeDetectionPass(RHI::FCmdListH CL);
        void SMAABlendWeightPass(RHI::FCmdListH CL);
        void SMAANeighborhoodBlendPass(RHI::FCmdListH CL);
        void VelocityPass(RHI::FCmdListH CL);
        void TemporalResolvePass(RHI::FCmdListH CL);
        void TemporalAAPass(RHI::FCmdListH CL, const FUpscaleInputs& Inputs);
        // Grass slots hold different blades every frame, so their past is this frame's own pose and they report camera motion only.
        void GatherGrassMotionCopies(TVector<RHI::FBufferCopy>& OutCopies);
        #if !defined(LE_SHIPPING)
        void VelocityDebugPass(RHI::FCmdListH CL);
        #endif
        //~ End Render Passes

        // What smooths this view's edges, where captures and probe bakes keep no history and take SMAA, as does T2x below native resolution.
        static EAntiAliasingMethod GetViewAntiAliasing(const FSceneView& View);
        static bool IsSMAAEnabledFor(const FSceneView& View);
        static bool IsSMAAT2xEnabledFor(const FSceneView& View);
        static bool IsTemporalUpscalerFor(const FSceneView& View);
        static bool IsUpscalingView(const FSceneView& View);
        // Only a temporal upscaler averages enough frames to hide rotating noise, and T2x's two-frame blend makes it crawl.
        static uint32 GetScreenSpaceNoiseIndex(const FSceneView& View);
        // What tonemapping and post-process materials read, the upscaled image when the view has one.
        const FSceneImage& GetPostInputImage() const;
        bool IsSMAAT2xEnabled() const;
        bool IsTemporalResolveReady() const;
        bool IsVelocityWanted() const;
        // Slot the neighborhood blend writes this frame; the resolve reads the other one as history.
        ENamedImage GetTemporalCurrentImage() const;
        ENamedImage GetTemporalHistoryImage() const;
        // The built-in TAA's output is the history it writes this frame, so post reads that rather than a second copy.
        ENamedImage GetTemporalAAWrittenImage() const;
        ENamedImage GetTemporalAAReadImage() const;
        static FVector2 GetTemporalJitterNDC(const FSceneView& View, uint32 FrameIndex);
        // How many jitter positions one cycle visits, two for T2x and the upscaler's count for a temporal upscaler.
        static uint32 GetTemporalPhaseCount(const FSceneView& View);
        // AreaTex slice the blend-weight pass resolves against, matched to the jitter this frame rendered.
        FVector4 GetSMAASubsampleIndices() const;

        // Extract-phase half: retained sync, then the draw and emit graphs, then the serial lighting tail.
        void CompileDrawCommands_Extract();
        void PreparePostProcess(FFrameData& Frame, const SPostProcessSettings* PostProcess);
        void PreparePrimaryGlobals(FFrameData& Frame, const FViewVolume& ViewVolume, const FViewLayerSettings& Layers);
        bool IsDefaultMaterialReady();
        void PrepareRetainedScene(ECS::FRegistry& Registry);
        void LaunchExtracts(ECS::FRegistry& Registry, FFrameData& Frame);
        void FinalizeLighting(ECS::FRegistry& Registry, FFrameData& Frame);

        void PrepareGatherScratch(FFrameData& Frame);
        void ScheduleSkinnedGather(ECS::FRegistry& Registry);

        // Each Schedule* builds its views on the main thread and spawns the tasks that use them; the templates take those views.
        void SchedulePrimitiveExtracts(ECS::FRegistry& Registry, FFrameData& Frame);
        void ScheduleBillboardExtract(ECS::FRegistry& Registry, FFrameData& Frame);
        void ScheduleTerrainExtract(ECS::FRegistry& Registry, FFrameData& Frame);
        void ScheduleParticleExtract(ECS::FRegistry& Registry, FFrameData& Frame);
        void ScheduleFogExtract(ECS::FRegistry& Registry, FFrameData& Frame);

        void ExtractWidgets(FFrameData& Frame, const auto& WidgetView, const auto& Transforms);
        void ExtractText(FFrameData& Frame);
        void ExtractSprites(FFrameData& Frame);
        void ExtractBillboards(FFrameData& Frame);
        void ExtractEditorIcons(FFrameData& Frame, const auto& Transforms, const auto& CameraView, const auto& CharacterView,
                                const auto& SkyLightView, const auto& ParticleView, const auto& AudioSourceView, const auto& AudioListenerView,
                                const auto& TerrainView, const auto&... TerrainModifierViews);
        void ExtractSelection(FFrameData& Frame, const auto& SelectedView);
        void ExtractTerrain(FFrameData& Frame, const auto& TerrainView, const auto& Transforms);
        void ExtractParticleFields(FFrameData& Frame);
        void ExtractParticles(FFrameData& Frame, const auto& ParticleView, const auto& Transforms);
        void ExtractDecals(FFrameData& Frame);
        void ExtractWater(FFrameData& Frame);
        void ExtractFog(FFrameData& Frame, const auto& CloudView, const auto& FogView, const auto& Transforms);
        void ExtractDebugText(FFrameData& Frame);
        void AppendDebugText(FFrameData& Frame, FSceneView& View, const FViewVolume& Volume);

        // Serial after the light tasks; the skylight reads the sun the directional pass resolved.
        const SEnvironmentComponent* ExtractEnvironment(ECS::FRegistry& Registry, FFrameData& Frame);
        void ExtractSkyLight(ECS::FRegistry& Registry, FFrameData& Frame, const SEnvironmentComponent* ActiveEnv);
        void ExtractWeather(ECS::FRegistry& Registry, FFrameData& Frame);
        void ExtractWeatherInteraction(ECS::FRegistry& Registry, FFrameData& Frame);
        void ExtractGroundFog(ECS::FRegistry& Registry, FFrameData& Frame);
        void ApplyWeatherToClouds(FFrameData& Frame);
        // The shelter boxes materials test when they sample Global Wind, nearest the camera first.
        void ExtractWindBlockers(ECS::FRegistry& Registry, FFrameData& Frame);
        // Dims and tints the sun's light by the preset's Environment layer, once the sun has its slot.
        void ApplyWeatherToSunlight(FFrameData& Frame);

        // Render-phase half: buffer resize + upload commands; reads extract-phase state.
        void CompileDrawCommands_Render(RHI::FCmdListH CL);
        void PlanCullCapacities(RHI::FCmdListH CL, const FFrameData& Frame);
        bool TrackCameraCut(const FFrameData& Frame);
        bool TrackSceneGrowth(const FFrameData& Frame);
        void ReservePreSkinBuffers(RHI::FCmdListH CL, uint32 PreSkinWanted);
        void ReserveMeshletDrawBuffers(RHI::FCmdListH CL, const FFrameData& Frame, uint32 DrawListWanted);
        void ReserveVisibleInstanceBuffers(RHI::FCmdListH CL, const FFrameData& Frame, bool bAfterCameraCut);
        void ReserveMeshletBlockList(RHI::FCmdListH CL, uint32 SceneListFloor);
        void UploadLightData(FFrameData& Frame);
        void PublishSceneRoot(RHI::FCmdListH CL, FFrameData& Frame);
        void PublishViewImageIndices(FFrameData& Frame);

        // Serial pre-pass so the parallel gather is pure reads; O(queued components).
        void ResolveDirtyMeshComponents();

        void ResolveDynamicMeshMaterials(ECS::FRegistry& Registry);

        // Reused by the resolve pass for one source's queued entities and one component's watch keys; keep capacity.
        TVector<ECS::FEntity> ResolveDirtyScratch;
        TVector<uint64> ResolveKeyScratch;

        // Dirty-slot runs for the partial retained upload; keeps capacity.
        TVector<FUIntVector2> RetainedRunScratch;

        // Reused to flatten a component's material overrides; keeps capacity.
        TVector<CMaterialInterface*> ResolveOverrideScratch;

        // Routes this frame's transform + component changes into the primitive table. O(changed).
        void SyncScenePrimitives();

        // Skeletal primitives only; statics flow through the retained batch registry, not a per-frame gather.
        void CullSkinnedPrimitives(const Jobs::FRange& Range, FThreadLocalDrawData& Local);
        void LayoutSkinnedBoneSlices(TVector<FThreadLocalDrawData>& ThreadLocal, const auto& FollowerStorage, const auto& SkeletalStorage);
        void EmitSkinnedPrimitives(const Jobs::FRange& Range, FThreadLocalDrawData& Local, const auto& SkeletalStorage);

        // What the sky tells the sun's light, read on the main thread before the light jobs start.
        struct FSkyLightInputs
        {
            FVector3 MoonDirection       = FVector3(0.0f, -1.0f, 0.0f);
            float    MoonPhaseBrightness = 1.0f;
            float    Altitude            = 0.0f;
            float    Aerosol             = 1.0f;
            bool     bThroughAtmosphere  = false;
        };
        FSkyLightInputs GatherSkyLightInputs(ECS::FRegistry& Registry, const SDirectionalLightComponent* Sun);
        void BuildSceneCullContext(const SDirectionalLightComponent* Sun, const FSkyLightInputs& Sky);
        void MergeMeshDrawData(TVector<FThreadLocalDrawData>& ThreadLocal);

        FThreadLocalDrawData& AcquireThreadLocalDrawData(uint32 Slot);

        // Per-primitive base in the bone arena; kNoBoneSlice for anything not gathered this frame.
        TVector<uint32>                        BoneSliceByPrimitive;
        // Primitive indices the cull kept, dense, filled straight from the parallel cull via a cursor.
        TVector<uint32>                        SkinnedCandidates;
        // Primitives whose slice the layout allocates serially, first the misses and then followers whose leader cannot lend.
        TVector<uint32>                        PendingSliceAllocs;
        // Follower primitive and the leader primitive that may lend it a slice, settled once every own slice is laid out.
        TVector<FUIntVector2>                  SharedPoses;
        TAtomic<uint32>                        SharedPoseCursor{0};
        // Per primitive, set when this frame's slice is the leader's, so the emit leaves it to the leader.
        TVector<uint8>                         BoneSliceBorrowed;

        FPreSkinShareTable                     PreSkinShare;
        // Ranges the layout packed for ungathered leaders, kept apart because other gather tasks own the thread locals then.
        TVector<FUIntVector2>                  LeaderPoseUploadRanges;
        TAtomic<uint32>                        SkinnedCandidateCursor{0};
        TAtomic<uint32>                        PendingSliceCursor{0};
        uint32                                 SkinnedCandidateCount = 0;
        // Snapshot of the primitive set's dense skeletal list, captured before the parallel cull.
        const uint32*                          SkeletalPrimitiveIndices = nullptr;
        // Frames a slice survives ungathered, so a mesh flicking through the cull does not thrash its base.
        static constexpr uint32                kBoneSliceGraceFrames = 300;
        uint32                                 BoneSliceFrameNumber = 0;
        TVector<uint64>                        BoneDirtyChunks;
        // Leaders the layout packs itself because nothing else gathered them this frame.
        TVector<uint32>                        UngatheredLeaderScratch;

        // An editor icon for a light, gathered only in an editor world.
        struct FLightIcon
        {
            ECS::FEntity   Entity;
            FVector3       Position;
            FVector3       Color;
        };

        // One fixed chunk of the CPU-resolved lights, so a chunk never overflows and the commit order never depends on scheduling.
        struct FLightBatch
        {
            static constexpr uint32 Capacity = 32;
            FLight         Lights[Capacity];
            uint32         LightLayers[Capacity];
            uint32         Slots[Capacity];
            // LightIndex holds the slot within Lights until the batch is committed.
            FShadowRequest Shadows[Capacity];
            FLightFunctionRequest LightFunctions[Capacity];
            FSceneCullContext::FLightSphere ShadowLights[Capacity];
            uint32         NumLights  = 0;
            uint32         NumShadows = 0;
            uint32         NumLightFunctions = 0;
            uint32         NumShadowLights = 0;
        };

        TVector<FLightBatch>                   LightBatches;
        uint32                                 NumLightChunks = 0;
        TVector<FLightIcon>                    DirectionalLightIcons;
        TArray<TVector<FLightIcon>, (uint32)ESceneLightKind::Num> LocalLightIcons;
        bool                                   bRecordLightIcons = false;

        void ScheduleLightExtract(ECS::FRegistry& Registry);
        const SDirectionalLightComponent* SelectActiveSun(const auto& DirectionalView, const auto& Transforms);
        void ProcessLightChunk(uint32 Chunk, const auto& Transforms, const auto& Points, const auto& Spots, const auto& Areas);
        void GatherLightIcons(ECS::FRegistry& Registry);
        void CommitLightBatches(uint32 FirstLocalLight);
        void ProcessPointLight(uint32 Slot, const SPointLightComponent& PointLight, const SGlobalTransformComponent& TransformComponent, FLightBatch& Batch);
        void ProcessSpotLight(uint32 Slot, const SSpotLightComponent& SpotLight, const SGlobalTransformComponent& TransformComponent, FLightBatch& Batch);
        void ProcessAreaLight(uint32 Slot, const SAreaLightComponent& AreaLight, const SGlobalTransformComponent& TransformComponent, FLightBatch& Batch);
        void ProcessDirectionalLight(const SDirectionalLightComponent& DirectionalLight, const FSkyLightInputs& Sky);
        // Places the sun's virtual shadow levels around the camera and decides which of them lost their cached pages.
        void ProcessVirtualSunShadow(const SDirectionalLightComponent& DirectionalLight, const FVector3& LightDir,
                                     FLightShadowData* ShadowData, int32 ShadowDataBase, float ShadowFar);

        void AllocateShadowTiles();
        // Hands each resolvable light function an atlas tile and flags its light, serially after the light tasks.
        void ResolveLightFunctions();
        
        void BuildCullViews(const FViewVolume& ViewVolume);
        // Folds this frame's retained changes into the sun's shadow cache and picks the virtual shadow pages it redraws.
        void UpdateSunShadowCache(FFrameData& Frame);
        void UpdateWorldDistanceField(FFrameData& Frame);
        bool HasCustomDepthPrimitives() const { return ScenePrimitives.GetCustomDepthPrimitiveCount() > 0u; }
        
        void BuildLightRelevanceVolumes();

        // Every volume that shades from the shared light buffer, so a light rejected here reaches nothing; bInCamera skips the camera's own test.
        bool IsLightRelevant(const FVector3& LightPosition, float LightRadius, bool bInCamera) const;
        
        struct FGraphicsPipelineKey
        {
            FShaderH VS = {};
            FShaderH PS = {};    // null = depth-only
            FShaderH MS = {};    // mesh shader; when set, a mesh pipeline is built (VS ignored)
            RHI::ETopology  Topology = RHI::ETopology::TriangleList;
            bool            bWireframe = false;
            bool            bAlphaToCoverage = false;
            uint8           SampleCount = 1;
            EFormat         DepthFormat = EFormat::UNKNOWN;
            bool            bVisBufferMasked = false;        // VISBUFFER_MASKED spec constant (id 4): VisBuffer geometry emits interpolants
            uint8           VertexFormat = VERTEX_FORMAT_ANY; // SPEC_VERTEX_FORMAT spec constant (id 5)
            uint8           TriCullMode = 0;
            uint8           SkyMode = (uint8)GSkyMode_Runtime;   // SPEC_SKY_MODE spec constant (id 8)
            TInlineVector<RHI::FColorTarget, 4> ColorTargets;
        };

        // Mirrors TRI_CULL_* in Includes/MeshletGeometry.slang.
        enum ETriCullFlags : uint8
        {
            TriCull_None      = 0,
            TriCull_Backface  = 1 << 0,   // only when the pipeline also sets ECullMode::Back
            TriCull_SmallPrim = 1 << 1,   // single-sample, non-wireframe pipelines only
        };

        // A miss builds before returning, or with bInBackground returns null until a worker has built it.
        RHI::FPipelineH      GetOrCreatePipeline(const FGraphicsPipelineKey& Key, bool bInBackground = false);
        RHI::FPipelineH      GetOrCreateComputePipeline(FShaderH CS, TSpan<const RHI::FSpecializationConstant> Constants = {}, bool bInBackground = false);

        // For pipelines a frame can draw without while they compile.
        RHI::FPipelineH      FindPipeline(const FGraphicsPipelineKey& Key) { return GetOrCreatePipeline(Key, !FrameSettings.bWaitForPipelines); }
        RHI::FPipelineH      FindComputePipeline(FShaderH CS, TSpan<const RHI::FSpecializationConstant> Constants = {})
        {
            return GetOrCreateComputePipeline(CS, Constants, !FrameSettings.bWaitForPipelines);
        }

        void BeginHDROverlayPass(RHI::FCmdListH CL, RHI::ELoadOp HDRLoadOp, bool bWithPicker, const RHI::FBlendDesc& HDRBlend, FGraphicsPipelineKey& Key);

        static uint64        HashGraphicsKey(const FGraphicsPipelineKey& Key);
        static uint64        PackRasterState(const FGraphicsPipelineKey& Key);

        // A miss is recorded by shader content, so the next run can build it before the frame that needs it.
        static void          RecordPrewarm(const FGraphicsPipelineKey& Key);
        static void          RecordPrewarm(FShaderH CS, TSpan<const RHI::FSpecializationConstant> Constants);

        // Requests a few of the pipelines earlier runs recorded, each once its shaders have loaded.
        static void          PrewarmRecordedPipelines();

        // The default material's stage, which stands in for a material whose pipeline is still compiling.
        static FShaderH      DefaultMaterialStage(EMaterialShaderStage Stage);
        static TMoveOnlyFunction<RHI::FPipelineH()> MakeGraphicsBuild(const FGraphicsPipelineKey& Key);
        static TMoveOnlyFunction<RHI::FPipelineH()> MakeComputeBuild(FShaderH CS, TSpan<const RHI::FSpecializationConstant> Constants);

        // Everything here is per PASS, not per batch.
        struct FMeshletPassContext
        {
            uint32            CullViewIndex     = 0;
            int32             ShadowDataIndex   = -1;
            int32             ShadowViewIndex   = 0;
            float             ViewportW         = 0.0f;
            float             ViewportH         = 0.0f;
            // Non-empty for a draw over consecutive shadow cull views starting at CullViewIndex.
            RHI::TGPUSpan<FShadowRasterViewGPU> ShadowViews;
            // The two VisBuffer phases each take their own slice; single-phase passes take All, which is final by the time it runs.
            EMeshletSlice     Slice             = EMeshletSlice::All;
        };

        // The sole authority: nothing rasterizes a meshlet this did not keep.
        void MeshletCullPass(RHI::FCmdListH CL, EMeshletSlice Slice, bool bShadowPhase = false);
        void CopyCullTotalsForReadback(RHI::FCmdListH CL);
#if !defined(LE_SHIPPING)
        // Counts the camera's draws from what the culls wrote, into the readback after the totals, while stats are collected.
        void RenderStatsPass(RHI::FCmdListH CL);
#endif

        void DrawMeshletBatch(RHI::FCmdListH CL, const FMeshDrawCommand& Batch, const FMeshletPassContext& Ctx);

        // Survivors one sub-draw covers, the mesh workgroup limit or one unsplit instanced draw on the vertex path.
        static uint32 MeshletsPerSubDraw()
        {
            const RHI::FDeviceCaps& Caps = RHI::GetDeviceCaps();
            return Caps.bMeshShaders ? Math::Max(Caps.MaxMeshWorkGroupCount, 1u) : kVertexPathMeshletsPerDraw;
        }

        // Fallback rewrites the key to one that can stand in while the material's own pipeline compiles, or returns false to skip the batch.
        template<typename TSetup, typename TBound, typename TFallback>
        void ForEachMeshletBatch(RHI::FCmdListH CL, const TVector<uint32>& DrawList,
                                 const FMeshletPassContext& Ctx, TSetup&& Setup, TBound&& Bound, TFallback&& Fallback)
        {
            const auto& DrawCommands = RenderFrame->Geometry.DrawCommands;

            for (uint32 Idx : DrawList)
            {
                const FMeshDrawCommand& Batch = DrawCommands[Idx];

                FGraphicsPipelineKey Key;
                Key.VertexFormat = SelectVertexFormat(Batch);

                if (!Setup(Key, Batch))
                {
                    continue;
                }

                RHI::FPipelineH Pipeline = FindPipeline(Key);
                if (!Pipeline)
                {
                    if (!Fallback(Key, Batch))
                    {
                        continue;
                    }
                    Pipeline = GetOrCreatePipeline(Key);
                    if (!Pipeline)
                    {
                        continue;
                    }
                }

                RHI::CmdSetPipeline(CL, Pipeline);
                Bound(Key, Batch);

                DrawMeshletBatch(CL, Batch, Ctx);
            }
        }

        template<typename TSetup, typename TBound>
        void ForEachMeshletBatch(RHI::FCmdListH CL, const TVector<uint32>& DrawList,
                                 const FMeshletPassContext& Ctx, TSetup&& Setup, TBound&& Bound)
        {
            ForEachMeshletBatch(CL, DrawList, Ctx, static_cast<TSetup&&>(Setup), static_cast<TBound&&>(Bound),
                                [](FGraphicsPipelineKey&, const FMeshDrawCommand&) { return false; });
        }

        template<typename TSetup>
        void ForEachMeshletBatch(RHI::FCmdListH CL, const TVector<uint32>& DrawList,
                                 const FMeshletPassContext& Ctx, TSetup&& Setup)
        {
            ForEachMeshletBatch(CL, DrawList, Ctx, static_cast<TSetup&&>(Setup),
                                [](const FGraphicsPipelineKey&, const FMeshDrawCommand&) {});
        }

        // Build and publish together, or the next view draws against the previous view's bindings.
        void SetSceneRoot(RHI::FCmdListH CL, FSceneView& View, uint64 SceneDataAddr)
        {
            SceneBindings.Root      = BuildViewSceneRoot(View);
            SceneBindings.SceneData = SceneDataAddr;
            CurrentSceneRootAddr    = SceneBindings.Root;
            RHI::CmdSetSharedRoots(CL, SceneBindings);
        }

        // Engine-wide per-draw args.
        template<typename T>
        RHI::GPUPtr MakeArgs(const T& PassData)
        {
            DEBUG_ASSERT(CurrentSceneRootAddr != 0);   // null root = GPU page fault at first scene-buffer read
            return RHI::CopyTransient(PassData);
        }

        // Zero leaves the args slot alone, which is safe only because no caller's shader reads a pass block.
        RHI::GPUPtr MakeArgs()
        {
            DEBUG_ASSERT(CurrentSceneRootAddr != 0);
            return 0;
        }

        template<typename T>
        void DispatchCompute(RHI::FCmdListH CL, FShaderH Shader, const T& PassData, uint32 GroupsX, uint32 GroupsY = 1u, uint32 GroupsZ = 1u)
        {
            RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(Shader));
            RHI::CmdDispatch(CL, MakeArgs(PassData), GroupsX, GroupsY, GroupsZ);
        }

        template<typename T>
        void DispatchComputeIndirect(RHI::FCmdListH CL, FShaderH Shader, const T& PassData, RHI::FGPURange Arguments)
        {
            RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(Shader));
            RHI::CmdDispatchIndirect(CL, MakeArgs(PassData), Arguments);
        }

        // One pass that runs a pixel shader over the whole target and leaves it readable.
        void DrawFullscreen(RHI::FCmdListH CL, FShaderH PixelShader, RHI::GPUPtr Args, const FSceneImage& Target,
                            RHI::ELoadOp LoadOp = RHI::ELoadOp::Undefined, const RHI::FBlendDesc& Blend = {});

        static void WriteBuffer(RHI::FCmdListH CL, RHI::GPUPtr Dst, const void* Data, uint64 Size);

        // Stage all of one buffer's runs before starting the next, or nothing groups.
        void StageWrite(RHI::GPUPtr Dst, const void* Data, uint64 Size, bool bFillBeforeSubmit = false);
        // Launched once the retained slots are synced, so the bounds build on workers while the rest of the frame records.
        void LaunchInstanceBlockBounds();
        void JoinInstanceBlockBounds();
        void FinishInstanceBlockBounds(RHI::FCmdListH CL);
        // Empty while the bounds are not current, which every reader takes as no block skip.
        RHI::TGPUSpan<FInstanceBlockBounds> CurrentInstanceBlockBounds() const
        {
            if (!bInstanceBlockBoundsValid)
            {
                return {};
            }
            return { InstanceBlockBoundsBuffer, (uint32)InstanceBlockBounds.Num() };
        }
        void DispatchMeshletBlockBuild(RHI::FCmdListH CL, bool bLatePass, bool bShadowPhase = false);
        bool bSplitMeshletPhasesThisFrame = false;
        void FlushStagedWrites(RHI::FCmdListH CL);

        // The GPU reads staging only once the list is submitted, so these PCIe-bound fills overlap the rest of the recording.
        void LaunchDeferredStageFills();
        void WaitDeferredStageFills();
        void RunDeferredStageFills(uint32 NumFills);

        // Scattered (Start, Count) runs of one array, into a single ring block and one copy command.
        void WriteBufferRuns(RHI::FCmdListH CL, RHI::GPUPtr Dst, const void* Src, uint64 Stride,
                             const TVector<FUIntVector2>& Runs, bool bFillBeforeSubmit = false);

        // Clears the active bit of each listed slot in the retained cull entries on the GPU.
        void DeactivateRetainedSlots(RHI::FCmdListH CL, const TVector<uint32>& Slots);
        void ZeroRetainedSlotRanges(RHI::FCmdListH CL, const TVector<FUIntVector2>& Ranges, uint32 SlotCount);

        // Stages each listed element compactly and scatters it to its slot on the GPU, for a fragmented dirty set.
        void WriteBufferScatter(RHI::FCmdListH CL, RHI::GPUPtr Dst, uint64 DstBytes, const void* Src, uint64 Stride,
                                RHI::FGPURange Slots, const TVector<uint32>& SlotList, bool bFillBeforeSubmit = false);

        // The fill skips the first RewrittenBytes, which the upload ring rewrites ahead of this list and a later fill would erase.
        void ReserveBuffer(RHI::FCmdListH CL, FSceneBuffer& Buffer, uint64 NeededBytes, bool bAllowShrink = true,
                           bool bPreserveContents = false, uint64 RewrittenBytes = 0);

        // Freed when this slot's previous GPU work has completed.
    
    private:
        
        struct FFrozenCull
        {
            TVector<FCullView> Views;
            FVector4           CameraPosition   = {};
            FMatrix4           CameraView       = {};
            FMatrix4           CameraProjection = {};
            float              NearPlane        = 0.0f;
            float              FarPlane         = 0.0f;
            FGPUFrustum        Frustum          = {};
            FGPUFrustum        ShadowFrustum    = {};
            uint32             CustomDepthCullView = Constants::kIndexNoneU32;
            uint32             ShadowViewBase   = Constants::kIndexNoneU32;
            uint32             ShadowFirstLevel = 0u;
            uint32             ShadowLastLevel  = 0u;
            bool               bValid           = false;
        };
        FFrozenCull FrozenCull;

        FRenderOrigin RenderOrigin;
        // Picks this frame's origin and brings what last frame left behind into its space.
        void FollowRenderOrigin(FFrameData& Frame);
        
        FSceneBuffer PreSkinnedVerticesBuffer { "Cull.PreSkinnedVertices", 1.2f };
        FSceneBuffer PreSkinnedPrevPositionsBuffer { "Cull.PreSkinnedPrevPositions", 1.2f };

        // Sharing one buffer would clear the flags the late dispatch still needs to read.
        TArray<FSceneBuffer, 2> InstanceVisibilityBuffers = MakeSceneRing<2>("Retained.InstanceVisibility", 1.5f, EBufferInit::Zeroed);
        uint32                                             InstanceVisibilityCapacity = 0;
        // One word per block of each instance's camera LOD, read and written in place since the late phase reads a word before replacing it.
        FSceneBuffer                                       MeshletVisibilityBuffer { "Retained.MeshletVisibility", 1.5f, EBufferInit::Zeroed };
        uint32                                             MeshletVisibilityCapacity = 0;
        uint8                                              InstanceVisibilityWriteIndex = 0;
        // Stamped by the late cull; starts past zero so a never-written slot can never read as visible.
        uint32                                             InstanceVisibilityTag = 1;
        uint32                                             StaleValidationCursor = 0;
        uint32                                             StaleValidationSurfaces = 0;
        uint32                                             StaleValidationEntities = 0;
        uint32                                             StaleValidationMissed = 0;
        uint8                                              StaleValidationSource = 0;
        TArray<FSceneImage, (int)ENamedImage::Num>          NamedImages = {};

        
        static constexpr uint32                 BLOOM_MIP_COUNT = 8;
        
        static constexpr uint32                 MaxSceneViews = 16;
        TVector<FSceneView>                     SceneViews;
        FSceneView*                             CurrentView = nullptr;
        
        uint32                                  CurrentCameraEarlyView = 0;

        FDelegateHandle                         SwapchainResizedHandle;

        FUIntVector3                            FroxelGridSize = FUIntVector3(160, 90, 128);

        // What an IBL bake last consumed, so a frame rebakes only when one of these moved.
        struct FIBLBakeSource
        {
            FEnvironmentParams                  Params       = {};
            int32                               MapID        = -1;
            FVector3                            SunDirection = FVector3(0.0f);
            bool                                bHasSun      = false;
            bool                                bValid       = false;
        };
        FIBLBakeSource                          SkyCubeBakeSource;
        FIBLBakeSource                          ConvolutionBakeSource;
        bool TakeIBLSourceChange(FIBLBakeSource& Source, const FFrameData& Frame, float SunCosThreshold, bool bResolutionChanged);
        void UpdateIBLDirty(FFrameData& Frame);

        FIBLBakeResolution                      AppliedIBLResolution           = {};
        FIBLBakeResolution                      LastExtractedIBLResolution     = {};

        static constexpr uint32                 MaxReflectionProbes    = 32;
        static constexpr uint32                 MinProbeFaceSize       = 32;
        static constexpr uint32                 MaxProbeFaceSize       = 1024;
        // Every slice shares the largest probe's face size, so many large probes shrink the array to fit rather than exhaust VRAM.
        static constexpr uint64                 ProbeArrayBudgetBytes  = 512ull << 20;

        // The array as the extract last requested it and as the render thread last allocated it.
        uint32                                  RequestedProbeArrayFaceSize = 0;
        uint32                                  RequestedProbeArrayProbes   = 0;
        uint32                                  ProbeArrayFaceSize          = 0;
        uint32                                  ProbeArrayProbes            = 0;

        // Address of this frame's uploaded probe array, and how many entries it holds.
        RHI::TGPUSpan<FGPUReflectionProbe>      ProbeBufferSpan;
        uint32                                  NumActiveProbes  = 0;

        TVector<uint32>                         PendingProbeBakes;
        uint32                                  BakedProbeMask   = 0;
        // Face size the scratch capture cube is currently allocated at; 0 = not yet created.
        uint32                                  ProbeCaptureCubeSize = 0;
        // The reserved FSceneView the six faces render through, held across bakes. -1 = none yet.
        int32                                   ProbeBakeViewIndex = -1;
        uint32                                  ProbeBakeViewSize  = 0;
        TAtomic<uint32>                         CompletedProbeBakes{0};
        bool                                    bCapturingProbe       = false;
        // Set when a bake shaded a slot as the default material because its pipeline was still compiling.
        TAtomic<bool>                           bProbeBakeFellBack{false};
        // Resolve table generation the probes last saw, and frames since it or a fallback last changed.
        uint32                                  ProbeObservedGeneration = 0;
        uint32                                  ProbeQuietFrames        = 0;
        bool                                    bProbeContentStale      = false;

        // The first shadow pass to open each atlas this frame clears it through LoadOp; the rest load.
        bool                                    bLocalAtlasClearedThisFrame = false;

        // Clear on the first call per frame, Load after; ResetPass_Render rearms it.
        RHI::ELoadOp TakeLocalAtlasLoadOp();

        TVector<FGPUReflectionProbe>            LastExtractedProbes;
        TVector<FReflectionProbeCapture>        LastExtractedCaptures;
        // Last global rebake-request counter this scene acted on. See RequestReflectionProbeRebake.
        uint32                                  LastSeenRebakeRequest = 0;
        uint32                                  AlwaysProbeCursor = 0;

        // Splines are extracted only for components with bSendToGPU, so a world that authors splines purely as data uploads nothing.
        RHI::TGPUSpan<FGPUSpline>               SplineBufferSpan;
        RHI::TGPUSpan<FGPUSplinePoint>          SplinePointBufferSpan;
        RHI::TGPUSpan<FGPUSplineSample>         SplineSampleBufferSpan;
        uint32                                  NumActiveSplines       = 0;

        // The pool write epoch an incremental extract last acted on; see PoolMayHaveChanged.
        struct FPoolWatch
        {
            uint64 Epoch = ~0ull;
        };

        // A spline's upload as of the inputs hashed into Key, rebuilt only when that key moves.
        struct FSplineExtractCache
        {
            uint64                   Key = 0;
            uint64                   DataKey = 0;
            uint32                   SeenSerial = 0;
            bool                     bValid = false;
            FGPUSpline               Header = {};
            TVector<FGPUSplinePoint> Points;
            TVector<FGPUSplineSample> Samples;
        };

        struct FProbeSortEntry
        {
            int32                   Priority = 0;
            FGPUReflectionProbe     Gpu = {};
            FReflectionProbeCapture Capture = {};
        };

        struct FProbeExtractCache
        {
            uint64          Key = 0;
            uint32          SeenSerial = 0;
            bool            bValid = false;
            FProbeSortEntry Entry;
        };

        ECS::TEntityMap<FSplineExtractCache>    SplineCache;
        TVector<FSplineSample>                  SplineSampleScratch;
        FPoolWatch                              SplinePoolWatch;
        ECS::TEntityMap<FProbeExtractCache>     ProbeCache;
        TVector<FProbeSortEntry>                ProbeSortScratch;
        // Last extract's probe walk, so an unchanged set skips the sort and the bake diff.
        TVector<ECS::FEntity>                   ProbeOrder;

        void ScheduleSplineExtract(ECS::FRegistry& Registry, FFrameData& Frame);
        void ExtractSplines(FFrameData& Frame, const auto& SplineView, bool bDataMayHaveChanged);
        void BuildSplineCache(FSplineExtractCache& Cache, ECS::FEntity Entity, const SSplineComponent& Spline, const FMatrix4& LocalToWorld);

        void SyncReflectionProbeArray(uint32 FaceSize, uint32 NumProbes);
        void SizeReflectionProbeArray(FFrameData& Frame);
        void SyncProbeCaptureCube(uint32 FaceSize);
        void ExtractReflectionProbes(ECS::FRegistry& Registry, FFrameData& Frame);
        bool GatherReflectionProbes(ECS::FRegistry& Registry);
        static FProbeSortEntry MakeProbeSortEntry(const SReflectionProbeComponent& Probe, const FMatrix4& WorldMatrix, uint32 CaptureFaceSize);
        void DiffReflectionProbesAgainstBake(FFrameData& Frame);
        void ScheduleReflectionProbeBake(FFrameData& Frame);
        // Renders the six faces, copies each into the scratch cube, prefilters into the probe's slice.
        void ReflectionProbeBakePass(RHI::FCmdListH CL);
        
        // Off unless the pass filling the volume dispatched, so the composite cannot read a stale one.
        struct FAtmosphereTerms
        {
            uint32 AerialInScatterIndex     = Constants::kIndexNoneU32;
            uint32 AerialTransmittanceIndex = Constants::kIndexNoneU32;
            float  AerialRange              = 0.0f;
            float  AerialIntensity          = 0.0f;
            uint32 CloudScatterIndex        = Constants::kIndexNoneU32;
            uint32 CloudDepthIndex          = Constants::kIndexNoneU32;
            uint32 FogShaftIndex            = Constants::kIndexNoneU32;
            uint32 FogShaftDepthIndex       = Constants::kIndexNoneU32;
            uint32 GroundFogIndex           = Constants::kIndexNoneU32;
            uint32 GroundFogDepthIndex      = Constants::kIndexNoneU32;
            uint32 FogScatterIndex          = Constants::kIndexNoneU32;
            float  FogScatterIntensity      = 0.0f;
        };
        FAtmosphereTerms                        AtmosphereTerms = {};
        

        
        TVector<CMaterialInterface*>            PendingPostProcessMaterials;
        
        FSceneRoot                                                      SceneRootShared = {};
        FSceneBindings                                                  SceneBindings = {};
        TVector<RHI::FBufferCopy>                                       StagedWrites;

        // Dest is a mapped staging pointer, or null when the bytes go through the upload ring to UploadDest.
        struct FDeferredStageFill
        {
            uint8*          Dest;
            const uint8*    Source;
            uint64          Bytes;
            RHI::GPUPtr     UploadDest = 0;
            // Set for a gather, which copies Bytes of elements of GatherWords 16-byte words from Source at these slots.
            const uint32*   GatherSlots = nullptr;
            uint32          GatherWords = 0;
        };
        TVector<FDeferredStageFill>                                     DeferredStageFills;
        Jobs::FTaskEvent                                                DeferredStageFillsDone;
        bool                                                            bDeferredStageFillsRunning = false;
        std::atomic<uint32>                                             DeferredFillCursor{0};
        bool                                                            bDeferredUploadsQueued = false;
        bool                                                            bDeferredGatherQueued  = false;
        TVector<RHI::FBufferCopy>                                       UploadCopyScratch;
        TVector<uint64>                                                 UploadCursorScratch;
        uint64                                                          CurrentSceneRootAddr = 0;
        // Builds the per-view FSceneRoot transient (shared addrs + view camera/clusters/IBL) -> address.
        uint64 BuildViewSceneRoot(FSceneView& View);
        void   EnsureLightGridCapacity(FSceneView& View);

        // OR-accumulated by the material lanes over STREAMING_FEEDBACK_WINDOW frames, then copied to a readback slot; read kFramesInFlight later.
        void EnsureStreamingFeedbackBuffer();
        void CollectStreamingFeedback(RHI::FCmdListH CL);
        void PublishStreamingFeedback();

        RHI::FUniqueGPUAllocation                                        StreamingFeedbackBuffer;
        TArray<RHI::FUniqueGPUAllocation, RHI::kFramesInFlight>          StreamingFeedbackReadback = {};
        /// Frame the slot was written on, so a slot is only read once its copy has certainly landed.
        TArray<uint64, RHI::kFramesInFlight>                StreamingFeedbackStamp = {};
        uint32                                              StreamingFeedbackSlots = 0;

        // Entries of Frame.Lighting.Lights, the sun and this frame's CPU-resolved lights, and of .Shadows.
        uint32                                              NumLiveLights  = 0;
        uint32                                              NumLiveShadows = 0;
        // Created on the first frame any light carries a light function, then kept.
        FSceneImage                                         LightFunctionAtlas;
        uint64                                              StreamingFeedbackFrame = 0;
        // Frames counted toward the current feedback window, and the newest window already handed to streaming.
        uint64                                              StreamingFeedbackTick = 0;
        uint64                                              StreamingFeedbackPublished = 0;
        
        TArray<FSceneBuffer, RHI::kFramesInFlight> RenderBucketRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.RenderBuckets", 1.5f);
        // Where each cull view's region of the draw list starts, which its visibility IDs are relative to.
        TArray<FSceneBuffer, RHI::kFramesInFlight> ViewDrawBaseRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.ViewDrawBases", 1.0f);
        TArray<FSceneBuffer, RHI::kFramesInFlight> MeshletDrawListRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.MeshletDrawList", kSceneBufferGrowth);
        TArray<FSceneBuffer, RHI::kFramesInFlight> MeshDrawArgsRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.MeshDrawArgs", 1.2f);
        TArray<FSceneBuffer, RHI::kFramesInFlight> FrameScratchRing = MakeSceneRing<RHI::kFramesInFlight>("Frame.Scratch", 1.5f);
        TArray<FSceneBuffer, RHI::kFramesInFlight> MeshletBlockRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.MeshletBlocks", 1.2f);
        TArray<FSceneBuffer, RHI::kFramesInFlight> BlockDispatchArgsRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.BlockDispatchArgs", 1.0f);
        TArray<FSceneBuffer, RHI::kFramesInFlight> SkinWorkBaseRing = MakeSceneRing<RHI::kFramesInFlight>("Skinning.WorkBase", 1.5f);
        TArray<FSceneBuffer, RHI::kFramesInFlight> SkinWorkEntryRing = MakeSceneRing<RHI::kFramesInFlight>("Skinning.WorkEntry", 1.5f);
        TArray<FSceneBuffer, RHI::kFramesInFlight> SkinDispatchArgsRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.SkinDispatchArgs", 1.0f);
        TArray<FSceneBuffer, RHI::kFramesInFlight> MeshletCullDispatchArgsRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.MeshletCullDispatchArgs", 1.0f);
        // The moved transforms each extract writes for the GPU to scatter, after the loop waited on that frame slot's fence.
        TArray<FSceneBuffer, RHI::kFramesInFlight> TransformStreamRing = MakeSceneRing<RHI::kFramesInFlight>("Scene.TransformStream", 1.25f);
        uint32                                     TransformStreamSlot = 0;
        TArray<FSceneBuffer, RHI::kFramesInFlight> InstanceViewRangeRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.InstanceViewRanges", 1.25f);
        TArray<FSceneBuffer, RHI::kFramesInFlight> TotalsRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.Totals", 1.0f);
        TArray<bool, RHI::kFramesInFlight>                                  TotalsZeroed = {};

        RHI::FGPUAllocation GetTotals() const { return TotalsRing[CurrentFrameSlot]; }

        FSceneBuffer RetainedCullEntryBuffer { "Retained.CullEntries", 1.5f, EBufferInit::Zeroed };
        FSceneBuffer InstanceBlockBoundsBuffer { "Retained.InstanceBlockBounds", 1.5f, EBufferInit::Zeroed };

        // The casters over the world distance field level that merges this frame, one cell per column of its bricks.
        FDistanceFieldGrid WorldDFGrid {
            { "WorldDF.Objects", kSceneBufferGrowth, EBufferInit::Undefined, false }, { "WorldDF.CellCounts", 1.0f, EBufferInit::Zeroed, false },
            { "WorldDF.CellItems", kSceneBufferGrowth, EBufferInit::Undefined, false }, { "WorldDF.Counters", 1.0f, EBufferInit::Zeroed, false },
            { "WorldDF.LargeObjects", 1.0f, EBufferInit::Undefined, false }, MakeSceneRing<RHI::kFramesInFlight>("Readback.WorldDFDemand", 1.0f) };
        // The moving casters around the camera, which DF AO traces near each receiver since the world field leaves them out.
        FDistanceFieldGrid DFAOMoverGrid {
            { "DFAOMovers.Objects", kSceneBufferGrowth, EBufferInit::Undefined, false }, { "DFAOMovers.CellCounts", 1.0f, EBufferInit::Zeroed, false },
            { "DFAOMovers.CellItems", kSceneBufferGrowth, EBufferInit::Undefined, false }, { "DFAOMovers.Counters", 1.0f, EBufferInit::Zeroed, false },
            { "DFAOMovers.LargeObjects", 1.0f, EBufferInit::Undefined, false }, MakeSceneRing<RHI::kFramesInFlight>("Readback.DFAOMoverDemand", 1.0f) };
        // The blocks of retained slots holding a distance-field caster, which every grid's cull walks.
        FSceneBuffer DistanceFieldBlockListBuffer { "DistanceField.Blocks", 1.5f, EBufferInit::Undefined };
        static constexpr uint32 kDFGridCellCapacity = 32u;
        static constexpr uint32 kDFGridMinObjects   = 16384u;
        static constexpr uint32 kTransformStreamGroupSize = 64u;
        // A caster past this count bins in the cull pass itself, slower but never dropped.
        static constexpr uint32 kDFGridMaxLargeCasters = 256u;
        TVector<FInstanceBlockBounds> InstanceBlockBounds;
        TVector<uint32>               DirtyInstanceBlocks;
        TVector<uint32>               BlockMergeScratch;
        // Per block, whether it holds a distance-field caster, and the compact list the sun's distance-field cull walks.
        TVector<uint8>                InstanceBlockHasDF;
        TVector<uint32>               DistanceFieldBlocks;
        bool                          bDistanceFieldBlocksDirty = true;
        TVector<FUIntVector2>         GPUWrittenSlotRanges;
        bool                          bInstanceBlockBoundsValid = false;
        Jobs::FTaskEvent              InstanceBlockBoundsDone;
        bool                          bBlockBoundsRunning = false;
        std::atomic<bool>             bBlockDFChanged{ false };
        bool                          bBlockBoundsLaunched   = false;
        bool                          bBlockBoundsRebuildAll = false;
        uint32                        BlockBoundsNumBlocks   = 0;
        FSceneBuffer RetainedTransformBuffer { "Retained.Transforms", 1.5f, EBufferInit::Zeroed };
        FSceneBuffer RetainedStaticBuffer { "Retained.Static", 1.5f, EBufferInit::Zeroed };
        // Parallel to the static buffer, the splat each slot draws as once it is too small for meshlets.
        FSceneBuffer RetainedProxyBuffer { "Retained.Proxies", 1.5f, EBufferInit::Zeroed };
        FSceneBuffer SurfaceDescBuffer { "Retained.SurfaceDescs", 1.5f, EBufferInit::Zeroed };
        // Slots CullInstances turned into proxies this frame and the indirect draw that splats them, each followed by the late occlusion cull's copy.
        TArray<FSceneBuffer, RHI::kFramesInFlight> ProxyListRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.ProxyList", 1.5f);
        TArray<FSceneBuffer, RHI::kFramesInFlight> ProxyDrawArgsRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.ProxyDrawArgs", 1.0f);
        uint32 ProxyListCapacity = 0;

        // Far plants held as impostor points, their shared types and bounds per point block, grown with their contents kept.
        FSceneBuffer ImpostorPointBuffer { "Impostor.Points", 1.5f, EBufferInit::Zeroed };
        FSceneBuffer ImpostorTypeBuffer { "Impostor.Types", 1.5f, EBufferInit::Zeroed };
        FSceneBuffer ImpostorBlockBuffer { "Impostor.BlockBounds", 1.5f, EBufferInit::Zeroed };
        // Points this frame uploaded and the cull walks, 0 when a buffer did not fit.
        uint32 ImpostorPointsLive = 0;
        // The sun's static shadow casters among the points as (level, point) words, and the strip draw that reads them.
        FSceneBuffer ImpostorShadowList { "Impostor.ShadowList", 1.25f };
        FSceneBuffer ImpostorShadowArgs { "Impostor.ShadowArgs", 1.0f };
        TArray<RHI::FUniqueGPUAllocation, RHI::kFramesInFlight> ImpostorShadowReadback = {};
        uint32 ImpostorShadowCapacity = 0;
        // The most casters a frame asked for, which the list grows toward.
        uint32 ImpostorShadowDemand = 0;
        bool   bImpostorShadowsListed = false;
        TVector<FVector4> ImpostorTouchScratch;
        // One arena per frame slot, since the next frame's upload can run on compute while this frame's passes still read poses.
        TArray<FSceneBuffer, RHI::kFramesInFlight> BoneArenaRing = MakeSceneRing<RHI::kFramesInFlight>("Skinning.BoneArena", 1.5f);
        // The upload serial each slot's arena last matched the mirror at, so it knows which dirty ranges it missed.
        TArray<uint64, RHI::kFramesInFlight>       BoneArenaSyncedSerial = {};
        uint64                                     BoneUploadSerial = 0;
        TVector<FUIntVector2>                      LastBoneUploadRanges;
        RHI::FGPUAllocation GetBoneArena() const { return BoneArenaRing[CurrentFrameSlot]; }
        // Snapshots taken before each frame's incremental uploads land, so motion vectors have a past.
        RHI::FUniqueGPUAllocation                                        PrevRetainedTransformBuffer;
        bool                                                bPrevMotionStateValid = false;
        TVector<FUIntVector2>                               MotionGrassRangeScratch;
        void SnapshotMotionState(RHI::FCmdListH CL);
        FSceneBuffer SkinnedFrameDataBuffer { "Skinning.FrameData", 1.25f };
        FSceneBuffer SkinnedSlotListBuffer { "Skinning.SlotList", 1.5f };
        TVector<uint64>                                     SkinnedSlotBits;
        TVector<FUIntVector2>                               SkinnedRunScratch;
        // Per chunk of the gathered skinned list, its meshlets, longest range and listed slots, then the bases the layout starts each chunk at.
        TVector<FUIntVector3>                               SkinnedLayoutChunks;
        uint32                                              CurrentSkinnedFrameTag = 0;
        // Per-frame posed meshlet spheres, so the cull can reject skinned geometry per meshlet.
        FSceneBuffer SkinnedMeshletBoundsBuffer { "Skinning.MeshletBounds", 1.25f };
        // Same index space and same base as the bounds arena, so the two are sized together.
        FSceneBuffer SkinnedMeshletConeBuffer { "Skinning.MeshletCones", 1.25f };
        uint32                                              SkinnedMeshletBoundsCapacity = 0;
        // Longest per-slot meshlet range, which is the x extent of the bounds dispatch.
        uint32                                              SkinnedBoundsMaxRange = 0;

        // Every gathered slot's surface meshlets, which bounds the skinning dispatch and sizes its work-entry map.
        uint32                                              SkinWorkCapacity = 0;
        // Slots the retained static buffer actually holds, which bounds the header lookup in that pass.
        uint32                                              RetainedStaticCapacity = 0;
        uint32                                              UploadedSurfaceDescs = 0;

        TArray<FSceneBuffer, RHI::kFramesInFlight> VisibleInstanceRing = MakeSceneRing<RHI::kFramesInFlight>("Cull.VisibleInstances", kSceneBufferGrowth);

        // Must run before anything reads Bones(): the skinning dispatch and the in-draw skinning fallback both do.
        void UploadBoneArena(RHI::FCmdListH CL, const FFrameData& Frame);

        // Must run before CullInstances and before the skinning dispatch.
        void UploadSkinnedFrameData(RHI::FCmdListH CL, FFrameData& Frame);
        void SkinnedMeshletBoundsPass(RHI::FCmdListH CL, const FFrameData& Frame);

        // Resolves the frame's GPU-crowd poses and uploads any newly baked clips, before the transfer barrier publishes them.
        void PrepareGpuPoses(RHI::FCmdListH CL, const FFrameData& Frame);
        void UploadGpuPosePools(RHI::FCmdListH CL);

        // Writes the GPU-crowd poses into this slot's bone arena, after its upload and before the first pass that reads bones.
        void EvaluateGpuPoses(RHI::FCmdListH CL);
        FGpuPoseRegistry GpuPoses;

        // Gives every mesh with cloth its particles for the frame and finds what is around it.
        void GatherCloth(TVector<FThreadLocalDrawData>& ThreadLocal);
        NODISCARD FClothLink PlaceCloth(const FClothRequest& Request, const SSkeletalMeshComponent& Component, const FMatrix4& Transform);
        // After the poses it hangs from and before anything reads skinned vertices.
        void SimulateCloth(RHI::FCmdListH CL, const FFrameData& Frame);
        FClothRegistry ClothStates;
        // Zeroed, which is how a particle nothing has simulated yet is told apart.
        FSceneBuffer   ClothVertexBuffer { "Cloth.Vertices", 1.5f, EBufferInit::Zeroed, false };
        // Slots whose list and frame data reached the GPU this frame, zero when either buffer failed to grow.
        uint32 SkinnedSlotsUploaded = 0;

        void DispatchGPUSceneCull(RHI::FCmdListH CL, const FFrameData& Frame);
        bool UploadRetainedInstances(RHI::FCmdListH CL, const FFrameData::FGeometry::FRetainedUpload& Upload);
        void UploadImpostorPoints(RHI::FCmdListH CL, const FFrameData::FGeometry::FRetainedUpload& Upload);
        // Appends the impostor points the camera sees to the proxy list, beside the retained slots CullInstances listed.
        void DispatchCullImpostorPoints(RHI::FCmdListH CL, const FFrameData& Frame, RHI::TGPUSpan<uint32> OutProxyList, RHI::FGPURange OutProxyCount);
        // Lists the points whose impostor lands in a static sun shadow page that draws this frame, ahead of the shadow raster.
        void CullImpostorShadows(RHI::FCmdListH CL);
        // Draws them into the static layer, inside the shadow raster's render pass.
        void DrawImpostorShadows(RHI::FCmdListH CL);
        void WriteRetainedInstances(RHI::FCmdListH CL, const FFrameData::FGeometry::FRetainedUpload& Upload);
        void UploadSurfaceDescs(RHI::FCmdListH CL, const FFrameData::FGeometry::FRetainedUpload& Upload);
        void DispatchCullInstances(RHI::FCmdListH CL, const FFrameData& Frame, FShaderH CullInstancesShader);
        void DispatchDrawPrefix(RHI::FCmdListH CL, const FFrameData& Frame, FShaderH DrawPrefixShader);
        // False when the bucket list could not grow to every view and batch, which skips the frame's meshlet draws.
        bool bCullBucketsValid = false;

        void PublishRetainedUpload();

        // Room for this many moved records in this frame slot's stream, or an empty target when it cannot be had.
        FTransformStreamTarget ReserveTransformStream(uint32 NumMoved);
        void ScatterTransformStream(RHI::FCmdListH CL, const FFrameData::FGeometry::FRetainedUpload& Upload);

        std::atomic<uint32>                                 RetainedDeviceCapacity{0};
        // Set when the impostor buffers lost their contents, so the next publish sends every point and type.
        std::atomic<bool>                                   bImpostorResendAll{true};

        std::atomic<bool>                                   bDepthPyramidValid{false};

        // Set when this frame's shadow levels wait for its depth before their meshlets are culled.
        bool                                                bVirtualShadowsThisFrame = false;

        // What the extract remembers between frames to tell which virtual levels lost their pages.
        struct FVirtualShadowPlacement
        {
            FVector3 LightDir = FVector3(0.0f);
            int64    DepthKeys[VSM_MAX_LEVELS] = {};
            uint32   PoolPages = 0u;
            uint32   Frame = 0u;
            bool     bPlaced = false;
        };
        FVirtualShadowPlacement                             VirtualShadowPlacement;

        // The sun's page table and pool, owned by the render thread and kept across frames.
        struct FVirtualShadowResources
        {
            FSceneBuffer Pages         { "VirtualShadow.Pages", 1.0f };
            FSceneBuffer Masks         { "VirtualShadow.Masks", 1.0f };
            FSceneBuffer FreeStack     { "VirtualShadow.FreeStack", 1.0f };
            FSceneBuffer Counters      { "VirtualShadow.Counters", 1.0f };
            FSceneBuffer StaticList    { "VirtualShadow.StaticList", 1.0f };
            FSceneBuffer RequestedList { "VirtualShadow.RequestedList", 1.0f };
            FSceneBuffer FillArgs      { "VirtualShadow.FillArgs", 1.0f };
            // Small opaque casters the shadow cull hands to the compute raster, an instance and a packed meshlet and view each.
            FSceneBuffer ComputeRasterList { "VirtualShadow.ComputeRasterList", 1.0f };
            // Eligible meshlets the last read-back frame counted, which decides whether the compute raster runs at all.
            uint32       ComputeRasterDemand = 0u;
            bool         bComputeRasterActive = false;
            // Set when the cull counts candidates this frame, so their demand is read back whether or not they were drawn.
            bool         bComputeRasterCounting = false;
            // The Shadow Raster view's record, two words per visible instance, of the levels it drew in compute and in hardware.
            FSceneBuffer ComputeRasterDebug { "VirtualShadow.ComputeRasterDebug", 1.25f };
            uint32       ComputeRasterDebugWords = 0u;
            FSceneImage  Pool;
            // The counters a frame ended with, read back once its slot comes around again.
            TArray<RHI::FUniqueGPUAllocation, RHI::kFramesInFlight> StatsReadback = {};
            uint32       PoolPages = 0u;
            // The pool the read-back requests call for, which it grows toward up to the light's limit.
            uint32       WantedPages = 0u;
            // Read-backs still holding counters from the pool before the last resize.
            uint32       SettleFrames = 0u;
            bool         bInitialized = false;
            // Set when the buffers are new, so the page pass empties the table and fills the free stack first.
            bool         bNeedsTable = false;
        };
        FVirtualShadowResources                             VirtualShadowResources;
        // Allocates the page table and pool for this frame's pool size, true when they are ready to use.
        bool EnsureVirtualShadowResources(RHI::FCmdListH CL);
        // The shadow cull's compute raster inputs this frame, left empty when the compute raster is off.
        void GetVirtualShadowComputeRaster(RHI::FCmdListH CL, RHI::TGPUSpan<FUIntVector2>& OutList, RHI::TGPUSpan<uint32>& OutCursors,
                                           RHI::TGPUSpan<uint32>& OutDebug);
        // The static and dynamic layers' append cursors, which count demand past the list's capacity.
        RHI::TGPUSpan<uint32> GetVirtualShadowComputeCursors() const;

        // A bit per draw whose batch keeps the bare mesh's shape, built once a frame for the camera's compute raster and the sun's.
        TVector<uint32>                                     ComputeRasterBatchBits;
        RHI::TGPUSpan<uint32>                               ComputeRasterBatchSpan;
        // The camera's compute raster, the slots the cull took, its cursor and phase start, and the nearest depth over VisID per pixel.
        FSceneBuffer                                        CameraRasterList    { "VisBuffer.ComputeRasterList", 1.0f };
        FSceneBuffer                                        CameraRasterCursors { "VisBuffer.ComputeRasterCursors", 1.0f };
        FSceneBuffer                                        CameraRasterTarget  { "VisBuffer.ComputeRasterTarget", 1.0f, EBufferInit::Zeroed };
        FUIntVector2                                        CameraRasterSize = FUIntVector2(0);
        // The cull counts eligible meshlets whenever the camera could raster in compute, and hands them over only once a frame had enough to pay for the resolve.
        bool                                                bCameraComputeRasterCounting = false;
        bool                                                bCameraComputeRaster = false;
        uint32                                              LastCameraRasterDemand = 0;
        // Builds the batch bits and readies the camera's compute raster, ahead of the frame's first cull.
        void PrepareComputeRaster(RHI::FCmdListH CL);
        // Rasterizes the meshlets the camera's cull handed over in one phase, then merges them into the VisBuffer and depth.
        void VisBufferComputeRasterPass(RHI::FCmdListH CL, bool bLate);

        // The graphics value the next frame's compute cull waits on, the last submission that reads what the cull rewrites.
        uint64                                              FrameCullGateValue = 0;
        bool ShouldCullOnCompute(const FFrameData& Frame) const;
        static bool HasGrassScatter(const FFrameData& Frame);

        static constexpr float kLongQuiet = 1.0e6f;

        FSceneImage                                         RainOcclusionImage;
        FSceneBuffer                                        RainVisibleBuffer  { "Weather.RainVisible", 1.25f };
        FSceneBuffer                                        RainArgsBuffer     { "Weather.RainArgs", 1.0f };
        FSceneBuffer                                        RainSplashBuffer   { "Weather.Splashes", 1.0f, EBufferInit::Zeroed };
        uint32                                              RainSplashCursor   = 0;
        FSceneBuffer                                        RainDripBuffer     { "Weather.Drips", 1.0f, EBufferInit::Zeroed };
        uint32                                              RainDripCursor     = 0;
        // The splash quads the cull found worth drawing, a raindrop's in the first list and an impact's in the second.
        FSceneBuffer                                        SplashQuadBuffer   { "Weather.SplashQuads", 1.0f };
        FSceneBuffer                                        SplashArgsBuffer   { "Weather.SplashArgs", 1.0f };
        // Seconds since a drip site was last found, so drips finish falling after the rain map stops finding new ones.
        float                                               RainDripQuietSeconds = kLongQuiet;
        // Kept by the extract, the fractions of a splash and a drip test still due.
        float                                               RainSplashesOwed   = 0.0f;
        float                                               RainDripsOwed      = 0.0f;
        uint32                                              WeatherIdleFrames  = 0;
        FSceneBuffer                                        SnowVisibleBuffer  { "Weather.SnowVisible", 1.25f };
        FSceneBuffer                                        SnowArgsBuffer     { "Weather.SnowArgs", 1.0f };

        // Ping-pong ripple, foam and trail field the interaction pass steps around the camera.
        FSceneImage                                         WeatherFieldImages[2];
        FSceneBuffer                                        WeatherSplashBuffer { "Weather.InteractionSplashes", 1.0f, EBufferInit::Zeroed };
        uint32                                              WeatherSplashCursor        = 0;
        // Seconds since the last splash spawned, so the draw stops once every splash has run its course.
        float                                               WeatherSplashQuietSeconds  = kLongQuiet;
        uint32                                              WeatherFieldSimulatedSerial = 0;

        // Kept by the extract, which decides each frame's passes, images and window ahead of the render.
        uint32                                              WeatherFieldParity         = 0;
        uint32                                              WeatherFieldQuietFrames    = ~0u;
        uint32                                              WeatherFieldSerial         = 0;
        float                                               WeatherFieldAccumulator    = 0.0f;
        // In world texels, so the window holds still while the render origin moves.
        FIntVector2                                         WeatherFieldOriginTexel    = FIntVector2(0);
        uint32                                              WeatherFieldResolution     = 0;
        float                                               WeatherFieldTexelWorld     = 0.0f;

        static constexpr uint32 kWeatherRainSplashCapacity   = 8192u;
        static constexpr uint32 kWeatherImpactSplashCapacity = 512u;
        static constexpr uint32 kWeatherRainDripCapacity     = 1024u;

        // Kept by the extract, one per runtime virtual texture written since it loaded, keyed by its bindless index.
        struct FVirtualTextureState
        {
            TWeakObjectPtr<CRuntimeVirtualTexture> Asset;
            FIntVector2 Origin         = FIntVector2(0);
            uint32      Resolution     = 0;
            float       TexelSize      = 0.0f;
            bool        bPlaced        = false;
            // What is left of the last decay that has not landed, since an RGBA8 texel cannot move by less than one step.
            float       DecayRemaining = 1.0f;
            uint32      RefreshRow     = 0;
            uint32      FastRefreshFrames = 0;
            uint64      CaptureKey     = 0;
        };
        struct FViewCaptureState
        {
            double  LastCaptureTime = -1.0;
            uint64  ChangeHash      = 0;
            uint32  CaptureRequests = 0;
            uint64  LastSeenSerial  = 0;
            bool    bCaptured       = false;
        };
        THashMap<ECS::FEntity, FViewCaptureState>           ViewCaptureStates;
        // The component capture being rendered, null for the primary view and editor previews.
        const FFrameData::FCaptureViewData*                 CurrentCapture = nullptr;
        bool                                                bWarnedCaptureViewsFull = false;
        bool                                                bWarnedCaptureFilterSlots = false;

        void  ExtractViewCaptures(ECS::FRegistry& Registry, FFrameData& Frame);
        int32 AcquireCaptureView(const FUIntVector2& Size);
        void  ReleaseIdleCaptureViews();
        void  RenderViewCaptures(RHI::FCmdListH CL);
        bool  ResolveViewCapture(RHI::FCmdListH CL, const FFrameData::FCaptureViewData& Capture);
        bool  CaptureHas(FFrameData::ECaptureFeature Feature) const { return CurrentCapture == nullptr || CurrentCapture->Has(Feature); }
        // Settles what every view shows this frame, and which overlays anything is worth drawing into.
        void  RefreshViewSettings();
        bool  ShowsEditorOverlays() const { return CurrentView->Settings.Shows(ESceneOverlay::Editor); }
        bool  AnyViewIn(ESceneViewMode Mode) const { return Algo::AnyOf(SceneViews, [Mode](const FSceneView& View) { return View.Settings.Mode == Mode; }); }
        // A capture without volumetrics never integrates its froxels, so its fog falls back to the analytic height fog.
        bool  UsesVolumetricFog() const { return RenderFrame->Volumetrics.bVolumetricFog && CaptureHas(FFrameData::ECaptureFeature::Volumetrics); }
        bool  IsLightOnDrawnLayer(const SRenderLayerMask& Layers) const
        {
            return ExtractFrame->ViewLayers.Draws(Layers) || (Layers.Bits & ExtractFrame->Views.CaptureLightLayers) != 0u;
        }

        THashMap<uint32, FVirtualTextureState>              VirtualTextureStates;
        // Where each writer was last frame, so its brush sweeps the whole way it moved.
        THashMap<ECS::FEntity, FVector2>                    VirtualTextureWriterPositions;

        void ExtractVirtualTextures(ECS::FRegistry& Registry, FFrameData& Frame);
        void VirtualTexturePass(RHI::FCmdListH CL);
        void PublishVirtualTextureGlobals(FSceneGlobalData& Globals);

        void PublishWeatherGlobals(FSceneGlobalData& Globals);
        void WeatherOcclusionPass(RHI::FCmdListH CL);
        void WeatherInteractionPass(RHI::FCmdListH CL);
        // Rain streaks and splashes, snow flakes and interaction splashes, all in one pass over the HDR target.
        void WeatherDrawPass(RHI::FCmdListH CL);
        // Copies the scene the drops refract into the water refraction image, returning its bindless index or kIndexNoneU32.
        uint32 CopySceneColorForRain(RHI::FCmdListH CL, RHI::ELoadOp HDRLoadOp);
        void ReleaseIdleWeatherResources();

        // The flow parting the ground fog around the camera, stepped at a fixed rate and kept between frames.
        struct FGroundFogState
        {
            FSceneImage Flow[2];
            FSceneImage Fill[2];
            FSceneImage Obstacles;
            // Kept by the extract, which decides each frame's steps and window ahead of the render.
            uint32      Parity         = 0;
            float       Accumulator    = 0.0f;
            // In world texels, so the window holds still while the render origin moves.
            FIntVector2 OriginTexel    = FIntVector2(0);
            uint32      Resolution     = 0;
            float       TexelWorld     = 0.0f;
            uint32      IdleFrames     = ~0u;
        };
        FGroundFogState GroundFogState;

        void GroundFogObstaclePass(RHI::FCmdListH CL);
        void GroundFogSimPass(RHI::FCmdListH CL);
        void GroundFogMarchPass(RHI::FCmdListH CL);
        void ReleaseIdleGroundFogResources();

        float                                               ShadowMinTexels = 0.0f;

        FSunShadowCache                                     SunShadowCache;
        #if !defined(LE_SHIPPING)
        FShadowRedrawReport                                 ShadowRedraws;
        #endif

        // Kept by the extract, which decides each frame's bricks.
        FWorldDistanceField                                 WorldDistanceField;
        uint32                                              WorldDFIdleFrames = 0u;
        // Where each terrain sat when the field last saw it, so a move or removal marks the old place too.
        struct FWorldDFTerrainBox
        {
            FVector3 Min = FVector3(0.0f);
            FVector3 Max = FVector3(0.0f);
            uint32   SeenUpdate = 0u;
        };
        THashMap<ECS::FEntity, FWorldDFTerrainBox>          WorldDFTerrainBoxes;
        uint32                                              WorldDFUpdateCount = 0u;
        void TouchWorldDFTerrains(const FFrameData& Frame);
        // Kept by the render, which owns the textures.
        TArray<FSceneImage, FWorldDistanceField::kLevels>   WorldDFLevels;
        // Set while the textures may hold what no brick list cleared, until a fresh update lands.
        bool                                                bWorldDFAwaitingFresh = true;

        static constexpr uint32                             kTotalsSlots = 10;
        // The readback carries the totals, then how many meshlets the camera's compute raster could have taken.
        static constexpr uint32                             kCameraRasterDemandSlot = kTotalsSlots;
        static constexpr uint32                             kReadbackSlots = kTotalsSlots + 1u;
#if !defined(LE_SHIPPING)
        // RenderStats.slang's words, kept past the totals on the GPU and past the readback slots on the host.
        static constexpr uint32                             kRenderStatsWords = 8;
#else
        static constexpr uint32                             kRenderStatsWords = 0;
#endif
        // A memory budget alone, 512 MiB a frame slot at the cap, since visibility IDs count from each view's own region of the list.
        static constexpr uint32                             kMaxDrawListEntries = 1u << 26;

        // Must match HISTOGRAM_BINS in LuminanceHistogram.slang and its TILE_DIM^2 thread count.
        static constexpr uint32                             kLuminanceHistogramBins = 256;

        // Frame scratch layout, in bytes. Grass cursors are last because their count is per frame.
        static constexpr uint64                             kScratchCullCountersOffset = 0;
        static constexpr uint64                             kScratchSpdCountersOffset  = 16;
        static constexpr uint32                             kScratchSpdCounterCount    = 2;
        static constexpr uint64                             kScratchHistogramOffset    = 32;
        static constexpr uint64                             kScratchGrassCursorsOffset = 32 + sizeof(uint32) * 256;

        static constexpr uint32                             kAerialLUTSize   = 32;
        static constexpr uint32                             kAerialLUTSlices = 32;

        static constexpr uint32                             kCloudNoiseSize = 128;

        TArray<RHI::FUniqueGPUAllocation, RHI::kFramesInFlight>   MeshletBoundReadback = {};
        uint32                                              LastDrawListRequired = 0;
        // The largest camera view's draws, which its own visibility ID range bounds.
        uint32                                              LastVisIDRequired = 0;
        // Divides every view's LOD error scale while the camera's draws crowd its VisID range, written by the readback and read by Extract.
        TAtomic<float>                                      DrawPressureLODDivisor{1.0f};
        uint32                                              LastVisibleInstances = 0;
        uint32                                              DrawListCapacity = 0;
        uint32                                              BlockListCapacity = 0;
        // A plain running max never decays, pinning the allocation at the session's peak forever.
        struct FDemandWindow
        {
            uint32 Observe(uint32 Demand)
            {
                Current = Math::Max(Current, Demand);
                if (++Frames >= kWindowFrames)
                {
                    Previous = Current;
                    Current  = Demand;
                    Frames   = 0;
                }
                return Math::Max(Current, Previous);
            }

            static constexpr uint32 kWindowFrames = 120;

            uint32 Current  = 0;
            uint32 Previous = 0;
            uint32 Frames   = 0;
        };

        FDemandWindow                                       BlockListDemand;
        // Highest demand seen this session, which sizes the lists for the frames after a camera cut.
        uint32                                              BlockListPeak = 0;
        uint32                                              DrawListPeak = 0;
        uint32                                              VisiblePeak = 0;
        FCullView                                           LastCameraCullView = {};
        bool                                                bHasLastCameraCullView = false;
        uint32                                              CameraCutFramesLeft = 0;
        // A load appends before its readback lands, so the lists hold the whole scene for the frames in between.
        uint32                                              SceneFloorFramesLeft = 0;
        uint32                                              LastSceneVisibilityWords = 0;
        uint32                                              LastSceneGrassSlots = 0;
        FDemandWindow                                       PreSkinDemand;
        FDemandWindow                                       VisibleInstanceDemand;
        FDemandWindow                                       DrawListDemand;
        uint32                                              PreSkinnedVertexCapacity = 0;
        uint32                                              PreSkinnedPrevCapacity = 0;
        uint32                                              MeshSubDrawsPerSlice = 1;
        // Logs only a new peak, since the value alternates with the frame ring.
        uint32                                              LoggedSubDrawPeak = 0;
        uint32                                              LastBlocksRequested = 0;
        uint32                                              LastPreSkinRequested = 0;
        uint32                                              MeshletDrawTagCounter = 0;
        uint32                                              FrameVisibleInstanceCapacity = 0;

        // Instance slots over the last few frames, since anything added after the readback it lags could be visible.
        uint32                                              RecentSlotCounts[RHI::kFramesInFlight + 1] = {};
        uint32                                              RecentSlotCursor = 0;
        void   UpdateMeshletBoundFeedback(uint8 Slot);
        TArray<FSceneBuffer, RHI::kFramesInFlight> MaterialClassifyRing = MakeSceneRing<RHI::kFramesInFlight>("Material.ClassifyBlock", 1.0f, EBufferInit::Undefined, /*bAllowShrink*/ false);
        // GPU-only scratch ordered by the graphics queue, so one copy serves every frame in flight.
        FSceneBuffer MaterialPairList { "Material.PairList", 1.2f };
        
        uint8                                                           CurrentFrameSlot = 0;

        FShadowAtlas                            ShadowAtlas;
        
        THashMap<ECS::FEntity, FTerrainGPUState> TerrainGPUStates;

        // The terrain extract decides which pages are resident and builds them, then TerrainUpdatePass uploads them into the atlases.
        FTerrainPageStreamer                    TerrainPageStreamer;
        // 16-bit heights, RG8 normals and RGBA8 layer weights, one 72 texel slot per page, shared by every terrain.
        FSceneImage                             TerrainHeightAtlas;
        FSceneImage                             TerrainNormalAtlas;
        FSceneImage                             TerrainWeightAtlas;
        FSceneImage                             TerrainHighWeightAtlas;

        // One scatter cursor per (terrain, species position); each records the block it last scattered into, so a reshuffle retires stale blades.
        THashMap<ECS::FEntity, TVector<FGrassGPUState>> GrassGPUStates;

        // One per species scattered this frame, drained by the batched retire that follows the scatters.
        struct FGrassRetireItem
        {
            uint32              SlotBase = 0;
            uint32              Capacity = 0;
            RHI::FGPURange      Cursor;
            RHI::FGPUAllocation PrevCursor;
            RHI::FGPUAllocation CursorReadback;
        };
        TVector<FGrassRetireItem>                       GrassRetireScratch;
        uint32                                          GrassCursorCursor = 0;
        FName                                           LastMissingMeshletDrawBuffer;
        
        THashMap<ECS::FEntity, TVector<FParticleGPUState>> ParticleGPUStates;

        struct FParticleCollisionSource
        {
            ECS::FEntity Entity;
            int32        EmitterIndex = 0;
            RHI::GPUPtr  EventBuffer = 0;
        };
        // One frame slot's copies of the collision lists of emitters that report them, read once the slot comes round again.
        struct FParticleCollisionReadback
        {
            RHI::FUniqueGPUAllocation               Buffer = {};
            TVector<FParticleCollisionSource> Sources;
        };
        TArray<FParticleCollisionReadback, RHI::kFramesInFlight> ParticleCollisionReadback = {};
        // Read back but not yet handed to the components, which the next extract does.
        THashMap<ECS::FEntity, TVector<SParticleCollision>> ParticleCollisionResults;
        void ReadParticleCollisions();
        void CopyParticleCollisions(RHI::FCmdListH CL);

        // One frame slot's copies of the grids of emitters that read theirs back, laid out one after another in Buffer.
        struct FParticleGridReadback
        {
            RHI::FUniqueGPUAllocation             Buffer = {};
            TVector<FParticleGridSnapshot>  Layouts;
            TVector<RHI::GPUPtr>            Grids;
            TVector<ECS::FEntity>           Owners;
        };
        TArray<FParticleGridReadback, RHI::kFramesInFlight> ParticleGridReadback = {};
        THashMap<ECS::FEntity, TVector<FParticleGridSnapshot>> ParticleGridResults;
        void ReadParticleGrids();
        void CopyParticleGrids(RHI::FCmdListH CL);
        THashMap<uint64, TVector<RHI::FUniqueGPUAllocation>>    ParticleBufferPool;
        uint64                                            ParticlePoolBytes = 0;
        // Set once a pooled buffer is handed out this frame, since its previous frame's reads need a barrier before the clear.
        bool                                              bParticlePoolReuseBarrierIssued = false;
        // Emitters given buffers this frame, held under a cap so a mass spawn ramps in over a few frames.
        uint32                                            ParticleSetupsThisFrame = 0;

        // One simulation dispatch, planned before any is recorded so independent emitters can share a barrier.
        struct FParticleSimStep
        {
            RHI::FPipelineH Pipeline;
            // Where this step's FParticleSimArgs sit in ParticleSimArgsScratch.
            uint32          ArgsOffset = 0;
            // Zero for a batched step, whose counters sit in ParticleCounterArena and are cleared together.
            RHI::GPUPtr     SpawnCounter = 0;
            RHI::GPUPtr     EventCounts = 0;
            uint32          Groups = 0;
            // Where Groups starts within the emitter, for work split across dispatches by the group limit.
            uint32          FirstGroup = 0;
            // Zeroed before the dispatch, the way the neighbor counts are before particles are bucketed again.
            RHI::GPUPtr     ClearAddress = 0;
            uint64          ClearBytes = 0;
            bool            bBarrierAfter = false;
            // Batched steps of a later wave read what an earlier wave wrote, so a barrier separates each wave from the next.
            uint8           Wave = 0;
        };
        // Spawn counters for every batched emitter, so one fill clears them all.
        RHI::FUniqueGPUAllocation                               ParticleCounterArena = {};
        uint32                                            ParticleCounterArenaSlots = 0;
        uint32                                            ParticleCounterSlotsUsed = 0;
        // Per-emitter sort arguments gathered for the single compact sort dispatch. Reused each frame.
        TVector<uint8>                                    ParticleSortScratch;
        // Planned simulation arguments, and the emitter and group tables of the dispatch being built. Reused each frame.
        TVector<uint8>                                    ParticleSimArgsScratch;
        TVector<uint8>                                    ParticleSimBatchEmitters;
        TVector<FUIntVector2>                             ParticleSimBatchGroups;
        // One planned particle draw, so consecutive ones on a pipeline go out as a single multi-draw.
        struct FParticleDraw
        {
            RHI::FPipelineH Pipeline;
            bool            bWriteDepth = false;
        };
        // Planned draws with their FParticlePushConstants and FParticleDrawArgsSource bytes. Reused each frame.
        TVector<FParticleDraw>                            ParticleDraws;
        TVector<uint8>                                    ParticleDrawConstants;
        TVector<uint8>                                    ParticleDrawArgSources;
        TVector<uint32>                                   ParticleShadowVertexCounts;
        // Every particle draw's indirect arguments back to back, gathered on the GPU each frame.
        RHI::FUniqueGPUAllocation                               ParticleDrawArgsArena = {};
        uint32                                            ParticleDrawArgsArenaSlots = 0;
        // Single-step emitters with no parent run back to back; the rest keep a barrier around every step. Reused each frame.
        TVector<FParticleSimStep>                         ParticleBatchedSteps;
        TVector<FParticleSimStep>                         ParticleSerialSteps;
        void RecordParticleSimSteps(RHI::FCmdListH CL);
        struct FParticleSimFrame;
        struct FParticleEmitterSim;
        void PruneParticleStates();
        void PrepareParticleSimFrame(FParticleSimFrame& Sim);
        FParticleGPUState* AcquireParticleEmitterState(RHI::FCmdListH CL, const FFrameData::FParticleExtract& Item, FParticleSimFrame& Sim);
        RHI::FPipelineH ResolveParticleSimPipeline(const FFrameData::FParticleExtract& Item, FParticleSimFrame& Sim);
        void SimulateParticleEmitter(RHI::FCmdListH CL, const FFrameData::FParticleExtract& Item, FParticleSimFrame& Sim);
        void PlanParticleSimStep(FParticleEmitterSim& E, FParticleSimFrame& Sim, uint32 StepIndex);
        void QueueParticleEmitterOutputs(FParticleEmitterSim& E, FParticleSimFrame& Sim);
        THashSet<ECS::FEntity>                            ParticleLiveScratch;

        FScenePrimitiveSet                      ScenePrimitives;
        FSceneLightSet                          LightSet;

        // A table kept on the GPU, where a frame sends only the entries that changed.
        template<typename TGPURecord>
        struct TRetainedTable
        {
            explicit TRetainedTable(const char* Name) : Buffer(Name, kSceneBufferGrowth) {}

            FSceneBuffer                   Buffer;
            TSceneRecordUpload<TGPURecord> Upload;
            RHI::TGPUSpan<TGPURecord>      Table;
            std::atomic<bool>              bLost{false};
        };

        // One entity type kept in such a table, fed by the records its sync found changed.
        template<typename TSource>
        struct TRetainedRecords : TRetainedTable<typename TSource::FGPURecord>
        {
            TRetainedRecords() : TRetainedTable<typename TSource::FGPURecord>(TSource::kBufferName) {}

            TSceneEntitySet<TSource> Set;
            // The origin the GPU copy was written against, so a move sends every record again.
            FVector3                 SentOrigin = FVector3(0.0f);
        };

        template<typename TSource>
        void SyncRecords(TRetainedRecords<TSource>& Records, FSceneRecordContext& Context, const FFrameData& Frame)
        {
            Records.Set.Sync(Context);
            if (Records.bLost.exchange(false, std::memory_order_acq_rel) || Records.SentOrigin != Frame.Origin.Value)
            {
                Records.SentOrigin = Frame.Origin.Value;
                Records.Set.MarkAllDirty();
            }
            Records.Set.TakeUploads(Records.Upload, [&](const typename TSource::FRecord& Record) { return TSource::ToGPU(Record, Frame.Origin); });
        }

        template<typename FGPURecord>
        void UploadRecords(RHI::FCmdListH CL, TRetainedTable<FGPURecord>& Records)
        {
            const bool bWritten = WriteRecordTable(CL, Records.Buffer, Records.Upload.Indices, Records.Upload.Records.GetData(), sizeof(FGPURecord), Records.Upload.Count);
            Records.Table = bWritten ? RHI::TGPUSpan<FGPURecord>{ Records.Buffer, Records.Upload.Count } : RHI::TGPUSpan<FGPURecord>{};
            Records.bLost.store(!bWritten && Records.Upload.Count != 0u, std::memory_order_release);
            Records.Upload.Indices.Reset();
            Records.Upload.Records.Reset();
        }

        // False when the table has no room, which leaves the GPU copy stale until every record is sent again.
        bool WriteRecordTable(RHI::FCmdListH CL, FSceneBuffer& Buffer, const TVector<uint32>& Indices, const void* Records, uint64 Stride, uint32 Count);
        void AttachRecordSets(ECS::FRegistry& Registry);
        void DetachRecordSets();
        void UploadRecordTables(RHI::FCmdListH CL);

        TRetainedRecords<FParticleAttractorSource> ParticleAttractorRecords;
        TRetainedRecords<FParticleColliderSource>  ParticleColliderRecords;
        TRetainedRecords<FFogVolumeSource>         FogVolumeRecords;
        TRetainedRecords<FWindBlockerSource>       WindBlockerRecords;
        TRetainedRecords<FWaterSource>             WaterRecords;
        TRetainedRecords<FDecalSource>             DecalRecords;
        TRetainedRecords<FSpriteSource>            SpriteRecords;
        TRetainedRecords<FBillboardSource>         BillboardRecords;
        // Sprite indices far to near within a sort order, rebuilt only when SpriteOrderKey says the view or the sprites changed.
        TRetainedTable<uint32>                     SpriteOrder = TRetainedTable<uint32>("Records.SpriteOrder");
        TVector<FFrameData::FSpriteBatch>          SpriteBatchesRetained;
        uint64                                     SpriteOrderKey = 0;
        // Every text entity's glyphs in world space, rebuilt as a whole when TextKey says any of them could differ.
        TSceneEntitySet<FTextSource>               TextSet;
        TRetainedTable<FGPUGlyph>                  TextGlyphTable = TRetainedTable<FGPUGlyph>("Records.TextGlyphs");
        TVector<FGPUGlyph>                         TextGlyphs;
        TVector<FFrameData::FTextBatch>            TextBatchesRetained;
        uint64                                     TextKey = 0;
        // Record indices in draw order, rebuilt only when DecalOrderKey says the order could differ.
        TRetainedTable<uint32>                     DecalOrder = TRetainedTable<uint32>("Records.DecalOrder");
        TVector<uint32>                            DecalOrderScratch;
        struct FDecalRun { CMaterial* ShaderOwner; uint64 SwitchKey; uint32 First; uint32 Count; };
        TVector<FDecalRun>                         DecalRuns;
        uint64                                     DecalOrderKey = 0;
        FDecalMaterialResolver                     DecalMaterials;
        FDecalParameterSlots                       DecalParameters;
        // The whole retained light set on the GPU, grown with the set's capacity.
        FSceneBuffer                            RetainedLightBuffer      = FSceneBuffer("Lights.Retained", kSceneBufferGrowth);
        FSceneBuffer                            RetainedLightBoundsBuffer = FSceneBuffer("Lights.RetainedBounds", kSceneBufferGrowth);
        FSceneBuffer                            RetainedLightLayerBuffer = FSceneBuffer("Lights.RetainedLayers", kSceneBufferGrowth);
        // A reallocated set holds garbage in slots nothing uploaded yet, so it is zeroed before the next upload.
        bool                                    bRetainedLightsFresh = true;
        // The transforms changed since the last sync, read against the cursor the way a Bevy system reads Changed against its last run.
        TVector<ECS::FEntity>                   MovedTransformScratch;
        ECS::FChangeCursor                      TransformCursor;
        TVector<uint64>                         DirtySlotBits;

        // Merge scratch, sized by draw slots (not by entities). Members so capacity survives frames.

        // The frame's mesh materials plus its terrain materials, the full list classify bins.
        TVector<FFrameData::FDeferredMaterialEntry> DeferredBinScratch;
        TVector<FShaderH>            BinnedDeferredSlotShaders;
        TVector<uint8>               BinnedDeferredSlotKinds;
        // Bit per EMaterialShadingModel among the binned materials, which specializes the lighting dispatch.
        uint32                       BinnedShadingModelMask = 0u;
        // Whether any binned material drives an extended lobe, which keeps the lighting's extended path compiled in.
        bool                         bBinnedExtendedSurface = false;
        TVector<uint32>                         BinnedDeferredSlotByMaterial;
        // Shader handle -> its dense bin, so binning stays linear in the visible material count.
        THashMap<uint64, uint32>                BinnedDeferredSlotLookup;
        bool                                    bWarnedDeferredBinExtent = false;
        bool                                    bWarnedDeferredSlotCap   = false;
        double                                  LastDeferredSlotCapToast = -1.0e9;

        struct FMaterialClassifyLayout
        {
            uint32 NumSlots      = 0;
            uint32 ScreenW       = 0;
            uint32 ScreenH       = 0;
            uint32 PairCapacity  = 0;   // (tile, slot) entries the pair list holds, taken from the allocation
            uint32 OverflowCountOffset = 0;
            uint32 TilesX        = 0;
            uint32 NumTiles      = 0;
            uint32 OverflowCapacity = 0;
            uint64 TileSlotsOffset  = 0;    // byte offsets into the pair list allocation
            uint64 OverflowOffset   = 0;
            uint64 PixelListOffset  = 0;
            uint32 PixelCapacity    = 0;

            // Byte offsets, packed to the live slot count; the shaders take each region by its own address.
            uint32 CountsOffset       = 0;
            uint32 OffsetsOffset      = 0;
            uint32 CursorsOffset      = 0;
            uint32 MaterialArgsOffset = 0;
            uint32 ScatterArgsOffset  = 0;
            uint32 BlockSize          = 0;
        };
        // Zeroed at the top of the classify pass before any early return, so a bail-out frame cannot leave later passes on a stale slot table.
        FMaterialClassifyLayout                 MaterialClassifyLayout;

        bool BuildDeferredMaterialBinning(RHI::FCmdListH CL);

        TVector<uint32>                         ShadowSizeScratch;
        TVector<uint32>                         ShadowSortedScratch;
        // Only the over-budget view trim uses these; persistent so that path allocates nothing.
        TVector<uint32>                         ShadowDropOrderScratch;
        TVector<bool>                           ShadowDropScratch;

        ECS::TEntityMap<FTextRenderCache>       TextCache;


        // What one emitter of an asset contributes whatever the instance, worked out once per asset per extract.
        struct FParticleEmitterStatics
        {
            CParticleEmitter* Emitter            = nullptr;
            int32             EmitterIndex       = 0;
            int32             SourceEmitterIndex = -1;
            uint32            RaisedEventMask    = 0u;
            float             RaisedEventRate    = 0.0f;
            uint32            MeshletHeaderSlot  = 0u;
            uint32            MeshletCount       = 0u;
            uint32            EmissionMeshSlot   = 0u;
            uint32            TextureIndex       = 0u;
            uint32            GridTargetSlot     = RHI::kInvalidHeapSlot;
            FUIntVector2      GridTargetExtent   = FUIntVector2(0u);
            bool              bReady             = false;
        };

        // A run of enabled emitters in ParticleEmitterStatics, and the asset's full emitter count.
        struct FParticleAssetStatics
        {
            int32 FirstEmitter = 0;
            int32 NumEmitters  = 0;
            int32 EmitterCount = 0;
        };

        struct FParticleMaterialStatics
        {
            FShaderH   VertexShader = {};
            FShaderH   PixelShader  = {};
            // Valid for the frame it was resolved in, the base a component's parameter overrides apply over.
            CMaterialInterface* Material = nullptr;
            int32      MaterialIndex = -1;
            EBlendMode BlendMode     = EBlendMode::Translucent;
            bool       bWritesDepth  = false;
            bool       bResolved     = false;
        };

        // One system this extract fills, owning the items from FirstItem for its asset's enabled emitters.
        struct FParticleSystemWork
        {
            ECS::FEntity              Entity;
            SParticleSystemComponent* Component = nullptr;
            int32                     Asset     = -1;
            int32                     FirstItem = 0;
        };

        TVector<FParticleEmitterStatics>        ParticleEmitterStatics;
        TVector<FParticleAssetStatics>          ParticleAssetStatics;
        THashMap<const CParticleSystem*, int32> ParticleAssetLookup;
        TVector<FParticleMaterialStatics>       ParticleMaterialStatics;
        THashMap<CMaterialInterface*, int32>    ParticleMaterialLookup;
        // Per particle item, its slot in ParticleMaterialStatics or -1.
        TVector<int32>                          ParticleItemMaterials;
        TVector<FParticleSystemWork>            ParticleSystemWork;

        int32 PrepareParticleSystems(const auto& ParticleView);
        int32 FindOrBuildParticleAssetStatics(CParticleSystem* PS);
        int32 FindOrResolveParticleMaterial(CMaterialInterface* Candidate);
        void  FillParticleSystemExtracts(FFrameData& Frame, const FParticleSystemWork& Work, const FMatrix4& WorldMatrix);
        void  FillParticleExtract(FFrameData::FParticleExtract& Item, const FParticleEmitterStatics& Statics, const SParticleSystemComponent& Component, int32 MaterialSlot) const;
        void  WriteBackParticleComponents();

        // The dense entities the live lists were last built from, so an unchanged pool rebuilds nothing.
        TVector<ECS::FEntity>                   TerrainDenseSnapshot;
        TVector<ECS::FEntity>                   ParticleDenseSnapshot;
        void RefreshLiveEntities(TSpan<const ECS::FEntity> DenseSlots, TVector<ECS::FEntity>& Live, TVector<ECS::FEntity>& DenseSnapshot);

        // Stamped on cache entries each extract, so the sweep finds the ones nobody visited.
        uint32                                  ExtractSerial = 0;
        static bool PoolMayHaveChanged(const ECS::FRegistry& Registry, ECS::FComponentTypeID TypeID, FPoolWatch& Watch);

        // Sorted before batching so alpha blending composites back to front.
        struct FSpriteSortEntry
        {
            // Sort order in the high half and the inverted depth bits in the low, so ascending is back to front.
            uint64 Key;
            uint32 Index;
            uint32 Pad;
        };
        TVector<FSpriteSortEntry>               SpriteSortScratch;
        TVector<FSpriteSortEntry>               SpriteSortSwap;
        
        TVector<FThreadLocalDrawData>           ThreadLocalStorage;

        // One sink per overlay, made the first time a view shows it.
        TArray<TUniquePtr<FDebugDrawRenderer>, kNumSceneOverlays> DebugSinks;
        ESceneOverlay                           ShownOverlays = ESceneOverlay::None;

        Jobs::FLatch                            ExtractLatch{0};
        Jobs::FTaskEvent                        LightsReady;

        FFrameData                              FrameData;

        FFrameData*                             ExtractFrame = nullptr;  // non-null while Extract runs
        FFrameData*                             RenderFrame  = nullptr;  // non-null while RenderView runs

        // Frames that reached Submit in RenderView, so Output holds a real image rather than undefined memory.
        uint64                                  FramesComposited = 0;

        // Set by whoever presents the display image, and copied into each extracted frame.
        float                                   DisplayHeadroomStops = 0.0f;
        bool                                    bWarnedNoComposite = false;
        bool                                    bWarnedFallbackMaterial = false;

        // A resize destroys Output, and only a ticking world can repaint it. Held until Extract runs.
        FUIntVector2                            PendingPrimarySize = FUIntVector2(0);
        bool                                    bHasPendingPrimarySize = false;
        FUIntVector2                            LastRequestedPrimarySize = FUIntVector2(0);
        double                                  PrimarySizeChangedSeconds = 0.0;

#if USING(WITH_EDITOR)
        // One past the frames in flight plus one, so the newest landed copy is never the one this frame rewrites.
        static constexpr uint32                 PickerReadbackRingSize = RHI::kFramesInFlight + 2;
        static constexpr uint32                 PickerRegionExtent = 64;
        struct FPickerReadbackSlot
        {
            RHI::FUniqueGPUAllocation Readback = {};       // CPURead buffer, Width*Height*4 bytes
            RHI::FUniqueGPUAllocation DepthReadback = {};  // the same window of scene depth, one float per texel
            RHI::FUniqueGPUAllocation FoliageReadback = {}; // one byte per texel, set where the front surface is foliage
            FMatrix4            InverseViewProjection = FMatrix4(1.0f);
            // Unjittered, so two copies taken from a camera that never moved compare equal.
            FMatrix4            InverseView = FMatrix4(1.0f);
            FVector3            CameraLocation = FVector3(0.0f);
            uint32              ImageWidth = 0;     // the picker image the window came from
            uint32              ImageHeight = 0;
            uint32              OriginX = 0;        // top-left of the copied region, in picker texels
            uint32              OriginY = 0;
            uint32              Width = 0;          // region dimensions
            uint32              Height = 0;
            uint64              SubmittedFrame = 0;
            int32               ViewHandle = 0;
            bool                bPending = false;
            bool                bHasDepth = false;
        };
        mutable TArray<FPickerReadbackSlot,     PickerReadbackRingSize> PickerReadbackRing;
        uint64                                  PickerReadbackFrame = 0;
        uint32                                  PickerReadbackWriteIndex = 0;

        TAtomic<uint64>                         PickerCursorPacked = 0;
        TAtomic<int32>                          PickerCursorView = 0;
        uint64                                  PickerCursorThisFrame = 0;
        int32                                   PickerViewThisFrame = 0;

        // Requests bump the serial on the game thread, and the render thread copies once per serial it has not served.
        FPickerReadbackSlot                     SurfaceSnapshot;
        TAtomic<uint32>                         SurfaceSnapshotRequest = 0;
        TAtomic<bool>                           bSurfaceSnapshotWanted = false;
        uint32                                  SurfaceSnapshotServed = 0;
        // Latched by the picker resolve, so the resolve that runs unclipped and the copy that follows agree on one request.
        bool                                    bSurfaceSnapshotThisFrame = false;

        void IssuePickerReadback(RHI::FCmdListH CL);

        // Copies Width by Height texels at Origin of the picker, foliage and depth images into Slot, stamped with this frame's camera.
        void CopyPickerRegion(RHI::FCmdListH CL, FPickerReadbackSlot& Slot, uint32 OriginX, uint32 OriginY, uint32 Width, uint32 Height);


        // The newest finished slot whose window covers the picker texel, or null.
        const FPickerReadbackSlot* FindPickerReadbackSlot(FUIntVector2 Texel, int32 ViewHandle) const;
#endif

    };
}
