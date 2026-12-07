#include "RuntimePCH.h"
#include "SceneRendererInternal.h"

namespace Lumina
{
    namespace
    {
        constexpr uint32 kTerrainShadowSteps      = 48u;

        // How far past a receiver a distance-field caster can still shade it.
        constexpr float  kSunDFMaxTrace           = 1000.0f;

        // Mirror of FDFObject in DistanceFieldGrid.slang.
        struct FDFObject
        {
            FTransform3x4 WorldToLocal;
            FVector4      Sphere;
            FVector3      VolumeMin;
            float         MaxDistance;
            FVector3      VolumeSize;
            float         MinScale;
            uint32        TextureIndex;
            uint32        Flags;
            float         VoxelSize;
            uint32        _Pad0;
        };
        static_assert(sizeof(FDFObject) == 112);

        // Mirror of FDFObjectGrid in DistanceFieldGrid.slang.
        struct FDFObjectGrid
        {
            RHI::TGPUSpan<FDFObject> Objects;
            RHI::TGPUSpan<uint32>    CellCounts;
            RHI::TGPUSpan<uint32>    CellItems;
            RHI::TGPUSpan<uint32>    Counters;
            FVector3                 Right;
            float                    CellSize;
            FVector3                 Up;
            float                    MinRadius;
            FVector2                 Origin;
            uint32                   Dimension;
            float                    SpherePad;
        };
        static_assert(sizeof(FDFObjectGrid) == 112);

        // Mirror of FPushConstants in DistanceFieldGridCull.slang.
        struct FDFGridCullArgs
        {
            RHI::TGPUSpan<uint32>             Blocks;
            RHI::TGPUSpan<FInstanceCullEntry> RetainedCullEntries;
            RHI::TGPUSpan<FTransform3x4>      RetainedTransforms;
            RHI::TGPUSpan<FInstanceStatic>    RetainedStatic;
            RHI::TGPUSpan<uint32>             LargeObjects;
            RHI::TGPUSpan<uint32>             MoverBits;
            uint32                            Casters;
            uint32                            _Pad[3];
            FDFObjectGrid                     Grid;
        };
        static_assert(offsetof(FDFGridCullArgs, Grid) == 112);

        // Mirror of FPushConstants in DistanceFieldGridBin.slang.
        struct FDFGridBinArgs
        {
            RHI::TGPUSpan<uint32> LargeObjects;
            FDFObjectGrid         Grid;
            uint32                bScatter;
        };

        // Mirror of FPushConstants in DistanceFieldGridScan.slang.
        struct FDFGridScanArgs
        {
            RHI::TGPUSpan<uint32> CellCounts;
        };

        // Mirror of FPushConstants in WorldDistanceFieldUpdate.slang.
        struct FWorldDFUpdateArgs
        {
            RHI::TGPUSpan<FWorldDFBrickGPU> Bricks;
            float                           LevelBoxes[FWorldDistanceField::kLevels][4];
            uint32                          Levels[FWorldDistanceField::kLevels];
            uint32                          _Pad;
            FDFObjectGrid                   Grid;
        };
        static_assert(offsetof(FWorldDFUpdateArgs, Grid) == 160);

        // Mirror of FPushConstants in DistanceFieldAO.slang.
        struct FDistanceFieldAOArgs
        {
            uint32        OutputSize[2];
            uint32        DepthSize[2];
            uint32        DepthIndex;
            uint32        GBufferBIndex;
            uint32        SlotImageIndex;
            uint32        OutputUAV;
            float         MaxDistance;
            float         ViewDistance;
            FWorldDistanceFieldGPU Field;
            uint32        bMovers;
            uint32        _Pad0;
            FDFObjectGrid Movers;
        };
        static_assert(offsetof(FDistanceFieldAOArgs, Movers) == 192);

        // Columns of the near mover grid across DF AO's view distance, each a few meters wide.
        constexpr uint32 kDFAOMoverGridDimension = 32u;
        // Mirror of kConeTanHalf in DistanceFieldAO.slang, how wide a cone grows per meter it travels.
        constexpr float  kDFAOConeTanHalf = 0.55f;

        // The field update reads a built grid's spans, and a grid of no cells, which no brick column falls inside, when there is none.
        void CopyRenderLevelBoxes(float (*Out)[4], const float (*World)[4], const FRenderOrigin& Origin)
        {
            for (uint32 Level = 0; Level < FWorldDistanceField::kLevels; ++Level)
            {
                const FVector3 Min = Origin.ToRender(FVector3(World[Level][0], World[Level][1], World[Level][2]));
                Out[Level][0] = Min.x;
                Out[Level][1] = Min.y;
                Out[Level][2] = Min.z;
                Out[Level][3] = World[Level][3];
            }
        }

        FDFObjectGrid MakeGridArgs(const FDistanceFieldGrid& Grid, const FDistanceFieldGridPlacement& Placement)
        {
            FDFObjectGrid Args = {};
            if (!Grid.bReady)
            {
                return Args;
            }
            Args.Objects    = { Grid.Objects, Grid.Objects.CapacityOf<FDFObject>() };
            Args.CellCounts = { Grid.CellCounts, Placement.Dimension * Placement.Dimension + 1u };
            Args.CellItems  = { Grid.CellItems, Grid.CellItems.CapacityOf<uint32>() };
            Args.Counters   = { Grid.Counters, 4u };
            Args.Right      = Placement.Right;
            Args.CellSize   = Placement.CellSize;
            Args.Up         = Placement.Up;
            Args.MinRadius  = Placement.MinRadius;
            Args.Origin     = Placement.Origin;
            Args.Dimension  = Placement.Dimension;
            Args.SpherePad  = Placement.SpherePad;
            return Args;
        }


        // Mirror of FPushConstants in SunFarShadow.slang.
        struct FSunFarShadowArgs
        {
            uint32   ScreenSize[2];
            uint32   DepthIndex;
            uint32   OutputUAV;
            FVector3 ToSun;
            float    TanHalfAngle;
            float    TerrainMaxDistance;
            uint32   TerrainSteps;
            uint32   _Pad[2];
            FWorldDistanceFieldGPU Field;
            float    DFNear;
            float    DFFar;
            float    DFMaxTrace;
            uint32   bDistanceField;
        };

        // Mirror of FPushConstants in SunContactShadow.slang.
        struct FSunContactShadowArgs
        {
            uint32   ScreenSize[2];
            uint32   DepthIndex;
            uint32   GBufferBIndex;
            FVector3 ToSun;
            float    Length;
            uint32   SlotImageIndex;
            uint32   FarMaskIndex;
            uint32   OutputUAV;
            uint32   Steps;
            uint32   _Pad[4];
        };
        static_assert(sizeof(FSunContactShadowArgs) == 64);

        // Matches the trace's numthreads in SunContactShadow.slang.
        constexpr uint32 kSunContactTraceGroup = 8u;
        // Matches kTile in SunContactResolve.slang, whose groups resolve their ordered jitter in shared memory.
        constexpr uint32 kSunContactTile = 16u;
    }

    bool FDefaultSceneRenderer::WantsSunFarShadowMask() const
    {
        if (RenderFrame == nullptr || !RenderFrame->Lighting.LightData.bHasSun)
        {
            return false;
        }
        return RenderFrame->Lighting.SunFarShadow.ContactSteps > 0u || WantsSunFarShadowTrace();
    }

    bool FDefaultSceneRenderer::WantsSunFarShadowTrace() const
    {
        if (RenderFrame == nullptr || !RenderFrame->Lighting.LightData.bHasSun)
        {
            return false;
        }
        const FFrameData& Frame = *RenderFrame;
        if (Frame.Lighting.SunFarShadow.bDistanceField)
        {
            return true;
        }
        if (!Frame.Lighting.SunFarShadow.bTerrain)
        {
            return false;
        }
        for (const FFrameData::FTerrainExtract& Terrain : Frame.Extracts.TerrainExtracts)
        {
            if (Terrain.bCastShadow)
            {
                return true;
            }
        }
        return false;
    }

    bool FDefaultSceneRenderer::SunFarShadowPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame = *RenderFrame;
        const FSceneImage& Mask  = GetNamedImage(ENamedImage::SunFarShadowMask);
        if (!WantsSunFarShadowTrace() || !Mask.IsValid())
        {
            return false;
        }

        static const FShaderH TraceCS = FShaderLibrary::Get("SunFarShadow.slang");
        const FSceneImage& Depth = GetNamedImage(ENamedImage::DepthAttachment);
        const int32 OutputSlot   = Mask.GetMipUAVIndex(0);
        if (!TraceCS || Depth.GetResourceID() < 0 || OutputSlot < 0)
        {
            return false;
        }

        SCENE_GPU_SCOPE(CL, "Sun Far Shadows");

        const auto& Settings = Frame.Lighting.SunFarShadow;

        FSunFarShadowArgs Args = {};
        Args.ScreenSize[0]      = Mask.GetSizeX();
        Args.ScreenSize[1]      = Mask.GetSizeY();
        Args.DepthIndex         = (uint32)Depth.GetResourceID();
        Args.OutputUAV          = (uint32)OutputSlot;
        Args.ToSun              = Settings.ToSun;
        Args.TanHalfAngle       = Settings.TanHalfAngle;
        Args.TerrainMaxDistance = Settings.TerrainDistance;
        // The pass also runs for distance field shadows alone, so the light's terrain switch has to reach the shader.
        Args.TerrainSteps       = Settings.bTerrain ? kTerrainShadowSteps : 0u;
        Args.DFNear             = Settings.DFNear;
        Args.DFFar              = Settings.DFFar;
        Args.DFMaxTrace         = kSunDFMaxTrace;
        Args.Field              = MakeWorldDistanceFieldArgs();
        Args.bDistanceField     = (Settings.bDistanceField && Args.Field.NumLevels > 0u) ? 1u : 0u;

        // Runs even with nothing to trace yet, since the lighting reads whatever this leaves in the mask.
        DispatchCompute(CL, TraceCS, Args,
            RenderUtils::GetGroupCount(Args.ScreenSize[0], 8u),
            RenderUtils::GetGroupCount(Args.ScreenSize[1], 8u), 1);

        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderWrite,
            RHI::EStageFlags::Compute | RHI::EStageFlags::PixelShader, RHI::EAccessFlags::ShaderRead);
        return true;
    }

    // Runs after the GBuffer for its opt-out bit, and multiplies into whatever the far trace left.
    void FDefaultSceneRenderer::SunContactShadowPass(RHI::FCmdListH CL)
    {
        const auto& Settings    = RenderFrame->Lighting.SunFarShadow;
        const FSceneImage& Mask = GetNamedImage(ENamedImage::SunFarShadowMask);
        if (Settings.ContactSteps == 0u || !WantsSunFarShadowMask() || !Mask.IsValid())
        {
            return;
        }

        static const FShaderH ContactCS = FShaderLibrary::Get("SunContactShadow.slang");
        static const FShaderH ResolveCS = FShaderLibrary::Get("SunContactResolve.slang");
        const int32 OutputSlot = Mask.GetMipUAVIndex(0);
        if (!ContactCS || !ResolveCS || OutputSlot < 0)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Sun Contact Shadows");

        FSunContactShadowArgs Args = {};
        Args.ScreenSize[0]  = Mask.GetSizeX();
        Args.ScreenSize[1]  = Mask.GetSizeY();
        Args.DepthIndex     = (uint32)GetNamedImage(ENamedImage::DepthAttachment).GetResourceID();
        Args.GBufferBIndex  = (uint32)GetNamedImage(ENamedImage::GBufferB).GetResourceID();
        Args.ToSun          = Settings.ToSun;
        Args.Length         = Settings.ContactLength;
        Args.SlotImageIndex = (uint32)GetNamedImage(ENamedImage::MaterialSlot).GetResourceID();
        Args.FarMaskIndex   = WantsSunFarShadowTrace() ? (uint32)Mask.GetResourceID() : RHI::kInvalidHeapSlot;
        Args.OutputUAV      = (uint32)OutputSlot;
        Args.Steps          = Settings.ContactSteps;

        DispatchCompute(CL, ContactCS, Args,
            RenderUtils::GetGroupCount(Args.ScreenSize[0], kSunContactTraceGroup),
            RenderUtils::GetGroupCount(Args.ScreenSize[1], kSunContactTraceGroup), 1);

        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderWrite,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::ShaderWrite);

        // The trace filled red whether or not the far trace ran, so the resolve always reads the mask back.
        Args.FarMaskIndex = (uint32)Mask.GetResourceID();
        DispatchCompute(CL, ResolveCS, Args,
            RenderUtils::GetGroupCount(Args.ScreenSize[0], kSunContactTile),
            RenderUtils::GetGroupCount(Args.ScreenSize[1], kSunContactTile), 1);

        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderWrite,
            RHI::EStageFlags::Compute | RHI::EStageFlags::PixelShader, RHI::EAccessFlags::ShaderRead);
    }

    void FDefaultSceneRenderer::UpdateWorldDistanceField(FFrameData& Frame)
    {
        // The idle frames after which the field's 28 MB go back to the pool.
        constexpr uint32 kIdleReleaseFrames = 600u;

        FFrameData::FWorldDF& Out = Frame.WorldDF;
        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        const bool bWanted = (Settings != nullptr && Settings->bDistanceFieldAO)
                          || (Frame.Lighting.LightData.bHasSun && Frame.Lighting.SunFarShadow.bDistanceField)
                          || Frame.SceneGlobalData.CullData.DebugMode == (uint32)ERenderSceneDebugFlags::WorldDistanceField;
        Out.bActive  = false;
        Out.bRelease = false;
        ScenePrimitives.SetStreamDistanceFieldSpheres(bWanted);
        if (!bWanted)
        {
            // Nothing that moves while the field is off reaches it, so it starts over rather than coming back stale.
            if (WorldDFIdleFrames == 0u)
            {
                WorldDistanceField.Reset();
            }
            if (WorldDFIdleFrames < kIdleReleaseFrames && ++WorldDFIdleFrames == kIdleReleaseFrames)
            {
                Out.bRelease = true;
            }
            return;
        }
        WorldDFIdleFrames = 0u;

        const FFrameData::FGeometry::FRetainedUpload& Upload = Frame.Geometry.RetainedUpload;
        const TVector<uint32>& StreamedBlocks = ScenePrimitives.GetStreamedBlocks();
        FSunShadowCache::FSlotChanges Changes;
        Changes.Dirty          = TSpan<const uint32>(Upload.DirtySlots.GetData(), Upload.DirtySlots.Num());
        Changes.DirtyStatic    = TSpan<const uint32>(Upload.DirtyStaticSlots.GetData(), Upload.DirtyStaticSlots.Num());
        Changes.Deactivated    = TSpan<const uint32>(Upload.DeactivatedSlots.GetData(), Upload.DeactivatedSlots.Num());
        Changes.StreamedBlocks = TSpan<const uint32>(StreamedBlocks.GetData(), StreamedBlocks.Num());
        Changes.bFull          = Upload.bFull || Upload.bFullStatic;

        TouchWorldDFTerrains(Frame);
        const TSpan<const FInstanceCullEntry> Entries(ScenePrimitives.GetRetainedCullEntries(), Upload.SlotCount);
        WorldDistanceField.Update(Frame.ViewVolume.GetViewPosition(), Changes, Entries, Out.Update);
        Out.bActive = true;
    }

    FWorldDistanceFieldGPU FDefaultSceneRenderer::MakeWorldDistanceFieldArgs() const
    {
        FWorldDistanceFieldGPU Args = {};
        // Zero levels, which every trace reads as open space, until a fresh update has covered the whole field.
        if (RenderFrame == nullptr || !RenderFrame->WorldDF.bActive || bWorldDFAwaitingFresh)
        {
            return Args;
        }
        for (uint32 Level = 0; Level < FWorldDistanceField::kLevels; ++Level)
        {
            const int32 Index = WorldDFLevels[Level].GetResourceID();
            if (Index < 0)
            {
                return {};
            }
            Args.Levels[Level] = (uint32)Index;
        }
        CopyRenderLevelBoxes(Args.LevelBoxes, RenderFrame->WorldDF.Update.LevelBoxes, RenderFrame->Origin);
        Args.NumLevels = FWorldDistanceField::kLevels;
        return Args;
    }

    void FDefaultSceneRenderer::TouchWorldDFTerrains(const FFrameData& Frame)
    {
        // Terrain heights live outside the retained slots, so their uploads, moves and removals mark the field here.
        const uint32 Update = ++WorldDFUpdateCount;
        for (const FFrameData::FTerrainExtract& Terrain : Frame.Extracts.TerrainExtracts)
        {
            if (Terrain.Resolution < 2)
            {
                continue;
            }
            const FVector3 Origin = FVector3(Terrain.WorldMatrix[3]);
            const float    Half   = Terrain.TileWorldSize * 0.5f;
            const FVector3 Min(Origin.x - Half, Origin.y, Origin.z - Half);
            const FVector3 Max(Origin.x + Half, Origin.y + Terrain.MaxHeight, Origin.z + Half);

            FWorldDFTerrainBox* Known = WorldDFTerrainBoxes.Find(Terrain.Entity);
            if (Known == nullptr || Known->Min != Min || Known->Max != Max)
            {
                if (Known != nullptr)
                {
                    WorldDistanceField.TouchBox(Known->Min, Known->Max);
                }
                WorldDistanceField.TouchBox(Min, Max);
                Known = &WorldDFTerrainBoxes.FindOrAdd(Terrain.Entity);
                Known->Min = Min;
                Known->Max = Max;
            }
            else if (Terrain.HeightChange == FFrameData::EHeightChange::Full)
            {
                WorldDistanceField.TouchBox(Min, Max);
            }
            else if (Terrain.HeightChange == FFrameData::EHeightChange::Rect)
            {
                const float Stride = Terrain.TileWorldSize / (float)(Terrain.Resolution - 1);
                WorldDistanceField.TouchBox(FVector3(Min.x + Terrain.HeightRectMin.x * Stride, Min.y, Min.z + Terrain.HeightRectMin.y * Stride),
                                            FVector3(Min.x + (Terrain.HeightRectMax.x + 1) * Stride, Max.y, Min.z + (Terrain.HeightRectMax.y + 1) * Stride));
            }
            Known->SeenUpdate = Update;
        }

        TVector<ECS::FEntity> Gone;
        for (const auto& [Entity, Box] : WorldDFTerrainBoxes)
        {
            if (Box.SeenUpdate != Update)
            {
                WorldDistanceField.TouchBox(Box.Min, Box.Max);
                Gone.Add(Entity);
            }
        }
        for (ECS::FEntity Entity : Gone)
        {
            WorldDFTerrainBoxes.Remove(Entity);
        }
    }

    void FDefaultSceneRenderer::WorldDistanceFieldPass(RHI::FCmdListH CL)
    {
        const FFrameData::FWorldDF& WorldDF = RenderFrame->WorldDF;
        if (WorldDF.bRelease)
        {
            for (FSceneImage& Level : WorldDFLevels)
            {
                Level.Release();
            }
            WorldDFGrid.Release();
            DFAOMoverGrid.Release();
            bWorldDFAwaitingFresh = true;
        }
        // Once per frame, since every view of it shares the one camera-centered field.
        if (!WorldDF.bActive || CurrentView == nullptr || !CurrentView->bIsPrimary)
        {
            return;
        }

        static const FShaderH UpdateCS = FShaderLibrary::Get("WorldDistanceFieldUpdate.slang");
        if (!UpdateCS)
        {
            WorldDistanceField.RequestReset();
            bWorldDFAwaitingFresh = true;
            return;
        }

        bool bCreated = false;
        for (uint32 Level = 0; Level < FWorldDistanceField::kLevels; ++Level)
        {
            FSceneImage& Image = WorldDFLevels[Level];
            if (Image.IsValid())
            {
                continue;
            }
            RHI::FTextureDesc Desc;
            Desc.Type      = RHI::ETextureType::Tex3D;
            Desc.Dimension = FUIntVector3(FWorldDistanceField::kResolution);
            Desc.Format    = EFormat::R16_FLOAT;
            Desc.Usage     = RHI::EImageUsageFlags::Sampled | RHI::EImageUsageFlags::Storage;
            Image = CreateSceneImage(Desc, true, true);
            RHI::SetDebugName(Image.Texture, "WorldDF.Level");
            bCreated = true;
        }
        // New textures hold nothing a brick list cleared, so the field stays dark to its readers until a fresh update covers every brick.
        if (bCreated && !WorldDF.Update.bFresh)
        {
            WorldDistanceField.RequestReset();
            bWorldDFAwaitingFresh = true;
        }

        const FWorldDistanceField::FFrame& Update = WorldDF.Update;
        if (Update.Bricks.IsEmpty())
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "World Distance Field");

        FWorldDFUpdateArgs Args = {};
        for (uint32 Level = 0; Level < FWorldDistanceField::kLevels; ++Level)
        {
            const int32 UAV = WorldDFLevels[Level].GetMipUAVIndex(0);
            if (UAV < 0)
            {
                WorldDistanceField.RequestReset();
                bWorldDFAwaitingFresh = true;
                return;
            }
            Args.Levels[Level] = (uint32)UAV;
        }
        CopyRenderLevelBoxes(Args.LevelBoxes, Update.LevelBoxes, RenderFrame->Origin);

        if (Update.CompositeLevel < FWorldDistanceField::kLevels)
        {
            const uint32 Level = Update.CompositeLevel;
            const float* Box = Args.LevelBoxes[Level];
            FDistanceFieldGridPlacement Placement;
            Placement.Right     = FVector3(1.0f, 0.0f, 0.0f);
            Placement.Up        = FVector3(0.0f, 0.0f, 1.0f);
            Placement.Origin    = FVector2(Box[0], Box[2]);
            Placement.CellSize  = FWorldDistanceField::BrickWorldSize(Level);
            Placement.Dimension = FWorldDistanceField::kBricksPerAxis;
            Placement.SpherePad = FWorldDistanceField::Band(Level) + FWorldDistanceField::VoxelSize(Level);
            Placement.MinRadius = FWorldDistanceField::MinCasterRadius(Level);

            // An empty scene has no grid to build and no caster to merge, so its bricks rightly come out empty.
            if (BuildDistanceFieldGrid(CL, WorldDFGrid, Placement, EDistanceFieldGridCasters::Settled))
            {
                Args.Grid = MakeGridArgs(WorldDFGrid, Placement);
                RHI::Barriers::ComputeToCompute(CL);
            }
            else if (RenderFrame->Geometry.RetainedUpload.SlotCount > 0u)
            {
                WorldDistanceField.RequestReset();
                bWorldDFAwaitingFresh = true;
                return;
            }
        }

        Args.Bricks = RHI::CopyTransientArray(Update.Bricks.GetData(), Update.Bricks.Num());
        RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(UpdateCS));
        // One group per brick, folded the way WorldDistanceFieldUpdate.slang unfolds it with MAX_DISPATCH_AXIS.
        const FUIntVector2 Groups = RenderUtils::FoldGroupCount((uint32)Update.Bricks.Num());
        RHI::CmdDispatch(CL, MakeArgs(Args), Groups.x, Groups.y, 1u);
        RHI::Barriers::ComputeToCompute(CL);

        if (Update.bFresh)
        {
            bWorldDFAwaitingFresh = false;
        }
    }

    bool FDefaultSceneRenderer::BuildDistanceFieldGrid(RHI::FCmdListH CL, FDistanceFieldGrid& Grid, const FDistanceFieldGridPlacement& Placement, EDistanceFieldGridCasters Casters)
    {
        Grid.bReady = false;
        const FFrameData& Frame = *RenderFrame;

        static const FShaderH CullCS = FShaderLibrary::Get("DistanceFieldGridCull.slang");
        static const FShaderH BinCS  = FShaderLibrary::Get("DistanceFieldGridBin.slang");
        static const FShaderH ScanCS = FShaderLibrary::Get("DistanceFieldGridScan.slang");
        const uint32 RetainedSlots = Frame.Geometry.RetainedUpload.SlotCount;
        const bool bRetainedFits = RetainedSlots > 0
                                && RetainedCullEntryBuffer.CapacityOf<FInstanceCullEntry>() >= RetainedSlots
                                && RetainedTransformBuffer.CapacityOf<FTransform3x4>()     >= RetainedSlots
                                && RetainedStaticBuffer.CapacityOf<FInstanceStatic>()      >= RetainedSlots;
        if (!CullCS || !BinCS || !ScanCS || !bRetainedFits || Placement.Dimension == 0u)
        {
            return false;
        }

        const uint32 NumCells = Placement.Dimension * Placement.Dimension;
        const uint32 MinItems = NumCells * kDFGridCellCapacity;
        // The extra slot past the last cell is where the scan leaves the total.
        const uint32 NumCellSlots = NumCells + 1u;

        // Holds the scan's item total, then the cull's caster and large caster counts.
        constexpr uint32 NumDemands = 3u;
        FSceneBuffer& DemandReadback = Grid.DemandReadback[CurrentFrameSlot];
        const uint32* Demand = DemandReadback.CpuAs<const uint32>();
        const uint32 ItemsWanted   = Demand != nullptr ? Math::Max(Demand[0], MinItems) : MinItems;
        const uint32 ObjectsWanted = Demand != nullptr ? Math::Max(Demand[1], kDFGridMinObjects) : kDFGridMinObjects;
        if (Demand != nullptr && Demand[2] > kDFGridMaxLargeCasters)
        {
            LOG_WARN_ONCE("Renderer: the {} distance-field grid needed {} large casters but holds {}, so it loses casters.", Grid.Objects.DebugName, Demand[2], kDFGridMaxLargeCasters);
        }
        if (DemandReadback.Gpu == 0)
        {
            DemandReadback.Adopt(RHI::Malloc(NumDemands * sizeof(uint32), RHI::kDefaultAlign, RHI::EMemoryType::CPURead));
            if (void* Host = DemandReadback.Cpu)
            {
                RHI::SetDebugName(DemandReadback.Gpu, DemandReadback.DebugName);
                Memory::Memzero(Host, NumDemands * sizeof(uint32));
            }
        }

        ReserveBuffer(CL, Grid.Objects,      (uint64)ObjectsWanted * sizeof(FDFObject), false, false);
        ReserveBuffer(CL, Grid.CellCounts,   (uint64)NumCellSlots * sizeof(uint32), false, false);
        ReserveBuffer(CL, Grid.CellItems,    (uint64)ItemsWanted * sizeof(uint32), false, false);
        ReserveBuffer(CL, Grid.Counters,     4u * sizeof(uint32), false, false);
        ReserveBuffer(CL, Grid.LargeObjects, (uint64)kDFGridMaxLargeCasters * sizeof(uint32), false, false);
        const uint32 NumItems   = Grid.CellItems.CapacityOf<uint32>();
        const uint32 NumObjects = Grid.Objects.CapacityOf<FDFObject>();
        if (NumObjects < kDFGridMinObjects ||
            Grid.LargeObjects.CapacityOf<uint32>() < kDFGridMaxLargeCasters ||
            Grid.CellCounts.CapacityOf<uint32>() < NumCellSlots ||
            NumItems < MinItems ||
            Grid.Counters.CapacityOf<uint32>() < 4u)
        {
            return false;
        }
        if (NumItems < ItemsWanted)
        {
            LOG_WARN_ONCE("Renderer: the {} distance-field grid needed {} cell items but could only grow to {}, so it loses casters.", Grid.Objects.DebugName, ItemsWanted, NumItems);
        }
        if (NumObjects < ObjectsWanted)
        {
            LOG_WARN_ONCE("Renderer: the {} distance-field grid needed {} casters but could only grow to {}, so it loses casters.", Grid.Objects.DebugName, ObjectsWanted, NumObjects);
        }

        RHI::CmdMemzero(CL, RHI::FGPURange{ Grid.CellCounts.Gpu, (uint64)NumCellSlots * sizeof(uint32) });
        RHI::CmdMemzero(CL, RHI::FGPURange{ Grid.Counters.Gpu, 4u * sizeof(uint32) });
        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferWrite,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::ShaderWrite);

        // Spans sized to what was reserved, which MakeGridArgs reads back once the grid is ready.
        Grid.bReady = true;
        FDFGridCullArgs Args = {};
        Args.RetainedCullEntries = { RetainedCullEntryBuffer, RetainedSlots };
        Args.RetainedTransforms  = { RetainedTransformBuffer, RetainedSlots };
        Args.RetainedStatic      = { RetainedStaticBuffer, RetainedSlots };
        Args.LargeObjects        = { Grid.LargeObjects, kDFGridMaxLargeCasters };
        Args.Casters             = (uint32)Casters;
        Args.Grid                = MakeGridArgs(Grid, Placement);
        const TVector<uint32>& MoverBits = Frame.WorldDF.Update.MoverBits;
        if (!MoverBits.IsEmpty())
        {
            Args.MoverBits = RHI::CopyTransientArray(MoverBits.GetData(), (uint32)MoverBits.Num());
        }
        Grid.bReady = false;

        // Only the blocks holding a distance-field caster, unless the block table is not current.
        static_assert(kInstanceCullBlockSize == 64u, "DistanceFieldGridCull.slang walks a block per 64-lane group.");
        const bool bBlockList = bInstanceBlockBoundsValid && !bDistanceFieldBlocksDirty;
        if (bBlockList && DistanceFieldBlocks.IsEmpty())
        {
            Grid.bReady = true;
            return true;
        }
        const uint32 NumGroups = bBlockList ? (uint32)DistanceFieldBlocks.Num() : RenderUtils::GetGroupCount(RetainedSlots, 64u);
        if (bBlockList)
        {
            Args.Blocks = { DistanceFieldBlockListBuffer, (uint32)DistanceFieldBlocks.Num() };
        }

        RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(CullCS));
        // DistanceFieldGridCull.slang undoes the fold with GroupID.y * MAX_DISPATCH_AXIS.
        const FUIntVector2 Groups = RenderUtils::FoldGroupCount(NumGroups);
        RHI::CmdDispatch(CL, MakeArgs(Args), Groups.x, Groups.y, 1u);

        // A group per large caster, then a lane per remaining caster, counted first and scattered once the scan has placed every cell.
        const uint32 BinGroups = kDFGridMaxLargeCasters + RenderUtils::GetGroupCount(NumObjects, 64u);
        FDFGridBinArgs BinArgs = {};
        BinArgs.LargeObjects = Args.LargeObjects;
        BinArgs.Grid         = Args.Grid;
        RHI::Barriers::ComputeToCompute(CL);
        RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(BinCS));
        RHI::CmdDispatch(CL, MakeArgs(BinArgs), BinGroups, 1u, 1u);

        FDFGridScanArgs ScanArgs = {};
        ScanArgs.CellCounts = Args.Grid.CellCounts;
        RHI::Barriers::ComputeToCompute(CL);
        RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(ScanCS));
        RHI::CmdDispatch(CL, MakeArgs(ScanArgs), 1u, 1u, 1u);

        BinArgs.bScatter = 1u;
        RHI::Barriers::ComputeToCompute(CL);
        RHI::CmdSetPipeline(CL, GetOrCreateComputePipeline(BinCS));
        RHI::CmdDispatch(CL, MakeArgs(BinArgs), BinGroups, 1u, 1u);

        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderWrite,
            RHI::EStageFlags::Compute | RHI::EStageFlags::Transfer, RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::TransferRead);
        if (DemandReadback.Gpu != 0)
        {
            RHI::CmdMemcpy(CL, { DemandReadback.Gpu, sizeof(uint32) }, { Grid.CellCounts.Gpu + NumCells * sizeof(uint32), sizeof(uint32) });
            RHI::CmdMemcpy(CL, { DemandReadback.Gpu + sizeof(uint32), 2u * sizeof(uint32) }, { Grid.Counters.Gpu, 2u * sizeof(uint32) });
            RHI::CmdBarrier(CL, RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferWrite, RHI::EStageFlags::Host, RHI::EAccessFlags::HostRead);
        }
        Grid.bReady = true;
        return true;
    }

    bool FDefaultSceneRenderer::WantsDistanceFieldAO(const FSceneView& View) const
    {
        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        return Settings != nullptr && Settings->bDistanceFieldAO && View.bIsPrimary;
    }

    bool FDefaultSceneRenderer::IsDistanceFieldAOTraced() const
    {
        return CurrentView != nullptr && WantsDistanceFieldAO(*CurrentView) && HasVisBufferGeometry()
            && GetNamedImage(ENamedImage::DistanceFieldAO).IsValid() && GetNamedImage(ENamedImage::DistanceFieldAOTrace).IsValid();
    }

    void FDefaultSceneRenderer::DistanceFieldAOPass(RHI::FCmdListH CL)
    {
        if (!IsDistanceFieldAOTraced())
        {
            return;
        }

        static const FShaderH TraceCS    = FShaderLibrary::Get("DistanceFieldAO.slang");
        static const FShaderH UpsampleCS = FShaderLibrary::Get("GTAOUpsample.slang");
        const FSceneImage& Depth  = GetNamedImage(ENamedImage::DepthAttachment);
        const FSceneImage& Trace  = GetNamedImage(ENamedImage::DistanceFieldAOTrace);
        const FSceneImage& Output = GetNamedImage(ENamedImage::DistanceFieldAO);
        const int32 TraceSlot = Trace.GetMipUAVIndex(0);
        if (!TraceCS || !UpsampleCS || Depth.GetResourceID() < 0 || TraceSlot < 0)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Distance Field AO");

        const CRendererSettings* Settings = GetDefault<CRendererSettings>();
        const float MaxDistance  = Math::Max(Settings->DistanceFieldAOMaxDistance, 0.5f);
        const float ViewDistance = Math::Max(Settings->DistanceFieldAOViewDistance, 10.0f);

        // Traced even without a field, since the lighting reads whatever this leaves behind.
        FDistanceFieldAOArgs Args = {};
        Args.OutputSize[0] = Trace.GetSizeX();
        Args.OutputSize[1] = Trace.GetSizeY();
        Args.DepthSize[0]  = Depth.GetSizeX();
        Args.DepthSize[1]  = Depth.GetSizeY();
        Args.DepthIndex     = (uint32)Depth.GetResourceID();
        Args.GBufferBIndex  = (uint32)GetNamedImage(ENamedImage::GBufferB).GetResourceID();
        Args.SlotImageIndex = (uint32)GetNamedImage(ENamedImage::MaterialSlot).GetResourceID();
        Args.OutputUAV      = (uint32)TraceSlot;
        Args.MaxDistance   = MaxDistance;
        Args.ViewDistance  = ViewDistance;
        Args.Field         = MakeWorldDistanceFieldArgs();

        // The world field leaves out whatever is still moving, so those casters are traced from their own fields where they are this frame.
        if (Args.Field.NumLevels > 0u && !RenderFrame->WorldDF.Update.MoverBits.IsEmpty())
        {
            const FVector3 Camera = RenderFrame->RenderView.GetViewPosition();
            FDistanceFieldGridPlacement Placement;
            Placement.Right     = FVector3(1.0f, 0.0f, 0.0f);
            Placement.Up        = FVector3(0.0f, 0.0f, 1.0f);
            Placement.Origin    = FVector2(Camera.x - ViewDistance, Camera.z - ViewDistance);
            Placement.CellSize  = 2.0f * ViewDistance / (float)kDFAOMoverGridDimension;
            Placement.Dimension = kDFAOMoverGridDimension;
            // A pixel gathers its movers from its own cell, so each is binned over everywhere its cones could reach it from.
            Placement.SpherePad = MaxDistance * (1.0f + kDFAOConeTanHalf);
            if (BuildDistanceFieldGrid(CL, DFAOMoverGrid, Placement, EDistanceFieldGridCasters::Moving))
            {
                Args.Movers  = MakeGridArgs(DFAOMoverGrid, Placement);
                Args.bMovers = 1u;
                RHI::Barriers::ComputeToCompute(CL);
            }
        }

        DispatchCompute(CL, TraceCS, Args,
            RenderUtils::GetGroupCount(Args.OutputSize[0], 8u),
            RenderUtils::GetGroupCount(Args.OutputSize[1], 8u), 1);
        RHI::Barriers::ComputeToCompute(CL);

        BilateralUpsample(CL, UpsampleCS, Trace, Output, Depth, 2u, /*bRawHalfDepth*/ true);
    }
}
